// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The Calibration-2 table: the count-to-kelvin lookup the FY-2 infrared channels need.
//
// It sits in its own translation unit because three things judge the same block -- the receiver
// while it listens, the L1B export, and the verification tool -- and a second copy of the rules
// would drift away from the first.

#include <QByteArray>
#include <QVector>

#include <array>

namespace nadirstation {

// Parses a block into the five lookup tables, with no opinion about whether the result is usable.
// The integrity checks live in decodeCalibration2() so that loading the reference baseline can
// reuse this without recursively validating itself.
void parseCalibration2Tables(const QByteArray& block, std::array<QVector<float>, 5>& luts);

// decodeCalibration2() rejects a block that is malformed, truncated, implausible as a table
// (non-monotonic, or with implausibly large jumps), or that disagrees with the verified reference
// shipped in resources/orbits. The last test is what makes a low signal-to-noise live capture safe
// to use: sparse damage that a range count cannot see shows up as a deviation from the reference.
bool decodeCalibration2(const QByteArray& block, std::array<QVector<float>, 5>& luts);

// The reference tables, or nullptr when the resource is missing. Loaded once.
const std::array<QVector<float>, 5>* referenceCalibrationTables();

}  // namespace nadirstation
