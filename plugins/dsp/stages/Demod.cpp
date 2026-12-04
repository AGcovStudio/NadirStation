// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The composite demodulators: one stage that is a whole front end.
//
// They stay whole on purpose: PskDemod is one object with a carrier and a timing loop that share
// state, and splitting it into two stages that both own half the loop would be a worse design than
// the one already measured against the recordings.

#include "StageCommon.h"
#include "StageRegistry.h"

#include <nadir/dsp/Dsp.h>

namespace {

using nadir::dspstages::Buffer;
using nadir::dspstages::Complex;
using nadir::dspstages::IDspStage;
using nadir::dspstages::kPi;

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

}  // namespace

namespace nadir::dspstages {

void addDemodulators(std::vector<Entry>& entries) {
    using nadir::sdk::Buffer;
    const auto iq = Buffer::Kind::Iq;
    const auto soft = Buffer::Kind::Soft;
    entries.push_back({{QStringLiteral("demod.psk"), NADIR_TEXT("PSK demodulator"),
                        NADIR_TEXT("composite: RRC or integrate-and-dump, Gardner, Costas"), iq, soft, false},
                       [] { return static_cast<IDspStage*>(new DemodStage<nadir::dsp::PskDemod>(QStringLiteral("demod.psk"), false)); }});
    entries.push_back({{QStringLiteral("demod.qpsk"), NADIR_TEXT("QPSK demodulator"),
                        NADIR_TEXT("composite: polyphase filter, Gardner, fourth-power acquisition"), iq, soft, false},
                       [] { return static_cast<IDspStage*>(new DemodStage<nadir::dsp::QpskDemod>(QStringLiteral("demod.qpsk"), true)); }});
}

}  // namespace nadir::dspstages
