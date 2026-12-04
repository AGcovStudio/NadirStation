// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// What the Decoder page shows: one snapshot of a receive chain, stage by stage.
//
// The pipeline builds this on its own thread about four times a second and hands it to the host as
// the payload of topic::kDiagnostics. Formatting happens where the numbers are known, so the page
// only draws. Every stage carries a health, a headline value, one number for its sparkline, the
// counters for the loss funnel, and a list of named metrics.

#include <QMetaType>
#include <QString>
#include <QVector>
#include <algorithm>
#include <cmath>

namespace nadir::sdk::diag {

enum Health : int { Idle = 0, Ok = 1, Warn = 2, Error = 3 };

struct Metric {
    QString name;
    QString value;
    int health = Idle;
    QString tip;        // optional: what the number means or what to check
};

struct Stage {
    QString key;        // stable id: iq, carrier, demod, sync, fec, data, product
    QString title;      // "Frame sync"
    QString detail;     // what this stage is on this link: "CCSDS ASM 1ACFFC1D"
    int health = Idle;
    QString headline;   // the big value on the node
    QString caption;    // what the headline is
    double spark = std::nan("");   // one value per snapshot for the sparkline (NaN = gap)
    QString sparkUnit;
    // Loss funnel: units that passed this stage and units it threw away, cumulative since the start.
    double passed = -1.0;
    double rejected = -1.0;
    QString unit;       // "frames", "CADUs", "lines"
    QString why;        // one sentence: why it has this colour, what to look at
    QVector<Metric> metrics;
};

struct Snapshot {
    QString link;       // "GK-2A LRIT"
    QString chain;      // "BPSK 128 ksym/s · r=1/2 Viterbi · RS(255,223) · CCSDS packets"
    qint64 ms = 0;      // wall clock, ms since epoch
    double streamSeconds = 0.0;   // signal time processed since the pipeline started
    QVector<Stage> stages;
};

inline int worst(int a, int b) { return std::max(a, b); }

}  // namespace nadir::sdk::diag

Q_DECLARE_METATYPE(nadir::sdk::diag::Snapshot)
