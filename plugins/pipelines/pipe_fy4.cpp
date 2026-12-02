// Part of NADIR Station, distributed under the GNU AGPL v3.0. See LICENSE.
// Copyright (C) 2026 AGcov (BI2QYN) -- original NADIR Station
// Copyright (C) 2026 6467        -- plugin architecture
//
// FY-4B HRIT-II and FY-4C HRIT, as a pipeline plugin.
//
// The receive chain itself is fy4hrit.cpp / fy4bhrit.cpp and did not change; what moved is the glue
// that used to sit in NadirStationDecoder::processFy4Samples -- the rate test, the statistics
// throttle, the packet-page snapshot -- and the counters it owned. The two carriers differ only in
// symbol rate (6 MSym/s QPSK 8/9 against 4.3 or 5.7 MSym/s 8PSK 3/4), so one module covers both.

#include "PipelineSupport.h"

#include "fy4bhrit.h"
#include "fy4hrit.h"

#include <nadir/sdk/Events.h>
#include <nadir/sdk/IPipeline.h>

#include <QDateTime>
#include <QObject>
#include <QVariant>

#include <algorithm>
#include <memory>

namespace {

using nadir::sdk::Level;
using nadir::sdk::SessionConfig;

// A quicklook is pushed at most this often; the engine already coalesces, this only stops the
// snapshot from being copied four times a second when nothing changed.
constexpr qint64 kSnapshotMs = 500;
constexpr qint64 kStatsMs = 200;
constexpr qint64 kStatusMs = 5000;

class Fy4Pipeline final : public QObject, public nadir::sdk::IPipeline {
    Q_OBJECT
public:
    QString id() const override { return QStringLiteral("fy4-hrit"); }
    QString linkName() const override { return QStringLiteral("FY-4 HRIT"); }

    bool matches(const SessionConfig& config) const override {
        // FY-4B and FY-4C share the name and are told apart by the symbol rate, exactly as the
        // decoder did: 6 MSym/s is HRIT-II, 4.3 and 5.7 MSym/s are the 8PSK carriers.
        if (!config.satelliteName.startsWith(QStringLiteral("FY-4"), Qt::CaseInsensitive)) return false;
        const double rate = config.symbolRate;
        return std::fabs(rate - 4300000.0) < 1.0 || std::fabs(rate - 5700000.0) < 1.0 ||
               std::fabs(rate - 6000000.0) < 1.0;
    }

    void configure(nadir::sdk::IHost* host, const SessionConfig& config) override {
        host_ = host;
        config_ = config;
        symbolRate_ = config.symbolRate;
        sampleRate_ = config.sampleRate;
        wantB_ = std::fabs(symbolRate_ - 6000000.0) < 1.0;
        if (engine_ && (engine_->linkName() == QStringLiteral("FY-4B HRIT-II")) != wantB_) engine_.reset();
        if (!engine_) {
            engine_ = wantB_ ? std::unique_ptr<nadirstation::fy4hrit::IEngine>(
                                   std::make_unique<nadirstation::fy4bhrit::Engine>())
                             : std::unique_ptr<nadirstation::fy4hrit::IEngine>(
                                   std::make_unique<nadirstation::fy4hrit::Engine>());
        }
        engine_->setOutputRoot(config.outputRoot);
        engine_->configure(config.sampleRate, config.symbolRate);
        snapshotPacer_.reset();
        statsPacer_.reset();
        statusPacer_.reset();
        lowRateReported_ = false;
        publishedLive_ = 0;
    }

    void start() override { reset(); }

    void reset() override {
        if (engine_) engine_->reset();
        samples_ = 0;
        peakSnr_ = 0.0f;
        lastLock_ = 0;
        lowRateReported_ = false;
    }

    void process(const nadir::sdk::SampleBlockPtr& block) override {
        if (!block || block->empty() || !engine_) return;
        if (!engine_->configured()) {
            if (!lowRateReported_) {
                lowRateReported_ = true;
                host_->status(Level::Warn, wantB_
                    ? QStringLiteral("FY-4B HRIT-II needs IQ at 1.45 x the symbol rate or more (6 MSym/s: 9 MS/s); 10 MS/s recommended.")
                    : QStringLiteral("FY-4C HRIT needs IQ at 1.3 x the symbol rate or more (4.3 MSym/s: 6 MS/s, 5.7 MSym/s: 8 MS/s); 8 MS/s recommended."));
            }
            return;
        }
        samples_ += block->size();
        const auto result = engine_->process(*block);
        if (!result.symbols.empty()) host_->constellation(std::make_shared<nadir::sdk::SampleBlock>(result.symbols));

        const qint64 now = nadir::pipe::nowMs();
        if (snapshotPacer_.due(kSnapshotMs, now)) publish(false);
        if (statsPacer_.due(kStatsMs, now)) publishStatistics(now);
    }

    void flush() override {
        if (!engine_) return;
        engine_->finish();
        publish(true);
    }

    void stop() override {
        if (!engine_) return;
        engine_->finish();
        publish(true);
    }

    QJsonObject describe() const override {
        QJsonObject o;
        o.insert(QStringLiteral("link"), wantB_ ? QStringLiteral("FY-4B HRIT-II") : QStringLiteral("FY-4C HRIT"));
        o.insert(QStringLiteral("modulation"), wantB_ ? QStringLiteral("QPSK") : QStringLiteral("8PSK"));
        o.insert(QStringLiteral("symbolRate"), symbolRate_);
        return o;
    }

private:
    void publish(bool final) {
        if (!engine_) return;
        auto live = engine_->takeLive();
        if (!live.message.isEmpty()) host_->status(Level::Info, live.message);
        for (const auto& done : engine_->takeCompleted()) {
            if (!done.message.isEmpty()) {
                host_->status(Level::Info, done.message);
                host_->log(done.message);
            }
            if (!done.paths.isEmpty()) host_->images(done.stamp, done.paths);
        }
        publishSnapshot();
    }

    void publishSnapshot() {
        if (!engine_) return;
        host_->event(nadir::sdk::topic::kFy4State, QVariant::fromValue(engine_->snapshot()));
    }

    void publishStatistics(qint64 now) {
        if (!engine_) return;
        const auto count = [](uint64_t n) { return int(std::min<uint64_t>(n, 2147483647u)); };
        lastLock_ = engine_->locked() ? 100 : 0;
        host_->statistics(lastLock_, count(engine_->framesDecoded() + engine_->framesFill()),
                          count(engine_->framesFailed() + engine_->framesDropped()),
                          float(std::clamp(engine_->lockMeasure(), 0.0f, 1.0f)), engine_->carrierOffsetHz());
        const float snr = float(engine_->esn0DecodedDb() > 0 ? engine_->esn0DecodedDb() : engine_->esn0HeaderDb());
        nadir::pipe::reportSnr(host_, snr, peakSnr_);

        if (statusPacer_.due(kStatusMs, now)) {
            host_->status(Level::Info, engine_->summaryLine());
            host_->log(engine_->summaryLine() +
                       QStringLiteral(" · offset %1 Hz").arg(engine_->carrierOffsetHz(), 0, 'f', 0));
        }
        publishDiagnostics();
    }

    void publishDiagnostics() {
        using namespace nadir::sdk::diag;
        const double streamSeconds = sampleRate_ > 0.0 ? double(samples_) / sampleRate_ : 0.0;
        auto iq = nadir::pipe::stage(QStringLiteral("iq"), QStringLiteral("Input"),
                                     QStringLiteral("baseband, %1 MS/s").arg(sampleRate_ / 1e6, 0, 'f', 2),
                                     QStringLiteral("%1").arg(sampleRate_ / 1e6, 0, 'f', 2),
                                     QStringLiteral("MS/s"), Ok);
        iq.passed = double(samples_);
        iq.unit = QStringLiteral("samples");

        auto demod = nadir::pipe::stage(QStringLiteral("demod"), QStringLiteral("DVB-S2 demod"),
                                        wantB_ ? QStringLiteral("QPSK 8/9, PLHEADER tracking")
                                               : QStringLiteral("8PSK 3/4, no pilots"),
                                        QStringLiteral("%1 Hz").arg(engine_->carrierOffsetHz(), 0, 'f', 0),
                                        QStringLiteral("carrier offset"),
                                        nadir::pipe::lockHealth(engine_->lockMeasure()));
        demod.passed = double(engine_->framesSeen());
        demod.rejected = double(engine_->framesFailed() + engine_->framesDropped());
        demod.unit = QStringLiteral("frames");

        auto fec = nadir::pipe::stage(QStringLiteral("fec"), QStringLiteral("LDPC"),
                                      QStringLiteral("MODCOD %1").arg(engine_->modcod()),
                                      QStringLiteral("%1").arg(engine_->framesDecoded()),
                                      QStringLiteral("decoded"),
                                      engine_->locked() ? Ok : Warn);
        fec.passed = double(engine_->framesDecoded());
        fec.rejected = double(engine_->framesFailed());
        fec.unit = QStringLiteral("frames");

        auto data = nadir::pipe::stage(QStringLiteral("data"), QStringLiteral("Transport stream"),
                                       QStringLiteral("MPE / PSI sections"),
                                       QStringLiteral("%1").arg(engine_->tsPackets()),
                                       QStringLiteral("TS packets"), Ok);
        data.passed = double(engine_->dataPackets());

        auto product = nadir::pipe::stage(QStringLiteral("product"), QStringLiteral("Products"),
                                          QStringLiteral("TS, pcap, session JSON"),
                                          QStringLiteral("%1").arg(engine_->ipDatagrams()),
                                          QStringLiteral("datagrams"), Ok);

        nadir::pipe::reportDiagnostics(host_, linkName(),
                                       wantB_ ? QStringLiteral("QPSK 6 Msym/s · LDPC 8/9 · CCSDS over UDP")
                                              : QStringLiteral("8PSK %1 Msym/s · LDPC 3/4 · MPEG-TS")
                                                  .arg(symbolRate_ / 1e6, 0, 'f', 1),
                                       {iq, demod, fec, data, product}, streamSeconds);
    }

    nadir::sdk::IHost* host_ = nullptr;
    SessionConfig config_;
    std::unique_ptr<nadirstation::fy4hrit::IEngine> engine_;
    bool wantB_ = false;
    double sampleRate_ = 8000000.0;
    double symbolRate_ = 4300000.0;
    quint64 samples_ = 0;
    float peakSnr_ = 0.0f;
    int lastLock_ = 0;
    int publishedLive_ = 0;
    bool lowRateReported_ = false;
    nadir::pipe::Pacer snapshotPacer_;
    nadir::pipe::Pacer statsPacer_;
    nadir::pipe::Pacer statusPacer_;
};

class Fy4Plugin final : public QObject, public nadir::sdk::IPipelinePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.pipeline/1.0")
    Q_INTERFACES(nadir::sdk::IPipelinePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::PipelineInfo> pipelines() const override {
        return {{QStringLiteral("fy4-hrit"), QStringLiteral("FY-4B / FY-4C HRIT"),
                 QStringLiteral("DVB-S2: 8PSK 3/4 at 4.3 or 5.7 Msym/s, QPSK 8/9 at 6 Msym/s")}};
    }

    nadir::sdk::IPipeline* createPipeline(const QString& id) override {
        if (id != QStringLiteral("fy4-hrit")) return nullptr;
        return new Fy4Pipeline;
    }

    void destroyPipeline(nadir::sdk::IPipeline* pipeline) override { delete pipeline; }
};

}  // namespace

#include "pipe_fy4.moc"
