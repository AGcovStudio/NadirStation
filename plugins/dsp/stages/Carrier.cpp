// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// Carrier recovery: removing the phase and frequency of the transmitter's oscillator.
//
// The Costas loop is decision-directed: it slices the symbol it is about to output, compares that
// decision with the received phase, and moves the local oscillator by the difference. Second order,
// so a constant frequency offset leaves no steady-state phase error.

#include "StageCommon.h"
#include "StageRegistry.h"

namespace {

using nadir::dspstages::Buffer;
using nadir::dspstages::Complex;
using nadir::dspstages::IDspStage;
using nadir::dspstages::kPi;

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


// ---------------------------------------------------------------------------------------------
// Carrier: decision-directed QPSK Costas loop.
//
// The same idea as the BPSK loop, applied to both axes: slice I and Q independently, compare the
// received symbol with that decision and take the imaginary part of the product as the phase error.
// A QPSK constellation has four-fold symmetry, so the fourth power of the signal is the acquisition
// aid -- that is left to the composite demodulator; this loop assumes the carrier is already within
// a few tens of degrees.
// ---------------------------------------------------------------------------------------------
class CostasQpsk final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("costas.qpsk"); }

    bool configure(const QJsonObject& p) override {
        loop_ = nadir::dspstages::loopBandwidth(p, 0.005);
        phase_ = 0.0;
        freq_ = 0.0;
        return true;
    }

    void reset() override {
        phase_ = 0.0;
        freq_ = 0.0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.resize(in.iq.size());
        for (std::size_t i = 0; i < in.iq.size(); ++i) {
            const Complex rotated = in.iq[i] * std::polar(1.0f, float(-phase_));
            // Each axis carries one bit of the symbol; its sign is the decision the loop steers by.
            const float di = rotated.real() >= 0.0f ? 1.0f : -1.0f;
            const float dq = rotated.imag() >= 0.0f ? 1.0f : -1.0f;
            // Im(rotated * conj(decision)): zero when the symbol sits on a constellation point.
            const float error = rotated.imag() * di - rotated.real() * dq;
            freq_ += loop_ * double(error);
            phase_ += freq_ + loop_ * double(error);
            if (phase_ > kPi) phase_ -= 2.0 * kPi;
            else if (phase_ < -kPi) phase_ += 2.0 * kPi;
            out.iq[i] = rotated;
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("phaseDeg"), phase_ * 180.0 / kPi);
        m.insert(QStringLiteral("frequency"), freq_);
        return m;
    }

private:
    double loop_ = 0.005;
    double phase_ = 0.0;
    double freq_ = 0.0;
};

}  // namespace

namespace nadir::dspstages {

void addCarrier(std::vector<Entry>& entries) {
    using nadir::sdk::Buffer;
    const auto iq = Buffer::Kind::Iq;
    entries.push_back({{QStringLiteral("costas.bpsk"), NADIR_TEXT("BPSK Costas loop"),
                        NADIR_TEXT("decision-directed carrier, second order"), iq, iq, false},
                       [] { return static_cast<IDspStage*>(new CostasBpsk); }});
    entries.push_back({{QStringLiteral("costas.qpsk"), NADIR_TEXT("QPSK Costas loop"),
                        NADIR_TEXT("decision-directed on both axes, second order"), iq, iq, false},
                       [] { return static_cast<IDspStage*>(new CostasQpsk); }});
}

}  // namespace nadir::dspstages
