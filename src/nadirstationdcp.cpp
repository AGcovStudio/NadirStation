#include "nadirstationdecoder.h"
#include "runtime_logger.h"

#include <QDateTime>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <tuple>

void NadirStationDecoder::resetDcp() {
    using namespace nadirstation::dcp;
    dcp_.reset(sampleRate_);
    dcpEntries_.clear();
    dcpReportIndex_ = 0;
    dcpLastUiMs_ = 0;
    dcpCarriers_.clear();
    dcpCarriersPending_ = false;
    dcpDir_ = QDir(outputRoot_).filePath(QStringLiteral("DCP/%1")
        .arg(QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss_zzz"))));
    emit dcpReset();
}

void NadirStationDecoder::processDcpSamples(const std::vector<std::complex<float>>& iq) {
    publishDcp(dcp_.process(iq));
}

void NadirStationDecoder::publishDcp(nadirstation::dcp::Update update, bool final) {
    using nadirstation::dcp::Report;
    if (update.carriersUpdated) {
        dcpCarriers_ = std::move(update.carriers);
        dcpCarriersPending_ = true;
    }

    std::vector<Report> changed;
    const auto score = [](const Report& r) {
        const int good = r.validBytes();
        const int bad = int(r.payload.size()) - good;
        return std::tuple{r.final, r.final && r.endMarker && bad == 0, good, r.endMarker, -bad};
    };
    for (auto& report : update.reports) {
        auto entry = std::find_if(dcpEntries_.begin(), dcpEntries_.end(), [&report](const DcpEntry& e) {
            return e.report.addressWord == report.addressWord &&
                   std::abs(e.report.syncSeconds - report.syncSeconds) < .15;
        });
        if (entry == dcpEntries_.end()) {
            if (dcpEntries_.size() == 256) dcpEntries_.pop_front();
            dcpEntries_.push_back(DcpEntry{std::move(report), ++dcpReportIndex_});
            entry = std::prev(dcpEntries_.end());
        } else {
            if (score(report) <= score(entry->report)) continue;
            report.syncSeconds = entry->report.syncSeconds;
            entry->report = std::move(report);
        }
        if (entry->report.final) archiveDcp(entry->report, entry->index);
        changed.push_back(entry->report);
    }

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (changed.empty() && !final && (!dcpCarriersPending_ || now - dcpLastUiMs_ < 180)) return;
    update.reports = std::move(changed);
    update.carriersUpdated = dcpCarriersPending_;
    if (dcpCarriersPending_) {
        update.carriers = dcpCarriers_;
        dcpCarriersPending_ = false;
    }
    dcpLastUiMs_ = now;
    emit dcpUpdate(std::make_shared<const nadirstation::dcp::Update>(std::move(update)));
}

void NadirStationDecoder::archiveDcp(const nadirstation::dcp::Report& report, std::uint64_t index) {
    if (dcpDir_.isEmpty()) return;
    if (!QDir().mkpath(dcpDir_)) {
        emit statusMessage(QStringLiteral("Could not create the DCP report folder."));
        return;
    }
    const QString address = QString::number(report.address, 16).rightJustified(6, QLatin1Char('0')).toUpper();
    const QByteArray bytes(reinterpret_cast<const char*>(report.payload.data()), qsizetype(report.payload.size()));
    const int good = report.validBytes();
    const QJsonObject data{
        {QStringLiteral("format"), QStringLiteral("International DCP · 100 bit/s")},
        {QStringLiteral("address"), address},
        {QStringLiteral("address_bch_word"), QString::number(report.addressWord, 16).rightJustified(8, QLatin1Char('0')).toUpper()},
        {QStringLiteral("sync_seconds"), report.syncSeconds},
        {QStringLiteral("carrier_offset_hz"), report.offsetHz},
        {QStringLiteral("carrier_hz"), dcpCenterHz_ > 0 ? QJsonValue(dcpCenterHz_ + report.offsetHz) : QJsonValue()},
        {QStringLiteral("cn_600hz_db"), double(report.cn)},
        {QStringLiteral("preamble_ebn0_db"), double(report.ebn0)},
        {QStringLiteral("end_marker"), report.endMarker},
        {QStringLiteral("complete"), report.endMarker && good == int(report.payload.size())},
        {QStringLiteral("payload_bytes"), int(report.payload.size())},
        {QStringLiteral("parity_valid_bytes"), good},
        {QStringLiteral("ia5"), QString::fromStdString(report.text())},
        {QStringLiteral("payload_hex"), QString::fromLatin1(bytes.toHex())}
    };
    const QString filename = QDir(dcpDir_).filePath(QStringLiteral("DCP_%1_%2.json").arg(index, 4, 10, QLatin1Char('0')).arg(address));
    QSaveFile file(filename);
    const QByteArray json = QJsonDocument(data).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size() || !file.commit()) {
        emit statusMessage(QStringLiteral("Could not save DCP report %1.").arg(address));
        return;
    }
    nadirstation::log::write(QStringLiteral("DCP %1: %2/%3 parity-valid bytes, %4")
        .arg(address).arg(good).arg(report.payload.size())
        .arg(report.endMarker ? QStringLiteral("end marker received") : QStringLiteral("partial reception")));
}
