// Part of NADIR Station, distributed under the GNU AGPL v3.0. See LICENSE.
// Copyright (C) 2026 AGcov (BI2QYN) -- original NADIR Station
// Copyright (C) 2026 6467        -- plugin architecture
//
// ELEKTRO-L LRIT (BPSK 294 ksym/s) and HRIT (OQPSK 1.15 Msym/s) as one pipeline plugin.
//
// Chain unchanged: gk2adecoder.cpp for the Viterbi/RS link, elektroxrit.cpp for the xRIT and image
// layer. Moved here: processElektroSamples, the lock-loss timer that re-measures the carrier on
// stream time, and the statistics/status throttles.

#include "PipelineSupport.h"

#include "elektroxrit.h"
#include "gk2adecoder.h"
#include "gk2ahrit.h"

#include <nadir/dsp/Dsp.h>
#include <nadir/sdk/IPipeline.h>

#include <QDateTime>
#include <QObject>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace {

using nadir::sdk::Level;
using nadir::sdk::SessionConfig;

constexpr float kCarrierLoopBw = 0.0003f;
constexpr float kTimingLoopBw = 0.0003f;
constexpr int kAcqBlocks = 8;
constexpr float kAcqMaxHz = 80000.0f;
constexpr qint64 kStatsMs = 200;
constexpr qint64 kStatusMs = 5000;

class ElektroPipeline final : public QObject, public nadir::sdk::IPipeline {
    Q_OBJECT
public:
    QString id() const override { return QStringLiteral("elektro-xrit"); }
    QString linkName() const override { return QStringLiteral("ELEKTRO-L"); }

    bool matches(const SessionConfig& config) const override {
        if (!config.satelliteName.startsWith(QStringLiteral("ELEKTRO-L"), Qt::CaseInsensitive)) return false;
        if (config.satelliteName.contains(QStringLiteral("GGAK"), Qt::CaseInsensitive)) return false;
        const double rate = config.symbolRate;
        return std::fabs(rate - 294000.0) < 1.0 || std::fabs(rate - 1150000.0) < 1.0;
    }

    void configure(nadir::sdk::IHost* host, const SessionConfig& config) override {
        host_ = host;
        config_ = config;
        sampleRate_ = config.sampleRate;
        symbolRate_ = config.symbolRate;
        hrit_ = std::fabs(symbolRate_ - 1150000.0) < 1.0;
        service_ = hrit_ ? QStringLiteral("HRIT") : QStringLiteral("LRIT");

        if (!hrit_) {
            demod_.setQpsk(false);
            demod_.setRectangularPulse(false);
            if (sampleRate_ >= 1.5 * symbolRate_)
                demod_.configure(static_cast<float>(sampleRate_), static_cast<float>(symbolRate_),
                                 config.rrcAlpha, config.pllBandwidth);
        } else {
            hritDecoder_.setAsync(true);
            hritDecoder_.setOffsetPairing(true);
            oqpsk_.setOffsetQ(true);
            oqpsk_.setAcquisition(kAcqBlocks, kAcqMaxHz);
            if (sampleRate_ >= 1.6 * symbolRate_)
                oqpsk_.configure(static_cast<float>(sampleRate_), static_cast<float>(symbolRate_),
                                 config.rrcAlpha, kCarrierLoopBw, kTimingLoopBw);
        }
        reset();
    }

    void start() override { reset(); }

    void reset() override {
        demod_.reset();
        oqpsk_.reset();
        hritDecoder_.reset();
        lritDecoder_.restartStream();
        assembler_.reset();
        assembler_.setStrict(true);
        assembler_.setLossTolerant(true);
        products_.reset();
        files_ = 0;
        samples_ = 0;
        streamMs_ = 0.0;
        snrY1_ = snrY2_ = 0.0;
        peakSnr_ = 0.0f;
        goodSeen_ = 0;
        lastGoodMs_ = 0.0;
        lastReacqMs_ = 0.0;
        reacq_ = 0;
        everLocked_ = false;
        statsPacer_.reset();
        statusPacer_.reset();
        lowRateReported_ = false;
    }

    void process(const nadir::sdk::SampleBlockPtr& block) override {
        if (!block || block->empty()) return;
        const double minRate = symbolRate_ * (hrit_ ? 1.6 : 1.5);
        if (sampleRate_ < minRate) {
            if (!lowRateReported_) {
                lowRateReported_ = true;
                host_->status(Level::Warn, QStringLiteral("ELEKTRO-L %1 needs IQ at %2 MS/s or more.")
                    .arg(service_).arg(minRate / 1e6, 0, 'f', 2));
            }
            return;
        }
        if (!products_) products_ = std::make_unique<nadirstation::elektro::XritProducts>(service_);

        samples_ += block->size();
        streamMs_ += 1000.0 * double(block->size()) / sampleRate_;

        std::vector<std::complex<float>> symbols;
        float lockMeasure = 0.0f;
        if (hrit_) {
            auto d = oqpsk_.process(*block);
            carrierOffsetHz_ = d.carrierOffsetHz;
            lockMeasure = oqpsk_.lockMeasure();
            symbols = std::move(d.symbols);
            if (!symbols.empty()) host_->constellation(std::make_shared<nadir::sdk::SampleBlock>(symbols));
            hritDecoder_.feed(symbols, [this](nadirstation::gk2a::Cadu&& c) { handleFrame(std::move(c)); });
        } else {
            auto d = demod_.process(*block);
            carrierOffsetHz_ = d.carrierOffsetHz;
            lockMeasure = demod_.lockMeasure();
            symbols = std::move(d.symbols);
            if (!symbols.empty()) host_->constellation(std::make_shared<nadir::sdk::SampleBlock>(symbols));
            // Same soft scale as GK-2A LRIT: half the normalised amplitude keeps noisy symbols
            // inside the Viterbi decoder's range instead of clipping them.
            std::vector<float> soft;
            soft.reserve(symbols.size());
            for (const auto& z : symbols) soft.push_back(-0.5f * z.real());
            lritDecoder_.feedSoftBits(soft, false);
            for (auto& c : lritDecoder_.takeCadus())
                if (c.syncFound) handleFrame(std::move(c));
        }

        {
            constexpr double alpha = 0.001, beta = 1.0 - alpha;
            double y1 = snrY1_, y2 = snrY2_;
            for (const auto& z : symbols) {
                const double m = double(z.real()) * z.real() + double(z.imag()) * z.imag();
                y1 = alpha * m + beta * y1;
                y2 = alpha * m * m + beta * y2;
            }
            snrY1_ = std::isfinite(y1) ? y1 : 0.0;
            snrY2_ = std::isfinite(y2) ? y2 : 0.0;
        }
        publishProducts();
        checkLock((hrit_ ? hritDecoder_.stats() : lritDecoder_.stats()).cadusWithGoodRs);

        const qint64 now = nadir::pipe::nowMs();
        if (!statsPacer_.due(kStatsMs, now)) return;
        publishStatistics(now, lockMeasure);
    }

    void flush() override { finalize(); }
    void stop() override { finalize(); }

    QJsonObject describe() const override {
        QJsonObject o;
        o.insert(QStringLiteral("link"), QStringLiteral("ELEKTRO-L ") + service_);
        o.insert(QStringLiteral("modulation"), hrit_ ? QStringLiteral("OQPSK") : QStringLiteral("BPSK"));
        o.insert(QStringLiteral("symbolRate"), symbolRate_);
        o.insert(QStringLiteral("fec"), QStringLiteral("r=1/2 K=7 + RS(255,223) depth 4"));
        return o;
    }

private:
    void handleFrame(nadirstation::gk2a::Cadu&& frame) {
        if (!frame.rsOk) return;
        if (host_->exportFrames() && frame.bytes.size() == nadirstation::gk2a::kCaduBytes)
            host_->archiveFrame(QStringLiteral("frames.cadu"),
                                QByteArray(reinterpret_cast<const char*>(frame.bytes.data()), int(frame.bytes.size())));
        for (auto& file : assembler_.feed(frame.bytes)) {
            ++files_;
            if (products_) products_->submit(std::move(file), config_.outputRoot);
        }
    }

    void publishProducts() {
        if (!products_) return;
        auto u = products_->take();
        if (!u.message.isEmpty()) host_->status(Level::Info, u.message);
        if (!u.preview.isNull()) host_->liveImage(u.stamp, u.preview, u.previewInfo);
        for (const auto& pair : u.completed) host_->images(pair.first, pair.second);
    }

    void finalize() {
        if (hrit_) hritDecoder_.drain([this](nadirstation::gk2a::Cadu&& c) { handleFrame(std::move(c)); });
        for (auto& file : assembler_.flush()) {
            ++files_;
            if (products_) products_->submit(std::move(file), config_.outputRoot);
        }
        if (products_) products_->finalize();
        publishProducts();
        const auto& stats = hrit_ ? hritDecoder_.stats() : lritDecoder_.stats();
        host_->log(QStringLiteral("ELEKTRO-L %1 finished: RS ok %2 / sync %3, corrected %4, packets %5, files %6, image segments %7, fill %8, CRC fail %9")
            .arg(service_).arg(stats.cadusWithGoodRs).arg(stats.cadusWithSync).arg(stats.cadusCorrected)
            .arg(assembler_.packetsSeen).arg(files_)
            .arg(products_ ? products_->segmentsDecoded() : 0)
            .arg(assembler_.fillerCadus).arg(assembler_.crcFailures));
    }

    // Loss of lock and re-acquisition, on stream time. No CADU through Reed-Solomon for 2.5 s after
    // frames were arriving (or 6 s from the start) means the carrier is measured again, then every
    // 1.5 s (six times) and every 10 s after that; successive attempts alternate the search span so
    // a spur that won once does not win every time.
    void checkLock(std::size_t goodNow) {
        if (goodNow != goodSeen_) {
            if (!everLocked_ || reacq_ > 0) {
                const QString msg = QStringLiteral("ELEKTRO-L %1: frames %2 (carrier %3 Hz)")
                    .arg(service_)
                    .arg(reacq_ > 0 ? QStringLiteral("back after re-acquisition %1").arg(reacq_) : QStringLiteral("locked"))
                    .arg(carrierOffsetHz_, 0, 'f', 0);
                host_->status(Level::Info, msg);
                host_->log(msg);
            }
            goodSeen_ = goodNow;
            lastGoodMs_ = streamMs_;
            everLocked_ = true;
            reacq_ = 0;
            return;
        }
        const double silent = streamMs_ - lastGoodMs_;
        const double sinceAttempt = streamMs_ - lastReacqMs_;
        const double first = everLocked_ ? 2500.0 : 6000.0;
        const double every = reacq_ < 6 ? 1500.0 : 10000.0;
        if (silent < first || sinceAttempt < every) return;
        ++reacq_;
        lastReacqMs_ = streamMs_;
        static constexpr float kSpans[] = {kAcqMaxHz, 25000.0f, 150000.0f};
        const float span = kSpans[reacq_ % 3];
        if (hrit_) {
            oqpsk_.setAcquisition(kAcqBlocks, span);
            oqpsk_.reset();
        } else {
            demod_.setInitialCarrierOffset(0.0f);
            demod_.reset();
            lritDecoder_.restartStream();
        }
        const QString msg = QStringLiteral("ELEKTRO-L %1: no frames for %2 s; carrier re-acquisition %3 (search ±%4 kHz)")
            .arg(service_).arg(silent / 1000.0, 0, 'f', 1).arg(reacq_).arg(span / 1000.0, 0, 'f', 0);
        host_->status(Level::Warn, msg);
        host_->log(msg);
    }

    void publishStatistics(qint64 now, float lockMeasure) {
        const auto& stats = hrit_ ? hritDecoder_.stats() : lritDecoder_.stats();
        const bool locked = hrit_ ? hritDecoder_.locked() : lritDecoder_.frameLocked();
        const int lock = locked ? 100 : (stats.cadusWithSync > 0 ? 50 : 0);
        const auto count = [](std::size_t n) { return int(std::min<std::size_t>(n, 2147483647u)); };
        host_->statistics(lock, count(stats.cadusWithGoodRs),
                          count(stats.cadusWithSync - std::min(stats.cadusWithSync, stats.cadusWithGoodRs)),
                          float(std::clamp(lockMeasure, 0.0f, 1.0f)), carrierOffsetHz_);

        const double signal = std::sqrt(std::max(0.0, 2.0 * snrY1_ * snrY1_ - snrY2_));
        const double noise = snrY1_ - signal;
        const float snr = (signal > 0.0 && noise > 1e-12) ? float(std::max(0.0, 10.0 * std::log10(signal / noise))) : 0.0f;
        nadir::pipe::reportSnr(host_, snr, peakSnr_);

        if (statusPacer_.due(kStatusMs, now)) {
            const QString msg = stats.cadusWithGoodRs == 0
                ? QStringLiteral("ELEKTRO-L %1: searching; carrier quality %2%, offset %3 Hz")
                      .arg(service_).arg(lockMeasure * 100.0f, 0, 'f', 1).arg(carrierOffsetHz_, 0, 'f', 0)
                : QStringLiteral("ELEKTRO-L %1: RS ok %2 / sync %3; packets %4; files %5; segments %6")
                      .arg(service_).arg(stats.cadusWithGoodRs).arg(stats.cadusWithSync)
                      .arg(assembler_.packetsSeen).arg(files_)
                      .arg(products_ ? products_->segmentsDecoded() : 0);
            const QString losses = products_ && (products_->skippedImages() || products_->archiveFailures())
                ? QStringLiteral("; images skipped %1, archive failures %2")
                      .arg(products_->skippedImages()).arg(products_->archiveFailures())
                : QString();
            host_->status(Level::Info, msg + losses);
            host_->log(msg + losses + QStringLiteral("; carrier quality %1% · offset %2 Hz · fill %3 · VC gaps %4 · CRC fail %5")
                .arg(lockMeasure * 100.0f, 0, 'f', 1).arg(carrierOffsetHz_, 0, 'f', 0)
                .arg(assembler_.fillerCadus).arg(assembler_.frameDiscontinuities).arg(assembler_.crcFailures));
        }
        publishDiagnostics(stats, locked);
    }

    void publishDiagnostics(const nadirstation::gk2a::DecodeStats& stats, bool locked) {
        using namespace nadir::sdk::diag;
        const double streamSeconds = sampleRate_ > 0.0 ? double(samples_) / sampleRate_ : 0.0;
        auto iq = nadir::pipe::stage(QStringLiteral("iq"), QStringLiteral("Input"),
                                     QStringLiteral("baseband, %1 MS/s").arg(sampleRate_ / 1e6, 0, 'f', 2),
                                     QStringLiteral("%1").arg(sampleRate_ / 1e6, 0, 'f', 2),
                                     QStringLiteral("MS/s"), Ok);
        iq.passed = double(samples_);
        iq.unit = QStringLiteral("samples");
        auto demod = nadir::pipe::stage(QStringLiteral("demod"), hrit_ ? QStringLiteral("OQPSK demod") : QStringLiteral("BPSK demod"),
                                        hrit_ ? QStringLiteral("1.15 Msym/s, offset Q")
                                              : QStringLiteral("294 ksym/s, RRC 0.5"),
                                        QStringLiteral("%1 Hz").arg(carrierOffsetHz_, 0, 'f', 0),
                                        QStringLiteral("carrier offset"), locked ? Ok : Warn);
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
        fec.rejected = double(stats.cadusWithSync - std::min(stats.cadusWithSync, stats.cadusWithGoodRs));
        fec.unit = QStringLiteral("CADUs");
        auto data = nadir::pipe::stage(QStringLiteral("data"), QStringLiteral("xRIT files"),
                                       QStringLiteral("loss-tolerant assembly"), QStringLiteral("%1").arg(files_),
                                       QStringLiteral("files"), Ok);
        data.metrics.append({QStringLiteral("Packets"), QStringLiteral("%1").arg(assembler_.packetsSeen), Idle, {}});
        data.metrics.append({QStringLiteral("Fill CADUs"), QStringLiteral("%1").arg(assembler_.fillerCadus), Idle, {}});
        auto product = nadir::pipe::stage(QStringLiteral("product"), QStringLiteral("Images"),
                                          QStringLiteral("LRIT/HRIT products"),
                                          QStringLiteral("%1").arg(products_ ? products_->segmentsDecoded() : 0),
                                          QStringLiteral("segments"), Ok);
        nadir::pipe::reportDiagnostics(host_, linkName() + QLatin1Char(' ') + service_,
                                       hrit_ ? QStringLiteral("OQPSK 1.15 Msym/s · r=1/2 K=7 · RS(255,223)")
                                             : QStringLiteral("BPSK 294 ksym/s · r=1/2 K=7 · RS(255,223)"),
                                       {iq, demod, sync, fec, data, product}, streamSeconds);
    }

    nadir::sdk::IHost* host_ = nullptr;
    SessionConfig config_;
    QString service_ = QStringLiteral("LRIT");
    bool hrit_ = false;
    double sampleRate_ = 3000000.0;
    double symbolRate_ = 294000.0;
    float carrierOffsetHz_ = 0.0f;
    nadir::dsp::PskDemod demod_;
    nadir::dsp::QpskDemod oqpsk_;
    nadirstation::gk2a::HritDecoder hritDecoder_;
    nadirstation::gk2a::LritDecoder lritDecoder_;
    nadirstation::gk2a::LritFileAssembler assembler_;
    std::unique_ptr<nadirstation::elektro::XritProducts> products_;
    double streamMs_ = 0.0;
    quint64 samples_ = 0;
    std::size_t files_ = 0;
    double snrY1_ = 0.0, snrY2_ = 0.0;
    float peakSnr_ = 0.0f;
    std::size_t goodSeen_ = 0;
    double lastGoodMs_ = 0.0;
    double lastReacqMs_ = 0.0;
    int reacq_ = 0;
    bool everLocked_ = false;
    bool lowRateReported_ = false;
    nadir::pipe::Pacer statsPacer_;
    nadir::pipe::Pacer statusPacer_;
};

class ElektroPlugin final : public QObject, public nadir::sdk::IPipelinePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.pipeline/1.0")
    Q_INTERFACES(nadir::sdk::IPipelinePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }
    QList<nadir::sdk::PipelineInfo> pipelines() const override {
        return {{QStringLiteral("elektro-xrit"), QStringLiteral("ELEKTRO-L LRIT / HRIT"),
                 QStringLiteral("BPSK 294 ksym/s or OQPSK 1.15 Msym/s, 1691 MHz")}};
    }
    nadir::sdk::IPipeline* createPipeline(const QString& id) override {
        if (id != QStringLiteral("elektro-xrit")) return nullptr;
        return new ElektroPipeline;
    }
    void destroyPipeline(nadir::sdk::IPipeline* pipeline) override { delete pipeline; }
};

}  // namespace

#include "pipe_elektro.moc"
