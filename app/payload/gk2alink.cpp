// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// GK-2A LRIT below the modem. See gk2alink.h for why this is one unit.

#include "gk2alink.h"

#include "Gk2aLritCycle.h"

#include <algorithm>
#include <cmath>

namespace nadirstation::gk2a {

namespace {

// The demodulator emits one signed soft stream from the carrier-corrected BPSK real axis.
// PskDemod normalises the symbols to a mean |Re| of 1. Half that keeps noisy symbols inside the
// Viterbi decoder's soft range instead of clipping them: on a GK-2A recording with noise added,
// 131 good frames against 91 at full scale (scratch A/B, 2026-10-18).
constexpr float kViterbiSoftScale = 0.5f;

constexpr qint64 kRsHoldMs = 5000;
constexpr qint64 kSyncHoldMs = 3000;
// The concatenated decoder gives up sync after 20 CADUs. One GK-2A CADU takes 128 ms, so first
// resynchronise FEC and frame state after a short margin.
constexpr qint64 kFecResyncMs = 3000;
constexpr qint64 kCarrierReacquireMs = 6000;
constexpr qint64 kCarrierRetryMs = 4000;

// Carrier offsets tried after the loops are reset, relative to the last carrier that produced a
// frame. Alternating sign and doubling step: a receiver that lost lock is usually a few hundred
// hertz away, and only an oscillator that drifted needs the far entries.
constexpr float kOffsetStepsHz[] = {0.0f, -250.0f, 250.0f, -500.0f, 500.0f, -1000.0f, 1000.0f};

}  // namespace

LritLink::LritLink(products::Gk2aLritCycle& products) : products_(products) {}

void LritLink::reset() {
    decoder_.reset();
    assembler_.reset();
    everHadFrame_ = false;
    lastSyncMs_ = 0;
    lastRsOkMs_ = 0;
    lastParityLogMs_ = 0;
    lastFrameMs_ = 0;
    recoveryAttempt_ = 0;
    recoveryReferenceCfoHz_ = 0.0f;
    lastGoodCfoHz_ = 0.0f;
    reacquired_ = false;
}

LritLink::Update LritLink::feed(const std::vector<std::complex<float>>& symbols, qint64 streamMs,
                                float carrierOffsetHz, float demodRate) {
    Update update;

    if (!symbols.empty()) {
        // One continuous chain: symbol and trellis state is never split across polarity
        // hypotheses or carrier-search candidates.
        std::vector<float> soft;
        soft.reserve(symbols.size());
        for (const auto& z : symbols) soft.push_back(-kViterbiSoftScale * z.real());

        decoder_.feedSoftBits(soft, false);
        bool synced = false;
        bool checked = false;
        for (const Cadu& cadu : decoder_.takeCadus()) {
            if (!cadu.syncFound) continue;
            synced = true;
            if (!cadu.rsOk) {
                // A 32-bit sync marker is the only thing holding a frame that failed its parity
                // together, and a false one arrives with a first-header pointer and a file type
                // that look like fields but are not. Feeding it to the reassembler splices its
                // bytes into whatever file is open on that channel. The same step is gated on the
                // check, so frames that fail it stop here and are only counted.
                ++update.parityRejected;
                continue;
            }
            checked = true;
            if (onCadu) onCadu(cadu);
            for (const LritFile& file : assembler_.feed(cadu.bytes)) {
                const auto written = products_.submit(file);
                if (written.completed) update.observations.push_back({written.stamp, written.products});
                if (!written.previewPath.isEmpty())
                    update.previews.emplace_back(written.stamp, written.previewPath);
            }
        }
        update.filesWritten = products_.filesWritten();

        if (update.parityRejected > 0 &&
            (lastParityLogMs_ == 0 || streamMs - lastParityLogMs_ >= 10000)) {
            lastParityLogMs_ = streamMs;
            const DecodeStats& s = decoder_.stats();
            if (log) {
                log(QStringLiteral(
                        "GK-2A: %1 CADU(s) in this block carried the sync marker but failed Reed-Solomon and "
                        "were dropped before reassembly (%2 of %3 frames have passed the check so far)")
                        .arg(static_cast<qulonglong>(update.parityRejected))
                        .arg(static_cast<qulonglong>(s.cadusWithGoodRs))
                        .arg(static_cast<qulonglong>(s.cadusWithSync)));
            }
        }
        if (checked) lastRsOkMs_ = streamMs;
        if (synced) {
            // Save the loop estimate only while a frame proves that the carrier/timing solution is
            // actually usable. Once sync is gone the live estimate may be the carrier loop winding
            // away from lock and is not a safe re-acquisition seed.
            lastSyncMs_ = streamMs;
            lastGoodCfoHz_ = carrierOffsetHz;
            lastFrameMs_ = streamMs;
            everHadFrame_ = true;
        }
        update.sawSync = synced;
        update.sawGoodFrame = checked;
    }

    refreshState(streamMs, carrierOffsetHz, demodRate, update);
    return update;
}

// The link state, evaluated whether or not the block produced symbols.
void LritLink::refreshState(qint64 now, float carrierOffsetHz, float demodRate, Update& update) {
    if (!everHadFrame_ || lastSyncMs_ == 0) {
        update.lock = 0;
        reacquired_ = false;
        recoveryAttempt_ = 0;
        return;
    }

    const qint64 silenceMs = std::max<qint64>(0, now - lastSyncMs_);
    if (silenceMs <= kSyncHoldMs) {
        update.lock = lastRsOkMs_ != 0 && now - lastRsOkMs_ < kRsHoldMs ? 100 : 50;
        if (reacquired_ && log) {
            log(QStringLiteral("GK-2A: CADU sync reacquired; recovery attempts=%1 CFO=%2 Hz")
                    .arg(recoveryAttempt_)
                    .arg(carrierOffsetHz, 0, 'f', 1));
        }
        reacquired_ = false;
        recoveryAttempt_ = 0;
        return;
    }

    // Keep the visible lock through a short CADU-sync gap while the most recent frame still has
    // fresh Reed-Solomon validation. The FEC/ASM state is still reset below at the CADU timeout;
    // this only stops the badge flickering to zero for the brief gaps that recover on the next CADU.
    update.lock = lastRsOkMs_ != 0 && now - lastRsOkMs_ < kRsHoldMs ? 100 : 0;
    if (silenceMs <= kFecResyncMs) return;

    if (recoveryAttempt_ == 0) {
        // Out-of-sync recovery: discard stale trellis and ASM history, but keep the demodulator's
        // filters and loops streaming continuously across the reset.
        const auto flushed = products_.finish(false);
        if (flushed.completed) update.observations.push_back({flushed.stamp, flushed.products});
        if (!flushed.previewPath.isEmpty()) update.previews.emplace_back(flushed.stamp, flushed.previewPath);
        assembler_.reset();
        decoder_.reset();
        recoveryReferenceCfoHz_ = lastGoodCfoHz_;
        recoveryAttempt_ = 1;
        reacquired_ = true;
        if (log) {
            log(QStringLiteral(
                    "GK-2A: no CADU for %1 ms; reset Viterbi/ASM, keeping carrier/timing loops "
                    "(CFO=%2 Hz, last RS=%3 ms ago)")
                    .arg(silenceMs)
                    .arg(carrierOffsetHz, 0, 'f', 1)
                    .arg(lastRsOkMs_ == 0 ? -1 : now - lastRsOkMs_));
        }
        return;
    }

    if (silenceMs < kCarrierReacquireMs) return;

    // If frame sync still has not returned the carrier/timing loops may have slipped. Reset the
    // demodulator, which measures the carrier again before its loops start (the offset below only
    // seeds the loop until that measurement is made).
    const qint64 nextAttemptAt =
        kCarrierReacquireMs + static_cast<qint64>(std::max(0, recoveryAttempt_ - 1)) * kCarrierRetryMs;
    if (silenceMs < nextAttemptAt) return;

    const int offsetIndex = (recoveryAttempt_ - 1) % static_cast<int>(std::size(kOffsetStepsHz));
    const float offsetHz = recoveryReferenceCfoHz_ + kOffsetStepsHz[offsetIndex];
    update.request.resetDemod = true;
    update.request.seedOffsetRad =
        demodRate > 0.0f ? (2.0f * 3.14159265358979323846f * offsetHz / demodRate) : 0.0f;
    decoder_.reset();
    ++recoveryAttempt_;
    reacquired_ = true;
    if (log) {
        log(QStringLiteral(
                "GK-2A: no CADU for %1 ms; carrier re-measured, loops and Viterbi reset near CFO %2 Hz (attempt %3)")
                .arg(silenceMs)
                .arg(offsetHz, 0, 'f', 1)
                .arg(recoveryAttempt_ - 1));
    }
}

LritLink::Update LritLink::finish(bool final) {
    Update update;
    const auto written = products_.finish(final);
    if (written.completed) update.observations.push_back({written.stamp, written.products});
    if (!written.previewPath.isEmpty()) update.previews.emplace_back(written.stamp, written.previewPath);
    update.filesWritten = products_.filesWritten();
    update.lock = 0;
    return update;
}

}  // namespace nadirstation::gk2a
