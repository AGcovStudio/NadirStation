// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Interface text, kept out of the code.
//
// Every string the operator can see is looked up in lang/<code>.json. The key is the English text
// itself, so a source file stays readable ("Settings", not "settings.title"), a missing key simply
// falls back to English, and a translator only needs the JSON: rewriting a language never rebuilds
// the program.
//
// Text is translated where it is created, not by walking widgets afterwards: a label is built with
// tr_("Settings"), so the call site says which strings are interface and a missing translation is
// visible in the source rather than hidden behind reflection. A language change takes effect on the
// next start, which is what keeps a page from having to re-run its whole construction.

#include <nadir/core/Export.h>

#include <QHash>
#include <QList>
#include <QStringList>
#include <QObject>
#include <QPair>
#include <QString>

namespace nadir {

class NADIR_CORE_API I18n : public QObject {
    Q_OBJECT
public:
    static I18n& instance();

    // Loads en.json as the base layer, then <code>.json over it. `directory` is the folder holding
    // the language files; the format is documented in docs/LANGUAGES.md.
    bool load(const QString& code, const QString& directory);
    void setDirectory(const QString& directory) { directory_ = directory; }
    QString directory() const { return directory_; }

    QString language() const { return code_; }
    // Code and display name of every language file found, sorted by code.
    QList<QPair<QString, QString>> available() const;

    // The translation of `source`, or `source` itself when the current language has no entry.
    QString t(const QString& source) const;


signals:
    void languageChanged(const QString& code);

private:
    I18n();
    QHash<QString, QString> overlay_;   // en.json, consulted before falling back to the source
    QHash<QString, QString> strings_;
    QString code_ = QStringLiteral("en");
    QString directory_;
};

// For a literal at a call site: QStringLiteral cannot be used inside a function argument that also
// needs translating, so this takes the UTF-8 bytes directly.
NADIR_CORE_API QString tr_(const char* source);

// For text that is already a QString -- a plugin's display name, a product title read from a file --
// and therefore cannot use the literal overload. Same lookup, same English fallback.
NADIR_CORE_API QString tr(const QString& source);

}  // namespace nadir
