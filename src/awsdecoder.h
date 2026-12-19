#pragma once

#include "dsp.h"
#include "gk2adecoder.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace nadirstation::aws {

// AWS-OSE-ICD-0083, issue 05, sections 4 and 5 and annex G.
inline constexpr double kFrequencyMHz = 1707.0;
inline constexpr float kSymbolRate = 1785000.0f;
inline constexpr float kMinimumRate = kSymbolRate * 1.75f;
inline constexpr std::size_t kInterleave = 5;
inline constexpr std::size_t kTransferBytes = 1115;
inline constexpr std::size_t kCaduBytes = 1279;
inline constexpr std::size_t kCaduBits = kCaduBytes * 8;

struct Stats {
    std::uint64_t good = 0, failed = 0, corrected = 0, rescued = 0, rescueAttempts = 0, relocks = 0;
};

class Decoder {
public:
    using Frame = std::function<void(std::span<const std::uint8_t>)>;
    void configure(double sampleRate);
    dsp::DPSKResult process(const std::vector<std::complex<float>>& iq, const Frame& frame);
    void feedSymbols(std::span<const std::complex<float>> symbols, const Frame& frame);
    void finish(const Frame& frame);
    bool configured() const { return configured_; }
    bool locked() const { return mapping_ >= 0; }
    const Stats& stats() const { return stats_; }
    void setHardDecisions(bool on) { hardDecisions_ = on; }
    void setRescueEnabled(bool on) { rescueEnabled_ = on; }

private:
    struct Hypothesis {
        gk2a::ViterbiDecoder viterbi;
        std::vector<std::uint8_t> bits;
        std::vector<std::int8_t> soft;
        int misses = 0;
    };

    void feed(int mapping, std::span<const std::complex<float>> symbols, bool final, const Frame& frame);
    bool rescue(const std::int8_t* soft, bool inverted, std::vector<std::uint8_t>& frame);
    void resetMappings();

    dsp::QpskDemod demod_;
    std::array<Hypothesis, 4> hypotheses_;
    int mapping_ = -1;
    bool configured_ = false, hardDecisions_ = false, rescueEnabled_ = true, reacquire_ = false;
    unsigned rescueSpacing_ = 0;
    std::size_t samplesWithoutFrame_ = 0, reacquisitionSamples_ = 0;
    Stats stats_;
};

// Extract complete, PEC-validated TM packets from derandomised, RS-verified CADUs.
class Packets {
public:
    using Handler = std::function<void(unsigned vcid, unsigned apid, std::span<const std::uint8_t>)>;
    void feed(std::span<const std::uint8_t> cadu, const Handler& packet);
    std::uint64_t badCrc() const { return badCrc_; }

private:
    struct Channel {
        int count = -1;
        std::vector<std::uint8_t> pending;
    };
    std::array<Channel, 8> channels_;
    std::uint64_t badCrc_ = 0;
};

}  // namespace nadirstation::aws
