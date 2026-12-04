#include "nadirstationdecoder.h"
#include "runtime_logger.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <cmath>
#include <limits>

void NadirStationDecoder::writeFrameArchive(const QString& name, const std::uint8_t* data, qsizetype size) {
    if (!frameExport_ || size <= 0 || sessionDir_.isEmpty()) return;
    auto [entry, inserted] = frameFiles_.try_emplace(name);
    auto& file = entry->second;
    if (inserted) {
        QDir().mkpath(sessionDir_);
        file = std::make_unique<QFile>(QDir(sessionDir_).filePath(name));
        if (!file->open(QIODevice::WriteOnly | QIODevice::Append)) {
            emit statusMessage(QStringLiteral("Frame export failed for %1: %2").arg(name, file->errorString()));
            file.reset();
        }
    }
    if (!file) return;
    const qint64 position = file->pos();
    if (file->write(reinterpret_cast<const char*>(data), size) != size) {
        file->resize(position);
        emit statusMessage(QStringLiteral("Frame export stopped for %1: %2").arg(name, file->errorString()));
        file.reset();
    }
}

void NadirStationDecoder::archiveCadu(const nadirstation::gk2a::Cadu& frame) {
    if (frame.rsOk && frame.bytes.size() == nadirstation::gk2a::kCaduBytes)
        writeFrameArchive(QStringLiteral("frames.cadu"), frame.bytes.data(), qsizetype(frame.bytes.size()));
}

void NadirStationDecoder::processMeteorLrpt(const std::vector<std::complex<float>>& iq) {
    if (sampleRate_ < 1.75 * nadirstation::meteor::kSymbolRate) {
        if (!lowRateReported_) {
            lowRateReported_ = true;
            emit statusMessage(QStringLiteral("METEOR LRPT needs at least 126 kS/s. Use 1 MS/s or 2 MS/s for reception."));
        }
        return;
    }
    const auto demod = meteorLrpt_.process(iq, [this](const auto& frame) {
        writeFrameArchive(QStringLiteral("frames.cadu"), frame.data(), qsizetype(frame.size()));
        meteorLrptImages_.feed(frame);
    });
    carrierOffsetHz_ = meteorLrpt_.carrierOffsetHz();
    publishConstellation(demod.symbols);
    for (const auto symbol : demod.symbols) {
        const double power = std::norm(symbol);
        meteorLrptMoment2_ += 0.0005 * (power - meteorLrptMoment2_);
        meteorLrptMoment4_ += 0.0005 * (power * power - meteorLrptMoment4_);
    }
    const auto segments = qsizetype(meteorLrptImages_.segments());
    if (segments >= meteorLrptPreviewAt_ + 42) {
        meteorLrptPreviewAt_ = segments;
        auto preview = meteorLrptImages_.preview();
        if (!preview.isNull())
            emit hritLivePreviewReady(QFileInfo(sessionDir_).fileName(), preview,
                                       QStringLiteral("METEOR LRPT · %1 image segments").arg(segments));
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - lastStatsEmitMs_ >= 200) {
        const auto asInt = [](std::uint64_t count) {
            return static_cast<int>(std::min(count, std::uint64_t(std::numeric_limits<int>::max())));
        };
        lock_ = meteorLrpt_.locked() ? 100 : 0;
        const double signal = std::sqrt(std::max(0.0, 2.0 * meteorLrptMoment2_ * meteorLrptMoment2_ - meteorLrptMoment4_));
        const double noise = meteorLrptMoment2_ - signal;
        if (lock_ && signal > 0.0 && noise > 0.0) {
            const float snr = float(10.0 * std::log10(signal / noise));
            peakDemodSnr_ = std::max(peakDemodSnr_, snr);
            if (std::isfinite(snr)) emit demodSnrMetricsReady(snr, peakDemodSnr_, snr);
        }
        emit decodeStats(lock_, asInt(meteorLrpt_.goodFrames()), asInt(meteorLrpt_.rejectedFrames()),
                         lock_ ? 1.0f : 0.0f, carrierOffsetHz_);
        lastStatsEmitMs_ = now;
    }
}

void NadirStationDecoder::finishMeteorLrpt() {
    meteorLrpt_.finish([this](const auto& frame) {
        writeFrameArchive(QStringLiteral("frames.cadu"), frame.data(), qsizetype(frame.size()));
        meteorLrptImages_.feed(frame);
    });
    const auto frames = meteorLrpt_.goodFrames();
    const auto segments = meteorLrptImages_.segments();
    if (frames == 0) {
        emit statusMessage(QStringLiteral("METEOR LRPT: no Reed–Solomon validated CADUs."));
        return;
    }
    const auto channels = meteorLrptImages_.save(sessionDir_);
    const auto derived = meteorLrptImages_.saveDerived(sessionDir_);
    QSaveFile manifest(QDir(sessionDir_).filePath(QStringLiteral("METEOR_LRPT_Observation.json")));
    if (manifest.open(QIODevice::WriteOnly)) {
        const QJsonObject observation{
            {QStringLiteral("spacecraft"), QStringLiteral("METEOR-M")},
            {QStringLiteral("service"), QStringLiteral("LRPT")},
            {QStringLiteral("symbol_rate"), nadirstation::meteor::kSymbolRate},
            {QStringLiteral("cadus_rs_ok"), qint64(frames)},
            {QStringLiteral("cadus_rejected"), qint64(meteorLrpt_.rejectedFrames())},
            {QStringLiteral("cadus_rescued"), qint64(meteorLrpt_.rescuedFrames())},
            {QStringLiteral("image_segments"), qint64(segments)},
            {QStringLiteral("calibration_packets"), qint64(meteorLrptImages_.calibrationPackets())},
            {QStringLiteral("derived_images"), qint64(derived.size())},
            {QStringLiteral("initial_carrier_offset_hz"), double(carrierOffsetHz_)},
        };
        if (manifest.write(QJsonDocument(observation).toJson()) >= 0) manifest.commit();
    }
    if (!channels.isEmpty()) emit imageReady(QFileInfo(sessionDir_).fileName(), channels + derived);
    const QString summary = QStringLiteral("METEOR LRPT: %1 RS-verified CADUs · %2 image segments · %3 channels · %4 derived images")
        .arg(frames).arg(segments).arg(channels.size()).arg(derived.size());
    nadirstation::log::write(summary);
    emit statusMessage(summary);
}
