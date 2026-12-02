// Part of NADIR Station, distributed under the GNU AGPL v3.0. See LICENSE.
// Copyright (C) 2026 AGcov (BI2QYN) -- original NADIR Station
// Copyright (C) 2026 6467        -- plugin architecture
//
// GOES GVAR, as a pipeline plugin.
//
// The receive chain is gvarengine.cpp, unchanged. Moved here: the statistics and telemetry
// throttles, the sync-based lock test, and the frame sink that writes gvar_blocks.bin when frame
// export is on -- all of which used to be members of NadirStationDecoder.

#include "PipelineSupport.h"

#include "gvarengine.h"

#include <nadir/sdk/Events.h>
#include <nadir/sdk/IPipeline.h>

#include <QDateTime>
#include <QObject>
#include <QVariant>
#include <QVector>

#include <algorithm>
#include <memory>

namespace {

using nadir::sdk::Level;
using nadir::sdk::SessionConfig;

constexpr qint64 kStatsMs = 200;
constexpr qint64 kTelemetryMs = 1000;
constexpr qint64 kStatusMs = 5000;

class GvarPipeline final : public QObject, public nadir::sdk::IPipeline {
    Q_OBJECT
public:
    QString id() const override { return QStringLiteral("goes-gvar"); }
    QString linkName() const override { return QStringLiteral("GOES GVAR"); }

    bool matches(const SessionConfig& config) const override {
        // 2.111 Msym/s is GVAR's alone in the table; the name test keeps a mistyped rate from
        // handing another service to this chain.
        const bool name = config.satelliteName.contains(QStringLiteral("GOES"), Qt::CaseInsensitive) ||
                          config.satelliteName.contains(QStringLiteral("GVAR"), Qt::CaseInsensitive);
        return name && std::fabs(config.symbolRate - 2111360.0) < 1.0;
    }

    void configure(nadir::sdk::IHost* host, const SessionConfig& config) override {
        host_ = host;
        sampleRate_ = config.sampleRate;
        symbolRate_ = config.symbolRate;
        if (!engine_) engine_ = std::make_unique<nadirstation::gvar::Engine>();
        engine_->setOutputRoot(config.outputRoot);
        engine_->setFrameSink(config.frameExportDir.isEmpty()
            ? nadirstation::gvar::Engine::FrameSink{}
            : [this](const QByteArray& data) {
                  host_->archiveFrame(QStringLiteral("gvar_blocks.bin"), data);
              });
        engine_->configure(config.sampleRate, config.symbolRate, config.rrcAlpha, config.pllBandwidth);
        engine_->reset();
        samples_ = 0;
        peakSnr_ = 0.0f;
        lastSyncs_ = 0;
        lastSyncMs_ = 0;
        statsPacer_.reset();
        telemetryPacer_.reset();
        statusPacer_.reset();
        lowRateReported_ = false;
    }

    void start() override { reset(); }
    void reset() override {
        if (engine_) engine_->reset();
        samples_ = 0;
        lastSyncs_ = 0;
        lastSyncMs_ = 0;
        lowRateReported_ = false;
    }

    void process(const nadir::sdk::SampleBlockPtr& block) override {
        if (!block || block->empty() || !engine_) return;
        if (!engine_->configured()) {
            if (!lowRateReported_) {
                lowRateReported_ = true;
                host_->status(Level::Warn, QStringLiteral("GOES GVAR needs IQ at 2.75 MS/s or more (2.111 Msym/s, roll-off 0.5); set the sample rate to 3 MS/s or more."));
            }
            return;
        }
        samples_ += block->size();
        const auto demod = engine_->process(*block);
        if (!demod.symbols.empty()) host_->constellation(std::make_shared<nadir::sdk::SampleBlock>(demod.symbols));
        publishLive();
        publishTelemetry(false);

        const qint64 now = nadir::pipe::nowMs();
        if (statsPacer_.due(kStatsMs, now)) publishStatistics(now);
    }

    void flush() override { finalize(); }
    void stop() override { finalize(); }

    QJsonObject describe() const override {
        QJsonObject o;
        o.insert(QStringLiteral("link"), QStringLiteral("GOES GVAR"));
        o.insert(QStringLiteral("modulation"), QStringLiteral("BPSK"));
        o.insert(QStringLiteral("symbolRate"), symbolRate_);
        return o;
    }

private:
    void finalize() {
        if (!engine_) return;
        engine_->finish();
        publishLive();
        publishTelemetry(true);
    }

    void publishLive() {
        if (!engine_) return;
        auto live = engine_->takeLive();
        if (!live.message.isEmpty()) host_->status(Level::Info, live.message);
        if (!live.live.isNull()) host_->liveImage(live.stamp, live.live, live.message);
        for (const auto& done : engine_->takeCompleted()) {
            if (!done.message.isEmpty()) {
                host_->status(Level::Info, done.message);
                host_->log(done.message);
            }
            if (!done.paths.isEmpty()) host_->images(done.stamp, done.paths);
        }
    }

    void publishTelemetry(bool force) {
        if (!engine_) return;
        const qint64 now = nadir::pipe::nowMs();
        if (!force && !telemetryPacer_.due(kTelemetryMs, now)) return;
        nadirstation::gvar::Engine::Telemetry t;
        if (engine_->takeTelemetry(t) && !t.block0.empty()) {
            nadir::sdk::GvarTelemetry view;
            view.block0 = QByteArray(reinterpret_cast<const char*>(t.block0.data()), int(t.block0.size()));
            view.consensus = QByteArray(reinterpret_cast<const char*>(t.consensus.data()), int(t.consensus.size()));
            view.votes = QVector<int>(t.votes.begin(), t.votes.end());
            view.stats = QVector<int>{t.window, int(std::min<uint64_t>(t.blocks0, 2147483647u)),
                                      int(std::min<uint64_t>(t.parityOk, 2147483647u)), t.errBits, t.comparedBits};
            for (const auto& p : t.products) {
                view.productInfo << p.blockId << p.productId << p.wordSize << p.wordCount
                                 << int(std::min<uint64_t>(p.count, 2147483647u));
                view.productPayloads << QByteArray(reinterpret_cast<const char*>(p.bytes.data()), int(p.bytes.size()));
            }
            host_->event(nadir::sdk::topic::kGvarTelemetry, QVariant::fromValue(view));
        }
        engine_->saveTelemetry(force);
    }

    void publishStatistics(qint64 now) {
        if (!engine_) return;
        const auto count = [](uint64_t n) { return int(std::min<uint64_t>(n, 2147483647u)); };
        const uint64_t syncs = engine_->syncs();
        if (syncs != lastSyncs_) { lastSyncs_ = syncs; lastSyncMs_ = now; }
        const bool recentSync = syncs > 0 && lastSyncMs_ != 0 && now - lastSyncMs_ <= 1500;
        const int lock = (recentSync || engine_->lockMeasure() > 0.5f) ? 100 : 0;
        host_->statistics(lock, count(engine_->blocksGood()), count(engine_->blocksBad()),
                          float(std::clamp(engine_->lockMeasure(), 0.0f, 1.0f)), engine_->carrierOffsetHz());
        nadir::pipe::reportSnr(host_, float(engine_->snrDb()), peakSnr_);

        if (statusPacer_.due(kStatusMs, now)) {
            const QString message = QStringLiteral("GOES GVAR: sync %1 · header CRC ok %2 / bad %3 · scan lines %4 · soft blocks %5 · queue %6 blocks")
                .arg(qulonglong(engine_->syncs())).arg(qulonglong(engine_->blocksGood()))
                .arg(qulonglong(engine_->blocksBad())).arg(qulonglong(engine_->linesStored()))
                .arg(qulonglong(engine_->softBlocks())).arg(engine_->queuedBlocks());
            host_->status(Level::Info, message);
            host_->log(message + QStringLiteral(" · carrier quality %1% · offset %2 Hz · SNR %3 dB")
                .arg(engine_->lockMeasure() * 100.f, 0, 'f', 1).arg(engine_->carrierOffsetHz(), 0, 'f', 0)
                .arg(engine_->snrDb(), 0, 'f', 1));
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
        auto demod = nadir::pipe::stage(QStringLiteral("demod"), QStringLiteral("BPSK demod"),
                                        QStringLiteral("2.111 Msym/s, block sync"),
                                        QStringLiteral("%1").arg(engine_->syncs()), QStringLiteral("syncs"),
                                        nadir::pipe::lockHealth(engine_->lockMeasure()));
        demod.passed = double(engine_->blocksGood() + engine_->blocksBad());
        demod.rejected = double(engine_->blocksBad());
        demod.unit = QStringLiteral("blocks");
        auto fec = nadir::pipe::stage(QStringLiteral("fec"), QStringLiteral("Block FEC"),
                                      QStringLiteral("header CRC + parity"), QStringLiteral("%1").arg(engine_->blocksGood()),
                                      QStringLiteral("good"), engine_->blocksGood() ? Ok : Warn);
        fec.passed = double(engine_->blocksGood());
        fec.rejected = double(engine_->blocksBad());
        fec.unit = QStringLiteral("blocks");
        auto data = nadir::pipe::stage(QStringLiteral("data"), QStringLiteral("Scan lines"),
                                       QStringLiteral("imager lines stored"), QStringLiteral("%1").arg(engine_->linesStored()),
                                       QStringLiteral("lines"), Ok);
        data.passed = double(engine_->linesStored());
        auto product = nadir::pipe::stage(QStringLiteral("product"), QStringLiteral("Products"),
                                          QStringLiteral("images and telemetry"), QStringLiteral("%1").arg(engine_->softBlocks()),
                                          QStringLiteral("soft blocks"), Ok);
        nadir::pipe::reportDiagnostics(host_, linkName(),
                                       QStringLiteral("BPSK 2.111 Msym/s · block FEC · GVAR image assembly"),
                                       {iq, demod, fec, data, product}, streamSeconds);
    }

    nadir::sdk::IHost* host_ = nullptr;
    std::unique_ptr<nadirstation::gvar::Engine> engine_;
    double sampleRate_ = 3000000.0;
    double symbolRate_ = 2111360.0;
    quint64 samples_ = 0;
    float peakSnr_ = 0.0f;
    uint64_t lastSyncs_ = 0;
    qint64 lastSyncMs_ = 0;
    bool lowRateReported_ = false;
    nadir::pipe::Pacer statsPacer_;
    nadir::pipe::Pacer telemetryPacer_;
    nadir::pipe::Pacer statusPacer_;
};

class GvarPlugin final : public QObject, public nadir::sdk::IPipelinePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.pipeline/1.0")
    Q_INTERFACES(nadir::sdk::IPipelinePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }
    QList<nadir::sdk::PipelineInfo> pipelines() const override {
        return {{QStringLiteral("goes-gvar"), QStringLiteral("GOES GVAR"),
                 QStringLiteral("BPSK 2.111 Msym/s, 10032-symbol blocks, GVAR image assembly")}};
    }
    nadir::sdk::IPipeline* createPipeline(const QString& id) override {
        if (id != QStringLiteral("goes-gvar")) return nullptr;
        return new GvarPipeline;
    }
    void destroyPipeline(nadir::sdk::IPipeline* pipeline) override { delete pipeline; }
};

}  // namespace

#include "pipe_gvar.moc"
