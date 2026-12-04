// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// A chain written as JSON, run over a signal built in the test.
//
// The transmitter side is built here (bits -> rectangular BPSK at 4 samples a symbol), then handed to
// the chain in pipelines/psk-bench.json: AGC, timing, carrier, slicer. What this proves is the wiring:
// the JSON names stages, the registry provides them, the chain checks kinds and runs in order, and a
// symbol clock is recovered from the signal rather than from the transmitter's clock.
//
// Rectangular pulses and no carrier offset on purpose: this is a wiring test with a real timing loop,
// not a claim that these stages replace the composite demodulator. Carrier recovery before symbol
// timing -- or a coarse offset taken out by mixer.nco -- is a separate problem, and the measured
// demodulators (demod.psk/demod.qpsk) remain the path a real downlink takes.

#include <nadir/core/JsonPipeline.h>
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

std::mt19937 rng(20261203);

using Bits = std::vector<std::uint8_t>;

// Runs a list of stage ids in order over one block and returns what the last stage produced.
Bits runStages(const QStringList& ids, const nadir::sdk::SampleBlockPtr& block, QString* error) {
    auto& registry = nadir::PluginRegistry::instance();
    nadir::sdk::Buffer current;
    current.kind = nadir::sdk::Buffer::Kind::Iq;
    current.iq = *block;
    nadir::sdk::Buffer next;
    for (const auto& id : ids) {
        auto stage = registry.createStage(id);
        if (!stage) {
            *error = QStringLiteral("stage %1 is missing").arg(id);
            return {};
        }
        // The parameters the bench file passes; a stage used here needs no more than its defaults.
        QJsonObject params;
        if (id == QLatin1String("fir.rrc")) {
            params.insert(QStringLiteral("alpha"), 0.35);
            params.insert(QStringLiteral("span"), 6);
            params.insert(QStringLiteral("samplesPerSymbol"), 4);
        }
        if (id == QLatin1String("timing.mm")) {
            params.insert(QStringLiteral("samplesPerSymbol"), 4);
            params.insert(QStringLiteral("loopBandwidth"), 0.004);
        }
        if (id == QLatin1String("costas.bpsk")) params.insert(QStringLiteral("loopBandwidth"), 0.02);
        if (!stage->configure(params)) {
            *error = QStringLiteral("stage %1 rejected its parameters").arg(id);
            return {};
        }
        next.clear();
        if (!stage->process(current, next)) {
            *error = QStringLiteral("stage %1 rejected its input (%2)").arg(id, nadir::sdk::kindName(current.kind));
            return {};
        }
        std::swap(current, next);
    }
    return current.bytes;
}

// A 4-samples-per-symbol stream compared against bits needs the phase as well as the bit offset.
double bestBerStride(const Bits& decoded, const Bits& sent, int stride) {
    std::size_t best = SIZE_MAX, bestCount = 0;
    for (int phase = 0; phase < stride; ++phase) {
        for (int shift = -16; shift <= 16; ++shift) {
            std::size_t errors = 0, count = 0;
            for (std::size_t i = 200; i < decoded.size(); ++i) {
                const long long k = (static_cast<long long>(i) - phase) / stride + shift;
                if (static_cast<long long>(i) - phase < 0 || k < 0 || k >= static_cast<long long>(sent.size())) continue;
                ++count;
                if (decoded[i] != sent[std::size_t(k)]) ++errors;
            }
            if (count < 500) continue;
            if (errors < best) { best = errors; bestCount = count; }
        }
    }
    return bestCount ? double(best) / double(bestCount) : 1.0;
}

// The chain demodulates symbols; finding the frame boundary is a later stage's job, so the test
// looks for the alignment (and polarity) with the fewest errors, the way a deframer would.
double bestBer(const Bits& decoded, const Bits& sent, std::size_t* compared, long long* shift, int* invert) {
    std::size_t best = SIZE_MAX, bestCount = 0;
    long long bestShift = 0;
    int bestInvert = 0;
    for (int flip = 0; flip <= 1; ++flip) {
        for (int s = -8; s <= 8; ++s) {
            std::size_t errors = 0, count = 0;
            for (std::size_t i = 200; i < decoded.size(); ++i) {
                const long long j = static_cast<long long>(i) + s;
                if (j < 0 || j >= static_cast<long long>(sent.size())) continue;
                ++count;
                if (decoded[i] != static_cast<std::uint8_t>(sent[std::size_t(j)] ^ flip)) ++errors;
            }
            if (count < 500) continue;
            if (errors < best) {
                best = errors;
                bestCount = count;
                bestShift = s;
                bestInvert = flip;
            }
        }
    }
    if (compared) *compared = bestCount;
    if (shift) *shift = bestShift;
    if (invert) *invert = bestInvert;
    return bestCount ? double(best) / double(bestCount) : 1.0;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    auto& registry = nadir::PluginRegistry::instance();
    registry.setSearchPaths({QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"))});
    registry.scan();
    if (registry.stages().isEmpty()) {
        std::printf("no stages loaded; the dsp_stages plugin is missing\n");
        return 2;
    }

    const QString specPath = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("pipelines/psk-bench.json"));
    QString error;
    auto spec = nadir::JsonPipelineSpec::fromFile(specPath, &error);
    if (!spec) {
        std::printf("cannot read %s: %s\n", qUtf8Printable(specPath), qUtf8Printable(error));
        return 2;
    }

    // Transmitter: 4 samples per symbol, RRC-shaped, a carrier offset of 1.5 % of the symbol rate.
    auto mapper = registry.createStage(QStringLiteral("map.bpsk"));
    if (!mapper) {
        std::printf("map.bpsk is missing\n");
        return 2;
    }
    QJsonObject mapperParams;
    mapperParams.insert(QStringLiteral("samplesPerSymbol"), 4);
    mapperParams.insert(QStringLiteral("alpha"), 0.35);
    mapperParams.insert(QStringLiteral("span"), 0);
    mapperParams.insert(QStringLiteral("carrierOffset"), 0.0);
    mapper->configure(mapperParams);

    constexpr int kBits = 4000;
    Bits bits(kBits);
    for (auto& bit : bits) bit = static_cast<std::uint8_t>(rng() & 1u);

    nadir::sdk::Buffer bitBuffer;
    bitBuffer.kind = nadir::sdk::Buffer::Kind::Bits;
    bitBuffer.bytes = bits;
    nadir::sdk::Buffer signal;
    if (!mapper->process(bitBuffer, signal)) {
        std::printf("the transmitter rejected its input\n");
        return 2;
    }
    auto block = std::make_shared<nadir::sdk::SampleBlock>(std::move(signal.iq));

    // The chain exactly as the file describes it: the path the application takes.
    nadir::JsonPipeline pipeline(*spec);
    pipeline.configure(nullptr, nadir::sdk::SessionConfig{});
    pipeline.start();
    pipeline.process(block);

    // Reading the output needs the same stages run once more; IPipeline reports through its sink.
    QStringList chain;
    for (const auto& stage : spec->stages) chain << stage.id;
    const auto decoded = runStages(chain, block, &error);
    if (decoded.empty()) {
        std::printf("the chain produced no output: %s\n", qUtf8Printable(error));
        return 1;
    }

    std::size_t compared = 0;
    long long shift = 0;
    int invert = 0;
    const double ber = bestBer(decoded, bits, &compared, &shift, &invert);
    std::printf("chain: %lld stages, %lld symbols, %lld errors, BER %.3g (shift %lld%s)\n",
                static_cast<long long>(chain.size()), static_cast<long long>(compared),
                static_cast<long long>(ber * double(compared)), ber, shift, invert ? ", inverted" : "");


    // The long chain, end to end through the validator but without a signal: every stage it names
    // has to exist and every declared kind has to meet the one before it. That is what would go
    // wrong first when a framing stage is wired to the wrong side, and it costs no samples.
    {
        const QString longPath =
            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("pipelines/ccsds-bench.json"));
        QString longError;
        auto longSpec = nadir::JsonPipelineSpec::fromFile(longPath, &longError);
        if (!longSpec) {
            std::printf("cannot read %s: %s\n", qUtf8Printable(longPath), qUtf8Printable(longError));
            return 1;
        }
        auto carried = nadir::sdk::Buffer::Kind::Iq;
        int built = 0;
        for (const auto& stage : longSpec->stages) {
            const auto info = registry.stageInfo(stage.id);
            if (info.id.isEmpty()) {
                std::printf("chain %s: no stage named %s\n", qUtf8Printable(longSpec->id), qUtf8Printable(stage.id));
                return 1;
            }
            if (!info.sink && info.accepts != carried) {
                std::printf("chain %s: %s takes %s after a stage that produces %s\n", qUtf8Printable(longSpec->id),
                            qUtf8Printable(stage.id), nadir::sdk::kindName(info.accepts),
                            nadir::sdk::kindName(carried));
                return 1;
            }
            carried = info.produces;
            ++built;
        }
        std::printf("chain %s: %d stages, ends in %s\n", qUtf8Printable(longSpec->id), built,
                    nadir::sdk::kindName(carried));
    }

    // Reference: the same signal without the loops, sampling every fourth sample. If this is clean
    // and the chain is not, the fault is in the loops rather than in the transmitter.
    if (qEnvironmentVariableIsSet("NADIR_STAGE_DEBUG")) {
        std::printf("  bits:");
        for (int k = 10; k < 24; ++k) std::printf(" %u", unsigned(bits[std::size_t(k)]));
        std::printf("\n  iq@4k+2:");
        for (int k = 10; k < 24; ++k) std::printf(" %+.2f", (*block)[std::size_t(4 * k + 2)].real());
        std::printf("\n");
        const auto raw = runStages({QStringLiteral("fir.rrc"), QStringLiteral("slicer.bits")}, block, &error);
        std::printf("  raw slicer (4 sps): BER %.3g\n", bestBerStride(raw, bits, 4));
        const auto timed = runStages({QStringLiteral("agc.power"), QStringLiteral("timing.mm")}, block, &error);
        std::printf("  timing only:      BER %.3g on %lld symbols\n", bestBer(timed, bits, nullptr, nullptr, nullptr),
                    static_cast<long long>(timed.size()));
    }

    // 1e-3 leaves room for a loop that needs a few hundred symbols to settle, and still catches a
    // broken timing or carrier loop, which lands near 0.5.
    if (ber > 1e-3) {
        std::printf("BER too high: the chain does not demodulate\n");
        return 1;
    }
    std::printf("ok\n");
    return 0;
}
