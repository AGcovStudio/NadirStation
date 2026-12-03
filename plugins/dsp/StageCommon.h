// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// What every stage file in this folder shares: the buffer contract, the complex type and the few
// constants. Keeping it in one header means a new stage file is a class and a registration line,
// not another twenty lines of includes that drift apart.

#include <nadir/sdk/IDspStage.h>
#include <nadir/sdk/IHost.h>

#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <vector>

namespace nadir::dspstages {

using nadir::sdk::Buffer;
using nadir::sdk::IDspStage;
using nadir::sdk::StageInfo;

using Complex = std::complex<float>;

inline constexpr double kPi = 3.14159265358979323846;

// Samples per symbol, taken in order from an explicit setting, from the rates the chain runner
// injects (sample rate and symbol rate of the session), or from a fallback for a bare test chain.
// One function, so a filter and a timing loop in the same chain cannot disagree about it.
inline int samplesPerSymbol(const QJsonObject& params, int fallback = 4) {
    const int explicitValue = params.value(QStringLiteral("samplesPerSymbol")).toInt(0);
    if (explicitValue > 0) return explicitValue;
    const double sampleRate = params.value(QStringLiteral("sampleRate")).toDouble(0.0);
    const double symbolRate = params.value(QStringLiteral("symbolRate")).toDouble(0.0);
    if (sampleRate > 0.0 && symbolRate > 0.0) return std::max(1, int(std::lround(sampleRate / symbolRate)));
    return fallback;
}

// A loop bandwidth as a fraction of the symbol rate, clamped to a range that cannot make a
// first-order loop oscillate or freeze. Every carrier and timing stage reads it the same way.
inline double loopBandwidth(const QJsonObject& params, double fallback) {
    return std::clamp(params.value(QStringLiteral("loopBandwidth")).toDouble(fallback), 1e-5, 0.5);
}

// The root-raised-cosine taps, shared by the receiver's matched filter and the transmitter used in
// loopback tests: one definition, so the two cannot drift apart.
inline std::vector<float> rrcTaps(float alpha, int span, int samplesPerSymbol) {
    const int length = span * samplesPerSymbol;
    std::vector<float> taps(static_cast<std::size_t>(2 * length + 1));
    const double mid = length;
    double sum = 0.0;
    for (int i = 0; i <= 2 * length; ++i) {
        const double t = (i - mid) / double(samplesPerSymbol);
        double value = 0.0;
        if (std::abs(t) < 1e-9) {
            value = 1.0 - alpha + 4.0 * alpha / kPi;
        } else if (std::abs(std::abs(t) - 1.0 / (4.0 * alpha)) < 1e-9 && alpha > 0.0) {
            value = alpha / std::sqrt(2.0) * ((1.0 + 2.0 / kPi) * std::sin(kPi / (4.0 * alpha))
                                              + (1.0 - 2.0 / kPi) * std::cos(kPi / (4.0 * alpha)));
        } else {
            const double num = std::sin(kPi * t * (1.0 - alpha))
                             + 4.0 * alpha * t * std::cos(kPi * t * (1.0 + alpha));
            const double den = kPi * t * (1.0 - (4.0 * alpha * t) * (4.0 * alpha * t));
            value = num / den;
        }
        taps[static_cast<std::size_t>(i)] = static_cast<float>(value);
        sum += value;
    }
    // Unit DC gain, so the AGC starts from a sane level whatever the span.
    for (auto& tap : taps) tap = static_cast<float>(tap / sum);
    return taps;
}

}  // namespace nadir::dspstages
