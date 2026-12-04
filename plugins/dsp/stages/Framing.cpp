// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// Framing: the boundary between a bit stream and the packets a downlink actually carries.
//
// A chain that stops at bits can only be watched, never used. These four stages are what turns one
// into the other: pack bits into octets, unpack them again, find the CCSDS marker and cut whole
// frames, and throw away the frames whose CRC says they are wrong. They are separate stages and not
// one "decoder" because a chain that only needs two of them should not pay for the third.

#include "StageCommon.h"
#include "StageRegistry.h"

#include <QString>

#include <cstring>

namespace {

using nadir::dspstages::Buffer;
using nadir::dspstages::IDspStage;

// ---------------------------------------------------------------------------------------------
// Bits to octets. The first bit of a byte is the most significant one, which is what every CCSDS
// link in this project transmits; `msbFirst: false` covers the links that do the opposite.
//
// A partial byte is carried into the next call rather than zero-padded at a block boundary. Blocks
// arrive every few milliseconds and hold an arbitrary number of bits, so padding would insert a
// byte every time the count was not a multiple of eight -- and every frame after it would be
// shifted by one bit.
class PackBits final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("bits.pack"); }

    bool configure(const QJsonObject& p) override {
        msbFirst_ = p.value(QStringLiteral("msbFirst")).toBool(true);
        invert_ = p.value(QStringLiteral("invert")).toBool(false);
        reset();
        return true;
    }

    void reset() override {
        partial_ = 0;
        held_ = 0;
        bits_ = 0;
        packed_ = 0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bits) return false;
        out.kind = Buffer::Kind::Bytes;
        out.bytes.clear();
        if (in.bytes.empty()) return true;

        out.bytes.reserve((held_ + in.bytes.size()) / 8 + 1);
        for (const std::uint8_t value : in.bytes) {
            std::uint8_t bit = value ? 1u : 0u;
            if (invert_) bit ^= 1u;
            if (msbFirst_) {
                partial_ = static_cast<std::uint8_t>((partial_ << 1) | bit);
            } else {
                partial_ = static_cast<std::uint8_t>(partial_ | (bit << held_));
            }
            ++bits_;
            if (++held_ == 8) {
                out.bytes.push_back(partial_);
                ++packed_;
                partial_ = 0;
                held_ = 0;
            }
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("bits"), static_cast<qint64>(bits_));
        m.insert(QStringLiteral("bytes"), static_cast<qint64>(packed_));
        m.insert(QStringLiteral("held"), held_);   // bits waiting for the rest of their byte
        return m;
    }

private:
    bool msbFirst_ = true;
    bool invert_ = false;
    std::uint8_t partial_ = 0;
    int held_ = 0;
    std::uint64_t bits_ = 0;
    std::uint64_t packed_ = 0;
};

// ---------------------------------------------------------------------------------------------
// Octets to bits: the inverse, and the way a chain reads a file of frames back as bits.
class UnpackBits final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("bits.unpack"); }

    bool configure(const QJsonObject& p) override {
        msbFirst_ = p.value(QStringLiteral("msbFirst")).toBool(true);
        invert_ = p.value(QStringLiteral("invert")).toBool(false);
        bits_ = 0;
        return true;
    }

    void reset() override { bits_ = 0; }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bytes) return false;
        out.kind = Buffer::Kind::Bits;
        out.bytes.clear();
        out.bytes.resize(in.bytes.size() * 8);
        std::size_t at = 0;
        for (const std::uint8_t byte : in.bytes) {
            for (int b = 0; b < 8; ++b) {
                const int shift = msbFirst_ ? (7 - b) : b;
                std::uint8_t bit = static_cast<std::uint8_t>((byte >> shift) & 1u);
                if (invert_) bit ^= 1u;
                out.bytes[at++] = bit;
            }
        }
        bits_ += at;
        return true;
    }

    QJsonObject metrics() const override {
        return {{QStringLiteral("bits"), static_cast<qint64>(bits_)}};
    }

private:
    bool msbFirst_ = true;
    bool invert_ = false;
    std::uint64_t bits_ = 0;
};

// ---------------------------------------------------------------------------------------------
// Find the CCSDS attached sync marker and cut whole frames out of a byte stream.
//
// A datagram does not start on a frame boundary and the transport in front of it may be a UDP
// header, a PID filter or nothing at all, so the boundary is found by scanning for the marker
// rather than by counting. What comes out is whole frames only: a fragment handed to a Reed-Solomon
// stage is a codeword that cannot be corrected.
class CaduFramer final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("frames.cadu"); }

    bool configure(const QJsonObject& p) override {
        const QByteArray hex = p.value(QStringLiteral("sync")).toString(QStringLiteral("1ACFFC1D")).toLatin1();
        sync_.clear();
        for (int i = 0; i + 1 < hex.size(); i += 2) {
            bool ok = false;
            const int value = hex.mid(i, 2).toInt(&ok, 16);
            if (!ok) { sync_.clear(); break; }
            sync_.push_back(static_cast<std::uint8_t>(value));
        }
        if (sync_.empty()) sync_ = {0x1A, 0xCF, 0xFC, 0x1D};
        frameBytes_ = std::clamp(p.value(QStringLiteral("frameBytes")).toInt(1024), 16, 65536);
        // A frame is emitted from its marker: the marker is what a downstream Reed-Solomon stage
        // expects at offset zero, and dropping it here would only make that stage scan again.
        buf_.clear();
        pos_ = 0;
        frames_ = 0;
        dropped_ = 0;
        return frameBytes_ > int(sync_.size());
    }

    void reset() override {
        buf_.clear();
        pos_ = 0;
        frames_ = 0;
        dropped_ = 0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bytes) return false;
        out.kind = Buffer::Kind::Bytes;
        out.bytes.clear();
        // Consumed bytes are dropped in one go: erasing per frame would make a long reception
        // quadratic in the frame count.
        if (pos_ > 65536) {
            buf_.erase(buf_.begin(), buf_.begin() + std::ptrdiff_t(pos_));
            pos_ = 0;
        }
        if (!in.bytes.empty()) buf_.insert(buf_.end(), in.bytes.begin(), in.bytes.end());
        slice(out);
        return true;
    }

    void finish() override {
        // Whatever is left is a partial frame: it is counted, not emitted, because half a codeword
        // reads as a whole one to everything downstream.
        dropped_ += buf_.size() - pos_;
        buf_.clear();
        pos_ = 0;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("frames"), static_cast<qint64>(frames_));
        m.insert(QStringLiteral("dropped"), static_cast<qint64>(dropped_));
        m.insert(QStringLiteral("buffered"), static_cast<qint64>(buf_.size() - pos_));
        return m;
    }

private:
    void slice(Buffer& out) {
        const std::size_t marker = sync_.size();
        const std::size_t frame = static_cast<std::size_t>(frameBytes_);
        while (true) {
            // Skip to the next marker. A marker can straddle two blocks, so the last marker-1 bytes
            // are kept when none is found.
            std::size_t at = pos_;
            while (at + marker <= buf_.size()) {
                if (std::memcmp(buf_.data() + at, sync_.data(), marker) == 0) break;
                ++at;
            }
            if (at + marker > buf_.size()) {
                // Keep the tail a marker could straddle, and account for what that discards. When
                // the buffer is shorter than the marker there is nothing yet to keep.
                const std::size_t keep = buf_.size() >= marker - 1 ? buf_.size() - (marker - 1) : 0;
                if (keep > pos_) {
                    dropped_ += keep - pos_;
                    pos_ = keep;
                }
                return;
            }
            dropped_ += at - pos_;
            pos_ = at;
            if (buf_.size() - pos_ < frame) return;
            out.bytes.insert(out.bytes.end(), buf_.begin() + std::ptrdiff_t(pos_),
                             buf_.begin() + std::ptrdiff_t(pos_ + frame));
            pos_ += frame;
            ++frames_;
        }
    }

    std::vector<std::uint8_t> sync_;
    int frameBytes_ = 1024;
    std::vector<std::uint8_t> buf_;
    std::size_t pos_ = 0;      // consumed prefix, dropped in one go rather than per frame
    std::uint64_t frames_ = 0;
    std::uint64_t dropped_ = 0;
};

// ---------------------------------------------------------------------------------------------
// CRC check: the filter that stops damaged frames before they reach a file.
//
// Two polynomials, both used by the links here: CRC-16/CCITT (0x1021) as the S-VISSR sectors and
// the HRIT virtual channels use it, and CRC-32/MPEG-2 (0x04C11DB7, no reflection, no final xor) as
// CCSDS uses it over a transfer frame. The check covers everything before the trailer, which is
// where a transmitter puts the remainder.
class CrcCheck final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("crc.verify"); }

    bool configure(const QJsonObject& p) override {
        const QString type = p.value(QStringLiteral("crc")).toString(QStringLiteral("crc16")).toLower();
        width32_ = type.startsWith(QStringLiteral("crc32"));
        trailer_ = std::clamp(p.value(QStringLiteral("trailerBytes")).toInt(width32_ ? 4 : 2),
                              width32_ ? 4 : 2, 4);
        frameBytes_ = p.value(QStringLiteral("frameBytes")).toInt(0);   // 0: the buffer is one frame
        drop_ = p.value(QStringLiteral("drop")).toBool(true);
        frames_ = passed_ = failed_ = 0;
        return true;
    }

    void reset() override { frames_ = passed_ = failed_ = 0; }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bytes) return false;
        out.kind = Buffer::Kind::Bytes;
        out.bytes.clear();
        if (in.bytes.empty()) return true;

        const std::size_t size = frameBytes_ > 0 ? static_cast<std::size_t>(frameBytes_) : in.bytes.size();
        for (std::size_t at = 0; at + size <= in.bytes.size(); at += size) {
            const std::uint8_t* frame = in.bytes.data() + at;
            ++frames_;
            const std::size_t body = size - static_cast<std::size_t>(trailer_);
            const std::uint32_t computed = width32_ ? crc32(frame, body) : crc16(frame, body);
            std::uint32_t received = 0;
            for (int i = 0; i < trailer_; ++i)
                received = (received << 8) | frame[body + static_cast<std::size_t>(i)];
            if (computed == received) {
                ++passed_;
                out.bytes.insert(out.bytes.end(), frame, frame + size);
            } else {
                ++failed_;
                if (!drop_) out.bytes.insert(out.bytes.end(), frame, frame + size);
            }
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("frames"), static_cast<qint64>(frames_));
        m.insert(QStringLiteral("passed"), static_cast<qint64>(passed_));
        m.insert(QStringLiteral("failed"), static_cast<qint64>(failed_));
        return m;
    }

private:
    static std::uint16_t crc16(const std::uint8_t* data, std::size_t size) {
        std::uint16_t crc = 0xFFFF;
        for (std::size_t i = 0; i < size; ++i) {
            crc ^= static_cast<std::uint16_t>(data[i]) << 8;
            for (int b = 0; b < 8; ++b)
                crc = static_cast<std::uint16_t>((crc & 0x8000u) ? ((crc << 1) ^ 0x1021u) : (crc << 1));
        }
        return crc;
    }

    static std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
        std::uint32_t crc = 0xFFFFFFFFu;
        for (std::size_t i = 0; i < size; ++i) {
            crc ^= static_cast<std::uint32_t>(data[i]) << 24;
            for (int b = 0; b < 8; ++b)
                crc = (crc & 0x80000000u) ? ((crc << 1) ^ 0x04C11DB7u) : (crc << 1);
        }
        return crc;
    }

    bool width32_ = false;
    int trailer_ = 2;
    int frameBytes_ = 0;
    bool drop_ = true;
    std::uint64_t frames_ = 0;
    std::uint64_t passed_ = 0;
    std::uint64_t failed_ = 0;
};

}  // namespace

namespace nadir::dspstages {

void addFraming(std::vector<Entry>& entries) {
    using nadir::sdk::Buffer;
    const auto bits = Buffer::Kind::Bits;
    const auto bytes = Buffer::Kind::Bytes;
    entries.push_back({{QStringLiteral("bits.pack"), NADIR_TEXT("Bits to octets"),
                        NADIR_TEXT("most significant bit first; a partial byte is carried, never padded"),
                        bits, bytes, false},
                       [] { return static_cast<IDspStage*>(new PackBits); }});
    entries.push_back({{QStringLiteral("bits.unpack"), NADIR_TEXT("Octets to bits"),
                        NADIR_TEXT("expands each byte to eight bits, the inverse of bits.pack"),
                        bytes, bits, false},
                       [] { return static_cast<IDspStage*>(new UnpackBits); }});
    entries.push_back({{QStringLiteral("frames.cadu"), NADIR_TEXT("CADU framer"),
                        NADIR_TEXT("scans for the CCSDS marker and emits whole frames from it"),
                        bytes, bytes, false},
                       [] { return static_cast<IDspStage*>(new CaduFramer); }});
    entries.push_back({{QStringLiteral("crc.verify"), NADIR_TEXT("CRC check"),
                        NADIR_TEXT("CRC-16/CCITT or CRC-32/MPEG-2 trailer, drops frames that fail"),
                        bytes, bytes, false},
                       [] { return static_cast<IDspStage*>(new CrcCheck); }});
}

}  // namespace nadir::dspstages
