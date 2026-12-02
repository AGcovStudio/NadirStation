// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The default DSP module: one entry per stage.
//
// This is the "big DSP DLL". Every stage a chain is built from lives here and is addressed by id:
// the filter, the AGC, the mixer, the timing loop, the carrier loop, the slicer, the FEC decoders and
// the encoders a test needs to build a signal. A chain in JSON names them in order; a separate
// plugin can register the same id to replace one of them without touching this file.
//
// Each stage declares what it accepts and what it produces, so the chain is checked before the first
// sample: iq -> iq for the signal path, iq -> soft at the slicer, soft -> bits at a decoder.

#include <nadir/dsp/Dsp.h>
#include <nadir/sdk/IDspStage.h>
#include <nadir/sdk/IHost.h>

#include "bcjr.h"
#include "gk2adecoder.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <vector>

namespace {

using nadir::sdk::Buffer;
using nadir::sdk::IDspStage;
using Complex = std::complex<float>;

constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------------------------------------
// FIR: root-raised cosine matched filter, at the input rate.
//
// The taps follow the usual RRC formula; the output is delayed by half the span, which the timing
// loop absorbs as a constant offset.
// ---------------------------------------------------------------------------------------------
class RrcFilter final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("fir.rrc"); }

    bool configure(const QJsonObject& p) override {
        alpha_ = static_cast<float>(p.value(QStringLiteral("alpha")).toDouble(0.35));
        span_ = std::max(2, p.value(QStringLiteral("span")).toInt(8));
        // The filter runs at the input rate, so its span is in symbols and its tap spacing is in
        // samples: deriving that from the rates keeps one file from having to state it twice.
        const double sampleRate = p.value(QStringLiteral("sampleRate")).toDouble(0.0);
        const double symbolRate = p.value(QStringLiteral("symbolRate")).toDouble(0.0);
        int sps = p.value(QStringLiteral("samplesPerSymbol")).toInt(0);
        if (sps <= 0) sps = (sampleRate > 0.0 && symbolRate > 0.0)
                                ? std::max(1, int(std::lround(sampleRate / symbolRate)))
                                : 4;
        taps_ = makeTaps(alpha_, span_, sps);
        history_.assign(taps_.size(), Complex{});
        return !taps_.empty();
    }

    void reset() override { std::fill(history_.begin(), history_.end(), Complex{}); }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.resize(in.iq.size());
        const std::size_t n = taps_.size();
        for (std::size_t i = 0; i < in.iq.size(); ++i) {
            std::move(history_.begin() + 1, history_.end(), history_.begin());
            history_.back() = in.iq[i];
            Complex acc{};
            for (std::size_t k = 0; k < n; ++k) acc += history_[n - 1 - k] * taps_[k];
            out.iq[i] = acc;
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("taps"), static_cast<int>(taps_.size()));
        m.insert(QStringLiteral("alpha"), alpha_);
        return m;
    }

    // Shared with the mapper, so the test transmitter and the receiver filter agree.
    static std::vector<float> makeTaps(float alpha, int span, int samplesPerSymbol) {
        const int length = span * samplesPerSymbol;
        std::vector<float> taps(static_cast<std::size_t>(2 * length + 1));
        const double mid = length;
        double sum = 0.0;
        for (int i = 0; i <= 2 * length; ++i) {
            const double t = (i - mid) / double(samplesPerSymbol);
            double value = 0.0;
            if (std::abs(t) < 1e-9) {
                value = 1.0 - alpha + 4.0 * alpha / kPi;
            } else if (std::abs(std::abs(t) - 1.0 / (4.0 * alpha)) < 1e-9 && alpha > 0.0) {
                value = alpha / std::sqrt(2.0) * ((1.0 + 2.0 / kPi) * std::sin(kPi / (4.0 * alpha))
                                                  + (1.0 - 2.0 / kPi) * std::cos(kPi / (4.0 * alpha)));
            } else {
                const double num = std::sin(kPi * t * (1.0 - alpha))
                                 + 4.0 * alpha * t * std::cos(kPi * t * (1.0 + alpha));
                const double den = kPi * t * (1.0 - (4.0 * alpha * t) * (4.0 * alpha * t));
                value = num / den;
            }
            taps[static_cast<std::size_t>(i)] = static_cast<float>(value);
            sum += value;
        }
        // Unit DC gain, so the AGC starts from a sane level whatever the span.
        for (auto& tap : taps) tap = static_cast<float>(tap / sum);
        return taps;
    }

private:
    float alpha_ = 0.35f;
    int span_ = 8;
    std::vector<float> taps_;
    std::vector<Complex> history_;
};

// ---------------------------------------------------------------------------------------------
// AGC: normalises the mean power to one.
// ---------------------------------------------------------------------------------------------
class Agc final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("agc.power"); }

    bool configure(const QJsonObject& p) override {
        target_ = static_cast<float>(p.value(QStringLiteral("target")).toDouble(1.0));
        rate_ = static_cast<float>(p.value(QStringLiteral("rate")).toDouble(0.001));
        gain_ = 1.0f;
        return true;
    }

    void reset() override { gain_ = 1.0f; }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.resize(in.iq.size());
        for (std::size_t i = 0; i < in.iq.size(); ++i) {
            const Complex y = in.iq[i] * gain_;
            const float power = std::norm(y);
            gain_ += rate_ * gain_ * (target_ - power) / std::max(power, 1e-6f);
            gain_ = std::clamp(gain_, 1e-4f, 1e4f);
            out.iq[i] = y;
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("gain"), gain_);
        return m;
    }

private:
    float target_ = 1.0f;
    float rate_ = 0.001f;
    float gain_ = 1.0f;
};

// ---------------------------------------------------------------------------------------------
// Mixer: a fixed frequency shift, so a chain can correct a known tuning offset.
// ---------------------------------------------------------------------------------------------
class Mixer final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("mixer.nco"); }

    bool configure(const QJsonObject& p) override {
        frequency_ = p.value(QStringLiteral("frequencyHz")).toDouble(0.0);
        rate_ = p.value(QStringLiteral("sampleRate")).toDouble(0.0);
        step_ = rate_ > 0.0 ? -2.0 * kPi * frequency_ / rate_ : 0.0;
        phase_ = 0.0;
        return true;
    }

    void reset() override { phase_ = 0.0; }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.resize(in.iq.size());
        for (std::size_t i = 0; i < in.iq.size(); ++i) {
            out.iq[i] = in.iq[i] * Complex(static_cast<float>(std::cos(phase_)), static_cast<float>(std::sin(phase_)));
            phase_ += step_;
            if (phase_ > kPi) phase_ -= 2.0 * kPi;
            if (phase_ < -kPi) phase_ += 2.0 * kPi;
        }
        return true;
    }

private:
    double frequency_ = 0.0;
    double rate_ = 0.0;
    double step_ = 0.0;
    double phase_ = 0.0;
};

// ---------------------------------------------------------------------------------------------
// Symbol timing: Mueller & Muller, at a fixed samples-per-symbol input.
//
// M&M works from the symbol decisions, so it needs no excess bandwidth and behaves on a signal whose
// roll-off the receiver's own filter has already eaten -- the case that made Gardner run away on an
// RTL-SDR at 3.2 MS/s.
// ---------------------------------------------------------------------------------------------
class TimingMm final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("timing.mm"); }

    bool configure(const QJsonObject& p) override {
        sps_ = std::max(1.0, p.value(QStringLiteral("samplesPerSymbol")).toDouble(4.0));
        loop_ = std::clamp(p.value(QStringLiteral("loopBandwidth")).toDouble(0.002), 1e-5, 0.5);
        period_ = sps_;
        pos_ = sps_;                    // first symbol at one symbol interval in
        havePrev_ = false;
        samples_.clear();
        return true;
    }

    void reset() override {
        period_ = sps_;
        pos_ = sps_;
        havePrev_ = false;
        samples_.clear();
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.clear();

        // A short history is enough: the loop only looks back one symbol.
        for (const auto& sample : in.iq) {
            samples_.push_back(sample);
            while (pos_ + 1.0 < double(samples_.size())) {
                const Complex y = interpolate(pos_);
                if (havePrev_) {
                    // Mueller & Muller: the error is the present sample judged against the previous
                    // decision, minus the previous sample judged against the present decision.
                    const float sign = prev_.real() >= 0.0f ? 1.0f : -1.0f;
                    const float signNow = y.real() >= 0.0f ? 1.0f : -1.0f;
                    const float error = y.real() * sign - prev_.real() * signNow;
                    period_ = std::clamp(period_ + loop_ * error, sps_ * 0.9, sps_ * 1.1);
                    pos_ += period_;
                } else {
                    pos_ += period_;
                    havePrev_ = true;
                }
                prev_ = y;
                out.iq.push_back(y);
            }
            // Drop what is well behind the interpolator, in one move rather than per sample.
            if (pos_ > 4096.0) {
                const auto drop = static_cast<std::size_t>(pos_) - 8;
                samples_.erase(samples_.begin(), samples_.begin() + static_cast<std::ptrdiff_t>(drop));
                pos_ -= double(drop);
            }
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("period"), period_);
        m.insert(QStringLiteral("nominal"), sps_);
        return m;
    }

private:
    Complex interpolate(double position) const {
        const auto index = static_cast<std::size_t>(position);
        const double frac = position - double(index);
        if (index + 1 >= samples_.size()) return samples_.back();
        return samples_[index] * float(1.0 - frac) + samples_[index + 1] * float(frac);
    }

    double sps_ = 4.0;
    double loop_ = 0.002;
    double period_ = 4.0;
    double pos_ = 4.0;
    bool havePrev_ = false;
    Complex prev_{};
    std::vector<Complex> samples_;
};

// ---------------------------------------------------------------------------------------------
// Carrier: decision-directed BPSK Costas loop, at the symbol rate.
//
// Second order: the phase is integrated and the frequency is nudged by the same error, which is what
// holds a drifting oscillator without a steady-state offset.
// ---------------------------------------------------------------------------------------------
class CostasBpsk final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("costas.bpsk"); }

    bool configure(const QJsonObject& p) override {
        loop_ = std::clamp(p.value(QStringLiteral("loopBandwidth")).toDouble(0.01), 1e-5, 0.5);
        damping_ = std::max(0.1, p.value(QStringLiteral("damping")).toDouble(0.707));
        // Proportional and integral gains of a second-order loop.
        const double theta = loop_ / (damping_ + 1.0 / (4.0 * damping_));
        kp_ = 4.0 * damping_ * theta / (1.0 + 2.0 * damping_ * theta + theta * theta);
        ki_ = 4.0 * theta * theta / (1.0 + 2.0 * damping_ * theta + theta * theta);
        phase_ = 0.0;
        frequency_ = 0.0;
        return true;
    }

    void reset() override {
        phase_ = 0.0;
        frequency_ = 0.0;
        lock_ = 0.0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.resize(in.iq.size());
        for (std::size_t i = 0; i < in.iq.size(); ++i) {
            const Complex rotated = in.iq[i] * Complex(static_cast<float>(std::cos(-phase_)),
                                                       static_cast<float>(std::sin(-phase_)));
            // Decision-directed phase detector: positive when the phase error is positive.
            const float decision = rotated.real() >= 0.0f ? 1.0f : -1.0f;
            const float error = decision * rotated.imag();
            frequency_ += ki_ * error;
            phase_ += kp_ * error + frequency_;
            if (phase_ > kPi) phase_ -= 2.0 * kPi;
            if (phase_ < -kPi) phase_ += 2.0 * kPi;
            lock_ += 0.001 * (std::cos(2.0 * error) - lock_);
            out.iq[i] = rotated;
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("phase"), phase_);
        m.insert(QStringLiteral("frequency"), frequency_);
        m.insert(QStringLiteral("lock"), lock_);
        return m;
    }

private:
    double loop_ = 0.01;
    double damping_ = 0.707;
    double kp_ = 0.0, ki_ = 0.0;
    double phase_ = 0.0, frequency_ = 0.0;
    double lock_ = 0.0;
};

// ---------------------------------------------------------------------------------------------
// Slicers: symbols to soft values, or to hard bits.
// ---------------------------------------------------------------------------------------------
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
        taps_ = span_ > 0 ? RrcFilter::makeTaps(alpha_, span_, sps_) : std::vector<float>{1.0f};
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
template <typename Demod>
class DemodStage final : public IDspStage {
public:
    DemodStage(QString id, bool qpsk) : id_(std::move(id)), qpsk_(qpsk) {}

    QString id() const override { return id_; }

    bool configure(const QJsonObject& p) override {
        sampleRate_ = static_cast<float>(p.value(QStringLiteral("sampleRate")).toDouble(6000000.0));
        symbolRate_ = static_cast<float>(p.value(QStringLiteral("symbolRate")).toDouble(qpsk_ ? 3000000.0 : 660000.0));
        const float alpha = static_cast<float>(p.value(QStringLiteral("rrcAlpha")).toDouble(0.5));
        const float loop = static_cast<float>(p.value(QStringLiteral("loopBandwidth")).toDouble(qpsk_ ? 0.004 : 0.02));
        if constexpr (std::is_same_v<Demod, nadir::dsp::QpskDemod>) {
            demod_.setOffsetQ(p.value(QStringLiteral("offsetQpsk")).toBool(false));
            demod_.setRectangularPulse(p.value(QStringLiteral("rectangularPulse")).toBool(false));
            demod_.configure(sampleRate_, symbolRate_, alpha, loop,
                             static_cast<float>(p.value(QStringLiteral("timingLoopBandwidth")).toDouble(0.0008)));
        } else {
            demod_.setQpsk(false);
            demod_.setRectangularPulse(p.value(QStringLiteral("rectangularPulse")).toBool(false));
            demod_.setFilterFirst(p.value(QStringLiteral("filterFirst")).toBool(false));
            demod_.configure(sampleRate_, symbolRate_, alpha, loop);
        }
        return true;
    }

    void reset() override { demod_.reset(); }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        last_ = demod_.process(in.iq);
        out.kind = Buffer::Kind::Soft;
        out.soft = last_.soft;
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("lock"), demod_.lockMeasure());
        m.insert(QStringLiteral("carrierOffsetHz"), last_.carrierOffsetHz);
        m.insert(QStringLiteral("acquisitions"), demod_.acquisitions());
        return m;
    }

private:
    QString id_;
    bool qpsk_ = false;
    float sampleRate_ = 6000000.0f;
    float symbolRate_ = 660000.0f;
    Demod demod_;
    nadir::dsp::DPSKResult last_;
};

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

class DspStagePlugin final : public QObject, public nadir::sdk::IStagePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.stage/1.0")
    Q_INTERFACES(nadir::sdk::IStagePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::StageInfo> stages() const override {
        using Kind = Buffer::Kind;
        return {
            {QStringLiteral("fir.rrc"), QStringLiteral("RRC matched filter"),
             QStringLiteral("root-raised cosine, alpha and span in symbols"), Kind::Iq, Kind::Iq, false},
            {QStringLiteral("agc.power"), QStringLiteral("Power AGC"),
             QStringLiteral("normalises mean power to one"), Kind::Iq, Kind::Iq, false},
            {QStringLiteral("mixer.nco"), QStringLiteral("Frequency shift"),
             QStringLiteral("fixed NCO, corrects a known tuning offset"), Kind::Iq, Kind::Iq, false},
            {QStringLiteral("timing.mm"), QStringLiteral("Mueller & Muller timing"),
             QStringLiteral("symbol clock from the decisions, needs no excess bandwidth"), Kind::Iq, Kind::Iq, false},
            {QStringLiteral("costas.bpsk"), QStringLiteral("BPSK Costas loop"),
             QStringLiteral("decision-directed carrier, second order"), Kind::Iq, Kind::Iq, false},
            {QStringLiteral("slicer.soft"), QStringLiteral("Soft slicer"),
             QStringLiteral("real part as a soft value"), Kind::Iq, Kind::Soft, false},
            {QStringLiteral("slicer.bits"), QStringLiteral("Hard slicer"),
             QStringLiteral("sign of the real part"), Kind::Iq, Kind::Bits, false},
            {QStringLiteral("demod.psk"), QStringLiteral("PSK demodulator"),
             QStringLiteral("composite: RRC or integrate-and-dump, Gardner, Costas"), Kind::Iq, Kind::Soft, false},
            {QStringLiteral("demod.qpsk"), QStringLiteral("QPSK demodulator"),
             QStringLiteral("composite: polyphase filter, Gardner, fourth-power acquisition"), Kind::Iq, Kind::Soft, false},
            {QStringLiteral("fec.viterbi.r12"), QStringLiteral("Viterbi r=1/2 K=7"),
             QStringLiteral("streaming, 64 states, decision delay 160"), Kind::Soft, Kind::Bits, false},
            {QStringLiteral("fec.bcjr.k7"), QStringLiteral("BCJR K=7"),
             QStringLiteral("soft-output, for the rescue path"), Kind::Soft, Kind::Soft, false},
            {QStringLiteral("map.bpsk"), QStringLiteral("BPSK transmitter"),
             QStringLiteral("bits to a shaped signal, for loopback tests"), Kind::Bits, Kind::Iq, false},
            {QStringLiteral("conv.k7.enc"), QStringLiteral("Convolutional encoder"),
             QStringLiteral("rate 1/2, K=7, the polynomials the decoder uses"), Kind::Bits, Kind::Bits, false},
            {QStringLiteral("interleave.block"), QStringLiteral("Block interleaver"),
             QStringLiteral("row/column, depth in rows"), Kind::Bits, Kind::Bits, false},
            {QStringLiteral("deinterleave.block"), QStringLiteral("Block deinterleaver"),
             QStringLiteral("the inverse of interleave.block"), Kind::Bits, Kind::Bits, false},
        };
    }

    nadir::sdk::IDspStage* createStage(const QString& id) override {
        if (id == QLatin1String("fir.rrc")) return new RrcFilter;
        if (id == QLatin1String("agc.power")) return new Agc;
        if (id == QLatin1String("mixer.nco")) return new Mixer;
        if (id == QLatin1String("timing.mm")) return new TimingMm;
        if (id == QLatin1String("costas.bpsk")) return new CostasBpsk;
        if (id == QLatin1String("slicer.soft")) return new SlicerSoft;
        if (id == QLatin1String("slicer.bits")) return new SlicerBits;
        if (id == QLatin1String("demod.psk")) return new DemodStage<nadir::dsp::PskDemod>(id, false);
        if (id == QLatin1String("demod.qpsk")) return new DemodStage<nadir::dsp::QpskDemod>(id, true);
        if (id == QLatin1String("fec.viterbi.r12")) return new ViterbiStage;
        if (id == QLatin1String("fec.bcjr.k7")) return new BcjrStage;
        if (id == QLatin1String("map.bpsk")) return new BpskMapper;
        if (id == QLatin1String("conv.k7.enc")) return new ConvEncoder;
        if (id == QLatin1String("interleave.block")) return new Interleaver(true);
        if (id == QLatin1String("deinterleave.block")) return new Interleaver(false);
        return nullptr;
    }

    void destroyStage(nadir::sdk::IDspStage* stage) override { delete stage; }
};

}  // namespace

#include "dsp_stages.moc"
