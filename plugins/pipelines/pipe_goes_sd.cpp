// Part of NADIR Station, distributed under the GNU AGPL v3.0. See LICENSE.
// Copyright (C) 2026 AGcov (BI2QYN) -- original NADIR Station
// Copyright (C) 2026 6467        -- plugin architecture
//
// GOES-N/O/P Sensor Data (imager 2.6208 Mbit/s) as a pipeline plugin.
//
// Chain unchanged (goessd.cpp). Moved here: the lock test based on how recently a sync word
// arrived, the statistics/status throttles and the frame sink for goes_sd_imager.bin.

#include "PipelineSupport.h"

#include "goessd.h"

#include <nadir/sdk/IPipeline.h>

#include <QObject>
#include <QVariant>

#include <algorithm>
#include <memory>

namespace {

using nadir::sdk::Level;
using nadir::sdk::SessionConfig;

constexpr qint64 kStatsMs = 200;
constexpr qint64 kStatusMs = 5000;

class GoesSdPipeline final : public QObject, public nadir::sdk::IPipeline {
    Q_OBJECT
public:
    QString id() const override { return QStringLiteral("goes-sd"); }
    QString linkName() const override { return QStringLiteral("GOES SD"); }

    bool matches(const SessionConfig& config) const override {
        const bool name = config.satelliteName.contains(QStringLiteral("GOES"), Qt::CaseInsensitive);
        return name && std::fabs(config.symbolRate - 2620800.0) < 1.0;
    }

    void configure(nadir::sdk::IHost* host, const SessionConfig& config) override {
        host_ = host;
        sampleRate_ = config.sampleRate;
        symbolRate_ = config.symbolRate;
        if (!engine_) engine_ = std::make_unique<nadirstation::goessd::Engine>();
        engine_->setOutputRoot(config.outputRoot);
        engine_->setFrameSink(config.frameExportDir.isEmpty()
            ? nadirstation::goessd::Engine::FrameSink{}
            : [this](const QByteArray& data) {
                  host_->archiveFrame(QStringLiteral("goes_sd_imager.bin"), data);
              });
        engine_->configure(config.sampleRate);
        engine_->reset();
        samples_ = 0;
        peakSnr_ = 0.0f;
        lastSyncs_ = 0;
        lastSyncMs_ = 0;
        statsPacer_.reset();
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
                host_->status(Level::Warn, QStringLiteral("GOES SD needs IQ at 3 MS/s or more (imager 2.6208 Mbit/s); set the sample rate to 6 MS/s."));
            }
            return;
        }
        samples_ += block->size();
        const auto demod = engine_->process(*block);
        if (!demod.symbols.empty()) host_->constellation(std::make_shared<nadir::sdk::SampleBlock>(demod.symbols));
        publishLive();
        const qint64 now = nadir::pipe::nowMs();
        if (statsPacer_.due(kStatsMs, now)) publishStatistics(now);
    }

    void flush() override { finalize(); }
    void stop() override { finalize(); }

    QJsonObject describe() const override {
        QJsonObject o;
        o.insert(QStringLiteral("link"), QStringLiteral("GOES SD"));
        o.insert(QStringLiteral("modulation"), QStringLiteral("BPSK"));
        o.insert(QStringLiteral("symbolRate"), symbolRate_);
        return o;
    }

private:
    void finalize() {
        if (!engine_) return;
        engine_->finish();
        publishLive();
    }

    void publishLive() {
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
    }

    void publishStatistics(qint64 now) {
        if (!engine_) return;
        const auto count = [](uint64_t n) { return int(std::min<uint64_t>(n, 2147483647u)); };
        const uint64_t syncs = engine_->syncs();
        if (syncs != lastSyncs_) { lastSyncs_ = syncs; lastSyncMs_ = now; }
        const int lock = (engine_->imagerLocked() && lastSyncMs_ != 0 && now - lastSyncMs_ <= 1500) ? 100 : 0;
        host_->statistics(lock, count(engine_->scans()), count(engine_->widthOutliers()),
                          float(std::clamp(engine_->lockMeasure(), 0.0f, 1.0f)), engine_->carrierOffsetHz());
        nadir::pipe::reportSnr(host_, float(engine_->snrDb()), peakSnr_);

        if (statusPacer_.due(kStatusMs, now)) {
            const QString message = QStringLiteral("GOES SD: sync BER %1% · blocks %2 · scans %3 · direction fixes %4 · sounder frames %5 (parity %6%)")
                .arg(engine_->syncBitErrorPct(), 0, 'f', 1).arg(qulonglong(engine_->blocks()))
                .arg(qulonglong(engine_->scans())).arg(qulonglong(engine_->directionFixes()))
                .arg(qulonglong(engine_->sounderFrames())).arg(engine_->sounderParityPct(), 0, 'f', 0);
            host_->status(Level::Info, message);
            host_->log(message + QStringLiteral(" · offset %1 Hz · SNR %2 dB")
                .arg(engine_->carrierOffsetHz(), 0, 'f', 0).arg(engine_->snrDb(), 0, 'f', 1));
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
                                        QStringLiteral("2.6208 Mbit/s"), QStringLiteral("%1").arg(engine_->syncs()),
                                        QStringLiteral("syncs"), nadir::pipe::lockHealth(engine_->lockMeasure()));
        demod.passed = double(engine_->blocks());
        auto fec = nadir::pipe::stage(QStringLiteral("fec"), QStringLiteral("Direction / parity"),
                                      QStringLiteral("scan width and sounding parity"),
                                      QStringLiteral("%1").arg(engine_->directionFixes()),
                                      QStringLiteral("fixes"), Ok);
        fec.rejected = double(engine_->widthOutliers());
        fec.unit = QStringLiteral("scans");
        auto data = nadir::pipe::stage(QStringLiteral("data"), QStringLiteral("Scans"),
                                       QStringLiteral("imager scans"), QStringLiteral("%1").arg(engine_->scans()),
                                       QStringLiteral("scans"), Ok);
        data.passed = double(engine_->scans());
        auto product = nadir::pipe::stage(QStringLiteral("product"), QStringLiteral("Products"),
                                          QStringLiteral("images"), QStringLiteral("%1").arg(engine_->sounderFrames()),
                                          QStringLiteral("sounder frames"), Ok);
        nadir::pipe::reportDiagnostics(host_, linkName(),
                                       QStringLiteral("BPSK 2.6208 Mbit/s · sync BER · SD image assembly"),
                                       {iq, demod, fec, data, product}, streamSeconds);
    }

    nadir::sdk::IHost* host_ = nullptr;
    std::unique_ptr<nadirstation::goessd::Engine> engine_;
    double sampleRate_ = 6000000.0;
    double symbolRate_ = 2620800.0;
    quint64 samples_ = 0;
    float peakSnr_ = 0.0f;
    uint64_t lastSyncs_ = 0;
    qint64 lastSyncMs_ = 0;
    bool lowRateReported_ = false;
    nadir::pipe::Pacer statsPacer_;
    nadir::pipe::Pacer statusPacer_;
};

class GoesSdPlugin final : public QObject, public nadir::sdk::IPipelinePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.pipeline/1.0")
    Q_INTERFACES(nadir::sdk::IPipelinePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }
    QList<nadir::sdk::PipelineInfo> pipelines() const override {
        return {{QStringLiteral("goes-sd"), QStringLiteral("GOES SD"),
                 QStringLiteral("Sensor Data 2.6208 Mbit/s, imager scans and sounder")}};
    }
    nadir::sdk::IPipeline* createPipeline(const QString& id) override {
        if (id != QStringLiteral("goes-sd")) return nullptr;
        return new GoesSdPipeline;
    }
    void destroyPipeline(nadir::sdk::IPipeline* pipeline) override { delete pipeline; }
};

}  // namespace

#include "pipe_goes_sd.moc"
