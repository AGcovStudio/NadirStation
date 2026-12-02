// Part of NADIR Station, distributed under the GNU AGPL v3.0. See LICENSE.
// Copyright (C) 2026 AGcov (BI2QYN) -- original NADIR Station
// Copyright (C) 2026 6467        -- plugin architecture
//
// GK-2A HRIT (3 Msym/s QPSK, 4.5 MHz) as a pipeline plugin.
//
// Everything below the glue is unchanged: gk2ahrit.cpp holds the demodulator and link decoder,
// gk2ahritimages.cpp the xRIT files, decryption and channel products. What moved here is
// processHritSamples with its counters and throttles, and the key-file search that used to read
// the application's settings.

#include "PipelineSupport.h"

#include "datapaths.h"
#include "gk2adecoder.h"
#include "gk2ahrit.h"
#include "gk2ahritimages.h"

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

constexpr float kHritCarrierLoopBw = 0.0003f;
constexpr float kHritTimingLoopBw = 0.0002f;
constexpr qint64 kStatsMs = 200;
constexpr qint64 kStatusMs = 5000;
constexpr qint64 kNoFrameMs = 5000;

class Gk2aHritPipeline final : public QObject, public nadir::sdk::IPipeline {
    Q_OBJECT
public:
    QString id() const override { return QStringLiteral("gk2a-hrit"); }
    QString linkName() const override { return QStringLiteral("GK-2A HRIT"); }

    bool matches(const SessionConfig& config) const override {
        return config.satelliteName.startsWith(QStringLiteral("GK-2A"), Qt::CaseInsensitive) &&
               std::fabs(config.symbolRate - 3000000.0) < 1.0;
    }

    void configure(nadir::sdk::IHost* host, const SessionConfig& config) override {
        host_ = host;
        config_ = config;
        sampleRate_ = config.sampleRate;
        symbolRate_ = config.symbolRate;
        keyPath_ = config.gk2aKeyPath;
        if (sampleRate_ >= 1.05 * symbolRate_)
            demod_.configure(static_cast<float>(sampleRate_), static_cast<float>(symbolRate_),
                             config.rrcAlpha, kHritCarrierLoopBw, kHritTimingLoopBw);
        decoder_.setAsync(true);
        reset();
    }

    void start() override { reset(); }

    void reset() override {
        decoder_.reset();
        assembler_.reset();
        assembler_.setStrict(true);
        assembler_.setLossTolerant(true);
        if (images_) images_->reset();
        filesCompleted_ = 0;
        samples_ = 0;
        snrY1_ = snrY2_ = 0.0;
        peakSnr_ = 0.0f;
        lastNoFrameMs_ = 0;
        statsPacer_.reset();
        statusPacer_.reset();
        lowRateReported_ = false;
        partialRateReported_ = false;
    }

    void process(const nadir::sdk::SampleBlockPtr& block) override {
        if (!block || block->empty()) return;
        // 4.5 MHz occupied, 6 MS/s is the comfortable rate. Below about 1.05 samples a symbol the
        // demodulator has nothing to interpolate; between that and 4.5 MS/s it still works with
        // the roll-off cut, which the operator is told once.
        if (sampleRate_ < 1.05 * symbolRate_) {
            if (!lowRateReported_) {
                lowRateReported_ = true;
                host_->status(Level::Warn, QStringLiteral("GK-2A HRIT needs IQ at %1 MS/s or more (3 Msym/s); use 3.2 MS/s or more.")
                    .arg(1.05 * symbolRate_ / 1e6, 0, 'f', 2));
            }
            return;
        }
        if (sampleRate_ < 4500000.0 && !partialRateReported_) {
            partialRateReported_ = true;
            host_->status(Level::Warn, QStringLiteral("GK-2A HRIT: %1 MS/s is below 4.5 MS/s, so the roll-off is cut; experimental demodulation, about 2–3 dB less sensitive, needs a strong signal (Es/N0 above about 6 dB).")
                .arg(sampleRate_ / 1e6, 0, 'f', 2));
        }
        samples_ += block->size();
        if (!images_) images_ = std::make_unique<nadirstation::gk2a::HritImages>();
        resolveKeyPath();

        const auto demod = demod_.process(*block);
        if (!demod.symbols.empty()) host_->constellation(std::make_shared<nadir::sdk::SampleBlock>(demod.symbols));
        decoder_.feed(demod.symbols, [this](nadirstation::gk2a::Cadu&& frame) { handleFrame(std::move(frame)); });

        // M2M4 over every demodulated symbol, exponential average alpha = 0.001 (~1000 symbols),
        // kept across blocks: the figure SatDump reports.
        {
            constexpr double alpha = 0.001, beta = 1.0 - alpha;
            double y1 = snrY1_, y2 = snrY2_;
            for (const auto& z : demod.symbols) {
                const double m = double(z.real()) * z.real() + double(z.imag()) * z.imag();
                y1 = alpha * m + beta * y1;
                y2 = alpha * m * m + beta * y2;
            }
            snrY1_ = std::isfinite(y1) ? y1 : 0.0;
            snrY2_ = std::isfinite(y2) ? y2 : 0.0;
        }
        publishLive();

        const qint64 now = nadir::pipe::nowMs();
        if (statsPacer_.due(kStatsMs, now)) publishStatistics(now, demod);
    }

    void flush() override { finalize(); }
    void stop() override { finalize(); }

    QJsonObject describe() const override {
        QJsonObject o;
        o.insert(QStringLiteral("link"), QStringLiteral("GK-2A HRIT"));
        o.insert(QStringLiteral("modulation"), QStringLiteral("QPSK"));
        o.insert(QStringLiteral("symbolRate"), symbolRate_);
        o.insert(QStringLiteral("fec"), QStringLiteral("r=1/2 K=7 + RS(255,223)"));
        return o;
    }

private:
    void resolveKeyPath() {
        if (QFileInfo::exists(keyPath_)) return;
        const QStringList candidates{
            QDir(nadirstation::defaultDataRoot()).filePath(QStringLiteral("resources/gk2a/EncryptionKeyMessage.bin")),
            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("resources/gk2a/EncryptionKeyMessage.bin")),
            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("EncryptionKeyMessage.bin")),
            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("../resources/gk2a/EncryptionKeyMessage.bin"))};
        for (const auto& path : candidates) {
            if (QFileInfo::exists(path)) { keyPath_ = path; return; }
        }
    }

    void handleFrame(nadirstation::gk2a::Cadu&& frame) {
        if (!frame.rsOk) return;
        if (host_->exportFrames() && frame.bytes.size() == nadirstation::gk2a::kCaduBytes)
            host_->archiveFrame(QStringLiteral("frames.cadu"),
                                QByteArray(reinterpret_cast<const char*>(frame.bytes.data()), int(frame.bytes.size())));
        if (!images_) images_ = std::make_unique<nadirstation::gk2a::HritImages>();
        for (auto& file : assembler_.feed(frame.bytes)) {
            ++filesCompleted_;
            images_->submit(std::move(file), config_.outputRoot, keyPath_);
        }
    }

    void publishLive() {
        if (!images_) return;
        auto update = images_->takeUpdate();
        if (!update.message.isEmpty()) {
            host_->status(Level::Info, update.message);
            host_->log(update.message);
        }
        if (!update.live.isNull()) host_->liveImage(update.stamp, update.live, update.message);
        if (!update.path.isEmpty())
            host_->imagePreview(update.stamp, update.paths.isEmpty() ? QStringList{update.path} : update.paths);
        for (auto& done : images_->takeCompleted()) {
            if (!done.message.isEmpty()) {
                host_->status(Level::Info, done.message);
                host_->log(done.message);
            }
            if (!done.paths.isEmpty()) host_->images(done.stamp, done.paths);
        }
    }

    void finalize() {
        if (!images_) return;
        // A file still open at the end (the closing packet was lost) is closed with its tail
        // zero-filled and decoded as far as it goes, instead of being dropped.
        for (auto& file : assembler_.flush()) {
            ++filesCompleted_;
            images_->submit(std::move(file), config_.outputRoot, keyPath_);
        }
        images_->drain();
        images_->requestFinalize();
        images_->drain();
        publishLive();
    }

    void publishStatistics(qint64 now, const nadir::dsp::DPSKResult& demod) {
        const auto& stats = decoder_.stats();
        if (stats.cadusWithGoodRs == 0 && stats.bitsIn > 6000000 &&
            (lastNoFrameMs_ == 0 || now - lastNoFrameMs_ > kNoFrameMs)) {
            const QString message = QStringLiteral("GK-2A HRIT: no CADU has passed RS yet; carrier quality %1%, offset %2 Hz; images need valid segments.")
                .arg(demod_.lockMeasure() * 100.f, 0, 'f', 1).arg(demod.carrierOffsetHz, 0, 'f', 0);
            host_->status(Level::Warn, message);
            host_->log(message);
            lastNoFrameMs_ = now;
        }
        if (stats.cadusWithGoodRs > 0 && statusPacer_.due(kStatusMs, now)) {
            const QString message = QStringLiteral("GK-2A HRIT: RS ok %1 / sync %2; packets %3; raw segments %4; assembly buffer %5 MiB")
                .arg(stats.cadusWithGoodRs).arg(stats.cadusWithSync)
                .arg(assembler_.packetsSeen).arg(filesCompleted_)
                .arg(assembler_.bufferedBytes() / 1048576.0, 0, 'f', 1);
            host_->status(Level::Info, message);
            host_->log(message + QStringLiteral("; carrier quality %1% · offset %2 Hz · QPSK mapping %3 · IQ total %4 · symbols %5 · fill frames %6 · VC gaps %7 · CRC fail %8")
                .arg(demod_.lockMeasure() * 100.f, 0, 'f', 1).arg(demod.carrierOffsetHz, 0, 'f', 0)
                .arg(decoder_.mapping()).arg(samples_).arg(stats.bitsIn).arg(assembler_.fillerCadus)
                .arg(assembler_.frameDiscontinuities).arg(assembler_.crcFailures));
        }
        const auto count = [](std::size_t n) { return int(std::min<std::size_t>(n, 2147483647u)); };
        host_->statistics(decoder_.locked() ? 100 : 0, count(stats.cadusWithGoodRs),
                          count(stats.cadusWithSync - stats.cadusWithGoodRs),
                          float(std::clamp(demod_.lockMeasure(), 0.0f, 1.0f)), demod.carrierOffsetHz);

        // M2M4: signal = sqrt(2*M2^2 - M4), noise = M2 - signal.
        const double signal = std::sqrt(std::max(0.0, 2.0 * snrY1_ * snrY1_ - snrY2_));
        const double noise = snrY1_ - signal;
        const float snr = (signal > 0.0 && noise > 1e-12) ? float(std::max(0.0, 10.0 * std::log10(signal / noise))) : 0.0f;
        nadir::pipe::reportSnr(host_, snr, peakSnr_);
        publishDiagnostics(stats);
    }

    void publishDiagnostics(const nadirstation::gk2a::DecodeStats& stats) {
        using namespace nadir::sdk::diag;
        const double streamSeconds = sampleRate_ > 0.0 ? double(samples_) / sampleRate_ : 0.0;
        auto iq = nadir::pipe::stage(QStringLiteral("iq"), QStringLiteral("Input"),
                                     QStringLiteral("baseband, %1 MS/s").arg(sampleRate_ / 1e6, 0, 'f', 2),
                                     QStringLiteral("%1").arg(sampleRate_ / 1e6, 0, 'f', 2),
                                     QStringLiteral("MS/s"), Ok);
        iq.passed = double(samples_);
        iq.unit = QStringLiteral("samples");
        auto demod = nadir::pipe::stage(QStringLiteral("demod"), QStringLiteral("QPSK demod"),
                                        QStringLiteral("3 Msym/s, roll-off 0.5"),
                                        QStringLiteral("%1%").arg(demod_.lockMeasure() * 100.0f, 0, 'f', 0),
                                        QStringLiteral("carrier quality"), nadir::pipe::lockHealth(demod_.lockMeasure()));
        demod.metrics.append({QStringLiteral("CFO"), QStringLiteral("%1 Hz").arg(demod_.carrierOffsetHz(), 0, 'f', 0), Idle, {}});
        demod.metrics.append({QStringLiteral("Mapping"), QStringLiteral("%1").arg(decoder_.mapping()), Idle, {}});
        auto sync = nadir::pipe::stage(QStringLiteral("sync"), QStringLiteral("CADU sync"),
                                       QStringLiteral("CCSDS ASM 1ACFFC1D"),
                                       QStringLiteral("%1").arg(stats.cadusWithSync), QStringLiteral("CADUs"),
                                       stats.cadusWithSync ? Ok : Warn);
        sync.passed = double(stats.cadusWithSync);
        sync.rejected = double(stats.bitsIn / 8 / std::max<std::size_t>(1, stats.cadusWithSync));
        sync.unit = QStringLiteral("CADUs");
        auto fec = nadir::pipe::stage(QStringLiteral("fec"), QStringLiteral("Viterbi + RS"),
                                      QStringLiteral("r=1/2 K=7, RS(255,223)"),
                                      QStringLiteral("%1").arg(stats.cadusWithGoodRs), QStringLiteral("RS ok"),
                                      stats.cadusWithGoodRs ? Ok : Warn);
        fec.passed = double(stats.cadusWithGoodRs);
        fec.rejected = double(stats.cadusWithSync - stats.cadusWithGoodRs);
        fec.unit = QStringLiteral("CADUs");
        auto data = nadir::pipe::stage(QStringLiteral("data"), QStringLiteral("xRIT files"),
                                       QStringLiteral("segment assembly"), QStringLiteral("%1").arg(filesCompleted_),
                                       QStringLiteral("files"), Ok);
        data.metrics.append({QStringLiteral("Packets"), QStringLiteral("%1").arg(assembler_.packetsSeen), Idle, {}});
        data.metrics.append({QStringLiteral("Buffer"), QStringLiteral("%1 MiB").arg(assembler_.bufferedBytes() / 1048576.0, 0, 'f', 1), Idle, {}});
        auto product = nadir::pipe::stage(QStringLiteral("product"), QStringLiteral("Channels"),
                                          QStringLiteral("five channels, L2"), QStringLiteral("%1").arg(filesCompleted_),
                                          QStringLiteral("files"), Ok);
        nadir::pipe::reportDiagnostics(host_, linkName(),
                                       QStringLiteral("QPSK 3 Msym/s · r=1/2 K=7 · RS(255,223) · xRIT"),
                                       {iq, demod, sync, fec, data, product}, streamSeconds);
    }

    nadir::sdk::IHost* host_ = nullptr;
    SessionConfig config_;
    nadir::dsp::QpskDemod demod_;
    nadirstation::gk2a::HritDecoder decoder_;
    nadirstation::gk2a::LritFileAssembler assembler_;
    std::unique_ptr<nadirstation::gk2a::HritImages> images_;
    QString keyPath_;
    double sampleRate_ = 6000000.0;
    double symbolRate_ = 3000000.0;
    std::uint64_t samples_ = 0;
    std::size_t filesCompleted_ = 0;
    double snrY1_ = 0.0, snrY2_ = 0.0;
    float peakSnr_ = 0.0f;
    qint64 lastNoFrameMs_ = 0;
    bool lowRateReported_ = false;
    bool partialRateReported_ = false;
    nadir::pipe::Pacer statsPacer_;
    nadir::pipe::Pacer statusPacer_;
};

class Gk2aHritPlugin final : public QObject, public nadir::sdk::IPipelinePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.pipeline/1.0")
    Q_INTERFACES(nadir::sdk::IPipelinePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }
    QList<nadir::sdk::PipelineInfo> pipelines() const override {
        return {{QStringLiteral("gk2a-hrit"), QStringLiteral("GK-2A HRIT"),
                 QStringLiteral("QPSK 3 Msym/s, r=1/2 K=7, RS(255,223), xRIT with AES key")}};
    }
    nadir::sdk::IPipeline* createPipeline(const QString& id) override {
        if (id != QStringLiteral("gk2a-hrit")) return nullptr;
        return new Gk2aHritPipeline;
    }
    void destroyPipeline(nadir::sdk::IPipeline* pipeline) override { delete pipeline; }
};

}  // namespace

#include "pipe_gk2a_hrit.moc"
