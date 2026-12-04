// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Payloads a pipeline sends to a page.
//
// The interface between a plugin and the application carries these as QVariant, so adding a page
// does not change a virtual table: the topic names live in IHost.h, the types here. A page that
// does not know a topic simply never subscribes.

#include "Types.h"

#include <QByteArray>
#include <QList>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace nadir::sdk {

// ELEKTRO-L GGAK page: the receiver state once per update.
struct GgakStatus {
    int syncState = 0;              // 0 searching, 1 candidate, 2 locked
    double carrierOffsetHz = 0.0;
    double carrierToNoiseDb = 0.0;
    bool carrierFound = false;
    double snrDb = 0.0;
    quint64 goodFrames = 0;
    quint64 badFrames = 0;
    QString outputDir;
};

// A completed observation handed to the image list.
struct Observation {
    QString stamp;
    QStringList paths;
    QString link;
};

// FY-4B / FY-4C HRIT packet page. The engine fills it; a plugin only copies it out.
struct Fy4Snapshot {
    bool configured = false, locked = false;
    double symbolRate = 0, esn0Header = 0, esn0Payload = 0, carrierHz = 0, lockMeasure = 0;
    int modcod = -1;
    quint64 seen = 0, acquisition = 0, fill = 0, decoded = 0, direct = 0, meanPrior = 0, emPrior = 0,
            nullPrior = 0, failed = 0, dropped = 0;
    quint64 tsPackets = 0, nullPackets = 0, crcErrors = 0, sections = 0, sectionCrcErrors = 0, datagrams = 0;
    QString pat, pmt, sdt, sessionDir;
    struct Pid { int pid = 0; quint64 packets = 0; quint64 tsc[4] = {0, 0, 0, 0}; QString role; };
    QList<Pid> pids;
    quint64 mpePayloadScr[4] = {0, 0, 0, 0}, mpeAddrScr[4] = {0, 0, 0, 0};
    QStringList tableIds;                          // "0x3E × 12"
    struct Flow { QString flow; quint64 packets = 0, bytes = 0; double entropy = 0; QString hint; };
    QList<Flow> flows;
    QStringList macs;
    struct Packet { QString time; quint64 frame = 0; int pid = 0; int cc = 0; int tsc = 0; bool pusi = false; QString hex; };
    QList<Packet> recent;                          // newest last, non-null packets only
    // CCSDS layer carried in the UDP datagrams (FY-4B HRIT; empty for FY-4C)
    QString link;                                  // "FY-4C HRIT", "FY-4B HRIT-II"
    quint64 cadus = 0, sourcePackets = 0, hritFiles = 0, keyFiles = 0, clearFiles = 0, partialFiles = 0;
    QStringList vcids, apids;                      // "VCID 1 × 272"
    QStringList hritLog;                           // newest last: file headers seen, files written
};

// FY-2 DOC payload as received, with the sector CRC result, so the page can tell raw bytes from
// integrity-accepted fields.
struct DocPayload {
    QByteArray payload;
    bool crcPassed = false;
};

// The satellite identity block, once enough consecutive DOC records agree.
struct SatelliteIdentity {
    int satelliteId = -1;
    double longitudeDeg = 0.0;
    int confirmations = 0;
    bool confirmed = false;
};

// A validated Calibration-2 block, or a request to clear the page.
struct CalibrationUpdate {
    QByteArray block;
    bool reset = false;
};

// MANAM schedule assembly: progress while groups arrive, the complete text when they have.
struct ManamUpdate {
    int revision = -1;
    int receivedGroups = 0;
    bool complete = false;
    bool reset = false;
    QByteArray scheduleText;
};

// GOES GVAR telemetry: block 0, the documentation consensus and the per-product payloads.
struct GvarTelemetry {
    QByteArray block0;
    QByteArray consensus;
    QVector<int> votes;
    QVector<int> stats;          // window, blocks0, parity ok, bit errors, bits compared
    QVector<int> productInfo;    // five ints per product
    QList<QByteArray> productPayloads;
};

}  // namespace nadir::sdk

Q_DECLARE_METATYPE(nadir::sdk::GgakStatus)
Q_DECLARE_METATYPE(nadir::sdk::Observation)
Q_DECLARE_METATYPE(nadir::sdk::Fy4Snapshot)
Q_DECLARE_METATYPE(nadir::sdk::DocPayload)
Q_DECLARE_METATYPE(nadir::sdk::SatelliteIdentity)
Q_DECLARE_METATYPE(nadir::sdk::CalibrationUpdate)
Q_DECLARE_METATYPE(nadir::sdk::ManamUpdate)
Q_DECLARE_METATYPE(nadir::sdk::GvarTelemetry)
