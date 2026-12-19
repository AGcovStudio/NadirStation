#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace nadirstation::fy4bhrit {

// Shortened binary BCH(57600, 57472), ETSI EN 302 307-1, tables 5a and 6a.
// The input starts at the highest polynomial coefficient of the scrambled BBFRAME.
inline bool correctBch89(std::uint8_t* bits) {
    constexpr int length = 57600;
    constexpr int strength = 8;
    constexpr int order = 65535;
    struct Field {
        std::array<std::uint16_t, 2 * order> power{};
        std::array<std::uint16_t, order + 1> log{};
        Field() {
            unsigned v = 1;
            for (int i = 0; i < order; ++i) {
                power[i] = power[i + order] = std::uint16_t(v);
                log[v] = std::uint16_t(i);
                v <<= 1;
                if (v & 0x10000) v ^= 0x1002d;
            }
        }
        std::uint16_t multiply(std::uint16_t a, std::uint16_t b) const {
            return a && b ? power[log[a] + log[b]] : 0;
        }
    };
    static const Field field;
    std::array<std::uint16_t, 2 * strength + 1> syndromes{};
    for (int j = 0; j < length; ++j) {
        if (!bits[length - 1 - j]) continue;
        for (int i = 1; i < 2 * strength; i += 2)
            syndromes[i] ^= field.power[(i * j) % order];
    }
    for (int i = 2; i <= 2 * strength; i += 2)
        syndromes[i] = field.multiply(syndromes[i / 2], syndromes[i / 2]);
    if (std::all_of(syndromes.begin(), syndromes.end(), [](auto s) { return s == 0; })) return true;

    // Berlekamp–Massey constructs the error locator polynomial.
    std::array<std::uint16_t, 2 * strength + 1> locator{1}, previous{1};
    int degree = 0;
    int shift = 1;
    std::uint16_t last = 1;
    for (int n = 0; n < 2 * strength; ++n) {
        std::uint16_t discrepancy = syndromes[n + 1];
        for (int i = 1; i <= degree; ++i)
            discrepancy ^= field.multiply(locator[i], syndromes[n + 1 - i]);
        if (!discrepancy) {
            ++shift;
            continue;
        }
        const auto saved = locator;
        const auto factor = field.power[order + field.log[discrepancy] - field.log[last]];
        for (int i = 0; i + shift <= 2 * strength; ++i)
            locator[i + shift] ^= field.multiply(factor, previous[i]);
        if (2 * degree <= n) {
            degree = n + 1 - degree;
            if (degree > strength) return false;
            previous = saved;
            last = discrepancy;
            shift = 1;
        } else {
            ++shift;
        }
    }

    // Search only transmitted positions. Validate the proposed flips against all syndromes.
    std::array<int, strength> errors{};
    int found = 0;
    for (int j = 0; j < length && found < degree; ++j) {
        std::uint16_t value = 1;
        for (int i = 1; i <= degree; ++i)
            if (locator[i]) value ^= field.power[order + field.log[locator[i]] - ((i * j) % order)];
        if (!value) errors[found++] = j;
    }
    if (found != degree) return false;
    for (int i = 1; i <= 2 * strength; ++i) {
        for (int j = 0; j < found; ++j) syndromes[i] ^= field.power[(i * errors[j]) % order];
        if (syndromes[i]) return false;
    }
    for (int j = 0; j < found; ++j) bits[length - 1 - errors[j]] ^= 1;
    return true;
}

}  // namespace nadirstation::fy4bhrit
