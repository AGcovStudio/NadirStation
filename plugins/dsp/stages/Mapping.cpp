// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// Mapping: between symbols and bits, in both directions and in both representations.
//
// Slicers turn a symbol into a soft value or a hard bit; the mappers do the reverse so a loopback
// test can build a signal; the differential stages undo the NRZ-M / NRZ-S encoding a transparent
// downlink applies so that a 180 degree phase slip costs two bits instead of the rest of the frame.
// The frame sync stage is here as well: it is the same idea, a decision taken on the bit stream.

#include "StageCommon.h"
#include "StageRegistry.h"

#include <deque>

namespace {

using nadir::dspstages::Buffer;
using nadir::dspstages::Complex;
using nadir::dspstages::IDspStage;
using nadir::dspstages::kPi;

class SlicerSoft final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("slicer.soft"); }
    bool configure(const QJsonObject& p) override {
        scale_ = static_cast<float>(p.value(QStringLiteral("scale")).toDouble(1.0));
        return true;
    }
    void reset() override {}
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Soft;
        out.soft.resize(in.iq.size());
        for (std::size_t i = 0; i < in.iq.size(); ++i) out.soft[i] = in.iq[i].real() * scale_;
        return true;
    }

private:
    float scale_ = 1.0f;
};

class SlicerBits final : public IDspStage {

public:
    QString id() const override { return QStringLiteral("slicer.bits"); }
    bool configure(const QJsonObject&) override { return true; }
    void reset() override {}
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Bits;
        out.bytes.resize(in.iq.size());
        for (std::size_t i = 0; i < in.iq.size(); ++i) out.bytes[i] = in.iq[i].real() >= 0.0f ? 0u : 1u;
        return true;
    }
};

// ---------------------------------------------------------------------------------------------
// Test transmitter: bits to a shaped BPSK signal, so a chain can be exercised without a recording.
// ---------------------------------------------------------------------------------------------

class BpskMapper final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("map.bpsk"); }

    bool configure(const QJsonObject& p) override {
        sps_ = std::max(1, p.value(QStringLiteral("samplesPerSymbol")).toInt(4));
        alpha_ = static_cast<float>(p.value(QStringLiteral("alpha")).toDouble(0.35));
        span_ = p.value(QStringLiteral("span")).toInt(6);
        offset_ = static_cast<float>(p.value(QStringLiteral("carrierOffset")).toDouble(0.0));
        // Pulse shaping at the transmitter: the receiver's matched filter then removes it. With
        // span 0 the symbols are rectangular, which is what an unfiltered downlink sends.
        taps_ = span_ > 0 ? nadir::dspstages::rrcTaps(alpha_, span_, sps_) : std::vector<float>{1.0f};
        // Straight convolution over a zero-stuffed stream: one delay line, no polyphase arithmetic
        // to get wrong. The cost is the same and the alignment is obvious.
        delay_.assign(taps_.size(), 0.0f);
        phase_ = 0.0;
        return true;
    }

    void reset() override {
        std::fill(delay_.begin(), delay_.end(), 0.0f);
        phase_ = 0.0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bits) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.clear();
        out.iq.reserve(in.bytes.size() * std::size_t(sps_));

        const double step = 2.0 * kPi * double(offset_) / double(sps_);   // cycles per symbol
        for (const auto bit : in.bytes) {
            const float symbol = bit ? -1.0f : 1.0f;
            for (int p = 0; p < sps_; ++p) {
                std::move_backward(delay_.begin(), delay_.end() - 1, delay_.end());
                delay_.front() = (p == 0) ? symbol : 0.0f;
                float acc = 0.0f;
                for (std::size_t i = 0; i < taps_.size(); ++i) acc += taps_[i] * delay_[i];
                const Complex carrier(static_cast<float>(std::cos(phase_)), static_cast<float>(std::sin(phase_)));
                out.iq.push_back(Complex{acc, 0.0f} * carrier);
                phase_ += step;
                if (phase_ > kPi) phase_ -= 2.0 * kPi;
            }
        }
        return true;
    }

private:
    int sps_ = 4;
    float alpha_ = 0.35f;
    int span_ = 6;
    float offset_ = 0.0f;
    std::vector<float> taps_;
    std::vector<float> delay_;
    double phase_ = 0.0;
};

// ---------------------------------------------------------------------------------------------
// Convolutional encoder and block interleaver: the transmitter side of a coding chain, so a
// loopback test can build one and check the decoders against it.
// ---------------------------------------------------------------------------------------------


// ---------------------------------------------------------------------------------------------
// QPSK transmitter: two bits per symbol, Gray mapped.
//
// Paired with demod.qpsk (or with costas.qpsk + timing.gardner) it closes the loop in a test: the
// same bits go in at one end and come out at the other, and a mistake anywhere between the two shows
// as errors rather than as a silently different constellation.
// ---------------------------------------------------------------------------------------------
class QpskMapper final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("map.qpsk"); }

    bool configure(const QJsonObject& p) override {
        sps_ = nadir::dspstages::samplesPerSymbol(p, 4);
        offset_ = static_cast<float>(p.value(QStringLiteral("carrierOffset")).toDouble(0.0));
        phase_ = 0.0;
        return true;
    }

    void reset() override { phase_ = 0.0; }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bits) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.clear();
        out.iq.reserve(in.bytes.size() / 2 * std::size_t(sps_) + std::size_t(sps_));

        const double step = 2.0 * kPi * double(offset_) / double(sps_);
        for (std::size_t i = 0; i + 1 < in.bytes.size(); i += 2) {
            // Gray mapping: the two nearest points differ in one bit, so a symbol error costs one.
            const float re = in.bytes[i] ? -1.0f : 1.0f;
            const float im = in.bytes[i + 1] ? -1.0f : 1.0f;
            const Complex symbol{re * 0.70710678f, im * 0.70710678f};
            for (int p = 0; p < sps_; ++p) {
                const Complex carrier(static_cast<float>(std::cos(phase_)), static_cast<float>(std::sin(phase_)));
                out.iq.push_back(symbol * carrier);
                phase_ += step;
                if (phase_ > kPi) phase_ -= 2.0 * kPi;
                else if (phase_ < -kPi) phase_ += 2.0 * kPi;
            }
        }
        return true;
    }

private:
    int sps_ = 4;
    float offset_ = 0.0f;
    double phase_ = 0.0;
};

// ---------------------------------------------------------------------------------------------
// Differential detection on soft symbols: z[k] * conj(z[k-1]).
//
// A suppressed-carrier DPSK link encodes the data in the change of phase between symbols, so this is
// the detector. Multiplying by the conjugate also rotates out a carrier offset that is small against
// the symbol rate, which is why a differential link tolerates one.
// ---------------------------------------------------------------------------------------------
class DifferentialSoft final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("diff.decode.soft"); }

    bool configure(const QJsonObject& p) override {
        (void)p;
        prev_ = Complex{};
        havePrev_ = false;
        power_ = 1.0f;
        return true;
    }

    void reset() override {
        prev_ = Complex{};
        havePrev_ = false;
        power_ = 1.0f;
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Soft) return false;
        out.kind = Buffer::Kind::Soft;
        out.soft.clear();
        out.soft.reserve(in.soft.size());
        // The buffer carries the real part only for a BPSK link; a QPSK one arrives as interleaved
        // I/Q pairs. Both are handled: an odd-length buffer is a real stream.
        const std::size_t n = in.soft.size();
        const bool paired = n % 2 == 0;
        const std::size_t symbols = paired ? n / 2 : n;
        const auto symbolAt = [&](std::size_t k) {
            return paired ? Complex{in.soft[2 * k], in.soft[2 * k + 1]} : Complex{in.soft[k], 0.0f};
        };
        for (std::size_t k = 0; k < symbols; ++k) {
            const Complex z = symbolAt(k);
            power_ = 0.98f * power_ + 0.02f * std::max(1e-6f, std::norm(z));
            if (havePrev_) {
                const Complex product = z * std::conj(prev_) / power_;
                out.soft.push_back(product.real());
                if (paired) out.soft.push_back(product.imag());
            }
            prev_ = z;
            havePrev_ = true;
        }
        return true;
    }

private:
    Complex prev_{};
    bool havePrev_ = false;
    float power_ = 1.0f;
};

// ---------------------------------------------------------------------------------------------
// Differential decoding of hard bits: NRZ-M (mark) or NRZ-S (space).
//
// NRZ-M transmits "change" and NRZ-S transmits "no change", both against the previous *transmitted*
// bit; decoding compares against the previous *received* bit, which is why one is a chain of XORs and
// the other is not. A 180 degree phase slip inverts the received stream, and this is what limits the
// damage to two bits instead of the rest of the frame.
// ---------------------------------------------------------------------------------------------
class DifferentialBits final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("diff.decode.bits"); }

    bool configure(const QJsonObject& p) override {
        const QString mode = p.value(QStringLiteral("mode")).toString(QStringLiteral("nrzm"));
        space_ = mode.compare(QLatin1String("nrzs"), Qt::CaseInsensitive) == 0;
        prevIn_ = 0;
        prevOut_ = 0;
        return true;
    }

    void reset() override {
        prevIn_ = 0;
        prevOut_ = 0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bits) return false;
        out.kind = Buffer::Kind::Bits;
        out.bytes.resize(in.bytes.size());
        for (std::size_t i = 0; i < in.bytes.size(); ++i) {
            const std::uint8_t bit = in.bytes[i] ? 1u : 0u;
            // Both conventions decode from the previous *received* bit: the difference is whether a
            // transition means one (NRZ-M) or zero (NRZ-S).
            const std::uint8_t transition = static_cast<std::uint8_t>(bit ^ prevIn_);
            const std::uint8_t decoded = static_cast<std::uint8_t>(space_ ? (1u ^ transition) : transition);
            out.bytes[i] = decoded;
            prevIn_ = bit;
        }
        return true;
    }

private:
    bool space_ = false;
    std::uint8_t prevIn_ = 0;
    std::uint8_t prevOut_ = 0;
};

// ---------------------------------------------------------------------------------------------
// Frame sync on a known marker.
//
// Drops bits until the marker appears and passes the rest of the block through. It is the crudest
// possible framer and that is the point: a chain being built by hand needs to know where a frame
// starts before anything downstream can be trusted, and the CCSDS attached sync marker (1ACFFC1D)
// is the one marker every one of these links shares.
// ---------------------------------------------------------------------------------------------
class SyncMarker final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("sync.marker"); }

    bool configure(const QJsonObject& p) override {
        const QString hex = p.value(QStringLiteral("marker")).toString(QStringLiteral("1ACFFC1D"));
        marker_.clear();
        for (int i = 0; i + 1 < hex.size(); i += 2) {
            bool ok = false;
            const auto byte = static_cast<std::uint8_t>(hex.mid(i, 2).toUInt(&ok, 16));
            if (!ok) break;
            for (int bit = 7; bit >= 0; --bit) marker_.push_back(std::uint8_t((byte >> bit) & 1u));
        }
        synced_ = false;
        window_.clear();
        return marker_.size() >= 8;
    }

    void reset() override {
        synced_ = false;
        window_.clear();
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bits) return false;
        out.kind = Buffer::Kind::Bits;
        out.bytes.clear();
        if (synced_) {
            out.bytes.assign(in.bytes.begin(), in.bytes.end());
            return true;
        }
        // Keep at most one marker's worth of history, and look for the marker in the only place it
        // can newly complete: the end of the buffer.
        for (std::size_t i = 0; i < in.bytes.size(); ++i) {
            window_.push_back(in.bytes[i] ? 1u : 0u);
            if (window_.size() > marker_.size()) window_.pop_front();
            if (window_.size() < marker_.size()) continue;
            if (!std::equal(window_.begin(), window_.end(), marker_.begin())) continue;
            // The frame starts here: everything after the marker in this block belongs to it. What
            // comes before was the tail of whatever preceded, and is dropped.
            synced_ = true;
            window_.clear();
            out.bytes.assign(in.bytes.begin() + std::ptrdiff_t(i + 1), in.bytes.end());
            break;
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("locked"), synced_);
        return m;
    }

private:
    std::vector<std::uint8_t> marker_;
    std::deque<std::uint8_t> window_;
    bool synced_ = false;
};

}  // namespace

namespace nadir::dspstages {

void addMapping(std::vector<Entry>& entries) {
    using nadir::sdk::Buffer;
    const auto iq = Buffer::Kind::Iq;
    const auto soft = Buffer::Kind::Soft;
    const auto bits = Buffer::Kind::Bits;
    entries.push_back({{QStringLiteral("slicer.soft"), NADIR_TEXT("Soft slicer"),
                        NADIR_TEXT("real part as a soft value"), iq, soft, false},
                       [] { return static_cast<IDspStage*>(new SlicerSoft); }});
    entries.push_back({{QStringLiteral("slicer.bits"), NADIR_TEXT("Hard slicer"),
                        NADIR_TEXT("sign of the real part"), iq, bits, false},
                       [] { return static_cast<IDspStage*>(new SlicerBits); }});
    entries.push_back({{QStringLiteral("map.bpsk"), NADIR_TEXT("BPSK transmitter"),
                        NADIR_TEXT("bits to a shaped signal, for loopback tests"), bits, iq, false},
                       [] { return static_cast<IDspStage*>(new BpskMapper); }});
    entries.push_back({{QStringLiteral("map.qpsk"), NADIR_TEXT("QPSK transmitter"),
                        NADIR_TEXT("two bits per symbol, Gray mapped, for loopback tests"), bits, iq, false},
                       [] { return static_cast<IDspStage*>(new QpskMapper); }});
    entries.push_back({{QStringLiteral("diff.decode.soft"), NADIR_TEXT("Differential detector"),
                        NADIR_TEXT("each symbol times the conjugate of the previous one"), soft, soft, false},
                       [] { return static_cast<IDspStage*>(new DifferentialSoft); }});
    entries.push_back({{QStringLiteral("diff.decode.bits"), NADIR_TEXT("Differential decoder"),
                        NADIR_TEXT("NRZ-M or NRZ-S, one bit in and one bit out"), bits, bits, false},
                       [] { return static_cast<IDspStage*>(new DifferentialBits); }});
    entries.push_back({{QStringLiteral("sync.marker"), NADIR_TEXT("Frame sync marker"),
                        NADIR_TEXT("drops bits until a known marker, then passes the frame"), bits, bits, false},
                       [] { return static_cast<IDspStage*>(new SyncMarker); }});
}

}  // namespace nadir::dspstages
