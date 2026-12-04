// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// Forward error correction and the coding chain: the symbol-level codecs plus the two codes the
// CCSDS links use (convolutional + Reed-Solomon), and the randomiser that sits between them.
//
// The Viterbi and BCJR decoders come from the GK-2A data link layer, which is the CCSDS one; the
// Reed-Solomon stage wraps the same implementation the live receiver uses, so a chain in JSON
// corrects exactly what the application corrects.

#include "StageCommon.h"
#include "StageRegistry.h"

#include "bcjr.h"
#include "gk2adecoder.h"

namespace {

using nadir::dspstages::Buffer;
using nadir::dspstages::Complex;
using nadir::dspstages::IDspStage;
using nadir::dspstages::kPi;

class ConvEncoder final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("conv.k7.enc"); }
    bool configure(const QJsonObject&) override { return true; }
    void reset() override { state_ = 0; }
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bits) return false;
        out.kind = Buffer::Kind::Bits;
        out.bytes.clear();
        for (const auto bit : in.bytes) {
            state_ = ((state_ << 1) | (bit & 1u)) & 0x7F;
            // The same polynomials the decoder uses, so the two cannot drift apart.
            const std::uint8_t b0 = parity(state_ & 0x79);
            const std::uint8_t b1 = parity(state_ & 0x5B);
            out.bytes.push_back(b0);
            out.bytes.push_back(b1);
        }
        return true;
    }
    QJsonObject metrics() const override { return {}; }

private:
    static std::uint8_t parity(std::uint8_t value) {
        value ^= value >> 4;
        value ^= value >> 2;
        value ^= value >> 1;
        return value & 1u;
    }
    std::uint32_t state_ = 0;
};

class Interleaver final : public IDspStage {
public:
    explicit Interleaver(bool encode) : encode_(encode) {}
    QString id() const override { return encode_ ? QStringLiteral("interleave.block") : QStringLiteral("deinterleave.block"); }
    bool configure(const QJsonObject& p) override {
        depth_ = std::max(1, p.value(QStringLiteral("depth")).toInt(4));
        return true;
    }
    void reset() override {}
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bits) return false;
        out.kind = Buffer::Kind::Bits;
        out.bytes.assign(in.bytes.size(), 0u);
        // Row/column block interleaver: write across, read down. The inverse is the same shape.
        const std::size_t rows = static_cast<std::size_t>(depth_);
        if (in.bytes.empty() || rows == 0) return true;
        const std::size_t columns = (in.bytes.size() + rows - 1) / rows;
        for (std::size_t i = 0; i < in.bytes.size(); ++i) {
            const std::size_t row = i / columns;
            const std::size_t column = i % columns;
            const std::size_t target = encode_ ? column * rows + row : row * columns + column;
            if (target < out.bytes.size()) out.bytes[target] = in.bytes[i];
        }
        return true;
    }

private:
    bool encode_ = true;
    int depth_ = 4;
};

// ---------------------------------------------------------------------------------------------
// The composite demodulators and the two FEC decoders, as stages.
//
// They stay whole on purpose: PskDemod is one object with a carrier and a timing loop that share
// state, and splitting it into two stages that both own half the loop would be a worse design than
// the one already measured against the recordings.
// ---------------------------------------------------------------------------------------------

class ViterbiStage final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("fec.viterbi.r12"); }
    bool configure(const QJsonObject& p) override {
        depth_ = p.value(QStringLiteral("tracebackDepth")).toInt(nadirstation::gk2a::kDecisionDelay);
        decoder_ = std::make_unique<nadirstation::gk2a::ViterbiDecoder>(depth_);
        return true;
    }
    void reset() override { if (decoder_) decoder_->resetStream(); }
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Soft || !decoder_) return false;
        out.kind = Buffer::Kind::Bits;
        out.bytes = decoder_->decodeStreaming(in.soft, false);
        return true;
    }
    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("tracebackDepth"), depth_);
        return m;
    }

private:
    std::unique_ptr<nadirstation::gk2a::ViterbiDecoder> decoder_;
    int depth_ = nadirstation::gk2a::kDecisionDelay;
};

class BcjrStage final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("fec.bcjr.k7"); }
    bool configure(const QJsonObject& p) override {
        gain_ = static_cast<float>(p.value(QStringLiteral("gain")).toDouble(1.0));
        differential_ = p.value(QStringLiteral("differential")).toBool(false);
        return true;
    }
    void reset() override {}
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Soft || in.soft.size() < 2) return false;
        std::vector<std::int8_t> quantised(in.soft.size());
        for (std::size_t i = 0; i < in.soft.size(); ++i)
            quantised[i] = static_cast<std::int8_t>(std::lround(std::clamp(in.soft[i] * 127.0f, -127.0f, 127.0f)));
        out.kind = Buffer::Kind::Soft;
        nadirstation::gk2a::BcjrK7::run(quantised.data(), in.soft.size() / 2, nullptr, gain_, 0, 0, out.soft,
                                        differential_);
        return true;
    }

private:
    float gain_ = 1.0f;
    bool differential_ = false;
};


// ---------------------------------------------------------------------------------------------
// CCSDS randomiser: the additive PN sequence that sits between the frame and the code.
//
// A transfer frame is XORed with a fixed sequence (h(x) = x^8 + x^7 + x^5 + x^3 + 1) so that a
// payload of zeros does not become a carrier of zeros, which would starve the symbol timing loop.
// XOR is its own inverse, so the same stage scrambles at the transmitter and descrambles here.
// ---------------------------------------------------------------------------------------------
class Randomiser final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("fec.randomize"); }

    bool configure(const QJsonObject& p) override {
        const int seed = p.value(QStringLiteral("seed")).toInt(0xFF);
        state_ = static_cast<std::uint8_t>(seed & 0xFF);
        return true;
    }

    void reset() override { state_ = 0xFF; }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bits) return false;
        out.kind = Buffer::Kind::Bits;
        out.bytes.resize(in.bytes.size());
        for (std::size_t i = 0; i < in.bytes.size(); ++i) {
            const std::uint8_t sequenceBit = static_cast<std::uint8_t>((state_ >> 7) & 1u);
            // Taps at 8, 7, 5 and 3; the register shifts towards the output bit.
            const std::uint8_t feedback = static_cast<std::uint8_t>(
                (((state_ >> 7) ^ (state_ >> 6) ^ (state_ >> 4) ^ (state_ >> 2)) & 1u));
            state_ = static_cast<std::uint8_t>(((state_ << 1) | feedback) & 0xFF);
            out.bytes[i] = static_cast<std::uint8_t>((in.bytes[i] ? 1u : 0u) ^ sequenceBit);
        }
        return true;
    }

private:
    std::uint8_t state_ = 0xFF;
};

// ---------------------------------------------------------------------------------------------
// Reed-Solomon (255,223), the CCSDS interleaved code.
//
// The same code the live GK-2A receiver corrects with, wrapped rather than reimplemented: a chain in
// JSON and the application then agree on what "corrected" means. Depth 4 is the CCSDS interleave;
// the correction is all-or-nothing per codeword, so a CADU that is beyond the code passes through
// unchanged and is still visible to whatever follows.
// ---------------------------------------------------------------------------------------------
class ReedSolomonStage final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("fec.rs.255.223"); }

    bool configure(const QJsonObject& p) override {
        depth_ = std::clamp(p.value(QStringLiteral("interleaveDepth")).toInt(4), 1, 5);
        dualBasis_ = p.value(QStringLiteral("dualBasis")).toBool(true);
        corrected_ = 0;
        failed_ = 0;
        return true;
    }

    void reset() override {
        corrected_ = 0;
        failed_ = 0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bytes) return false;
        out.kind = Buffer::Kind::Bytes;
        out.bytes = in.bytes;
        constexpr std::size_t kCaduBytes = 1024;
        if (out.bytes.size() % kCaduBytes != 0) return true;   // not a whole CADU: pass it on
        for (std::size_t offset = 0; offset + kCaduBytes <= out.bytes.size(); offset += kCaduBytes) {
            std::vector<std::uint8_t> cadu(out.bytes.begin() + std::ptrdiff_t(offset),
                                           out.bytes.begin() + std::ptrdiff_t(offset + kCaduBytes));
            const int changed = nadirstation::gk2a::rsCorrect(cadu, depth_, dualBasis_);
            if (changed < 0) {
                ++failed_;
                continue;
            }
            if (changed > 0) ++corrected_;
            std::copy(cadu.begin(), cadu.end(), out.bytes.begin() + std::ptrdiff_t(offset));
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("correctedCadus"), static_cast<int>(corrected_));
        m.insert(QStringLiteral("uncorrectableCadus"), static_cast<int>(failed_));
        m.insert(QStringLiteral("interleaveDepth"), depth_);
        return m;
    }

private:
    int depth_ = 4;
    bool dualBasis_ = true;
    std::uint64_t corrected_ = 0;
    std::uint64_t failed_ = 0;
};

}  // namespace

namespace nadir::dspstages {

void addFec(std::vector<Entry>& entries) {
    using nadir::sdk::Buffer;
    const auto bits = Buffer::Kind::Bits;
    const auto soft = Buffer::Kind::Soft;
    const auto bytes = Buffer::Kind::Bytes;
    entries.push_back({{QStringLiteral("conv.k7.enc"), NADIR_TEXT("Convolutional encoder"),
                        NADIR_TEXT("rate 1/2, K=7, the polynomials the decoder uses"), bits, bits, false},
                       [] { return static_cast<IDspStage*>(new ConvEncoder); }});
    entries.push_back({{QStringLiteral("interleave.block"), NADIR_TEXT("Block interleaver"),
                        NADIR_TEXT("row/column, depth in rows"), bits, bits, false},
                       [] { return static_cast<IDspStage*>(new Interleaver(true)); }});
    entries.push_back({{QStringLiteral("deinterleave.block"), NADIR_TEXT("Block deinterleaver"),
                        NADIR_TEXT("the inverse of interleave.block"), bits, bits, false},
                       [] { return static_cast<IDspStage*>(new Interleaver(false)); }});
    entries.push_back({{QStringLiteral("fec.viterbi.r12"), NADIR_TEXT("Viterbi r=1/2 K=7"),
                        NADIR_TEXT("streaming, 64 states, decision delay 160"), soft, bits, false},
                       [] { return static_cast<IDspStage*>(new ViterbiStage); }});
    entries.push_back({{QStringLiteral("fec.bcjr.k7"), NADIR_TEXT("BCJR K=7"),
                        NADIR_TEXT("soft-output, for the rescue path"), soft, soft, false},
                       [] { return static_cast<IDspStage*>(new BcjrStage); }});
    entries.push_back({{QStringLiteral("fec.randomize"), NADIR_TEXT("CCSDS randomiser"),
                        NADIR_TEXT("additive PN sequence; scrambles and descrambles alike"), bits, bits, false},
                       [] { return static_cast<IDspStage*>(new Randomiser); }});
    entries.push_back({{QStringLiteral("fec.rs.255.223"), NADIR_TEXT("Reed-Solomon (255,223)"),
                        NADIR_TEXT("interleaved CCSDS code, corrects up to 16 bytes a codeword"),
                        bytes, bytes, false},
                       [] { return static_cast<IDspStage*>(new ReedSolomonStage); }});
}

}  // namespace nadir::dspstages
