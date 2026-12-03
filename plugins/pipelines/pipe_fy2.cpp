// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
//
// FY-2G/H S-VISSR (BPSK 660 kbaud, unfiltered NRZ-M) as a pipeline plugin.
//
// The frame parse, the DOC state, the Calibration-2 tables and the picture cycle are
// app/payload/svissr/SvissrReceiver, the same class the built-in chain drives; what is here is the
// modem, the differential decoder in front of it, and the reporting. That is the whole point of
// the split: a decoder change lands in both routes at once.

#include "PipelineSupport.h"

#include "SvissrReceiver.h"

#include <nadir/dsp/Dsp.h>
#include <nadir/sdk/IPipeline.h>

#include <QObject>

#include <algorithm>
#include <cmath>

namespace {

using nadir::sdk::Level;
using nadir::sdk::SessionConfig;

constexpr double kFy2SymbolRate = 660000.0;
constexpr float kFy2RrcAlpha = 0.5f;
constexpr qint64 kStatsMs = 200;
constexpr qint64 kStatusMs = 5000;

class Fy2Pipeline final : public QObject, public nadir::sdk::IPipeline {
    Q_OBJECT
public:
    QString id() const override { return QStringLiteral("fy2-svissr"); }
    QString linkName() const override { return QStringLiteral("FY-2 S-VISSR"); }

    bool matches(const SessionConfig& config) const override {
        const QString name = config.satelliteName;
        const bool fy2 = name.startsWith(QStringLiteral("FY-2"), Qt::CaseInsensitive) ||
                         name.startsWith(QStringLiteral("FY2"), Qt::CaseInsensitive);
        return fy2 && std::fabs(config.symbolRate - kFy2SymbolRate) < 1.0;
    }

    void configure(nadir::sdk::IHost* host, const SessionConfig& config) override {
        host_ = host;
        config_ = config;
        sampleRate_ = config.sampleRate;
        symbolRate_ = config.symbolRate;

        // S-VISSR is unfiltered rectangular NRZ, so the matched filter is integrate-and-dump; an
        // RRC here costs about 0.4 dB, which is why the built-in chain sets the same flag.
        demod_.setRectangularPulse(true);
        demod_.setQpsk(false);
        if (sampleRate_ >= symbolRate_ * (1.0 + double(kFy2RrcAlpha)))
            demod_.configure(static_cast<float>(sampleRate_), static_cast<float>(symbolRate_),
                             kFy2RrcAlpha, config.pllBandwidth > 0.f ? config.pllBandwidth : 0.02f);

        installSink();
        receiver_.configure(config.outputRoot, spacecraftName(), config.sourceLabel, sampleRate_);
        reset();
    }

    void start() override { reset(); }

    void reset() override {
        receiver_.reset();
        receiver_.configure(config_.outputRoot, spacecraftName(), config_.sourceLabel, sampleRate_);
        demod_.reset();
        nrzmLastBit_ = 0;
        nrzmLastReliability_ = 255;
        samples_ = 0;
        statsPacer_.reset();
        statusPacer_.reset();
    }

    void process(const nadir::sdk::SampleBlockPtr& block) override {
        if (!block || block->empty()) return;
        samples_ += block->size();

        const auto demod = demod_.process(*block);
        if (demod.symbols.empty()) return;
        host_->constellation(std::make_shared<nadir::sdk::SampleBlock>(demod.symbols));

        // Differential (NRZ-M) decoding: the transmitted bit is the change between consecutive
        // symbols, so the hard decision is XORed with the previous one. The reliability of a bit is
        // the weaker of the two symbols it was taken from, which is what the sector CRC correction
        // needs to know before it tries to repair a bit.
        std::vector<std::uint8_t> bits;
        std::vector<std::uint8_t> reliability;
        std::vector<float> soft;
        bits.reserve(demod.symbols.size());
        reliability.reserve(demod.symbols.size());
        soft.reserve(demod.symbols.size());
        for (std::size_t i = 0; i < demod.symbols.size(); ++i) {
            const auto& symbol = demod.symbols[i];
            const std::uint8_t hard = symbol.real() < 0.0f ? 1u : 0u;
            const float value = i < demod.soft.size() ? demod.soft[i] : 1.0f;
            const auto current = static_cast<std::uint8_t>(
                std::clamp(static_cast<int>(std::lround(value * 255.0f)), 0, 255));
            soft.push_back(symbol.real());
            bits.push_back(static_cast<std::uint8_t>(hard ^ nrzmLastBit_));
            reliability.push_back(std::min(current, nrzmLastReliability_));
            nrzmLastBit_ = hard;
            nrzmLastReliability_ = current;
        }

        apply(receiver_.submit(bits, reliability, &soft, nadir::pipe::nowMs()));

        const qint64 now = nadir::pipe::nowMs();
        host_->statistics(lock_, receiver_.goodFrames(), receiver_.badFrames(), demod_.lockMeasure(),
                          demod.carrierOffsetHz);
        if (statsPacer_.due(kStatsMs, now)) publishStatus(now, demod);
    }

    void flush() override {
        apply(receiver_.finish(true));
    }

    void stop() override {
        apply(receiver_.finish(true));
    }

    QJsonObject describe() const override {
        QJsonObject o;
        o.insert(QStringLiteral("link"), QStringLiteral("FY-2 S-VISSR"));
        o.insert(QStringLiteral("modulation"), QStringLiteral("BPSK, unfiltered NRZ-M"));
        o.insert(QStringLiteral("symbolRate"), kFy2SymbolRate);
        o.insert(QStringLiteral("fec"), QStringLiteral("sector CRC-16, DOC, Calibration-2"));
        o.insert(QStringLiteral("products"), QStringLiteral("2291-line disk, five channels, ten strips"));
        return o;
    }

private:
    QString spacecraftName() const {
        const QString name = config_.satelliteName.trimmed().toUpper();
        if (name.startsWith(QStringLiteral("FY-2")) || name.startsWith(QStringLiteral("FY2")))
            return name.startsWith(QStringLiteral("FY-2")) ? name : QStringLiteral("FY-") + name.mid(3);
        return QStringLiteral("FY-2");
    }

    void installSink() {
        auto& sink = receiver_.sink;
        sink.log = [this](const QString& line) { host_->log(line); };
        sink.status = [this](const QString& line) { host_->status(Level::Info, line); };
        sink.archiveFrame = [this](const QString& name, const std::uint8_t* data, qsizetype size) {
            host_->archiveFrame(name, QByteArray(reinterpret_cast<const char*>(data), int(size)));
        };
        sink.telemetry = [this](const QByteArray& block) {
            host_->event(QStringLiteral("telemetry.block"), block);
        };
        sink.docPayload = [this](const QByteArray& payload, bool crcPassed) {
            nadir::sdk::DocPayload doc;
            doc.payload = payload;
            doc.crcPassed = crcPassed;
            host_->event(QStringLiteral("doc.payload"), QVariant::fromValue(doc));
        };
        sink.identity = [this](int id, double longitude, int confirmations, bool confirmed) {
            nadir::sdk::SatelliteIdentity identity;
            identity.satelliteId = id;
            identity.longitudeDeg = longitude;
            identity.confirmations = confirmations;
            identity.confirmed = confirmed;
            host_->event(QStringLiteral("doc.identity"), QVariant::fromValue(identity));
        };
        sink.orbitAttitude = [this](const QByteArray& block) {
            host_->event(QStringLiteral("doc.orbit"), block);
        };
        sink.manamProgress = [this](int revision, int groups) {
            nadir::sdk::ManamUpdate update;
            update.revision = revision;
            update.receivedGroups = groups;
            host_->event(QStringLiteral("manam.update"), QVariant::fromValue(update));
        };
        sink.manamComplete = [this](int revision, const QByteArray& schedule) {
            nadir::sdk::ManamUpdate update;
            update.revision = revision;
            update.complete = true;
            update.scheduleText = schedule;
            host_->event(QStringLiteral("manam.update"), QVariant::fromValue(update));
        };
        sink.manamReset = [this] {
            nadir::sdk::ManamUpdate update;
            update.reset = true;
            host_->event(QStringLiteral("manam.update"), QVariant::fromValue(update));
        };
        sink.calibration = [this](const QByteArray& block) {
            nadir::sdk::CalibrationUpdate update;
            update.block = block;
            host_->event(QStringLiteral("calibration.block"), QVariant::fromValue(update));
        };
        sink.calibrationReset = [this] {
            nadir::sdk::CalibrationUpdate update;
            update.reset = true;
            host_->event(QStringLiteral("calibration.block"), QVariant::fromValue(update));
        };
        sink.beginSession = [this] { return host_->sessionDirectory(); };
    }

    void apply(const nadirstation::svissr::Receiver::Update& update) {
        lock_ = update.lock;
        if (!update.previewPaths.isEmpty()) host_->imagePreview(update.previewStamp, update.previewPaths);
        if (!update.productsPaths.isEmpty()) host_->images(update.productsStamp, update.productsPaths);
    }

    void publishStatus(qint64 now, const nadir::dsp::DPSKResult& demod) {
        if (!statusPacer_.due(kStatusMs, now)) return;
        const QString message =
            QStringLiteral("FY-2 S-VISSR: lines %1 (%2 rejected); calibration %3 / 25; carrier %4% · offset %5 Hz")
                .arg(receiver_.lastLineNumber())
                .arg(receiver_.badFrames())
                .arg(receiver_.calibrationGroups())
                .arg(demod_.lockMeasure() * 100.f, 0, 'f', 1)
                .arg(demod.carrierOffsetHz, 0, 'f', 0);
        host_->status(Level::Info, message);
        host_->log(message);
        publishDiagnostics(demod);
    }

    void publishDiagnostics(const nadir::dsp::DPSKResult& demod) {
        using namespace nadir::sdk::diag;
        const double streamSeconds = sampleRate_ > 0.0 ? double(samples_) / sampleRate_ : 0.0;
        auto iq = nadir::pipe::stage(QStringLiteral("iq"), QStringLiteral("Input"),
                                     QStringLiteral("baseband, %1 MS/s").arg(sampleRate_ / 1e6, 0, 'f', 2),
                                     QStringLiteral("%1").arg(sampleRate_ / 1e6, 0, 'f', 2),
                                     QStringLiteral("MS/s"), Ok);
        iq.passed = double(samples_);
        iq.unit = QStringLiteral("samples");
        auto modem = nadir::pipe::stage(QStringLiteral("demod"), QStringLiteral("BPSK demod"),
                                        QStringLiteral("660 kbaud, integrate-and-dump"),
                                        QStringLiteral("%1%").arg(demod_.lockMeasure() * 100.0f, 0, 'f', 0),
                                        QStringLiteral("carrier quality"),
                                        nadir::pipe::lockHealth(demod_.lockMeasure()));
        modem.metrics.append({QStringLiteral("CFO"), QStringLiteral("%1 Hz").arg(demod.carrierOffsetHz, 0, 'f', 0), Idle, {}});
        auto sync = nadir::pipe::stage(QStringLiteral("sync"), QStringLiteral("PN frame sync"),
                                       QStringLiteral("10 000-bit marker"),
                                       QStringLiteral("%1").arg(receiver_.frameLocked() ? QStringLiteral("locked")
                                                                                       : QStringLiteral("searching")),
                                       QString(), receiver_.frameLocked() ? Ok : Warn);
        auto sectors = nadir::pipe::stage(QStringLiteral("sectors"), QStringLiteral("Sector checks"),
                                          QStringLiteral("twelve sectors, CRC-16, zero filler"),
                                          QStringLiteral("%1").arg(receiver_.goodFrames()),
                                          QStringLiteral("lines"),
                                          receiver_.goodFrames() > 0 ? Ok : Warn);
        sectors.passed = double(receiver_.goodFrames());
        sectors.rejected = double(receiver_.badFrames());
        auto doc = nadir::pipe::stage(QStringLiteral("doc"), QStringLiteral("DOC"),
                                      QStringLiteral("line number, picture flag, subcommutation"),
                                      QStringLiteral("%1").arg(receiver_.calibrationGroups()),
                                      QStringLiteral("cal. groups"),
                                      receiver_.calibrationReady() ? Ok : Warn);
        doc.metrics.append({QStringLiteral("MANAM"), QStringLiteral("%1 / 25").arg(receiver_.manamGroups()), Idle, {}});
        doc.metrics.append({QStringLiteral("Orbit"), QStringLiteral("%1 / 25").arg(receiver_.orbitGroups()), Idle, {}});
        auto product = nadir::pipe::stage(QStringLiteral("product"), QStringLiteral("Full disk"),
                                          QStringLiteral("2291 lines, five channels"),
                                          QStringLiteral("%1").arg(receiver_.lastLineNumber()),
                                          QStringLiteral("lines"), Ok);
        nadir::pipe::reportDiagnostics(host_, linkName(),
                                       QStringLiteral("BPSK 660 kbaud · NRZ-M · sector CRC · DOC · Calibration-2"),
                                       {iq, modem, sync, sectors, doc, product}, streamSeconds);
    }

    nadir::sdk::IHost* host_ = nullptr;
    SessionConfig config_;
    nadir::dsp::PskDemod demod_;
    nadirstation::svissr::Receiver receiver_;
    double sampleRate_ = 0.0;
    double symbolRate_ = kFy2SymbolRate;
    std::uint64_t samples_ = 0;
    std::uint8_t nrzmLastBit_ = 0;
    std::uint8_t nrzmLastReliability_ = 255;
    int lock_ = 0;
    nadir::pipe::Pacer statsPacer_;
    nadir::pipe::Pacer statusPacer_;
};

class Fy2Plugin final : public QObject, public nadir::sdk::IPipelinePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.pipeline/1.0")
    Q_INTERFACES(nadir::sdk::IPipelinePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }
    QList<nadir::sdk::PipelineInfo> pipelines() const override {
        return {{QStringLiteral("fy2-svissr"), NADIR_TEXT("FY-2G/H S-VISSR"),
                 NADIR_TEXT("BPSK 660 kbaud, NRZ-M, twelve sectors, 2291-line disk")}};
    }
    nadir::sdk::IPipeline* createPipeline(const QString& id) override {
        if (id != QStringLiteral("fy2-svissr")) return nullptr;
        return new Fy2Pipeline;
    }
    void destroyPipeline(nadir::sdk::IPipeline* pipeline) override { delete pipeline; }
};

}  // namespace

#include "pipe_fy2.moc"
