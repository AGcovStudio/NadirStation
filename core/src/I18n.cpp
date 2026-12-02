#include <nadir/core/I18n.h>

#include <QAbstractButton>
#include <QAction>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGroupBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QTabWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QWidget>
#include <algorithm>
#include <functional>

namespace nadir {

namespace {

// Where a widget's English source and the text we last set are kept. The pair is what makes the
// round trip work: when the current text is still the one we wrote, the stored source is the truth;
// when the application has changed it since, the new text is the new source.
constexpr auto kSourceProperty = "_nadir_i18n_src";
constexpr auto kAppliedProperty = "_nadir_i18n_dst";

// Combo box items cannot carry properties, so the same pair is kept in two item-data roles.
constexpr int kItemSourceRole = Qt::UserRole + 989;
constexpr int kItemAppliedRole = Qt::UserRole + 988;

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
        for (auto it = strings.begin(); it != strings.end(); ++it)
            overlay_.insert(it.key(), it.value().toString());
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

void I18n::applyWidget(QWidget* widget) const {
    if (!widget) return;

    const auto applyText = [this, widget](const char* property, const QString& current,
                                          const std::function<void(const QString&)>& set) {
        if (current.isEmpty()) return;
        const QByteArray sourceKey = QByteArray(kSourceProperty) + property;
        const QByteArray appliedKey = QByteArray(kAppliedProperty) + property;
        const auto applied = widget->property(appliedKey.constData()).toString();
        QString source = widget->property(sourceKey.constData()).toString();
        // A text the application replaced since our last pass is a new source, not a stale one.
        if (source.isEmpty() || (!applied.isEmpty() && current != applied)) source = current;
        const auto translated = t(source);
        if (translated == source && applied.isEmpty()) return;   // nothing to do, nothing to store
        if (translated != current) set(translated);
        widget->setProperty(sourceKey.constData(), source);
        widget->setProperty(appliedKey.constData(), translated);
    };

    applyText("title", widget->windowTitle(), [widget](const QString& text) { widget->setWindowTitle(text); });

    if (auto* label = qobject_cast<QLabel*>(widget)) {
        applyText("text", label->text(), [label](const QString& text) { label->setText(text); });
    }
    if (auto* button = qobject_cast<QAbstractButton*>(widget)) {
        applyText("text", button->text(), [button](const QString& text) { button->setText(text); });
    }
    if (auto* group = qobject_cast<QGroupBox*>(widget)) {
        applyText("title", group->title(), [group](const QString& text) { group->setTitle(text); });
    }
    if (auto* edit = qobject_cast<QLineEdit*>(widget)) {
        applyText("placeholder", edit->placeholderText(),
                  [edit](const QString& text) { edit->setPlaceholderText(text); });
    }
    if (auto* tabs = qobject_cast<QTabWidget*>(widget)) {
        for (int i = 0; i < tabs->count(); ++i) {
            const auto current = tabs->tabText(i);
            const auto key = QStringLiteral("tab%1").arg(i);
            const auto applied = tabs->property((kAppliedProperty + key.toLatin1()).constData()).toString();
            QString source = tabs->property((kSourceProperty + key.toLatin1()).constData()).toString();
            if (source.isEmpty() || (!applied.isEmpty() && current != applied)) source = current;
            const auto translated = t(source);
            if (translated != current) tabs->setTabText(i, translated);
            tabs->setProperty((kSourceProperty + key.toLatin1()).constData(), source);
            tabs->setProperty((kAppliedProperty + key.toLatin1()).constData(), translated);
        }
    }
    if (auto* combo = qobject_cast<QComboBox*>(widget)) {
        for (int i = 0; i < combo->count(); ++i) {
            const auto current = combo->itemText(i);
            if (current.isEmpty()) continue;
            QString source = combo->itemData(i, kItemSourceRole).toString();
            const auto applied = combo->itemData(i, kItemAppliedRole).toString();
            if (source.isEmpty() || (!applied.isEmpty() && current != applied)) source = current;
            const auto translated = t(source);
            if (translated != current) combo->setItemText(i, translated);
            combo->setItemData(i, source, kItemSourceRole);
            combo->setItemData(i, translated, kItemAppliedRole);
        }
    }
    if (auto* table = qobject_cast<QTableWidget*>(widget)) {
        for (int column = 0; column < table->columnCount(); ++column) {
            auto* item = table->horizontalHeaderItem(column);
            if (!item) continue;
            const auto current = item->text();
            const auto translated = t(current);
            if (translated != current) item->setText(translated);
        }
    }
    if (auto* tree = qobject_cast<QTreeWidget*>(widget)) {
        auto* header = tree->headerItem();
        if (!header) return;
        for (int column = 0; column < tree->columnCount(); ++column) {
            const auto current = header->text(column);
            const auto translated = t(current);
            if (translated != current) header->setText(column, translated);
        }
    }
}

void I18n::applyActions(QWidget* root) const {
    if (!root) return;
    for (auto* action : root->findChildren<QAction*>()) {
        const auto text = action->text();
        if (text.isEmpty()) continue;
        // Menu text may carry a mnemonic and an accelerator ("&Open...\tCtrl+O"); translate only
        // the visible part and put the rest back untouched.
        auto visible = text;
        QString suffix;
        const int tab = visible.indexOf(QLatin1Char('\t'));
        if (tab >= 0) {
            suffix = visible.mid(tab);
            visible = visible.left(tab);
        }
        const auto translated = t(visible);
        if (translated != visible) action->setText(translated + suffix);
    }
}

void I18n::translate(QWidget* root) const {
    if (!root) return;
    applyWidget(root);
    for (auto* child : root->findChildren<QWidget*>()) applyWidget(child);
    applyActions(root);
}

void I18n::retranslate(QWidget* root) const {
    // The difference from translate() is inside applyWidget(): with a stored source and a stored
    // applied text the walk restores the source's translation whatever the current language is.
    translate(root);
}

void I18n::translateDialog(QWidget* dialog) const {
    if (!dialog) return;
    translate(dialog);
    // A dialog is usually sized before its text is translated; ask for a re-layout so the longer
    // language fits.
    dialog->adjustSize();
}

QStringList I18n::collect(QWidget* root) const {
    QStringList out;
    if (!root) return out;

    const auto add = [&out](const QString& text) {
        if (text.trimmed().isEmpty()) return;
        // A value that is only a number, a time or a path is data, not interface: translating it
        // would produce a key nobody can maintain and a lookup that never hits.
        // Require one run of at least three letters: "12 dB", "1687.500 MHz" and a timestamp are
        // data that happens to contain letters, and a translator cannot maintain them.
        int run = 0, longest = 0;
        for (const QChar c : text) {
            run = c.isLetter() ? run + 1 : 0;
            longest = std::max(longest, run);
        }
        if (longest < 3) return;
        if (!out.contains(text)) out.append(text);
    };

    const auto walk = [&add](QWidget* widget) {
        if (!widget) return;
        add(widget->windowTitle());
        if (auto* label = qobject_cast<QLabel*>(widget)) add(label->text());
        if (auto* button = qobject_cast<QAbstractButton*>(widget)) add(button->text());
        if (auto* group = qobject_cast<QGroupBox*>(widget)) add(group->title());
        if (auto* edit = qobject_cast<QLineEdit*>(widget)) add(edit->placeholderText());
        if (auto* tabs = qobject_cast<QTabWidget*>(widget)) {
            for (int i = 0; i < tabs->count(); ++i) add(tabs->tabText(i));
        }
        if (auto* combo = qobject_cast<QComboBox*>(widget)) {
            for (int i = 0; i < combo->count(); ++i) add(combo->itemText(i));
        }
        if (auto* table = qobject_cast<QTableWidget*>(widget)) {
            for (int c = 0; c < table->columnCount(); ++c)
                if (auto* item = table->horizontalHeaderItem(c)) add(item->text());
        }
        if (auto* tree = qobject_cast<QTreeWidget*>(widget)) {
            if (auto* header = tree->headerItem())
                for (int c = 0; c < tree->columnCount(); ++c) add(header->text(c));
        }
    };

    walk(root);
    for (auto* child : root->findChildren<QWidget*>()) walk(child);
    for (auto* action : root->findChildren<QAction*>()) {
        auto text = action->text();
        const int tab = text.indexOf(QLatin1Char('\t'));
        if (tab >= 0) text = text.left(tab);
        add(text);
    }
    out.sort(Qt::CaseInsensitive);
    return out;
}

}  // namespace nadir
