// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// See Calibration2.h. Moved out of the decoder unchanged so a pipeline plugin can judge a block
// with the same rules the built-in chain uses.

#include "Calibration2.h"

#include "runtime_logger.h"

#include <QCoreApplication>

#include <QFile>
#include <QString>

#include <algorithm>
#include <cmath>

namespace {
quint32 readBigEndian32(const QByteArray& bytes, int offset) {
    return (quint32(static_cast<quint8>(bytes[offset])) << 24) |
           (quint32(static_cast<quint8>(bytes[offset + 1])) << 16) |
           (quint32(static_cast<quint8>(bytes[offset + 2])) << 8) |
           quint32(static_cast<quint8>(bytes[offset + 3]));
}

}  // namespace

namespace nadirstation {

// Parses a Calibration-2 block into the five lookup tables, with no opinion
// about whether the result is usable. The integrity checks live in
// decodeCalibration2() so that loading the reference baseline can reuse this
// without recursively validating itself.
void parseCalibration2Tables(const QByteArray& block, std::array<QVector<float>, 5>& luts) {
    // Layout of the block, in bytes: the VIS table is 64 big-endian knots from offset 256, one every
    // 16 counts; each IR channel is a 1024-entry big-endian table, the four channels 4096 bytes apart
    // from offset 1280.
    constexpr int kVisKnotsAt = 256, kVisKnots = 64, kVisSpacing = 16;
    constexpr int kIrTablesAt = 1280, kIrTableStride = 4096, kTableSize = 1024;

    for (auto& lut : luts) lut.fill(0.0f, kTableSize);

    // VIS: read the knots, then interpolate linearly inside each segment. The first segment and the
    // counts from the last knot upwards are reserved invalids and stay zero.
    std::array<float, kVisKnots> knot{};
    for (int k = 0; k < kVisKnots; ++k)
        knot[static_cast<std::size_t>(k)] = static_cast<float>(readBigEndian32(block, kVisKnotsAt + k * 4)) * 1.0e-8f;
    QVector<float>& vis = luts[0];
    for (int segment = 1; segment < kVisKnots - 1; ++segment) {
        const float from = knot[static_cast<std::size_t>(segment)];
        const float rise = knot[static_cast<std::size_t>(segment) + 1] - from;
        const int base = segment * kVisSpacing;
        vis[base] = from;
        for (int offset = 1; offset < kVisSpacing; ++offset)
            vis[base + offset] = from + rise * (static_cast<float>(offset) / 15.0f);
    }

    // IR channels, wire order IR1..IR4. The tables are sent in reverse count order, so entry n of the
    // wire table is the value for count 1023 - n.
    for (int channel = 0; channel < 4; ++channel) {
        QVector<float>& table = luts[static_cast<std::size_t>(channel) + 1];
        const int start = kIrTablesAt + kIrTableStride * channel;
        for (int count = 0; count < kTableSize; ++count) {
            const int wireIndex = kTableSize - 1 - count;
            table[count] = static_cast<float>(readBigEndian32(block, start + wireIndex * 4)) * 1.0e-3f;
        }
    }
}

// The reference table shipped with the station: a complete, already-verified
// Calibration-2 block (its decoded tables agree with the official NSMC
// CALChannelIR1..IR4 to 7e-06 K). Loaded once and used to check blocks that
// actually arrive over the air.
const std::array<QVector<float>, 5>* referenceCalibrationTables() {
    static std::array<QVector<float>, 5> reference;
    static bool loaded = false;
    static bool usable = false;
    if (!loaded) {
        loaded = true;
        const QString path = QCoreApplication::applicationDirPath() +
            QStringLiteral("/resources/orbits/fy2_calibration2_backup.bin");
        QFile file(path);
        if (file.open(QIODevice::ReadOnly)) {
            const QByteArray block = file.readAll();
            if (block.size() >= 1280 + 4 * 4096) {
                parseCalibration2Tables(block, reference);
                usable = true;
                nadirstation::log::write(QStringLiteral(
                    "FY-2 Calibration-2 reference table loaded from %1").arg(path));
            }
        }
        if (!usable) {
            nadirstation::log::write(QStringLiteral(
                "FY-2 Calibration-2 reference table not available; live tables will "
                "be accepted on their internal consistency alone"));
        }
    }
    return usable ? &reference : nullptr;
}

// Why this is stricter than a range count.
//
// The original test counted how many of the 1024 values fell in 100..500 K and
// rejected the block below 768. A real block received here (hash 7C1993A1,
// seven sessions) carries 26 extreme values -- down to -2.1e6 K -- yet keeps
// 1014..1020 of 1024 in range, so it passed and its damaged table reached the
// products. A count cannot see damage that is sparse and scattered; these tests
// look at the shape of the table and, decisively, at how far it departs from
// the verified reference.
bool decodeCalibration2(const QByteArray& block, std::array<QVector<float>, 5>& luts) {
    constexpr int requiredBytes = 1280 + 4 * 4096;
    if (block.size() < requiredBytes) return false;
    parseCalibration2Tables(block, luts);

    bool ok = true;
    for (int channel = 1; channel < 5 && ok; ++channel) {
        const QVector<float>& table = luts[static_cast<std::size_t>(channel)];
        int valid = 0;
        int outOfRange = 0;
        int descending = 0;
        int bigJumps = 0;
        for (int i = 0; i < table.size(); ++i) {
            const float value = table[i];
            if (!std::isfinite(value)) { ++outOfRange; continue; }
            if (value >= 100.0f && value <= 500.0f) ++valid;
            else ++outOfRange;
            if (i > 0) {
                const float delta = value - table[i - 1];
                if (delta < 0.0f) ++descending;
                if (std::fabs(delta) > 20.0f) ++bigJumps;
            }
        }
        if (valid < 768) {
            nadirstation::log::write(QStringLiteral(
                "Calibration-2 rejected: IR%1 has only %2/1024 values in 100..500 K")
                .arg(channel).arg(valid));
            ok = false;
            break;
        }
        // A genuine table is monotonic in count and smooth. Measured on the
        // healthy reference: 0 descending steps and 0 jumps above 20 K; on the
        // damaged block: 11/54/19/25 descending steps.
        if (descending > 12 || bigJumps > 12) {
            nadirstation::log::write(QStringLiteral(
                "Calibration-2 rejected: IR%1 is not a plausible table "
                "(%2 descending step(s), %3 jump(s) over 20 K, %4 out of range)")
                .arg(channel).arg(descending).arg(bigJumps).arg(outOfRange));
            ok = false;
            break;
        }
        // The decisive test: compare against the verified local reference. The
        // reference's reserved end entries are not temperatures, so they are
        // excluded; everything else must agree closely. This is what makes a
        // low signal-to-noise live capture safe to use.
        if (const auto* reference = referenceCalibrationTables()) {
            const QVector<float>& ref = (*reference)[static_cast<std::size_t>(channel)];
            float worst = 0.0f;
            int worstIndex = -1;
            for (int i = 16; i < 1008; ++i) {
                const float r = ref[i];
                if (!(r >= 100.0f && r <= 500.0f)) continue;
                const float deviation = std::fabs(table[i] - r);
                if (deviation > worst) { worst = deviation; worstIndex = i; }
            }
            if (worstIndex >= 0 && worst > 20.0f) {
                nadirstation::log::write(QStringLiteral(
                    "Calibration-2 rejected: IR%1 deviates from the verified reference "
                    "by %2 K at count %3 (limit 20 K)")
                    .arg(channel).arg(double(worst), 0, 'f', 3).arg(worstIndex));
                ok = false;
                break;
            }
        }
    }
    return ok;
}

} // namespace nadirstation
