// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The S-VISSR frame locker: acquisition from the symbols, then the marker in the generator's register.

#include "SvissrLink.h"

#include <QByteArray>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace nadirstation::svissr {
namespace {

// Tuning of the frame locker. These are the values the decoder has always run with.
constexpr int kScoreCeiling = 5000;         // the score never climbs above this
constexpr int kScoreMissPenalty = 2;        // lost for every received bit the generator did not predict
constexpr int kScoreTrusted = 1000;         // the marker is only believed above this score
constexpr int kEarlyMarkerMinBits = 10000;  // a marker closer to the frame start than this is not the next frame's

namespace {
// ---- Acquisition from the symbols ------------------------------------------------------------------
//
// The preamble is the generator's own sequence (period 32767). After the receiver's differential
// decoding it is what the locker sees; before it, the symbols are the running XOR of that sequence,
// which is again periodic with the same period. Correlating the last kProbeSymbols symbols against
// that periodic sequence finds the generator's phase from the single symbol error rate, where the
// generator-follower has to see 15 clean differential bits in a row. The correlation is only a way
// of starting the generator; the marker is still recognised in the generator's register, exactly as
// before.
constexpr int kPnPeriod = 32767;
constexpr int kProbeSymbols = 512;       // symbols correlated at a time
constexpr int kProbeWords = kProbeSymbols / 64;
constexpr int kProbeStride = 512;        // one search per this many symbols, while not locked
constexpr int kProbePrefilter = 24;      // 3 sigma over the first four words: worth finishing
constexpr int kProbeDeviation = 80;      // 7 sigma over 512 symbols: a false peak in 6e9 searches
// The marker is believed from the correlation alone only after the preamble has been tracked for this
// long. The scrambler also appears inside a frame wherever the data is zero (the 2048-bit fill fields
// above all), and a generator started there reaches the marker's phase 32767 symbols after it;
// those stretches are far shorter than the 10000-symbol preamble.
constexpr int kAssistMinRun = 6000;
constexpr int kAssistBitsMax = 40000;    // far longer than a preamble; only a backstop, the phase check ends it first
constexpr int kAssistCheckEvery = 512;
constexpr int kAssistWeakDeviation = 40; // below this the correlation has gone

struct PnTables {
    static constexpr int kShiftWords = (kPnPeriod + kProbeSymbols + 64) / 64 + 2;
    std::array<uint8_t, kPnPeriod> step{};    // the generator's output bit
    std::array<uint8_t, kPnPeriod> level{};   // its running XOR: what the symbols are in the preamble
    std::vector<uint64_t> shifted;            // level packed 64 at a time, at each of the 64 bit offsets

    PnTables() {
        uint32_t reg = 1;
        for (int j = 0; j < kPnPeriod; ++j) {
            const uint32_t bit = ((reg >> 14) ^ (reg >> 13)) & 1u;
            reg = ((reg << 1) | bit) & 0x7FFFu;
            step[static_cast<std::size_t>(j)] = static_cast<uint8_t>(bit);
        }
        uint8_t run = 0;
        for (int j = 0; j < kPnPeriod; ++j) {
            run ^= step[static_cast<std::size_t>(j)];
            level[static_cast<std::size_t>(j)] = run;
        }
        const std::size_t span = static_cast<std::size_t>(kShiftWords) * 64 + 128;
        std::vector<uint8_t> extended(span);
        for (std::size_t j = 0; j < span; ++j) extended[j] = level[j % kPnPeriod];
        shifted.assign(static_cast<std::size_t>(64) * kShiftWords, 0);
        for (int s = 0; s < 64; ++s)
            for (int w = 0; w < kShiftWords; ++w) {
                uint64_t v = 0;
                for (int b = 0; b < 64; ++b)
                    v |= static_cast<uint64_t>(extended[static_cast<std::size_t>(64 * w + s + b)]) << b;
                shifted[static_cast<std::size_t>(s) * kShiftWords + static_cast<std::size_t>(w)] = v;
            }
    }
};

const PnTables& pnTables() {
    static const PnTables tables;
    return tables;
}

struct ProbeResult { int offset = -1; int deviation = 0; };

// Offset into the periodic sequence whose next kProbeSymbols values differ most (or least) from
// the window. Only the size of the deviation matters: a carrier phase of 180 degrees inverts the
// symbols, and the sign of the deviation says which.
template <typename Pop>
inline ProbeResult probeBest(const std::array<uint64_t, kProbeWords>& window, const PnTables& tables, Pop pop) {
    ProbeResult best;
    for (int k = 0; k < kPnPeriod; ++k) {
        const uint64_t* row = &tables.shifted[static_cast<std::size_t>(k & 63) * PnTables::kShiftWords
                                              + static_cast<std::size_t>(k >> 6)];
        int differ = pop(window[0] ^ row[0]) + pop(window[1] ^ row[1])
                   + pop(window[2] ^ row[2]) + pop(window[3] ^ row[3]);
        if (std::abs(differ - 128) < kProbePrefilter) continue;
        for (int w = 4; w < kProbeWords; ++w) differ += pop(window[static_cast<std::size_t>(w)] ^ row[w]);
        const int deviation = std::abs(differ - kProbeSymbols / 2);
        if (deviation > best.deviation) { best.deviation = deviation; best.offset = k; }
    }
    return best;
}

inline int popSoftware(uint64_t x) {
    x = x - ((x >> 1) & 0x5555555555555555ULL);
    x = (x & 0x3333333333333333ULL) + ((x >> 2) & 0x3333333333333333ULL);
    x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0FULL;
    return static_cast<int>((x * 0x0101010101010101ULL) >> 56);
}

#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
__attribute__((target("popcnt"))) ProbeResult probeBestHardware(
        const std::array<uint64_t, kProbeWords>& window, const PnTables& tables) {
    return probeBest(window, tables, [](uint64_t x) { return static_cast<int>(__builtin_popcountll(x)); });
}
bool hardwarePopcount() {
    static const bool has = __builtin_cpu_supports("popcnt") != 0;
    return has;
}
#else
ProbeResult probeBestHardware(const std::array<uint64_t, kProbeWords>& window, const PnTables& tables) {
    return probeBest(window, tables, popSoftware);
}
bool hardwarePopcount() { return false; }
#endif

ProbeResult probeSymbols(const std::array<uint64_t, kProbeWords>& window) {
    const PnTables& tables = pnTables();
    if (hardwarePopcount()) return probeBestHardware(window, tables);
    return probeBest(window, tables, popSoftware);
}
}  // namespace
}  // namespace

void FrameLocker::reset() {
    received_ = 0;
    generator_ = 0;
    score_ = 1;
    collecting_ = false;
    dropFrame();
    symbolsSeen_ = 0;
    frameStart_ = 0;
    symbolRing_.fill(0);
    symbolCount_ = 0;
    symbolState_ = 0;
    sinceSearch_ = 0;
    assisted_ = false;
    assistedBitsLeft_ = 0;
    assistedRun_ = 0;
    assistedWeakChecks_ = 0;
    assistedSinceCheck_ = 0;
    assistedIndex_ = 0;
}

// Advances the local generator by one bit and updates the score.
void FrameLocker::followGenerator(uint8_t bit) {
    received_ = (received_ << 1) | bit;
    const uint64_t predicted = ((generator_ >> 14) ^ (generator_ >> 13)) & 1u;
    generator_ = (generator_ << 1) | predicted;
    if (bit == predicted) {
        if (score_ < kScoreCeiling) ++score_;
        return;
    }
    score_ -= kScoreMissPenalty;
    if (score_ <= 0) {
        score_ = 1;
        // A generator whose phase came from a correlation is not reloaded from the last received
        // bits when it misses: those are the noisy ones.
        if (!assisted_) generator_ = received_;
    }
}

// Keeps the symbol history and, while the generator is not trusted, looks for the preamble in it.
void FrameLocker::trackSymbol(uint8_t bit) {
    symbolState_ = static_cast<uint8_t>(symbolState_ ^ bit);
    const std::size_t pos = static_cast<std::size_t>(symbolCount_ & (kProbeSymbols - 1));
    const uint64_t mask = uint64_t{1} << (pos & 63);
    if (symbolState_) symbolRing_[pos >> 6] |= mask; else symbolRing_[pos >> 6] &= ~mask;
    ++symbolCount_;

    if (assisted_) {
        assistedIndex_ = (assistedIndex_ + 1) % kPnPeriod;
        if (++assistedRun_ >= kAssistMinRun && score_ <= kScoreTrusted) score_ = kScoreTrusted + 1;
        if (--assistedBitsLeft_ <= 0 || !assistedPhaseHolds()) {
            assisted_ = false;
            score_ = 1;
            generator_ = received_;
        }
        return;
    }
    if (collecting_ || score_ > kScoreTrusted || symbolCount_ < kProbeSymbols) return;
    if (++sinceSearch_ < kProbeStride) return;
    sinceSearch_ = 0;
    acquireFromSymbols();
}

bool FrameLocker::acquireFromSymbols() {
    std::array<uint64_t, kProbeWords> window{};
    for (int i = 0; i < kProbeSymbols; ++i) {
        const std::size_t pos = static_cast<std::size_t>((symbolCount_ - kProbeSymbols + static_cast<uint64_t>(i))
                                                         & (kProbeSymbols - 1));
        const uint64_t bit = (symbolRing_[pos >> 6] >> (pos & 63)) & 1u;
        window[static_cast<std::size_t>(i >> 6)] |= bit << (i & 63);
    }
    const ProbeResult found = probeSymbols(window);
    if (found.offset < 0 || found.deviation < kProbeDeviation) return false;

    // The newest symbol sits kProbeSymbols - 1 past the start of the matched stretch. The
    // generator's register holds the last 64 output bits, newest in bit 0.
    const PnTables& tables = pnTables();
    const int newest = (found.offset + kProbeSymbols - 1) % kPnPeriod;
    uint64_t reg = 0;
    for (int m = 0; m < 64; ++m) {
        const int j = ((newest - m) % kPnPeriod + kPnPeriod) % kPnPeriod;
        reg |= static_cast<uint64_t>(tables.step[static_cast<std::size_t>(j)]) << m;
    }
    const bool alreadyInPhase = std::popcount(generator_ ^ reg) <= 4;
    generator_ = reg;
    if (!alreadyInPhase) score_ = 1;   // otherwise the follower's own score stands
    assisted_ = true;
    assistedRun_ = kProbeSymbols;
    assistedBitsLeft_ = kAssistBitsMax;
    assistedWeakChecks_ = 0;
    assistedSinceCheck_ = 0;
    assistedIndex_ = static_cast<uint32_t>(newest);
    return true;
}

// While assisted, the last kProbeSymbols symbols are compared with the sequence at the expected
// phase every kAssistCheckEvery symbols; two weak checks in a row end the assistance.
bool FrameLocker::assistedPhaseHolds() {
    if (++assistedSinceCheck_ < kAssistCheckEvery) return true;
    assistedSinceCheck_ = 0;
    const PnTables& tables = pnTables();
    int differ = 0;
    const int start = static_cast<int>(((static_cast<int64_t>(assistedIndex_) - (kProbeSymbols - 1)) % kPnPeriod + kPnPeriod) % kPnPeriod);
    for (int i = 0; i < kProbeSymbols; ++i) {
        const std::size_t pos = static_cast<std::size_t>((symbolCount_ - kProbeSymbols + static_cast<uint64_t>(i))
                                                         & (kProbeSymbols - 1));
        const uint8_t sym = static_cast<uint8_t>((symbolRing_[pos >> 6] >> (pos & 63)) & 1u);
        differ += sym ^ tables.level[static_cast<std::size_t>((start + i) % kPnPeriod)];
    }
    if (std::abs(differ - kProbeSymbols / 2) >= kAssistWeakDeviation) {
        assistedWeakChecks_ = 0;
        return true;
    }
    return ++assistedWeakChecks_ < 2;
}

bool FrameLocker::markerInGenerator() const {
    return std::popcount(generator_ ^ SYNC_MARKER) <= MAX_SYNC_MARKER_BIT_ERRORS && score_ > kScoreTrusted;
}

void FrameLocker::takeBit(uint8_t bit, uint8_t trust, const float* soft) {
    if (soft) frameSoft_.push_back(*soft);
    partialByte_ = static_cast<uint8_t>((partialByte_ << 1) | (bit & 1u));
    frameTrust_.push_back(trust);
    if (++bitsInByte_ == 8) {
        frameBytes_.append(static_cast<char>(partialByte_));
        bitsInByte_ = 0;
    }
    ++bitsTaken_;
}

bool FrameLocker::frameIsWhole() const {
    return bitsInByte_ == 0 && frameBytes_.size() == static_cast<int>(SVISSR_DATA_BITS / 8);
}

void FrameLocker::dropFrame() {
    frameBytes_.clear();
    frameTrust_.clear();
    frameSoft_.clear();
    bitsTaken_ = 0;
    bitsInByte_ = 0;
    partialByte_ = 0;
}

void FrameLocker::beginFrame(uint64_t position) {
    assisted_ = false;
    dropFrame();
    frameTrust_.reserve(SVISSR_DATA_BITS);
    frameSoft_.reserve(SVISSR_DATA_BITS);
    frameStart_ = position;
    collecting_ = true;
    score_ = 0;
}

DeframedFrame FrameLocker::releaseFrame() {
    DeframedFrame frame{std::move(frameBytes_), std::move(frameTrust_), frameStart_, std::move(frameSoft_)};
    dropFrame();
    return frame;
}

std::vector<DeframedFrame> FrameLocker::consume(
        const std::vector<uint8_t>& bits, const std::vector<uint8_t>& reliability,
        const std::vector<float>* soft) {
    std::vector<DeframedFrame> frames;
    const float zeroSoft = 0.0f;
    if (soft && soft->size() != bits.size()) soft = nullptr;
    constexpr int kFrameBits = static_cast<int>(SVISSR_DATA_BITS);
    for (std::size_t i = 0; i < bits.size(); ++i) {
        const uint8_t bit = bits[i] & 1u;
        const uint8_t trust = i < reliability.size() ? reliability[i] : 255;
        followGenerator(bit);
        trackSymbol(bit);
        const uint64_t here = symbolsSeen_ + i;

        if (!collecting_) {
            if (markerInGenerator()) beginFrame(here);
            continue;
        }

        // A short fade or a clock slip can corrupt a few bits without changing the nominal frame
        // length. If the next marker shows up after the DOC region, close this row early with the
        // missing bits marked untrusted and start on the new frame at once.
        if (bitsTaken_ > kEarlyMarkerMinBits && markerInGenerator()) {
            while (bitsTaken_ < kFrameBits) takeBit(0, 0, soft ? &zeroSoft : nullptr);
            if (frameIsWhole()) frames.push_back(releaseFrame());
            beginFrame(here);   // the matching bit belongs to the marker
            continue;
        }

        takeBit(bit, trust, soft ? &(*soft)[i] : nullptr);
        if (bitsTaken_ == kFrameBits) {
            collecting_ = false;
            if (frameIsWhole()) frames.push_back(releaseFrame());
            else dropFrame();
        }
    }
    symbolsSeen_ += bits.size();
    return frames;
}

}  // namespace nadirstation::svissr
