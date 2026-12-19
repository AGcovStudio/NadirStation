#include "nadirstationdecoder.h"
#include "runtime_logger.h"

#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <limits>

namespace {
int displayCount(std::uint64_t count) {
    return static_cast<int>(std::min<std::uint64_t>(count, std::numeric_limits<int>::max()));
}
}

void NadirStationDecoder::beginAws() {
    awsPackets_ = {};
    awsDirectory_.clear();
    awsScience_ = awsNav_ = 0;
    awsOutputError_ = false;
    awsMoment2_ = awsMoment4_ = 0.0;
    for (auto* file : {&awsCadu_, &awsDirect_, &awsDump_}) file->close();
}

void NadirStationDecoder::takeAwsFrame(std::span<const std::uint8_t> frame) {
    if (awsOutputError_) return;
    if (awsDirectory_.isEmpty()) {
        awsDirectory_ = QDir(outputRoot_).filePath(QStringLiteral("AWS PFM/") +
            QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz")));
        if (!QDir().mkpath(awsDirectory_)) {
            awsOutputError_ = true;
            emit statusMessage(QStringLiteral("AWS: cannot create %1").arg(awsDirectory_));
            return;
        }
    }
    const auto write = [this](QFile& file, const QString& name, std::span<const std::uint8_t> bytes) {
        if (!file.isOpen()) {
            file.setFileName(QDir(awsDirectory_).filePath(name));
            if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
                awsOutputError_ = true;
                emit statusMessage(QStringLiteral("AWS: cannot open %1 (%2)").arg(file.fileName(), file.errorString()));
                return false;
            }
        }
        if (file.write(reinterpret_cast<const char*>(bytes.data()), qsizetype(bytes.size())) != qsizetype(bytes.size())) {
            awsOutputError_ = true;
            emit statusMessage(QStringLiteral("AWS: write failed for %1 (%2)").arg(file.fileName(), file.errorString()));
            return false;
        }
        return true;
    };
    if (!write(awsCadu_, QStringLiteral("AWS_PFM.cadu"), frame)) return;
    awsPackets_.feed(frame, [&](unsigned vc, unsigned apid, auto packet) {
        if (awsOutputError_) return;
        if (vc == 3 && write(awsDirect_, QStringLiteral("AWS_DDB_VC3.pkt"), packet)) {
            awsScience_ += apid == 100;
            awsNav_ += apid == 51;
        }
        if (vc == 2) write(awsDump_, QStringLiteral("AWS_DUMP_VC2.pkt"), packet);
    });
}

void NadirStationDecoder::processAwsSamples(const std::vector<std::complex<float>>& iq) {
    if (!awsDecoder_.configured()) {
        if (!lowRateReported_) {
            lowRateReported_ = true;
            emit statusMessage(QStringLiteral("AWS PFM: use I/Q sampled at 3.125 MS/s or higher; 6 MS/s recommended."));
        }
        return;
    }
    const auto block = awsDecoder_.process(iq, [this](auto frame) { takeAwsFrame(frame); });
    carrierOffsetHz_ = block.carrierOffsetHz;
    if (!block.symbols.empty()) {
        publishConstellation(block.symbols);
        for (std::size_t i = 0; i < block.symbols.size(); i += 8) {
            const auto p = double(std::norm(block.symbols[i]));
            if (!std::isfinite(p)) continue;
            awsMoment2_ += 0.003 * (p - awsMoment2_);
            awsMoment4_ += 0.003 * (p * p - awsMoment4_);
        }
    }
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (lastStatsEmitMs_ && now - lastStatsEmitMs_ < 200) return;
    lastStatsEmitMs_ = now;
    const auto stats = awsDecoder_.stats();
    const bool locked = awsDecoder_.locked();
    lock_ = locked ? 100 : 0;
    emit decodeStats(lock_, displayCount(stats.good), displayCount(stats.failed), locked ? 1.f : 0.f, carrierOffsetHz_);
    const double signal = std::sqrt(std::max(0.0, 2.0 * awsMoment2_ * awsMoment2_ - awsMoment4_));
    const double noise = awsMoment2_ - signal;
    if (signal > 0.0 && noise > 1e-9) {
        const auto snr = float(10.0 * std::log10(signal / noise));
        peakDemodSnr_ = std::max(peakDemodSnr_, snr);
        emit demodSnrMetricsReady(snr, peakDemodSnr_, snr);
    }
    if (!awsOutputError_ && (!lastHritProgressStatusMs_ || now - lastHritProgressStatusMs_ >= 3000)) {
        lastHritProgressStatusMs_ = now;
        emit statusMessage(QStringLiteral("AWS PFM: %1 CADUs, %2 failed, %3 rescued, %4 science packets")
            .arg(stats.good).arg(stats.failed).arg(stats.rescued).arg(awsScience_));
    }
}

void NadirStationDecoder::finishAws() {
    awsDecoder_.finish([this](auto frame) { takeAwsFrame(frame); });
    for (auto* file : {&awsCadu_, &awsDirect_, &awsDump_}) {
        if (file->isOpen() && !file->flush()) awsOutputError_ = true;
        file->close();
    }
    const auto stats = awsDecoder_.stats();
    if (!awsDirectory_.isEmpty()) {
        const QJsonObject report{
            {QStringLiteral("service"), QStringLiteral("AWS PFM L-band")},
            {QStringLiteral("sample_rate"), sampleRate_},
            {QStringLiteral("symbol_rate"), double(nadirstation::aws::kSymbolRate)},
            {QStringLiteral("cadus_valid"), qint64(stats.good)},
            {QStringLiteral("cadus_failed"), qint64(stats.failed)},
            {QStringLiteral("cadus_corrected"), qint64(stats.corrected)},
            {QStringLiteral("cadus_rescued"), qint64(stats.rescued)},
            {QStringLiteral("relocks"), qint64(stats.relocks)},
            {QStringLiteral("vc3_science_packets"), qint64(awsScience_)},
            {QStringLiteral("vc3_navatt_packets"), qint64(awsNav_)},
            {QStringLiteral("packet_crc_failures"), qint64(awsPackets_.badCrc())},
            {QStringLiteral("output_error"), awsOutputError_},
        };
        QSaveFile json(QDir(awsDirectory_).filePath(QStringLiteral("AWS_PFM_Session.json")));
        if (json.open(QIODevice::WriteOnly)) {
            const auto bytes = QJsonDocument(report).toJson();
            if (json.write(bytes) != bytes.size() || !json.commit()) awsOutputError_ = true;
        } else awsOutputError_ = true;
    }
    const auto message = awsOutputError_
        ? QStringLiteral("AWS PFM: output incomplete (%1)").arg(awsDirectory_)
        : awsDirectory_.isEmpty() ? QStringLiteral("AWS PFM: no valid CADUs.")
        : QStringLiteral("AWS PFM: %1 CADUs, %2 science packets — %3")
            .arg(stats.good).arg(awsScience_).arg(awsDirectory_);
    nadirstation::log::write(message);
    emit statusMessage(message);
}
