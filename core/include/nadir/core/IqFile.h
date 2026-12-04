// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// What a recording says about itself.
//
// These helpers used to be static members of the WAV receiver. Reading a recording is now the job
// of a plugin, but the application still has to name a file's format and read its sample rate in
// the file picker and the status line, so the shared knowledge lives here and both sides call it.

#include <QString>

namespace nadir::iqfile {

enum class Format { Wav, CS16, CS8, CU8 };

// From the file name; anything without a raw I/Q extension is read as WAV.
Format formatForPath(const QString& path);
const char* formatName(Format format);
bool isRawIq(const QString& path);

// A "<name>.txt" sidecar with a "rate <Hz>" field, or a rate with its unit in the file name
// ("..._2500000SPS_...", "2.5MSPS"). 0 when neither says.
double rateFromSidecar(const QString& path);
double rateFromName(const QString& path);

// Width of the strongest signal in a raw recording, in Hz, from the 10-90 % points of its power
// above the noise floor. 0 when it cannot be measured. Used to tell ELEKTRO-L LRIT (about 0.3 MHz)
// from HRIT (about 1.15 MHz), which share 1691 MHz.
double occupiedBandwidthHz(const QString& path, double sampleRate);

}  // namespace nadir::iqfile
