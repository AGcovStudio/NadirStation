// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The stages that turn bits into packets, and the decimator that makes a rate fit.
//
// These four are where a chain stops being a signal and starts being data, so the properties worth
// checking are the ones a chain depends on rather than a golden output: bits survive a round trip in
// either bit order, a partial byte is carried instead of padded, frames are cut from the marker
// wherever it falls in the stream, a CRC that fails is a frame that does not go on, and decimating a
// constant keeps it constant.

#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IDspStage.h>

#include <QCoreApplication>
#include <QDir>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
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

// The registry hands out a handle that destroys the stage through the plugin that made it, which is
// what keeps the vtable and the allocator on the same side of the module boundary.
nadir::PluginRegistry::StageHandle make(const QString& id, const QJsonObject& params) {
    auto stage = nadir::PluginRegistry::instance().createStage(id);
    if (!stage) {
        std::printf("  missing stage: %s\n", qPrintable(id));
        ++failures;
        return {};
    }
    if (!stage->configure(params)) {
        std::printf("  %s rejected its parameters\n", qPrintable(id));
        ++failures;
        return {};
    }
    return stage;
}

Buffer bits(const std::vector<std::uint8_t>& values) {
    Buffer b;
    b.kind = Buffer::Kind::Bits;
    b.bytes = values;
    return b;
}

Buffer bytes(const std::vector<std::uint8_t>& values) {
    Buffer b;
    b.kind = Buffer::Kind::Bytes;
    b.bytes = values;
    return b;
}

Buffer iq(const std::vector<std::complex<float>>& values) {
    Buffer b;
    b.kind = Buffer::Kind::Iq;
    b.iq = values;
    return b;
}

// The transmitter side of the CRC stage: the same polynomial, computed independently, so a stage
// that checks nothing cannot agree with a frame this builds.
std::uint16_t crc16(const std::uint8_t* data, std::size_t size) {
    std::uint16_t crc = 0xFFFF;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= static_cast<std::uint16_t>(data[i]) << 8;
        for (int b = 0; b < 8; ++b)
            crc = static_cast<std::uint16_t>((crc & 0x8000u) ? ((crc << 1) ^ 0x1021u) : (crc << 1));
    }
    return crc;
}

void testPackUnpack() {
    std::printf("bits.pack / bits.unpack\n");
    std::mt19937 rng(12345);
    std::vector<std::uint8_t> data(300);
    for (auto& byte : data) byte = static_cast<std::uint8_t>(rng());

    auto unpack = make(QStringLiteral("bits.unpack"), QJsonObject{});
    auto pack = make(QStringLiteral("bits.pack"), QJsonObject{});
    if (!unpack || !pack) return;

    Buffer expanded;
    unpack->process(bytes(data), expanded);
    check(expanded.bytes.size() == data.size() * 8, "every byte becomes eight bits");
    check(expanded.bytes[0] == ((data[0] >> 7) & 1u), "the first bit is the most significant one");

    Buffer repacked;
    pack->process(expanded, repacked);
    check(repacked.bytes == data, "packing what was unpacked gives the same octets");

    // Least significant bit first, which some links transmit instead.
    auto unpackLsb = make(QStringLiteral("bits.unpack"), QJsonObject{{QStringLiteral("msbFirst"), false}});
    auto packLsb = make(QStringLiteral("bits.pack"), QJsonObject{{QStringLiteral("msbFirst"), false}});
    if (!unpackLsb || !packLsb) return;
    Buffer lsb;
    unpackLsb->process(bytes(data), lsb);
    check(lsb.bytes[0] == (data[0] & 1u), "msbFirst: false starts at the least significant bit");
    Buffer back;
    packLsb->process(lsb, back);
    check(back.bytes == data, "the least-significant-first order round trips too");

    // A block boundary in the middle of a byte: the three bits come out as nothing, and the five
    // that follow complete the byte. Padding here would shift every frame after it by one bit.
    auto splitter = make(QStringLiteral("bits.pack"), QJsonObject{});
    if (!splitter) return;
    Buffer first;
    splitter->process(bits({1, 0, 1}), first);
    check(first.bytes.empty(), "three bits produce no byte yet");
    Buffer second;
    splitter->process(bits({1, 0, 0, 0, 0}), second);
    check(second.bytes.size() == 1 && second.bytes[0] == 0xB0, "the byte is completed, not padded at the boundary");
}

void testFramer() {
    std::printf("frames.cadu\n");
    const std::size_t frame = 1024;
    const std::uint8_t marker[4] = {0x1A, 0xCF, 0xFC, 0x1D};

    // Three frames, a transport header in front of the first and a truncated one at the end: the
    // condition a UDP-fed chain is always in.
    std::vector<std::uint8_t> stream = {0xDE, 0xAD, 0xBE, 0xEF, 0x00};
    std::vector<std::vector<std::uint8_t>> sent;
    for (int f = 0; f < 3; ++f) {
        std::vector<std::uint8_t> one(frame, static_cast<std::uint8_t>(f + 1));
        std::memcpy(one.data(), marker, 4);
        one[4] = static_cast<std::uint8_t>(f);
        sent.push_back(one);
        stream.insert(stream.end(), one.begin(), one.end());
    }
    stream.insert(stream.end(), marker, marker + 4);
    stream.resize(stream.size() + 300, 0x11);   // the start of a frame the stream never finished

    auto framer = make(QStringLiteral("frames.cadu"), QJsonObject{});
    if (!framer) return;

    // Fed in pieces that do not line up with anything, which is what the receiver does.
    std::vector<std::uint8_t> collected;
    for (std::size_t at = 0; at < stream.size(); at += 317) {
        const std::size_t end = std::min(stream.size(), at + 317);
        Buffer out;
        framer->process(bytes(std::vector<std::uint8_t>(stream.begin() + std::ptrdiff_t(at),
                                                        stream.begin() + std::ptrdiff_t(end))),
                        out);
        collected.insert(collected.end(), out.bytes.begin(), out.bytes.end());
    }
    check(collected.size() == frame * 3, "three whole frames, and not the truncated fourth");
    bool identical = collected.size() == frame * 3;
    for (int f = 0; f < 3 && identical; ++f)
        identical = std::memcmp(collected.data() + std::size_t(f) * frame, sent[std::size_t(f)].data(), frame) == 0;
    check(identical, "each frame starts at its marker and is byte for byte the one that was sent");

    const auto metrics = framer->metrics();
    check(metrics.value(QStringLiteral("frames")).toInt() == 3, "the frame count matches");
    check(metrics.value(QStringLiteral("dropped")).toInt() >= 5, "the header in front of the first frame is counted as dropped");
}

void testCrc() {
    std::printf("crc.verify\n");
    const std::size_t size = 64;
    auto build = [&](std::uint8_t seed) {
        std::vector<std::uint8_t> frame(size, seed);
        frame[1] = static_cast<std::uint8_t>(seed * 7);
        const std::uint16_t crc = crc16(frame.data(), size - 2);
        frame[size - 2] = static_cast<std::uint8_t>(crc >> 8);
        frame[size - 1] = static_cast<std::uint8_t>(crc & 0xFF);
        return frame;
    };

    std::vector<std::uint8_t> good = build(0x42);
    std::vector<std::uint8_t> bad = build(0x77);
    bad[5] ^= 0x01;   // a single bit, which is what a raw link actually delivers

    std::vector<std::uint8_t> both = good;
    both.insert(both.end(), bad.begin(), bad.end());

    auto stage = make(QStringLiteral("crc.verify"),
                      QJsonObject{{QStringLiteral("frameBytes"), int(size)}});
    if (!stage) return;
    Buffer out;
    stage->process(bytes(both), out);
    check(out.bytes.size() == size, "only the frame whose CRC matches is passed on");
    check(out.bytes == good, "and it is the frame that was transmitted intact");

    const auto metrics = stage->metrics();
    check(metrics.value(QStringLiteral("passed")).toInt() == 1, "one frame passed");
    check(metrics.value(QStringLiteral("failed")).toInt() == 1, "one frame was rejected");

    auto keep = make(QStringLiteral("crc.verify"),
                     QJsonObject{{QStringLiteral("frameBytes"), int(size)}, {QStringLiteral("drop"), false}});
    if (!keep) return;
    Buffer kept;
    keep->process(bytes(both), kept);
    check(kept.bytes.size() == size * 2, "with drop off the frame is passed on and only counted");
}

void testDecimator() {
    std::printf("fir.decimate\n");
    auto stage = make(QStringLiteral("fir.decimate"),
                      QJsonObject{{QStringLiteral("factor"), 2}, {QStringLiteral("tapsPerPhase"), 16}});
    if (!stage) return;

    // A constant in, a constant out: a decimating filter with unit DC gain must not change the
    // level, and the transient has to settle within the filter's own length.
    std::vector<std::complex<float>> flat(4096, std::complex<float>(1.0f, 0.0f));
    Buffer out;
    stage->process(iq(flat), out);
    check(out.iq.size() == flat.size() / 2, "half the samples come out");
    float tail = 0.0f;
    for (std::size_t i = out.iq.size() - 100; i < out.iq.size(); ++i) tail += out.iq[i].real();
    check(std::abs(tail / 100.0f - 1.0f) < 0.01f, "a constant input keeps its level");

    // A tone below the new Nyquist survives; one that would alias does not.
    auto tone = [](double cyclesPerSample, std::size_t n) {
        std::vector<std::complex<float>> s(n);
        for (std::size_t i = 0; i < n; ++i) {
            const double phase = 2.0 * 3.14159265358979323846 * cyclesPerSample * double(i);
            s[i] = std::complex<float>(static_cast<float>(std::cos(phase)), static_cast<float>(std::sin(phase)));
        }
        return s;
    };
    auto power = [](const std::vector<std::complex<float>>& s) {
        double sum = 0.0;
        for (const auto& z : s) sum += double(z.real()) * z.real() + double(z.imag()) * z.imag();
        return s.empty() ? 0.0 : sum / double(s.size());
    };
    auto low = make(QStringLiteral("fir.decimate"),
                    QJsonObject{{QStringLiteral("factor"), 2}, {QStringLiteral("tapsPerPhase"), 24}});
    auto high = make(QStringLiteral("fir.decimate"),
                     QJsonObject{{QStringLiteral("factor"), 2}, {QStringLiteral("tapsPerPhase"), 24}});
    if (!low || !high) return;
    Buffer passed;
    Buffer folded;
    low->process(iq(tone(0.05, 4096)), passed);
    high->process(iq(tone(0.40, 4096)), folded);
    // 0.40 cycles per input sample is 0.80 after decimation by two: past the new Nyquist.
    const double passPower = power(std::vector<std::complex<float>>(passed.iq.begin() + 200, passed.iq.end()));
    const double stopPower = power(std::vector<std::complex<float>>(folded.iq.begin() + 200, folded.iq.end()));
    check(passPower > 0.5, "a tone inside the new band passes");
    check(stopPower < 0.02, "a tone that would alias is filtered before it is thrown away");
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    auto& registry = nadir::PluginRegistry::instance();
    registry.setSearchPaths({QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"))});
    registry.scan();
    for (const auto& error : registry.loadErrors()) std::printf("  plugin: %s\n", qPrintable(error));

    std::printf("declarations\n");
    struct Declared {
        const char* id;
        Buffer::Kind accepts;
        Buffer::Kind produces;
    };
    const Declared declared[] = {
        {"bits.pack", Buffer::Kind::Bits, Buffer::Kind::Bytes},
        {"bits.unpack", Buffer::Kind::Bytes, Buffer::Kind::Bits},
        {"frames.cadu", Buffer::Kind::Bytes, Buffer::Kind::Bytes},
        {"crc.verify", Buffer::Kind::Bytes, Buffer::Kind::Bytes},
        {"fir.decimate", Buffer::Kind::Iq, Buffer::Kind::Iq},
    };
    for (const auto& d : declared) {
        const auto info = registry.stageInfo(QString::fromLatin1(d.id));
        const bool ok = !info.id.isEmpty() && info.accepts == d.accepts && info.produces == d.produces;
        std::printf("  %-20s %s\n", d.id, ok ? "ok" : "FAIL");
        if (!ok) ++failures;
    }

    testPackUnpack();
    testFramer();
    testCrc();
    testDecimator();

    if (failures == 0) {
        std::printf("\nall checks passed\n");
        return 0;
    }
    std::printf("\n%d check(s) failed\n", failures);
    return 1;
}
