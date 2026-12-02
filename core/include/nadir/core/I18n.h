#pragma once
// Interface text, kept out of the code.
//
// Every string the operator can see is looked up in lang/<code>.json. The key is the English text
// itself, so a source file stays readable ("Settings", not "settings.title"), a missing key simply
// falls back to English, and a translator only needs the JSON: rewriting a language never rebuilds
// the program.
//
// Two entry points on purpose:
//   * t() for text the code composes or creates at run time (status lines, dialogs);
//   * translate()/retranslate() for the static text of a widget tree, which is where most of the
//     interface lives. A widget's English source is remembered on the widget, so switching
//     languages both ways is lossless and does not need a retranslate function in every page.

#include <QHash>
#include <QList>
#include <QObject>
#include <QPair>
#include <QString>

class QWidget;

namespace nadir {

class I18n : public QObject {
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

    // Walks `root` and translates the static text of the widgets inside it.
    void translate(QWidget* root) const;
    // Same walk, for a language change: uses each widget's remembered source instead of its current
    // text, so en -> zh -> en round-trips exactly.
    void retranslate(QWidget* root) const;
    // A widget created after the initial pass (a dialog): translate it, then show it.
    void translateDialog(QWidget* dialog) const;

    // Every translatable string currently visible in `root`, sorted and unique. The application's
    // --dump-ui-strings mode uses it to write the skeleton a translator starts from, so the keys
    // are exactly what the interface shows rather than what a regular expression guessed.
    QStringList collect(QWidget* root) const;

signals:
    void languageChanged(const QString& code);

private:
    I18n();
    void applyWidget(QWidget* widget) const;
    void applyActions(QWidget* root) const;
    QHash<QString, QString> overlay_;   // en.json, consulted before falling back to the source
    QHash<QString, QString> strings_;
    QString code_ = QStringLiteral("en");
    QString directory_;
};

// For a literal at a call site: QStringLiteral cannot be used inside a function argument that also
// needs translating, so this takes the UTF-8 bytes directly.
QString tr_(const char* source);

}  // namespace nadir
