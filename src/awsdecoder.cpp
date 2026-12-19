#include "awsdecoder.h"
#include "bcjr.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace nadirstation::aws {
namespace {
constexpr std::array<std::uint8_t, 4> kMarker{0x1a, 0xcf, 0xfc, 0x1d};

unsigned word(std::span<const std::uint8_t> bytes) {
    return (unsigned(bytes[0]) << 8) | bytes[1];
}

bool header(std::span<const std::uint8_t> cadu) {
    // TM version 00, 10-bit spacecraft ID 104, no operational control field.
    if ((word(cadu.subspan(4)) & 0xfff1) != (104u << 4)) return false;
    const unsigned pointer = word(cadu.subspan(8)) & 0x7ff;
    return pointer < kTransferBytes - 6 || pointer >= 0x7fe;
}

template<class Bit>
void pack(std::vector<std::uint8_t>& result, Bit read) {
    result.resize(kCaduBytes);
    std::copy(kMarker.begin(), kMarker.end(), result.begin());
    for (std::size_t i = 4; i < result.size(); ++i) {
        unsigned byte = 0;
        for (int k = 0; k < 8; ++k) byte = (byte << 1) | unsigned(read(8 * i + k));
        result[i] = static_cast<std::uint8_t>(byte);
    }
    gk2a::derandomise(result);
}

bool validCrc(std::span<const std::uint8_t> data) {
    unsigned crc = 0xffff;
    for (const auto byte : data) {
        crc ^= unsigned(byte) << 8;
        for (int k = 0; k < 8; ++k)
            crc = ((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0)) & 0xffff;
    }
    return crc == 0;
}
}

void Decoder::configure(double sampleRate) {
    resetMappings();
    stats_ = {};
    rescueSpacing_ = 0;
    samplesWithoutFrame_ = 0;
    configured_ = std::isfinite(sampleRate) && sampleRate >= kMinimumRate;
    if (!configured_) return;
    reacquisitionSamples_ = static_cast<std::size_t>(2.5 * sampleRate);
    demod_.setAcquisition(2, 140000.0f);
    demod_.configure(static_cast<float>(sampleRate), kSymbolRate, 0.45f, 0.002f, 0.00045f);
}

void Decoder::resetMappings() {
    mapping_ = -1;
    reacquire_ = false;
    for (auto& h : hypotheses_) {
        h.viterbi.reset();
        h.bits.clear();
        h.soft.clear();
        h.misses = 0;
    }
}

dsp::DPSKResult Decoder::process(const std::vector<std::complex<float>>& iq, const Frame& frame) {
    if (!configured_) return {};
    auto result = demod_.process(iq);
    const auto before = stats_.good;
    feedSymbols(result.symbols, frame);
    samplesWithoutFrame_ = stats_.good > before ? 0 : samplesWithoutFrame_ + iq.size();
    if (samplesWithoutFrame_ >= reacquisitionSamples_) {
        samplesWithoutFrame_ = 0;
        demod_.reset();
        resetMappings();
    }
    return result;
}

void Decoder::feedSymbols(std::span<const std::complex<float>> symbols, const Frame& frame) {
    if (symbols.empty()) return;
    if (locked()) feed(mapping_, symbols, false, frame);
    else for (int mapping = 0; mapping < int(hypotheses_.size()) && !locked(); ++mapping)
        feed(mapping, symbols, false, frame);
    if (reacquire_) resetMappings();
}

void Decoder::finish(const Frame& frame) {
    if (locked()) feed(mapping_, {}, true, frame);
    else for (int mapping = 0; mapping < int(hypotheses_.size()) && !locked(); ++mapping)
        feed(mapping, {}, true, frame);
    resetMappings();
}

void Decoder::feed(int mapping, std::span<const std::complex<float>> symbols, bool final, const Frame& frame) {
    auto& h = hypotheses_[mapping];
    const auto firstSoft = h.soft.size();
    h.soft.reserve(firstSoft + 2 * symbols.size());
    const auto quantize = [this](float v) -> std::int8_t {
        if (!std::isfinite(v) || v == 0.0f) return 0;
        if (hardDecisions_) return v > 0 ? 64 : -64;
        return static_cast<std::int8_t>(std::clamp(v * 43.0f, -127.0f, 127.0f));
    };
    for (const auto x : symbols) {
        const float a = mapping & 2 ? x.imag() : x.real();
        const float b = mapping & 2 ? x.real() : x.imag();
        h.soft.push_back(quantize(a));
        h.soft.push_back(quantize(mapping & 1 ? -b : b));
    }
    auto decoded = h.viterbi.decodeQuantized(std::span(h.soft).subspan(firstSoft), final);
    h.bits.insert(h.bits.end(), decoded.begin(), decoded.end());
    const auto bits = std::span(h.bits);
    std::size_t pos = 0;
    std::uint32_t marker = 0;
    const auto loadMarker = [&](std::size_t at) {
        std::uint32_t value = 0;
        for (std::size_t i = at; i < at + 32; ++i) value = (value << 1) | bits[i];
        return value;
    };
    if (bits.size() >= kCaduBits) marker = loadMarker(0);
    std::vector<std::uint8_t> data;
    while (pos + kCaduBits <= bits.size()) {
        const int errors = std::popcount(marker ^ gk2a::kSyncWord);
        const int distance = std::min(errors, 32 - errors);
        const bool inverted = errors > 16;
        if (locked() || distance <= 4) {
            pack(data, [&](std::size_t k) { return bool(bits[pos + k]) ^ inverted; });
            const int corrected = gk2a::rsCorrect(data, kInterleave);
            const bool direct = corrected >= 0 && header(data);
            bool rescued = false;
            if (locked() && rescueSpacing_ > 0) --rescueSpacing_;
            if (!direct && locked() && distance <= 5 && rescueEnabled_ && rescueSpacing_ == 0) {
                // Bound the additional work on sustained weak signals.
                rescueSpacing_ = 4;
                ++stats_.rescueAttempts;
                rescued = rescue(h.soft.data() + 2 * pos, inverted, data);
            }
            if (direct || rescued) {
                if (!locked() && stats_.good) ++stats_.relocks;
                mapping_ = mapping;
                ++stats_.good;
                stats_.corrected += corrected > 0 || rescued;
                stats_.rescued += rescued;
                h.misses = 0;
                frame(data);
                pos += kCaduBits;
                if (pos + kCaduBits <= bits.size()) marker = loadMarker(pos);
                continue;
            }
            if (locked()) {
                ++stats_.failed;
                if (distance <= 5) h.misses = 0;
                else if (++h.misses >= 5) { reacquire_ = true; return; }
                pos += kCaduBits;
                if (pos + kCaduBits <= bits.size()) marker = loadMarker(pos);
                continue;
            }
        }
        ++pos;
        if (pos + kCaduBits <= bits.size()) marker = (marker << 1) | bits[pos + 31];
    }
    h.bits.erase(h.bits.begin(), h.bits.begin() + static_cast<std::ptrdiff_t>(pos));
    h.soft.erase(h.soft.begin(), h.soft.begin() + static_cast<std::ptrdiff_t>(2 * pos));
}

bool Decoder::rescue(const std::int8_t* soft, bool inverted, std::vector<std::uint8_t>& frame) {
    std::vector<std::int8_t> prior(kCaduBits, -1);
    for (int bit = 0; bit < 32; ++bit)
        prior[bit] = static_cast<std::int8_t>(((gk2a::kSyncWord >> (31 - bit)) & 1u) ^ inverted);
    std::vector<float> posterior;
    unsigned solved = 0;
    const auto& pn = gk2a::LritDecoder::randomiserBits();
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<std::uint8_t> candidate;
        gk2a::BcjrK7::run(soft, kCaduBits, prior.data(), 0.065f, gk2a::kG1, gk2a::kG2, posterior);
        pack(candidate, [&](std::size_t k) { return (posterior[k] > 0.0f) ^ inverted; });
        for (std::size_t byte = 4; byte < candidate.size(); ++byte)
            if (solved & (1u << ((byte - 4) % kInterleave))) candidate[byte] = frame[byte];
        const unsigned next = gk2a::rsRecoverConventional(candidate, posterior, solved, kInterleave, true);
        if (next == (1u << kInterleave) - 1 && header(candidate)) {
            frame.swap(candidate);
            return true;
        }
        if (next == solved) return false;
        frame.swap(candidate);
        for (std::size_t byte = 4; byte < frame.size(); ++byte) {
            if (!(next & (1u << ((byte - 4) % kInterleave)))) continue;
            const auto bits = frame[byte] ^ pn[(byte - 4) % pn.size()];
            for (int bit = 0; bit < 8; ++bit)
                prior[8 * byte + bit] = static_cast<std::int8_t>(((bits >> (7 - bit)) & 1u) ^ inverted);
        }
        solved = next;
    }
    return false;
}

void Packets::feed(std::span<const std::uint8_t> cadu, const Handler& packet) {
    if (cadu.size() != kCaduBytes || !header(cadu)) return;
    const unsigned vc = (cadu[5] >> 1) & 7;
    auto& channel = channels_[vc];
    if (channel.count < 0 || ((channel.count + 1) & 255) != cadu[7]) channel.pending.clear();
    channel.count = cadu[7];
    const unsigned pointer = word(cadu.subspan(8)) & 0x7ff;
    if (pointer == 0x7fe || vc == 7) { channel.pending.clear(); return; }
    const auto zone = cadu.subspan(10, kTransferBytes - 6);
    const auto consume = [&](std::span<const std::uint8_t> bytes, bool start) {
        auto& pending = channel.pending;
        if (pending.empty() && !start) return;
        pending.insert(pending.end(), bytes.begin(), bytes.end());
        std::size_t pos = 0;
        while (pending.size() - pos >= 6) {
            const auto remain = std::span(pending).subspan(pos);
            const unsigned apid = word(remain) & 0x7ff;
            const auto length = 7u + word(remain.subspan(4));
            if ((remain[0] & 0xf0) != 0 || length < 8 || length > 16384) { pending.clear(); return; }
            if (remain.size() < length) break;
            const auto complete = remain.first(length);
            if (apid != 0x7ff) {
                if (validCrc(complete)) packet(vc, apid, complete);
                else ++badCrc_;
            }
            pos += length;
            if (!start) { pending.clear(); return; }
        }
        pending.erase(pending.begin(), pending.begin() + static_cast<std::ptrdiff_t>(pos));
    };
    if (pointer == 0x7ff) { consume(zone, false); return; }
    consume(zone.first(pointer), false);
    channel.pending.clear();
    consume(zone.subspan(pointer), true);
}

}  // namespace nadirstation::aws
