// Part of NADIR Station, distributed under the GNU AGPL v3.0. See LICENSE.
#pragma once
// Small helpers every ported pipeline uses. Not an interface: the plugin contract stays in sdk/.
//
// A chain that moved out of the decoder keeps the throttles it had there (statistics at 5 Hz, a
// status line every 5 s, SNR at 10 Hz). Those are the same numbers, so the pages behave exactly as
// they did before the move; putting them here keeps nine copies of the arithmetic out of nine files.

#include <nadir/sdk/Diagnostics.h>
#include <nadir/sdk/IHost.h>

#include <QDateTime>
#include <QString>
#include <QVariant>
#include <QVariantList>
#include <QVector>

#include <algorithm>
#include <utility>

namespace nadir::pipe {

inline qint64 nowMs() { return QDateTime::currentMSecsSinceEpoch(); }

// True at most once per interval. `last == 0` means "first time", which the chains treat as due.
struct Pacer {
    qint64 last = 0;
    bool due(qint64 intervalMs, qint64 now) {
        if (last != 0 && now - last < intervalMs) return false;
        last = now;
        return true;
    }
    void reset() { last = 0; }
};

// The live SNR meter: one figure for the block, so peak and average are fed the same number and the
// host's own averaging does the rest.
inline void reportSnr(nadir::sdk::IHost* host, float snr, float& peak) {
    peak = std::max(peak, snr);
    if (host) host->event(nadir::sdk::topic::kDemodSnr, QVariantList{snr, peak, snr});
}

inline nadir::sdk::diag::Stage stage(const QString& key, const QString& title, const QString& detail,
                                     QString headline, QString caption, int health = nadir::sdk::diag::Idle) {
    nadir::sdk::diag::Stage s;
    s.key = key;
    s.title = title;
    s.detail = detail;
    s.headline = std::move(headline);
    s.caption = std::move(caption);
    s.health = health;
    return s;
}

// Health for a lock measure in [0, 1], with the thresholds the pages already use for the badge.
inline int lockHealth(double measure) {
    if (measure >= 0.6) return nadir::sdk::diag::Ok;
    if (measure >= 0.25) return nadir::sdk::diag::Warn;
    return nadir::sdk::diag::Error;
}

inline void reportDiagnostics(nadir::sdk::IHost* host, const QString& link, const QString& chain,
                              QVector<nadir::sdk::diag::Stage> stages, double streamSeconds) {
    if (!host) return;
    nadir::sdk::diag::Snapshot snapshot;
    snapshot.link = link;
    snapshot.chain = chain;
    snapshot.ms = nowMs();
    snapshot.streamSeconds = streamSeconds;
    snapshot.stages = std::move(stages);
    host->diagnostics(QVariant::fromValue(snapshot));
}

}  // namespace nadir::pipe
