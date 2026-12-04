// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The table the DSP module is assembled from.
//
// Each file in stages/ owns one part of a chain -- filters, timing, carrier, mapping, forward error
// correction, the composite demodulators -- and adds its stages through one of the functions below.
// The plugin itself only concatenates the lists, so a new stage is a class and one push_back in the
// file it belongs to, and this header never has to change.

#include <nadir/sdk/IDspStage.h>

#include <functional>
#include <vector>

namespace nadir::dspstages {

// One stage as the registry sees it: what it declares, and how to make one. The factory is a
// std::function because a few stages are the same class with a different constructor argument
// (interleaver and deinterleaver, BPSK and QPSK demodulator).
struct Entry {
    nadir::sdk::StageInfo info;
    std::function<nadir::sdk::IDspStage*()> create;
};

void addFilters(std::vector<Entry>& entries);
void addTiming(std::vector<Entry>& entries);
void addCarrier(std::vector<Entry>& entries);
void addMapping(std::vector<Entry>& entries);
void addFec(std::vector<Entry>& entries);
void addFraming(std::vector<Entry>& entries);
void addDemodulators(std::vector<Entry>& entries);

}  // namespace nadir::dspstages
