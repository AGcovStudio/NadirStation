#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace nadirstation::fy4 {

// Locate the DVB-S2 null-packet header, then measure every packet slot including the partial
// slots at each end. Alignment only needs the clipped best header score. Slot likelihoods
// use the original LLRs so a partly matching data packet still fails the fill test.
template<int DataBits, class Prbs>
double fillScore(const float* llr, const Prbs& prbs, std::uint8_t nullCrc) {
    constexpr int packetBytes = 188;
    constexpr int dataBytes = DataBits / 8;
    constexpr float log2 = 0.69314718f;
    const std::array<std::uint8_t, 4> header{nullCrc, 0x1f, 0xff, 0x10};
    std::array<float, 32> sign{};
    for (int i = 0; i < 32; ++i)
        sign[std::size_t(i)] = (header[std::size_t(i / 8)] >> (7 - i % 8) & 1) ? -1.f : 1.f;

    thread_local std::array<float, DataBits> plain, clipped;
    for (int i = 0; i < DataBits; ++i) {
        const float value = prbs[std::size_t(80 + i)] ? -llr[80 + i] : llr[80 + i];
        plain[std::size_t(i)] = value;
        clipped[std::size_t(i)] = std::clamp(value, -8.f, 8.f);
    }
    int bestOffset = 0;
    double best = -1e30;
    for (int offset = 0; offset < packetBytes; ++offset) {
        double score = 0;
        for (int pos = offset; pos + 4 <= dataBytes; pos += packetBytes)
            for (int bit = 0; bit < 32; ++bit)
                score += sign[std::size_t(bit)] * clipped[std::size_t(pos * 8 + bit)];
        if (score > best) {
            best = score;
            bestOffset = offset;
        }
    }

    double worst = 1e30;
    auto slot = [&](int start, int end, int packetOffset) {
        if (end <= start) return;
        const int headerEnd = std::clamp(start + 4 - packetOffset, start, end);
        double score = 0.0;
        int bit = start * 8;
        for (int h = packetOffset * 8; bit < headerEnd * 8; ++bit, ++h) {
            const float value = sign[std::size_t(h)] * plain[std::size_t(bit)];
            score += (value < 0.f ? value : 0.f) + log2;
        }
        for (; bit < end * 8; ++bit) {
            const float value = plain[std::size_t(bit)];
            score += (value < 0.f ? value : 0.f) + log2;
        }
        const double threshold = std::min(12.0, 0.5 * (end - start) * 8 * std::log(2.0));
        worst = std::min(worst, score - threshold + 12.0);
    };
    slot(0, bestOffset, packetBytes - bestOffset);
    int pos = bestOffset;
    for (; pos + packetBytes <= dataBytes; pos += packetBytes) slot(pos, pos + packetBytes, 0);
    slot(pos, dataBytes, 0);
    return worst;
}

}  // namespace nadirstation::fy4
