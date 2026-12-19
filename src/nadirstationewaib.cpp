#include "nadirstationdecoder.h"
#include "runtime_logger.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QTextStream>
#include <algorithm>
#include <cmath>
#include <limits>

void NadirStationDecoder::resetEwaib() {
    ewaib_.reset(sampleRate_);
    ewaibArchived_.clear();
    ewaibLastUiMs_ = 0;
    ewaibLinkStats_ = {};
    ewaibPeak_ = -std::numeric_limits<float>::infinity();
    ewaibDir_ = QDir(outputRoot_).filePath(QStringLiteral("FY-4A EWAIB/%1")
        .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz"))));
    emit ewaibReset();
}

void NadirStationDecoder::publishEwaib(nadirstation::ewaib::Update update, bool final) {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (!final && update.packets.empty() && now - ewaibLastUiMs_ < 220) return;
    for (const auto& file : update.files) {
        const QString name = QString::fromStdString(file.name);
        const QString crc = QStringLiteral("%1").arg(file.checksum, 8, 16, QLatin1Char('0')).toUpper();
        const QString key = name + QLatin1Char('/') + crc;
        if (ewaibArchived_.contains(key)) continue;
        QDir dir(ewaibDir_);
        if (!QDir().mkpath(ewaibDir_)) {
            emit statusMessage(QStringLiteral("Could not create the EWAIB output folder."));
            continue;
        }
        const QString path = dir.exists(name) ? dir.filePath(crc + QLatin1Char('_') + name) : dir.filePath(name);
        QSaveFile target(path);
        const auto size = qsizetype(file.bytes.size());
        if (!target.open(QIODevice::WriteOnly) ||
            target.write(reinterpret_cast<const char*>(file.bytes.data()), size) != size || !target.commit()) {
            emit statusMessage(QStringLiteral("Could not save EWAIB file %1.").arg(name));
            continue;
        }
        ewaibArchived_.insert(key);
        nadirstation::log::write(QStringLiteral("FY-4A EWAIB recovered %1 · %2 bytes · CRC32 %3")
            .arg(name).arg(size).arg(crc));
    }
    if (frameExport_ && !update.packets.empty() && QDir().mkpath(ewaibDir_)) {
        QFile index(QDir(ewaibDir_).filePath(QStringLiteral("packets.csv")));
        if (index.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
            QTextStream out(&index);
            if (index.size() == 0) out << "seconds,type,file_id,block_or_count,cfo_hz,preamble_snr_db,payload_hex\n";
            for (const auto& packet : update.packets) {
                const QByteArray bytes(reinterpret_cast<const char*>(packet.bytes.data()), qsizetype(packet.bytes.size()));
                const int kind = static_cast<int>(packet.kind);
                out << packet.seconds << ',' << kind << ',' << packet.fileId << ',' << packet.block << ','
                    << packet.carrierOffsetHz << ',' << packet.snr << ',' << bytes.toHex() << '\n';
            }
        }
    }
    if (QDir(ewaibDir_).exists()) update.archivePath = ewaibDir_.toStdString();
    ewaibLastUiMs_ = now;
    const float snr = update.carrier ? update.snr : std::numeric_limits<float>::quiet_NaN();
    ewaibLinkStats_ = {update.phyHeaders, update.goodPackets, update.badCrc, update.completeFiles,
                      update.badFiles, update.carrierOffsetHz, update.carrier};
    diagSnrDb_.store(snr);
    if (std::isfinite(snr)) ewaibPeak_ = std::max(ewaibPeak_, snr);
    const bool hadCarrier = update.carrier;
    const auto display = [](std::uint64_t count) {
        return static_cast<int>(std::min(count, std::uint64_t(std::numeric_limits<int>::max())));
    };
    emit decodeStats(hadCarrier ? 100 : 0, display(update.goodPackets), display(update.badCrc),
                     hadCarrier ? 1.0f : 0.0f, float(update.carrierOffsetHz));
    // The Live page already keeps a rolling SNR average and rejects non-finite samples.
    emit demodSnrMetricsReady(snr, ewaibPeak_, snr);
    if (final)
        nadirstation::log::write(QStringLiteral("FY-4A EWAIB finished: PHY CRC %1 / %2, files %3, incomplete %4")
            .arg(update.goodPackets).arg(update.badCrc).arg(update.completeFiles).arg(update.badFiles));
    emit ewaibUpdate(std::make_shared<const nadirstation::ewaib::Update>(std::move(update)));
}
