#pragma once

#include "passpredict.h"

#include <QDateTime>
#include <QStringList>

namespace nadirstation::polar {

class Imager;

struct MetopOrbit {
    pass::TleEntry tle;
    double epochUnix = 0.0;
    QString source;
    QString message;

    bool valid() const { return epochUnix > 0.0; }
};

// Select the matching TLE nearest the observation time. A user-selected file takes precedence.
MetopOrbit findMetopOrbit(int spacecraftId, const QDateTime& observation,
                          const QString& caduPath = {}, const QString& tlePath = {});
QStringList saveMetopAvhrrMaps(const Imager& imager, const MetopOrbit& orbit,
                              const QString& dir, const QString& mapsDir, QString& report);

}  // namespace nadirstation::polar
