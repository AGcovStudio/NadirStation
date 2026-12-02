// Part of NADIR Station, distributed under the GNU AGPL v3.0. See LICENSE.
// Copyright (C) 2026 AGcov (BI2QYN) -- original NADIR Station
// Copyright (C) 2026 6467        -- plugin architecture
//
// METEOR-M LRPT (72 kBd QPSK, 137.9 MHz) as a pipeline plugin.
//
// Chain unchanged (meteorlrpt.cpp). Moved here: the statistics and preview throttles, the product
// folder choice and the observation manifest that used to be written in NadirStationDecoder.

#include "PipelineSupport.h"

#include "gk2adecoder.h"
#include "meteorlrpt.h"

#include <nadir/dsp/Dsp.h>
#include <nadir/sdk/IPipeline.h>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QSaveFile>

#include <algorithm>
#include <limits>
#include <memory>

namespace {

using nadir::sdk::Level;
using nadir::sdk::SessionConfig;

constexpr qint64 kStatsMs = 200;
constexpr int kPreviewSegments = 42;   // one preview per 42 new segments, as before

class MeteorLrptPipeline final : public QObject, public nadir::sdk::IPipeline {
    Q_OBJECT
public:
    QString id() const override { return QStringLiteral("meteor-lrpt"); }
    QString linkName() const override { return QStringLiteral("METEOR LRPT"); }

    bool matches(const SessionConfig& config) const override {
        return config.satelliteName.startsWith(QStringLiteral("METEOR"), Qt::CaseInsensitive) &&
               std::fabs(config.symbolRate - nadirstation::meteor::kSymbolRate) < 1.0;
    }

    void configure(nadir::sdk::IHost* host, const SessionConfig& config) override {
        host_ = host;
        config_ = config;
        sampleRate_ = config.sampleRate;
        receiver_.configure(sampleRate_);
        reset();
    }

    void start() override { reset(); }

    void reset() override {
        receiver_ = nadirstation::meteor::LrptReceiver{};
        images_ = nadirstation::meteor::LrptImages{};
        previewAt_ = 0;
        moment2_ = moment4_ = 0.0;
        peakSnr_ = 0.0f;
        samples_ = 0;
        statsPacer_.reset();
        lowRateReported_ = false;
    }

    void process(const nadir::sdk::SampleBlockPtr& block) override {
        if (!block || block->empty()) return;
        if (sampleRate_ < 1.75 * nadirstation::meteor::kSymbolRate) {
            if (!lowRateReported_) {
                lowRateReported_ = true;
                host_->status(Level::Warn, QStringLiteral("METEOR LRPT needs at least 126 kS/s. Use 1 MS/s or 2 MS/s for reception."));
            }
            return;
        }
        samples_ += block->size();
        const auto frameHandler = [this](const std::vector<std::uint8_t>& frame) {
            if (host_->exportFrames())
                host_->archiveFrame(QStringLiteral("frames.cadu"),
                                    QByteArray(reinterpret_cast<const char*>(frame.data()), int(frame.size())));
            images_.feed(frame);
        };
        const auto demod = receiver_.process(*block, frameHandler);
        if (!demod.symbols.empty()) host_->constellation(std::make_shared<nadir::sdk::SampleBlock>(demod.symbols));
        for (const auto symbol : demod.symbols) {
            const double power = std::norm(symbol);
            moment2_ += 0.0005 * (power - moment2_);
            moment4_ += 0.0005 * (power * power - moment4_);
        }
        const auto segments = qsizetype(images_.segments());
        if (segments >= previewAt_ + kPreviewSegments) {
            previewAt_ = segments;
            auto preview = images_.preview();
            if (!preview.isNull())
                host_->liveImage(QFileInfo(host_->sessionDirectory()).fileName(), preview,
                                 QStringLiteral("METEOR LRPT · %1 image segments").arg(segments));
        }
        const qint64 now = nadir::pipe::nowMs();
        if (statsPacer_.due(kStatsMs, now)) publishStatistics(now);
    }

    void flush() override { finalize(); }
    void stop() override { finalize(); }

    QJsonObject describe() const override {
        QJsonObject o;
        o.insert(QStringLiteral("link"), QStringLiteral("METEOR LRPT"));
        o.insert(QStringLiteral("modulation"), QStringLiteral("QPSK"));
        o.insert(QStringLiteral("symbolRate"), nadirstation::meteor::kSymbolRate);
        return o;
    }

private:
    void finalize() {
        const auto frameHandler = [this](const std::vector<std::uint8_t>& frame) {
            if (host_->exportFrames())
                host_->archiveFrame(QStringLiteral("frames.cadu"),
                                    QByteArray(reinterpret_cast<const char*>(frame.data()), int(frame.size())));
            images_.feed(frame);
        };
        receiver_.finish(frameHandler);
        const auto frames = receiver_.goodFrames();
        const auto segments = images_.segments();
        if (frames == 0) {
            host_->status(Level::Warn, QStringLiteral("METEOR LRPT: no Reed–Solomon validated CADUs."));
            return;
        }
        const QString dir = host_->sessionDirectory();
        const auto channels = images_.save(dir);
        const auto derived = images_.saveDerived(dir);
        QSaveFile manifest(QDir(dir).filePath(QStringLiteral("METEOR_LRPT_Observation.json")));
        if (manifest.open(QIODevice::WriteOnly)) {
            const QJsonObject observation{
                {QStringLiteral("spacecraft"), QStringLiteral("METEOR-M")},
                {QStringLiteral("service"), QStringLiteral("LRPT")},
                {QStringLiteral("symbol_rate"), nadirstation::meteor::kSymbolRate},
                {QStringLiteral("cadus_rs_ok"), qint64(frames)},
                {QStringLiteral("cadus_rejected"), qint64(receiver_.rejectedFrames())},
                {QStringLiteral("cadus_rescued"), qint64(receiver_.rescuedFrames())},
                {QStringLiteral("image_segments"), qint64(segments)},
                {QStringLiteral("calibration_packets"), qint64(images_.calibrationPackets())},
                {QStringLiteral("derived_images"), qint64(derived.size())},
                {QStringLiteral("initial_carrier_offset_hz"), double(receiver_.carrierOffsetHz())}};
            if (manifest.write(QJsonDocument(observation).toJson()) >= 0) manifest.commit();
        }
        if (!channels.isEmpty()) host_->images(QFileInfo(dir).fileName(), channels + derived);
        const QString summary = QStringLiteral("METEOR LRPT: %1 RS-verified CADUs · %2 image segments · %3 channels · %4 derived images")
            .arg(frames).arg(segments).arg(channels.size()).arg(derived.size());
        host_->status(Level::Info, summary);
        host_->log(summary);
    }

    void publishStatistics(qint64 now) {
        const auto asInt = [](std::uint64_t count) {
            return static_cast<int>(std::min(count, std::uint64_t(std::numeric_limits<int>::max())));
        };
        const int lock = receiver_.locked() ? 100 : 0;
        const double signal = std::sqrt(std::max(0.0, 2.0 * moment2_ * moment2_ - moment4_));
        const double noise = moment2_ - signal;
        float snr = 0.0f;
        if (lock && signal > 0.0 && noise > 0.0) snr = float(10.0 * std::log10(signal / noise));
        if (std::isfinite(snr)) nadir::pipe::reportSnr(host_, snr, peakSnr_);
        host_->statistics(lock, asInt(receiver_.goodFrames()), asInt(receiver_.rejectedFrames()),
                          lock ? 1.0f : 0.0f, receiver_.carrierOffsetHz());
        publishDiagnostics(lock);
    }

    void publishDiagnostics(int lock) {
        using namespace nadir::sdk::diag;
        const double streamSeconds = sampleRate_ > 0.0 ? double(samples_) / sampleRate_ : 0.0;
        auto iq = nadir::pipe::stage(QStringLiteral("iq"), QStringLiteral("Input"),
                                     QStringLiteral("baseband, %1 MS/s").arg(sampleRate_ / 1e6, 0, 'f', 2),
                                     QStringLiteral("%1").arg(sampleRate_ / 1e6, 0, 'f', 2),
                                     QStringLiteral("MS/s"), Ok);
        iq.passed = double(samples_);
        iq.unit = QStringLiteral("samples");
        auto demod = nadir::pipe::stage(QStringLiteral("demod"), QStringLiteral("QPSK demod"),
                                        QStringLiteral("72 kBd, eight mappings"),
                                        QStringLiteral("%1").arg(receiver_.carrierOffsetHz(), 0, 'f', 0),
                                        QStringLiteral("carrier offset"),
                                        lock ? Ok : Warn);
        demod.metrics.append({QStringLiteral("Acquisitions"), QStringLiteral("%1").arg(receiver_.acquisitions()), Idle, {}});
        auto fec = nadir::pipe::stage(QStringLiteral("fec"), QStringLiteral("Viterbi + RS"),
                                      QStringLiteral("r=1/2 K=7, RS(255,223)"),
                                      QStringLiteral("%1").arg(receiver_.goodFrames()), QStringLiteral("CADUs"),
                                      receiver_.goodFrames() ? Ok : Warn);
        fec.passed = double(receiver_.goodFrames());
        fec.rejected = double(receiver_.rejectedFrames());
        fec.unit = QStringLiteral("CADUs");
        fec.metrics.append({QStringLiteral("Rescued"), QStringLiteral("%1").arg(receiver_.rescuedFrames()), Idle, {}});
        auto data = nadir::pipe::stage(QStringLiteral("data"), QStringLiteral("JPEG segments"),
                                       QStringLiteral("six channels"), QStringLiteral("%1").arg(images_.segments()),
                                       QStringLiteral("segments"), Ok);
        auto product = nadir::pipe::stage(QStringLiteral("product"), QStringLiteral("Products"),
                                          QStringLiteral("channels and derived images"),
                                          QStringLiteral("%1").arg(images_.segments()), QStringLiteral("segments"), Ok);
        nadir::pipe::reportDiagnostics(host_, linkName(),
                                       QStringLiteral("QPSK 72 kBd · r=1/2 K=7 · RS(255,223) · LRPT JPEG"),
                                       {iq, demod, fec, data, product}, streamSeconds);
    }

    nadir::sdk::IHost* host_ = nullptr;
    SessionConfig config_;
    nadirstation::meteor::LrptReceiver receiver_;
    nadirstation::meteor::LrptImages images_;
    double sampleRate_ = 2000000.0;
    quint64 samples_ = 0;
    qsizetype previewAt_ = 0;
    double moment2_ = 0.0, moment4_ = 0.0;
    float peakSnr_ = 0.0f;
    bool lowRateReported_ = false;
    nadir::pipe::Pacer statsPacer_;
};

class MeteorLrptPlugin final : public QObject, public nadir::sdk::IPipelinePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.pipeline/1.0")
    Q_INTERFACES(nadir::sdk::IPipelinePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }
    QList<nadir::sdk::PipelineInfo> pipelines() const override {
        return {{QStringLiteral("meteor-lrpt"), QStringLiteral("METEOR-M LRPT"),
                 QStringLiteral("QPSK 72 kBd at 137.9 MHz, six channels")}};
    }
    nadir::sdk::IPipeline* createPipeline(const QString& id) override {
        if (id != QStringLiteral("meteor-lrpt")) return nullptr;
        return new MeteorLrptPipeline;
    }
    void destroyPipeline(nadir::sdk::IPipeline* pipeline) override { delete pipeline; }
};

}  // namespace

#include "pipe_meteor_lrpt.moc"
