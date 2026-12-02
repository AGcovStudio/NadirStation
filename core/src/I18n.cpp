// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include <nadir/core/I18n.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>

namespace nadir {

namespace {

QString metaName(const QJsonObject& root, const QString& fallback) {
    const auto meta = root.value(QStringLiteral("$meta")).toObject();
    const auto name = meta.value(QStringLiteral("name")).toString();
    return name.isEmpty() ? fallback : name;
}

}  // namespace

I18n::I18n() = default;

I18n& I18n::instance() {
    static I18n singleton;
    return singleton;
}

QString tr_(const char* source) {
    return I18n::instance().t(QString::fromUtf8(source));
}

QString tr(const QString& source) {
    return I18n::instance().t(source);
}

bool I18n::load(const QString& code, const QString& directory) {
    if (!directory.isEmpty()) directory_ = directory;
    if (directory_.isEmpty()) return false;

    overlay_.clear();
    strings_.clear();
    code_ = code.isEmpty() ? QStringLiteral("en") : code;

    const auto readFile = [this](const QString& path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) return QJsonObject{};
        const auto doc = QJsonDocument::fromJson(file.readAll());
        return doc.object();
    };

    // English first: it may reword a source string without touching code, and a language file is
    // allowed to translate only part of the interface.
    const QString base = QDir(directory_).filePath(QStringLiteral("en.json"));
    if (QFileInfo::exists(base)) {
        const auto root = readFile(base);
        const auto strings = root.value(QStringLiteral("strings")).toObject();
        for (auto it = strings.begin(); it != strings.end(); ++it) {
            // An empty value is a placeholder from the extraction tool, not a translation.
            const auto value = it.value().toString();
            if (!value.isEmpty()) overlay_.insert(it.key(), value);
        }
    }

    if (code_ != QStringLiteral("en")) {
        const QString path = QDir(directory_).filePath(code_ + QStringLiteral(".json"));
        if (!QFileInfo::exists(path)) {
            // Keep the code so a later save writes to the file the operator asked for, but run on
            // English rather than on a half-loaded mixture.
            emit languageChanged(code_);
            return false;
        }
        const auto root = readFile(path);
        const auto strings = root.value(QStringLiteral("strings")).toObject();
        for (auto it = strings.begin(); it != strings.end(); ++it) {
            const auto value = it.value().toString();
            if (!value.isEmpty()) strings_.insert(it.key(), value);
        }
    }

    emit languageChanged(code_);
    return true;
}

QList<QPair<QString, QString>> I18n::available() const {
    QList<QPair<QString, QString>> out;
    QDir dir(directory_);
    for (const auto& entry : dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
        QFile file(entry.absoluteFilePath());
        if (!file.open(QIODevice::ReadOnly)) continue;
        const auto root = QJsonDocument::fromJson(file.readAll()).object();
        const auto stem = entry.completeBaseName();
        out.append({stem, metaName(root, stem)});
    }
    return out;
}

QString I18n::t(const QString& source) const {
    if (source.isEmpty()) return source;
    const auto hit = strings_.constFind(source);
    if (hit != strings_.constEnd()) return hit.value();
    const auto base = overlay_.constFind(source);
    if (base != overlay_.constEnd()) return base.value();
    return source;
}

}  // namespace nadir
