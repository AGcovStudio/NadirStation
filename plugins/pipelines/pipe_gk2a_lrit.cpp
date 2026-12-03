// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
//
// GK-2A LRIT (BPSK 128 ksym/s, r=1/2 K=7, RS(255,223)) as a pipeline plugin.
//
// Nothing below is new: app/payload/gk2alink holds the Viterbi/ASM/Reed-Solomon chain, the
// CADU-to-file reassembly and the re-acquisition policy, and app/products/Gk2aLritCycle decides
// where a file goes and how it is rendered. What this module adds is the modem, the session
// parameters it was configured with, and the reporting -- which is the whole reason a downlink
// should be a plugin rather than a branch in the application.

#include "PipelineSupport.h"

#include "Gk2aLritCycle.h"
#include "gk2alink.h"

#include <nadir/dsp/Dsp.h>
#include <nadir/sdk/IPipeline.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QObject>

#include <algorithm>
#include <cmath>
#include <memory>

namespace {

using nadir::sdk::Level;
using nadir::sdk::SessionConfig;

// GK-2A LRIT is 64 kbit/s through a rate-1/2 convolutional code, so 128 ksym/s on the air and
// 400 kS/s of IQ is comfortable. The carrier loop is the one the recordings were tuned with.
constexpr double kLritSymbolRate = 128000.0;
constexpr float kLritRrcAlpha = 0.5f;
constexpr float kLritLoopBw = 0.02f;
constexpr qint64 kStatsMs = 200;
constexpr qint64 kStatusMs = 5000;

class Gk2aLritPipeline final : public QObject, public nadir::sdk::IPipeline {
    Q_OBJECT
public:
    QString id() const override { return QStringLiteral("gk2a-lrit"); }
    QString linkName() const override { return QStringLiteral("GK-2A LRIT"); }

    bool matches(const SessionConfig& config) const override {
        return config.satelliteName.startsWith(QStringLiteral("GK-2A"), Qt::CaseInsensitive) &&
               std::fabs(config.symbolRate - kLritSymbolRate) < 1.0;
    }

    void configure(nadir::sdk::IHost* host, const SessionConfig& config) override {
        host_ = host;
        config_ = config;
        sampleRate_ = config.sampleRate;
        keyPath_ = config.gk2aKeyPath;
        // Below about 1.05 samples a symbol the timing interpolator has nothing to work with; the
        // demodulator says so itself, but the operator should hear it from the chain that failed.
        if (sampleRate_ >= 1.05 * kLritSymbolRate) {
            demod_.configure(static_cast<float>(sampleRate_), static_cast<float>(kLritSymbolRate),
                             kLritRrcAlpha, config.pllBandwidth > 0.f ? config.pllBandwidth : kLritLoopBw);
        }
        products_.log = [this](const QString& line) { host_->log(line); };
        products_.configure(config.outputRoot, keyPath_);
        // A CADU the link accepted is the frame-export unit: the marker and the parity check mean
        // it is a real frame from the carrier, not a guess at where one might have been.
        link_.log = [this](const QString& line) { host_->log(line); };
        link_.onCadu = [this](const nadirstation::gk2a::Cadu& frame) {
            if (!host_->exportFrames()) return;
            if (frame.bytes.size() != nadirstation::gk2a::kCaduBytes) return;
            host_->archiveFrame(QStringLiteral("svissr_lrit.cadu"),
                                QByteArray(reinterpret_cast<const char*>(frame.bytes.data()),
                                           int(frame.bytes.size())));
        };
        reset();
    }

    void start() override { reset(); }

    void reset() override {
        link_.reset();
        products_.reset();
        samples_ = 0;
        streamMsExact_ = 0.0;
        statsPacer_.reset();
        statusPacer_.reset();
        lowRateReported_ = false;
    }

    void process(const nadir::sdk::SampleBlockPtr& block) override {
        if (!block || block->empty()) return;
        if (!(sampleRate_ >= 1.05 * kLritSymbolRate)) {
            if (!lowRateReported_) {
                lowRateReported_ = true;
                host_->status(Level::Warn,
                              QStringLiteral("GK-2A LRIT needs IQ at %1 kS/s or more (128 ksym/s); "
                                             "raise the sample rate.")
                                  .arg(1.05 * kLritSymbolRate / 1e3, 0, 'f', 0));
            }
            return;
        }

        // Stream time, not wall clock: a recording is processed far faster than it played, so the
        // link's timeouts would otherwise expire seven times too slowly and a lost signal would
        // never be noticed.
        streamMsExact_ += static_cast<double>(block->size()) * 1000.0 / sampleRate_;
        samples_ += block->size();
        const qint64 streamMs = static_cast<qint64>(std::llround(streamMsExact_));

        const auto demod = demod_.process(*block);
        if (!demod.symbols.empty())
            host_->constellation(std::make_shared<nadir::sdk::SampleBlock>(demod.symbols));

        apply(link_.feed(demod.symbols, streamMs, demod.carrierOffsetHz, demod_.sampleRate()));

        const qint64 now = nadir::pipe::nowMs();
        const auto& stats = link_.stats();
        host_->statistics(lock_, int(std::min<std::size_t>(stats.cadusWithGoodRs, 2147483647u)),
                          int(std::min<std::size_t>(stats.cadusAssembled - stats.cadusWithGoodRs, 2147483647u)),
                          demod_.lockMeasure(), demod.carrierOffsetHz);
        if (statsPacer_.due(kStatsMs, now)) publishStatus(now, stats, demod);
    }

    void flush() override {
        apply(link_.finish(true));
        publishFinal();
    }

    void stop() override {
        apply(link_.finish(true));
        publishFinal();
    }

    QJsonObject describe() const override {
        QJsonObject o;
        o.insert(QStringLiteral("link"), QStringLiteral("GK-2A LRIT"));
        o.insert(QStringLiteral("modulation"), QStringLiteral("BPSK"));
        o.insert(QStringLiteral("symbolRate"), kLritSymbolRate);
        o.insert(QStringLiteral("fec"), QStringLiteral("r=1/2 K=7 + RS(255,223) depth 4"));
        o.insert(QStringLiteral("products"), QStringLiteral("10-strip LRIT disk, DES key from the operator"));
        return o;
    }

private:
    void apply(const nadirstation::gk2a::LritLink::Update& update) {
        for (const auto& observation : update.observations) host_->images(observation.stamp, observation.products);
        for (const auto& preview : update.previews)
            host_->imagePreview(preview.first, QStringList{preview.second});
        lock_ = update.lock;

        if (!update.request.resetDemod) return;
        // The carrier loop is seeded before the reset: the offset the link chose is relative to the
        // estimate it kept while frames were still arriving, and reset() clears the loop's own state.
        demod_.setInitialCarrierOffset(update.request.seedOffsetRad);
        demod_.reset();
        link_.reset();
    }

    void publishStatus(qint64 now, const nadirstation::gk2a::DecodeStats& stats,
                       const nadir::dsp::DPSKResult& demod) {
        const auto& assembler = link_.assembler();
        if (statusPacer_.due(kStatusMs, now) && stats.cadusWithGoodRs > 0) {
            const QString message =
                QStringLiteral("GK-2A LRIT: RS ok %1 / sync %2; packets %3; files %4; carrier %5% · offset %6 Hz")
                    .arg(stats.cadusWithGoodRs)
                    .arg(stats.cadusWithSync)
                    .arg(assembler.packetsSeen)
                    .arg(products_.filesWritten())
                    .arg(demod_.lockMeasure() * 100.f, 0, 'f', 1)
                    .arg(demod.carrierOffsetHz, 0, 'f', 0);
            host_->status(Level::Info, message);
            host_->log(message);
        }
        publishDiagnostics(stats, demod);
    }

    void publishDiagnostics(const nadirstation::gk2a::DecodeStats& stats,
                            const nadir::dsp::DPSKResult& demod) {
        using namespace nadir::sdk::diag;
        const double streamSeconds = sampleRate_ > 0.0 ? double(samples_) / sampleRate_ : 0.0;
        auto iq = nadir::pipe::stage(QStringLiteral("iq"), QStringLiteral("Input"),
                                     QStringLiteral("baseband, %1 kS/s").arg(sampleRate_ / 1e3, 0, 'f', 0),
                                     QStringLiteral("%1").arg(sampleRate_ / 1e3, 0, 'f', 0),
                                     QStringLiteral("kS/s"), Ok);
        iq.passed = double(samples_);
        iq.unit = QStringLiteral("samples");
        auto modem = nadir::pipe::stage(QStringLiteral("demod"), QStringLiteral("BPSK demod"),
                                        QStringLiteral("128 ksym/s, roll-off 0.5"),
                                        QStringLiteral("%1%").arg(demod_.lockMeasure() * 100.0f, 0, 'f', 0),
                                        QStringLiteral("carrier quality"),
                                        nadir::pipe::lockHealth(demod_.lockMeasure()));
        modem.metrics.append({QStringLiteral("CFO"), QStringLiteral("%1 Hz").arg(demod.carrierOffsetHz, 0, 'f', 0), Idle, {}});
        auto sync = nadir::pipe::stage(QStringLiteral("sync"), QStringLiteral("CADU sync"),
                                       QStringLiteral("CCSDS ASM 1ACFFC1D"),
                                       QStringLiteral("%1").arg(stats.cadusWithSync), QStringLiteral("CADUs"),
                                       stats.cadusWithSync ? Ok : Warn);
        sync.passed = double(stats.cadusWithSync);
        sync.unit = QStringLiteral("CADUs");
        auto fec = nadir::pipe::stage(QStringLiteral("fec"), QStringLiteral("Viterbi + RS"),
                                      QStringLiteral("r=1/2 K=7, RS(255,223) depth 4"),
                                      QStringLiteral("%1").arg(stats.cadusWithGoodRs), QStringLiteral("RS ok"),
                                      stats.cadusWithGoodRs ? Ok : Warn);
        fec.passed = double(stats.cadusWithGoodRs);
        fec.rejected = double(stats.cadusWithSync - stats.cadusWithGoodRs);
        fec.unit = QStringLiteral("CADUs");
        auto files = nadir::pipe::stage(QStringLiteral("files"), QStringLiteral("LRIT files"),
                                        QStringLiteral("packet reassembly"),
                                        QStringLiteral("%1").arg(products_.filesWritten()),
                                        QStringLiteral("files"), Ok);
        files.metrics.append({QStringLiteral("Packets"), QStringLiteral("%1").arg(link_.assembler().packetsSeen), Idle, {}});
        auto product = nadir::pipe::stage(QStringLiteral("product"), QStringLiteral("Disk"),
                                          QStringLiteral("ten strips, 220 lines each"),
                                          QStringLiteral("%1").arg(products_.filesWritten()),
                                          QStringLiteral("files"), Ok);
        nadir::pipe::reportDiagnostics(host_, linkName(),
                                       QStringLiteral("BPSK 128 ksym/s · r=1/2 K=7 · RS(255,223) · LRIT"),
                                       {iq, modem, sync, fec, files, product}, streamSeconds);
    }

    void publishFinal() {
        // A reception that ends mid-observation still has something worth writing: the service
        // closes the strips it has and says so.
        const auto update = products_.finish(true);
        if (update.completed) host_->images(update.stamp, update.products);
        if (!update.previewPath.isEmpty()) host_->imagePreview(update.stamp, QStringList{update.previewPath});
    }

    nadir::sdk::IHost* host_ = nullptr;
    SessionConfig config_;
    nadir::dsp::PskDemod demod_;
    nadirstation::products::Gk2aLritCycle products_;
    nadirstation::gk2a::LritLink link_{products_};
    QString keyPath_;
    double sampleRate_ = 0.0;
    std::uint64_t samples_ = 0;
    double streamMsExact_ = 0.0;
    int lock_ = 0;
    bool lowRateReported_ = false;
    nadir::pipe::Pacer statsPacer_;
    nadir::pipe::Pacer statusPacer_;
};

class Gk2aLritPlugin final : public QObject, public nadir::sdk::IPipelinePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.pipeline/1.0")
    Q_INTERFACES(nadir::sdk::IPipelinePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }
    QList<nadir::sdk::PipelineInfo> pipelines() const override {
        return {{QStringLiteral("gk2a-lrit"), NADIR_TEXT("GK-2A LRIT"),
                 NADIR_TEXT("BPSK 128 ksym/s, r=1/2 K=7, RS(255,223), ten-strip disk")}};
    }
    nadir::sdk::IPipeline* createPipeline(const QString& id) override {
        if (id != QStringLiteral("gk2a-lrit")) return nullptr;
        return new Gk2aLritPipeline;
    }
    void destroyPipeline(nadir::sdk::IPipeline* pipeline) override { delete pipeline; }
};

}  // namespace

#include "pipe_gk2a_lrit.moc"
