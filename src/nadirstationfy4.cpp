// FY-4C HRIT (DVB-S2) glue for NadirStationDecoder. The receive chain is in fy4hrit.cpp.
#include "nadirstationdecoder.h"
#include "fy4hrit.h"
#include "runtime_logger.h"
#include <QDateTime>
#include <algorithm>

void NadirStationDecoder::publishFy4Updates() {
    if (!fy4_) return;
    auto live = fy4_->takeLive();
    if (!live.message.isEmpty()) emit statusMessage(live.message);
    for (auto& done : fy4_->takeCompleted()) {
        if (!done.message.isEmpty()) { emit statusMessage(done.message); nadirstation::log::write(done.message); }
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (fy4LastSnapshotMs_ == 0 || now - fy4LastSnapshotMs_ >= 500) {
        fy4LastSnapshotMs_ = now;
        emit fy4Snapshot(fy4_->snapshot());
    }
}

void NadirStationDecoder::finalizeFy4Observation() {
    if (!fy4_) return;
    fy4_->finish();
    fy4LastSnapshotMs_ = 0;
    if (!hritDspRunningNow()) publishFy4Updates();
}

void NadirStationDecoder::processFy4Samples(const std::vector<std::complex<float>>& iq) {
    if (!fy4_ || !fy4_->configured()) {
        if (!lowRateReported_) {
            lowRateReported_ = true;
            emit statusMessage(isFy4bHrit()
                ? QStringLiteral("FY-4B HRIT-II needs IQ at 1.45 x the symbol rate or more (6 MSym/s: 9 MS/s); 10 MS/s recommended.")
                : QStringLiteral("FY-4C HRIT needs IQ at 1.3 x the symbol rate or more (4.3 MSym/s: 6 MS/s, 5.7 MSym/s: 8 MS/s); 8 MS/s recommended."));
        }
        return;
    }
    hritIqSamples_ += iq.size();
    const auto r = fy4_->process(iq);
    carrierOffsetHz_ = r.carrierOffsetHz;
    if (!r.symbols.empty()) publishConstellation(r.symbols);
    if (!hritDspRunningNow()) publishFy4Updates();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (lastStatsEmitMs_ == 0 || now - lastStatsEmitMs_ >= 200) {
        const auto count = [](uint64_t n) { return int(std::min<uint64_t>(n, 2147483647u)); };
        lock_ = fy4_->locked() ? 100 : 0;
        emit decodeStats(lock_, count(fy4_->framesDecoded() + fy4_->framesFill()), count(fy4_->framesFailed() + fy4_->framesDropped()),
                         std::clamp(fy4_->lockMeasure(), 0.f, 1.f), carrierOffsetHz_);
        const float snr = float(fy4_->esn0DecodedDb() > 0 ? fy4_->esn0DecodedDb() : fy4_->esn0HeaderDb());
        peakDemodSnr_ = std::max(peakDemodSnr_, snr);
        emit demodSnrMetricsReady(snr, peakDemodSnr_, snr);
        lastStatsEmitMs_ = now;
        if (lastHritProgressStatusMs_ == 0 || now - lastHritProgressStatusMs_ > 5000) {
            const QString message = fy4_->summaryLine();
            emit statusMessage(message);
            nadirstation::log::write(message + QStringLiteral(" · offset %1 Hz").arg(carrierOffsetHz_, 0, 'f', 0));
            lastHritProgressStatusMs_ = now;
        }
    }
}
