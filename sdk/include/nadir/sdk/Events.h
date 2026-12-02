// Part of NADIR Station, distributed under the GNU AGPL v3.0. See LICENSE.
#pragma once
// Payloads a pipeline sends to a page.
//
// The interface between a plugin and the application carries these as QVariant, so adding a page
// does not change a virtual table: the topic names live in IHost.h, the types here. A page that
// does not know a topic simply never subscribes.

#include "Types.h"

#include <QByteArray>
#include <QMetaType>
#include <QString>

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

}  // namespace nadir::sdk

Q_DECLARE_METATYPE(nadir::sdk::GgakStatus)
Q_DECLARE_METATYPE(nadir::sdk::Observation)
