// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// Filters and level control: the front of a chain, where the signal is shaped and normalised.
//
// Everything here runs at the input rate and hands on the input rate. The matched filters are the
// two shapes a downlink actually uses -- root-raised cosine for a PSK link, a half-symbol step for
// Manchester -- and the integrate-and-dump decimates because a rectangular symbol has no shape to
// preserve beyond its own interval.

#include "StageCommon.h"
#include "StageRegistry.h"

namespace {

using nadir::dspstages::Buffer;
using nadir::dspstages::Complex;
using nadir::dspstages::IDspStage;
using nadir::dspstages::kPi;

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
        return nadir::dspstages::rrcTaps(alpha, span, samplesPerSymbol);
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


// ---------------------------------------------------------------------------------------------
// Integrate and dump: the matched filter for a rectangular symbol.
//
// It decimates -- one output sample per symbol -- because a rectangle has nothing left to preserve
// once its own interval has been summed. Used where the symbol clock is already known: a bench
// chain, or a link whose timing loop runs before this stage.
// ---------------------------------------------------------------------------------------------
class IntegrateDump final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("fir.integrate"); }

    bool configure(const QJsonObject& p) override {
        sps_ = nadir::dspstages::samplesPerSymbol(p, 4);
        acc_ = Complex{};
        count_ = 0;
        return true;
    }

    void reset() override {
        acc_ = Complex{};
        count_ = 0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.clear();
        out.iq.reserve(in.iq.size() / std::size_t(sps_) + 1);
        for (const auto& sample : in.iq) {
            acc_ += sample;
            if (++count_ == sps_) {
                // The mean, not the sum: the output stays on the input's scale whatever the rate.
                out.iq.push_back(acc_ / float(sps_));
                acc_ = Complex{};
                count_ = 0;
            }
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("samplesPerSymbol"), sps_);
        return m;
    }

private:
    int sps_ = 4;
    Complex acc_{};
    int count_ = 0;
};

// ---------------------------------------------------------------------------------------------
// DC blocker: a one-pole high-pass on I and Q.
//
// Every direct-conversion tuner leaves a spike at its own centre frequency. Tuning away moves the
// spike off the signal (see the decoder's frequency shift), but a recording already made with the
// spike on top of the carrier needs it removed afterwards, which is what this is for.
// ---------------------------------------------------------------------------------------------
class DcBlockerStage final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("fir.dcblock"); }

    bool configure(const QJsonObject& p) override {
        const double sampleRate = p.value(QStringLiteral("sampleRate")).toDouble(6000000.0);
        const double cutoff = p.value(QStringLiteral("cutoffHz")).toDouble(30.0);
        pole_ = std::clamp(1.0f - float(2.0 * kPi * cutoff / std::max(1.0, sampleRate)), 0.0f, 0.9999f);
        prevIn_ = Complex{};
        prevOut_ = Complex{};
        return true;
    }

    void reset() override {
        prevIn_ = Complex{};
        prevOut_ = Complex{};
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Iq;
        out.iq.resize(in.iq.size());
        for (std::size_t i = 0; i < in.iq.size(); ++i) {
            const Complex y = in.iq[i] - prevIn_ + pole_ * prevOut_;
            prevIn_ = in.iq[i];
            prevOut_ = y;
            out.iq[i] = y;
        }
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("pole"), pole_);
        return m;
    }

private:
    float pole_ = 0.9999f;
    Complex prevIn_{};
    Complex prevOut_{};
};

// ---------------------------------------------------------------------------------------------
// Manchester matched filter: correlating with the half-symbol step.
//
// A Manchester symbol is +1 for one half and -1 for the other, so the filter is the shape of the
// symbol itself. On a PM/Manchester downlink (METEOR HRPT, MetOp AHRPT) this is what turns the
// phase transitions back into a level the slicer can read, and it removes the data-dependent DC
// that a plain integrate-and-dump would leave behind.
// ---------------------------------------------------------------------------------------------
class ManchesterFilter final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("manchester.mf"); }

    bool configure(const QJsonObject& p) override {
        const int sps = nadir::dspstages::samplesPerSymbol(p, 8);
        half_ = std::max(1, sps / 2);
        taps_.assign(std::size_t(2 * half_), 0.0f);
        // taps_[k] multiplies the sample k places back in the delay line, so the tail of the array
        // is the half that arrived first: +1 there, -1 on the newer half. A symbol that goes high
        // and then low therefore correlates positive.
        for (int i = 0; i < half_; ++i) taps_[std::size_t(i)] = -1.0f / float(half_);
        for (int i = half_; i < 2 * half_; ++i) taps_[std::size_t(i)] = 1.0f / float(half_);
        history_.assign(taps_.size(), Complex{});
        return true;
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
        m.insert(QStringLiteral("halfSymbolSamples"), half_);
        return m;
    }

private:
    int half_ = 4;
    std::vector<float> taps_;
    std::vector<Complex> history_;
};

// ---------------------------------------------------------------------------------------------
// Decimating low-pass: the stage that makes an arbitrary sample rate fit the rest of the chain.
//
// A receiver gives what it gives -- 2.4 MS/s from a Pluto, 1.5 MS/s from an old recording -- while
// the timing loops and the matched filter want a fixed number of samples per symbol. Filtering down
// and taking every n-th sample is how the two are reconciled, and the filter has to come first: the
// content that would alias after decimation has to be gone before the samples are thrown away.
//
// The taps are a windowed sinc, normalised to unit DC gain. The cutoff defaults to 0.45 of the
// output Nyquist, which leaves the roll-off of a PSK link intact and still suppresses what folds.
class DecimatorStage final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("fir.decimate"); }

    bool configure(const QJsonObject& p) override {
        factor_ = std::clamp(p.value(QStringLiteral("factor")).toInt(2), 2, 64);
        const int tapsPerPhase = std::clamp(p.value(QStringLiteral("tapsPerPhase")).toInt(16), 4, 128);
        // `cutoff` is a fraction of the *new* Nyquist, not of the input rate: after decimation by n
        // the usable band is 1/2n of the input rate, and a filter described in that unit keeps its
        // meaning when the factor changes. 0.9 leaves a PSK roll-off intact and still stops what
        // would fold back into the band.
        const double shape = std::clamp(p.value(QStringLiteral("cutoff")).toDouble(0.9), 0.05, 0.99);
        const double fc = shape * 0.5 / double(factor_);
        taps_ = makeTaps(fc, tapsPerPhase * factor_);
        history_.assign(taps_.size(), Complex{});
        phase_ = 0;
        inCount_ = outCount_ = 0;
        return !taps_.empty();
    }

    void reset() override {
        std::fill(history_.begin(), history_.end(), Complex{});
        phase_ = 0;
        inCount_ = outCount_ = 0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Iq) return false;
        out.kind = Buffer::Kind::Iq;
        if (in.iq.empty()) return true;
        out.iq.reserve(in.iq.size() / static_cast<std::size_t>(factor_) + 1);
        const std::size_t n = taps_.size();
        for (const Complex& sample : in.iq) {
            std::move(history_.begin() + 1, history_.end(), history_.begin());
            history_.back() = sample;
            ++inCount_;
            if (phase_++ % factor_ != 0) continue;
            Complex acc{};
            for (std::size_t k = 0; k < n; ++k) acc += history_[n - 1 - k] * taps_[k];
            out.iq.push_back(acc);
        }
        outCount_ += out.iq.size();
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("factor"), factor_);
        m.insert(QStringLiteral("taps"), static_cast<int>(taps_.size()));
        m.insert(QStringLiteral("in"), static_cast<qint64>(inCount_));
        m.insert(QStringLiteral("out"), static_cast<qint64>(outCount_));
        return m;
    }

private:
    // Hann-windowed sinc, `length` taps, cutoff as a fraction of the sample rate.
    static std::vector<float> makeTaps(double cutoff, int length) {
        std::vector<float> taps(static_cast<std::size_t>(length));
        const double mid = (length - 1) / 2.0;
        double sum = 0.0;
        for (int i = 0; i < length; ++i) {
            const double t = (i - mid);
            const double sinc = t == 0.0 ? 2.0 * cutoff : std::sin(2.0 * kPi * cutoff * t) / (kPi * t);
            const double window = 0.5 - 0.5 * std::cos(2.0 * kPi * i / (length - 1));
            taps[static_cast<std::size_t>(i)] = static_cast<float>(sinc * window);
            sum += sinc * window;
        }
        for (auto& tap : taps) tap = static_cast<float>(tap / sum);
        return taps;
    }

    int factor_ = 2;
    int phase_ = 0;
    std::vector<float> taps_;
    std::vector<Complex> history_;
    std::uint64_t inCount_ = 0;
    std::uint64_t outCount_ = 0;
};

}  // namespace

namespace nadir::dspstages {

void addFilters(std::vector<Entry>& entries) {
    using nadir::sdk::Buffer;
    const auto iq = Buffer::Kind::Iq;
    entries.push_back({{QStringLiteral("fir.rrc"), NADIR_TEXT("RRC matched filter"),
                        NADIR_TEXT("root-raised cosine, alpha and span in symbols"), iq, iq, false},
                       [] { return static_cast<IDspStage*>(new RrcFilter); }});
    entries.push_back({{QStringLiteral("agc.power"), NADIR_TEXT("Power AGC"),
                        NADIR_TEXT("normalises mean power to one"), iq, iq, false},
                       [] { return static_cast<IDspStage*>(new Agc); }});
    entries.push_back({{QStringLiteral("mixer.nco"), NADIR_TEXT("Frequency shift"),
                        NADIR_TEXT("fixed NCO, corrects a known tuning offset"), iq, iq, false},
                       [] { return static_cast<IDspStage*>(new Mixer); }});
    entries.push_back({{QStringLiteral("fir.integrate"), NADIR_TEXT("Integrate and dump"),
                        NADIR_TEXT("rectangular matched filter, one sample per symbol"), iq, iq, false},
                       [] { return static_cast<IDspStage*>(new IntegrateDump); }});
    entries.push_back({{QStringLiteral("fir.dcblock"), NADIR_TEXT("DC blocker"),
                        NADIR_TEXT("one-pole high-pass, removes the tuner's DC spike"), iq, iq, false},
                       [] { return static_cast<IDspStage*>(new DcBlockerStage); }});
    entries.push_back({{QStringLiteral("fir.decimate"), NADIR_TEXT("Decimating low-pass"),
                        NADIR_TEXT("windowed-sinc low-pass and integer decimation; cutoff is a fraction of the new Nyquist"),
                        iq, iq, false},
                       [] { return static_cast<IDspStage*>(new DecimatorStage); }});
    entries.push_back({{QStringLiteral("manchester.mf"), NADIR_TEXT("Manchester matched filter"),
                        NADIR_TEXT("half-symbol +1/-1 correlation, for PM/Manchester links"), iq, iq, false},
                       [] { return static_cast<IDspStage*>(new ManchesterFilter); }});
}

}  // namespace nadir::dspstages
