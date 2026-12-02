#pragma once

#include <QCoreApplication>
#include <QDir>
#include <QStandardPaths>

namespace nadirstation {

inline QString defaultDataRoot() {
#ifdef Q_OS_WIN
    const QString parent = QCoreApplication::applicationDirPath();
#else
    const QString parent = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
#endif
    return QDir(parent).filePath(QStringLiteral("NadirStationDATA"));
}

inline QString observationDataRoot(const QString& configured) {
    if (configured.isEmpty()) return defaultDataRoot();
    const QString path = QDir::cleanPath(configured);
    const QDir appDir(QCoreApplication::applicationDirPath());
    for (const QString& oldName : {QStringLiteral("FY2_DATA"), QStringLiteral("NadirStation_DATA"),
                                   QStringLiteral("MGAS_DATA")}) {
#ifdef Q_OS_WIN
        if (path.compare(appDir.filePath(oldName), Qt::CaseInsensitive) == 0) return defaultDataRoot();
#else
        if (path == appDir.filePath(oldName)) return defaultDataRoot();
#endif
    }
    return path;
}

}  // namespace nadirstation
