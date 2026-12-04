// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// Symbol timing: where one symbol ends and the next begins.
//
// Two detectors, because they fail in different places. Mueller & Muller works from the symbol
// decisions and needs no excess bandwidth, so it survives a signal whose roll-off the receiver's
// own filter has already eaten. Gardner works from the samples halfway between two decisions and
// tolerates a carrier offset that has not been removed yet, which is what a chain needs when timing
// runs before the carrier loop.

#include "StageCommon.h"
#include "StageRegistry.h"

namespace {

using nadir::dspstages::Buffer;
using nadir::dspstages::Complex;
using nadir::dspstages::IDspStage;
using nadir::dspstages::kPi;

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


// ---------------------------------------------------------------------------------------------
// Symbol timing: Gardner, on two samples per symbol.
//
// The detector compares the samples halfway between two decisions with the difference between the
// decisions themselves; a carrier offset that has not been removed yet rotates all three equally and
// cancels, which is why this runs before the carrier loop on a chain built that way. The interval
// is corrected, not the phase, so a steady clock error is tracked to zero and a jittering one averages
// out.
// ---------------------------------------------------------------------------------------------
class TimingGardner final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("timing.gardner"); }

    bool configure(const QJsonObject& p) override {
        sps_ = std::max(2.0, p.value(QStringLiteral("samplesPerSymbol")).toDouble(2.0));
        loop_ = nadir::dspstages::loopBandwidth(p, 0.002);
        period_ = sps_;
        pos_ = sps_;
        havePrev_ = false;
        power_ = 1.0f;
        samples_.clear();
        return true;
    }

    void reset() override {
        period_ = sps_;
        pos_ = sps_;
        havePrev_ = false;
        power_ = 1.0f;
        samples_.clear();
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.clear();

        for (const auto& sample : in.iq) {
            samples_.push_back(sample);
            while (pos_ + 1.0 < double(samples_.size())) {
                const Complex y = interpolate(pos_);
                if (havePrev_) {
                    const Complex mid = interpolate(pos_ - 0.5 * period_);
                    // Gardner: (current - previous) projected onto the midpoint sample. A positive
                    // error means the instant was late, so the interval shrinks -- the sign is the
                    // opposite of the phase update a Costas loop uses. The power estimate keeps the
                    // loop gain the same on a weak signal as on a strong one.
                    const float error = (y.real() - prev_.real()) * mid.real()
                                      + (y.imag() - prev_.imag()) * mid.imag();
                    power_ = 0.98f * power_ + 0.02f * std::max(1e-6f, std::norm(y));
                    period_ = std::clamp(period_ - loop_ * double(error / power_), sps_ * 0.9, sps_ * 1.1);
                }
                pos_ += period_;
                havePrev_ = true;
                prev_ = y;
                out.iq.push_back(y);
            }
            // Keep only what the interpolator can still reach: a short history is enough because the
            // loop looks back one symbol, and growing without bound would follow the whole stream.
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
        const auto index = static_cast<std::size_t>(std::max(0.0, position));
        const double frac = std::max(0.0, position) - double(index);
        if (index + 1 >= samples_.size()) return samples_.empty() ? Complex{} : samples_.back();
        return samples_[index] * float(1.0 - frac) + samples_[index + 1] * float(frac);
    }

    double sps_ = 2.0;
    double loop_ = 0.003;
    double period_ = 2.0;
    double pos_ = 2.0;
    bool havePrev_ = false;
    Complex prev_{};
    float power_ = 1.0f;
    std::vector<Complex> samples_;
};

}  // namespace

namespace nadir::dspstages {

void addTiming(std::vector<Entry>& entries) {
    using nadir::sdk::Buffer;
    const auto iq = Buffer::Kind::Iq;
    entries.push_back({{QStringLiteral("timing.mm"), NADIR_TEXT("Mueller & Muller timing"),
                        NADIR_TEXT("symbol clock from the decisions, needs no excess bandwidth"), iq, iq, false},
                       [] { return static_cast<IDspStage*>(new TimingMm); }});
    entries.push_back({{QStringLiteral("timing.gardner"), NADIR_TEXT("Gardner timing"),
                        NADIR_TEXT("two samples per symbol, tolerant of a carrier offset"), iq, iq, false},
                       [] { return static_cast<IDspStage*>(new TimingGardner); }});
}

}  // namespace nadir::dspstages
