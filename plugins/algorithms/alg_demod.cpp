// The demodulators, as algorithms.
//
// PskDemod and QpskDemod are the Costas/Gardner chains: matched filter, AGC, carrier loop and
// symbol timing. They already carry their own state across blocks, which is what a streaming
// algorithm needs, so this file is a thin skin over them: JSON parameters in, soft symbols out,
// loop health in metrics().

#include <nadir/dsp/Dsp.h>
#include <nadir/sdk/IDspAlgorithm.h>

#include <QJsonObject>
#include <QObject>

#include <algorithm>
#include <cmath>

namespace {

using nadir::dsp::DPSKResult;
using nadir::dsp::PskDemod;
using nadir::dsp::QpskDemod;
using nadir::sdk::Buffer;

// The two demodulators do not share a base class, so the common part is a template and the
// differences (QPSK options, filter-first) are guarded by requires-expressions.
template <typename Demod>
class DemodAlgorithm final : public nadir::sdk::IDspAlgorithm {
public:
    DemodAlgorithm(QString id, bool qpsk) : id_(std::move(id)), qpsk_(qpsk) {}

    QString id() const override { return id_; }

    bool configure(const QJsonObject& p) override {
        sampleRate_ = static_cast<float>(p.value(QStringLiteral("sampleRate")).toDouble(6000000.0));
        symbolRate_ = static_cast<float>(p.value(QStringLiteral("symbolRate")).toDouble(qpsk_ ? 3000000.0 : 660000.0));
        rrcAlpha_ = static_cast<float>(p.value(QStringLiteral("rrcAlpha")).toDouble(0.5));
        loopBw_ = static_cast<float>(p.value(QStringLiteral("loopBandwidth")).toDouble(qpsk_ ? 0.004 : 0.02));
        timingBw_ = static_cast<float>(p.value(QStringLiteral("timingLoopBandwidth")).toDouble(0.0008));

        if constexpr (std::is_same_v<Demod, QpskDemod>) {
            demod_.setOffsetQ(p.value(QStringLiteral("offsetQpsk")).toBool(false));
            demod_.setRectangularPulse(p.value(QStringLiteral("rectangularPulse")).toBool(false));
            demod_.setForceLowRate(p.value(QStringLiteral("forceLowRate")).toBool(false));
            demod_.setTimingFreeze(p.value(QStringLiteral("freezeTiming")).toBool(false));
            const auto damping = p.value(QStringLiteral("loopDamping"));
            if (damping.isDouble()) demod_.setLoopDamping(damping.toDouble());
        } else {
            demod_.setQpsk(false);
            demod_.setRectangularPulse(p.value(QStringLiteral("rectangularPulse")).toBool(false));
            demod_.setFilterFirst(p.value(QStringLiteral("filterFirst")).toBool(false));
        }

        if constexpr (std::is_same_v<Demod, QpskDemod>) {
            demod_.configure(sampleRate_, symbolRate_, rrcAlpha_, loopBw_, timingBw_);
        } else {
            demod_.configure(sampleRate_, symbolRate_, rrcAlpha_, loopBw_);
        }
        const auto offset = p.value(QStringLiteral("carrierOffsetHz"));
        if (offset.isDouble()) {
            // The loop starts from a measured offset, in radians per sample at the demodulator rate.
            demod_.setInitialCarrierOffset(static_cast<float>(offset.toDouble() * 2.0 * 3.14159265358979 / sampleRate_));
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
        m.insert(QStringLiteral("timingQuality"), last_.timingQuality);
        m.insert(QStringLiteral("acquisitions"), demod_.acquisitions());
        return m;
    }

private:
    QString id_;
    bool qpsk_ = false;
    float sampleRate_ = 6000000.0f;
    float symbolRate_ = 660000.0f;
    float rrcAlpha_ = 0.5f;
    float loopBw_ = 0.02f;
    float timingBw_ = 0.0008f;
    Demod demod_;
    DPSKResult last_;
};

class DemodPlugin final : public QObject, public nadir::sdk::IAlgorithmPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.algorithm/1.0")
    Q_INTERFACES(nadir::sdk::IAlgorithmPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::AlgorithmInfo> algorithms() const override {
        return {
            {QStringLiteral("demod.psk"), QStringLiteral("BPSK/QPSK demodulator"),
             QStringLiteral("RRC or integrate-and-dump, Gardner timing, Costas carrier loop")},
            {QStringLiteral("demod.qpsk"), QStringLiteral("QPSK/OQPSK demodulator"),
             QStringLiteral("polyphase matched filter, Gardner timing, fourth-power acquisition")},
        };
    }

    nadir::sdk::IDspAlgorithm* createAlgorithm(const QString& id) override {
        if (id == QStringLiteral("demod.psk"))
            return new DemodAlgorithm<PskDemod>(id, false);
        if (id == QStringLiteral("demod.qpsk"))
            return new DemodAlgorithm<QpskDemod>(id, true);
        return nullptr;
    }

    void destroyAlgorithm(nadir::sdk::IDspAlgorithm* algorithm) override { delete algorithm; }
};

}  // namespace

#include "alg_demod.moc"
