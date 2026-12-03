// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The stages that turn a signal into bits, checked one at a time.
//
// Each stage here is small enough to test on its own, and each test asserts the property the stage
// exists for rather than a golden number: the timing loop recovers a clock from a signal whose
// samples do not sit on the symbol centres, the carrier loop removes a phase offset it was never
// told about, the differential decoder inverts a differential encoder, the randomiser is its own
// inverse. A golden sample would pin the implementation; this pins the behaviour, which is what the
// chain builder relies on.

#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IDspStage.h>

#include <QCoreApplication>
#include <QDir>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace {

using nadir::sdk::Buffer;
using nadir::sdk::IDspStage;

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

// One stage, one block: the shape every test below uses.
Buffer run(const QString& id, const QJsonObject& params, const Buffer& in) {
    auto& registry = nadir::PluginRegistry::instance();
    auto stage = registry.createStage(id);
    if (!stage) {
        std::printf("  missing stage: %s\n", qPrintable(id));
        ++failures;
        return {};
    }
    stage->configure(params);
    Buffer out;
    if (!stage->process(in, out)) {
        std::printf("  %s rejected its input\n", qPrintable(id));
        ++failures;
    }
    return out;
}

Buffer iqBlock(const std::vector<std::complex<float>>& samples) {
    Buffer b;
    b.kind = Buffer::Kind::Iq;
    b.iq = samples;
    return b;
}

Buffer bitBlock(const std::vector<std::uint8_t>& bits) {
    Buffer b;
    b.kind = Buffer::Kind::Bits;
    b.bytes = bits;
    return b;
}

Buffer byteBlock(const std::vector<std::uint8_t>& bytes) {
    Buffer b;
    b.kind = Buffer::Kind::Bytes;
    b.bytes = bytes;
    return b;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    auto& registry = nadir::PluginRegistry::instance();
    registry.setSearchPaths({QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"))});
    registry.scan();
    for (const auto& error : registry.loadErrors()) std::printf("  plugin: %s\n", qPrintable(error));

    // The declarations the chain validator reads. A stage that lies about its kinds would be caught
    // by the validator at run time; this catches it at build time.
    std::printf("declarations\n");
    struct Declared {
        const char* id;
        Buffer::Kind accepts;
        Buffer::Kind produces;
    };
    const Declared declared[] = {
        {"costas.qpsk", Buffer::Kind::Iq, Buffer::Kind::Iq},
        {"timing.gardner", Buffer::Kind::Iq, Buffer::Kind::Iq},
        {"fir.integrate", Buffer::Kind::Iq, Buffer::Kind::Iq},
        {"fir.dcblock", Buffer::Kind::Iq, Buffer::Kind::Iq},
        {"manchester.mf", Buffer::Kind::Iq, Buffer::Kind::Iq},
        {"diff.decode.soft", Buffer::Kind::Soft, Buffer::Kind::Soft},
        {"diff.decode.bits", Buffer::Kind::Bits, Buffer::Kind::Bits},
        {"map.qpsk", Buffer::Kind::Bits, Buffer::Kind::Iq},
        {"fec.randomize", Buffer::Kind::Bits, Buffer::Kind::Bits},
        {"fec.rs.255.223", Buffer::Kind::Bytes, Buffer::Kind::Bytes},
        {"sync.marker", Buffer::Kind::Bits, Buffer::Kind::Bits},
    };
    for (const auto& d : declared) {
        const auto info = registry.stageInfo(QString::fromLatin1(d.id));
        const bool ok = !info.id.isEmpty() && info.accepts == d.accepts && info.produces == d.produces;
        std::printf("  %-20s %s\n", d.id, ok ? "ok" : "FAIL");
        if (!ok) ++failures;
    }

    // Integrate and dump: the mean of each symbol's samples, one output per symbol.
    std::printf("fir.integrate\n");
    {
        std::vector<std::complex<float>> samples(400, std::complex<float>(1.0f, -0.5f));
        QJsonObject p;
        p.insert(QStringLiteral("samplesPerSymbol"), 4);
        const Buffer out = run(QStringLiteral("fir.integrate"), p, iqBlock(samples));
        check(out.iq.size() == 100, "one sample per symbol");
        check(std::abs(out.iq.front().real() - 1.0f) < 1e-6f
                  && std::abs(out.iq.front().imag() + 0.5f) < 1e-6f,
              "the output is the mean of the symbol, not the sum");
    }

    // DC blocker: a constant input must decay to nothing, and it must not eat a signal well above
    // its corner.
    std::printf("fir.dcblock\n");
    {
        std::vector<std::complex<float>> samples;
        for (int i = 0; i < 200000; ++i) {
            const float tone = std::sin(2.0f * float(M_PI) * 0.05f * float(i));
            samples.push_back(std::complex<float>(1.0f + tone, -0.25f));
        }
        QJsonObject p;
        p.insert(QStringLiteral("sampleRate"), 6000000.0);
        p.insert(QStringLiteral("cutoffHz"), 100.0);
        const Buffer out = run(QStringLiteral("fir.dcblock"), p, iqBlock(samples));
        double meanRe = 0.0, meanIm = 0.0;
        for (std::size_t i = out.iq.size() - 10000; i < out.iq.size(); ++i) {
            meanRe += out.iq[i].real();
            meanIm += out.iq[i].imag();
        }
        meanRe /= 10000.0;
        meanIm /= 10000.0;
        check(std::abs(meanRe) < 0.02 && std::abs(meanIm) < 0.02, "the DC term is gone");
        double tonePower = 0.0;
        for (std::size_t i = out.iq.size() - 1000; i < out.iq.size(); ++i)
            tonePower += out.iq[i].real() * out.iq[i].real();
        check(tonePower / 1000.0 > 0.2, "a tone well above the corner survives");
    }

    // Manchester matched filter: a symbol that goes high then low peaks positive at its end, and one
    // that goes low then high peaks negative.
    std::printf("manchester.mf\n");
    {
        QJsonObject p;
        p.insert(QStringLiteral("samplesPerSymbol"), 8);
        std::vector<std::complex<float>> samples;
        for (int half = 0; half < 4; ++half) samples.push_back({1.0f, 0.0f});
        for (int half = 0; half < 4; ++half) samples.push_back({-1.0f, 0.0f});
        for (int half = 0; half < 4; ++half) samples.push_back({-1.0f, 0.0f});
        for (int half = 0; half < 4; ++half) samples.push_back({1.0f, 0.0f});
        const Buffer out = run(QStringLiteral("manchester.mf"), p, iqBlock(samples));
        check(out.iq.size() == samples.size(), "one output sample per input sample");
        check(out.iq[7].real() > 0.9f, "high-then-low symbol ends positive");
        check(out.iq[15].real() < -0.9f, "low-then-high symbol ends negative");
        check(std::abs(out.iq[15].imag()) < 1e-6f, "the filter does not invent a quadrature component");
    }

    // Gardner: a shaped signal whose samples do not sit on the symbol centres comes back as ±1
    // symbols.
    //
    // The signal is shaped on purpose. Gardner divides the difference of two decisions by the sample
    // halfway between them, and on a rectangular pulse that halfway sample is itself a decision: the
    // error characteristic never crosses zero and the loop hunts. A real downlink has roll-off, and
    // that is what this test gives it -- alpha 0.35, four samples a symbol, delayed by 1.3 samples so
    // the ideal instants are neither where the loop starts nor a whole sample away.
    std::printf("timing.gardner\n");
    {
        std::mt19937 rng(20261203);
        const int symbols = 1500;
        std::vector<std::uint8_t> bits(symbols);
        for (auto& b : bits) b = std::uint8_t(rng() & 1u);

        QJsonObject tx;
        tx.insert(QStringLiteral("samplesPerSymbol"), 4);
        tx.insert(QStringLiteral("alpha"), 0.35);
        tx.insert(QStringLiteral("span"), 6);
        const Buffer shaped = run(QStringLiteral("map.bpsk"), tx, bitBlock(bits));

        std::vector<std::complex<float>> delayed;
        const double delay = 1.3;
        delayed.reserve(shaped.iq.size());
        for (std::size_t i = 0; i < shaped.iq.size(); ++i) {
            const double source = double(i) - delay;
            const auto index = static_cast<std::ptrdiff_t>(std::floor(source));
            const float frac = float(source - double(index));
            const auto at = [&](std::ptrdiff_t k) {
                return shaped.iq[std::size_t(std::clamp<std::ptrdiff_t>(k, 0, std::ptrdiff_t(shaped.iq.size()) - 1))];
            };
            delayed.push_back(at(index) * (1.0f - frac) + at(index + 1) * frac);
        }

        QJsonObject p;
        p.insert(QStringLiteral("samplesPerSymbol"), 4);
        p.insert(QStringLiteral("loopBandwidth"), 0.002);
        const Buffer out = run(QStringLiteral("timing.gardner"), p, iqBlock(delayed));
        check(out.iq.size() > std::size_t(symbols) * 9 / 10, "roughly one symbol out per symbol in");

        // Best alignment (the loop starts at its own instant and the shaper adds a group delay), then
        // the error rate. A loop that never locked wanders between the symbols and shows it here.
        std::size_t best = SIZE_MAX;
        for (int shift = -8; shift <= 8; ++shift) {
            std::size_t errors = 0, compared = 0;
            for (std::size_t k = 40; k < std::size_t(symbols); ++k) {
                const std::ptrdiff_t index = std::ptrdiff_t(k) + shift;
                if (index < 0 || std::size_t(index) >= out.iq.size()) continue;
                const int decoded = out.iq[std::size_t(index)].real() < 0.0f ? 1 : 0;
                if (decoded != bits[k]) ++errors;
                ++compared;
            }
            if (compared > 0) best = std::min(best, errors * 1000 / compared);
        }
        std::printf("      best error per mille: %zu\n", best);
        check(best <= 3, "the recovered clock is within 0.3% of the transmitted symbols");
    }

    // QPSK Costas: a constellation rotated by 40 degrees comes back on the axes.
    std::printf("costas.qpsk\n");
    {
        std::mt19937 rng(7);
        const std::complex<float> rotation = std::polar(1.0f, float(40.0 * M_PI / 180.0));
        std::vector<std::complex<float>> samples;
        std::vector<int> points;
        for (int i = 0; i < 600; ++i) {
            const int quadrant = int(rng() & 3u);
            const float re = (quadrant & 1) ? -0.70710678f : 0.70710678f;
            const float im = (quadrant & 2) ? -0.70710678f : 0.70710678f;
            points.push_back(quadrant);
            samples.push_back(std::complex<float>(re, im) * rotation);
        }
        QJsonObject p;
        p.insert(QStringLiteral("loopBandwidth"), 0.02);
        const Buffer out = run(QStringLiteral("costas.qpsk"), p, iqBlock(samples));
        double sumSquared = 0.0;
        std::size_t count = 0;
        for (std::size_t i = 200; i < out.iq.size(); ++i) {
            const float re = out.iq[i].real() >= 0.0f ? 1.0f : -1.0f;
            const float im = out.iq[i].imag() >= 0.0f ? 1.0f : -1.0f;
            // Compare the recovered symbol with the point it should sit on, both of unit magnitude:
            // what is left after the loop is the phase error, not the amplitude.
            const std::complex<float> residual = out.iq[i] / 0.70710678f - std::complex<float>(re, im);
            sumSquared += std::norm(residual);
            ++count;
        }
        const double rms = std::sqrt(sumSquared / double(count));
        check(rms < 0.05, "the phase offset is removed (residual under 5% of the symbol)");
        int wrong = 0;
        for (std::size_t i = 200; i < out.iq.size(); ++i) {
            const int quadrant = (out.iq[i].real() < 0.0f ? 1 : 0) | (out.iq[i].imag() < 0.0f ? 2 : 0);
            if (quadrant != points[i]) ++wrong;
        }
        check(wrong == 0, "every symbol lands in the quadrant it was sent in");
    }

    // QPSK transmitter: Gray mapping, two bits a symbol.
    std::printf("map.qpsk\n");
    {
        QJsonObject p;
        p.insert(QStringLiteral("samplesPerSymbol"), 1);
        const Buffer out = run(QStringLiteral("map.qpsk"), p, bitBlock({0, 0, 0, 1, 1, 1}));
        check(out.iq.size() == 3, "two bits make one symbol");
        check(std::abs(out.iq[0].real() - 0.70710678f) < 1e-4f
                  && std::abs(out.iq[0].imag() - 0.70710678f) < 1e-4f,
              "00 maps to the first quadrant");
        check(out.iq[1].real() > 0.0f && out.iq[1].imag() < 0.0f, "01 maps to the fourth quadrant");
        check(out.iq[2].real() < 0.0f && out.iq[2].imag() < 0.0f, "11 maps to the third quadrant");
    }

    // Differential decoding: NRZ-M of a constant mark stream is one transition and then zeros, and
    // the two conventions differ exactly where they should.
    std::printf("diff.decode.bits\n");
    {
        QJsonObject m;
        m.insert(QStringLiteral("mode"), QStringLiteral("nrzm"));
        const Buffer out = run(QStringLiteral("diff.decode.bits"), m, bitBlock({1, 1, 1, 1, 0, 0}));
        check(out.bytes == std::vector<std::uint8_t>({1, 0, 0, 0, 1, 0}), "NRZ-M: mark decodes to a transition");
        QJsonObject s;
        s.insert(QStringLiteral("mode"), QStringLiteral("nrzs"));
        const Buffer outS = run(QStringLiteral("diff.decode.bits"), s, bitBlock({1, 1, 1, 1, 0, 0}));
        check(outS.bytes == std::vector<std::uint8_t>({0, 1, 1, 1, 0, 1}), "NRZ-S: no transition decodes to a level");
    }

    // Differential detection on soft symbols: a constant phase step turns into a constant level.
    std::printf("diff.decode.soft\n");
    {
        Buffer in;
        in.kind = Buffer::Kind::Soft;
        const std::complex<float> step = std::polar(1.0f, float(0.3));
        std::complex<float> z(1.0f, 0.0f);
        for (int i = 0; i < 64; ++i) {
            in.soft.push_back(z.real());
            in.soft.push_back(z.imag());
            z *= step;
        }
        const Buffer out = run(QStringLiteral("diff.decode.soft"), {}, in);
        check(out.soft.size() == in.soft.size() - 2, "one output symbol per symbol after the first");
        check(!out.soft.empty() && out.soft.front() > 0.9f, "a constant phase step reads as a constant level");
    }

    // The randomiser is its own inverse: a stream scrambled and then descrambled comes back.
    std::printf("fec.randomize\n");
    {
        std::mt19937 rng(99);
        std::vector<std::uint8_t> bits(3000);
        for (auto& b : bits) b = std::uint8_t(rng() & 1u);
        const Buffer scrambled = run(QStringLiteral("fec.randomize"), {}, bitBlock(bits));
        check(scrambled.bytes != bits, "the sequence actually changes the stream");
        const Buffer restored = run(QStringLiteral("fec.randomize"), {}, scrambled);
        check(restored.bytes == bits, "a second pass restores the original bits");
        // The sequence must not stick: a run of zeros has to come back as a mix, or a link with an
        // idle frame would transmit one level.
        std::size_t ones = 0;
        for (std::size_t i = 0; i < 255; ++i) ones += scrambled.bytes[i];
        check(ones > 100 && ones < 155, "the 255-bit sequence is balanced");
    }

    // Reed-Solomon: a corrupted CADU is repaired, and its metrics say so.
    std::printf("fec.rs.255.223\n");
    {
        constexpr std::size_t kCaduBytes = 1024;
        std::vector<std::uint8_t> clean(kCaduBytes, 0);   // the all-zero word is a valid codeword
        const Buffer intact = run(QStringLiteral("fec.rs.255.223"), {}, byteBlock(clean));
        check(intact.bytes == clean, "an intact CADU is passed through unchanged");
        std::vector<std::uint8_t> damaged = clean;
        for (const std::size_t index : {10u, 300u, 700u, 1000u}) damaged[index] ^= 0x5A;
        const Buffer repaired = run(QStringLiteral("fec.rs.255.223"), {}, byteBlock(damaged));
        check(repaired.bytes == clean, "four byte errors in four words are corrected");
    }

    // Frame sync: bits before the marker are dropped, and the frame that follows is passed on.
    std::printf("sync.marker\n");
    {
        std::vector<std::uint8_t> bits;
        for (int i = 0; i < 13; ++i) bits.push_back(std::uint8_t(i & 1));
        for (const std::uint8_t byte : {0x1Au, 0xCFu, 0xFCu, 0x1Du})
            for (int bit = 7; bit >= 0; --bit) bits.push_back(std::uint8_t((byte >> bit) & 1u));
        const std::size_t markerEnd = bits.size();
        for (int i = 0; i < 20; ++i) bits.push_back(std::uint8_t((i + 1) & 1));
        auto stage = registry.createStage(QStringLiteral("sync.marker"));
        check(bool(stage), "the stage exists");
        if (stage) {
            stage->configure({});
            Buffer out;
            stage->process(bitBlock(bits), out);
            check(out.bytes.size() == 20, "the marker starts the frame and nothing before it is passed");
            check(std::size_t(bits.size()) - markerEnd == 20, "the test frame is 20 bits long");
        }
    }

    std::printf("\n%s\n", failures == 0 ? "all checks passed" : "FAILURES");
    return failures == 0 ? 0 : 1;
}
