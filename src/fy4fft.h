#pragma once

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>
#include <vector>

namespace nadirstation::fy4 {

// Unscaled radix-2 FFT for the PLHEADER search. Each stage uses the same twiddles for every
// group and every search. Store them once, using the same double-precision recurrence.
template<std::size_t Size, bool Inverse>
void headerFft(std::vector<std::complex<float>>& samples) {
    static const auto twiddles = [] {
        std::vector<std::complex<float>> result(Size - 1);
        for (std::size_t half = 1; half < Size; half <<= 1) {
            const double angle = std::numbers::pi_v<double> / double(half) * (Inverse ? 1 : -1);
            const std::complex<double> step(float(std::cos(angle)), float(std::sin(angle)));
            std::complex<double> phase(1.0, 0.0);
            for (std::size_t j = 0; j < half; ++j) {
                result[half - 1 + j] = std::complex<float>(phase);
                phase *= step;
            }
        }
        return result;
    }();

    for (std::size_t i = 1, j = 0; i < Size; ++i) {
        std::size_t bit = Size >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(samples[i], samples[j]);
    }
    for (std::size_t half = 1; half < Size; half <<= 1) {
        const auto* terms = twiddles.data() + half - 1;
        for (std::size_t i = 0; i < Size; i += 2 * half) {
            for (std::size_t j = 0; j < half; ++j) {
                const auto low = samples[i + j];
                const auto high = samples[i + j + half] * terms[j];
                samples[i + j] = low + high;
                samples[i + j + half] = low - high;
            }
        }
    }
}

}  // namespace nadirstation::fy4
