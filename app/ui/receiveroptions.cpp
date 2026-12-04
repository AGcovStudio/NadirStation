// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// See receiveroptions.h.

#include "receiveroptions.h"

#include <nadir/core/I18n.h>
#include <nadir/core/PluginRegistry.h>

#include "uikit.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>

using namespace nadir::sdk;

namespace {
QSettings storedSettings() { return QSettings(QStringLiteral("AGcov"), QStringLiteral("NadirStation")); }

// Where these settings lived before the panel was built from plugin declarations. Read once, so an
// upgrade keeps the gain stages and the server address the operator had set; the new key is written
// from then on.
QString legacyKey(const QString& receiverId, const QString& key) {
    if (receiverId == QLatin1String("hackrf") &&
        (key == QLatin1String("amplifier") || key == QLatin1String("lna") || key == QLatin1String("vga")))
        return QStringLiteral("hackrf/") + key;
    if (receiverId == QLatin1String("satdump") &&
        (key == QLatin1String("host") || key == QLatin1String("port") || key == QLatin1String("device")))
        return QStringLiteral("satdump/") + key;
    return {};
}
}  // namespace

ReceiverOptions::ReceiverOptions(QGridLayout* form, QObject* parent) : QObject(parent), fieldLayout_(form) {
    // Room for the labels is the panel's business: it already gave column 0 to them and column 1
    // the stretch, which is why the rows line up with the Input list above. Our block starts where
    // the panel ends now and stays there: a grid keeps its row count after widgets are taken out,
    // so recomputing it on every rebuild would walk down the panel a row at a time.
    firstRow_ = form != nullptr ? form->rowCount() : 0;
}

void ReceiverOptions::setReceiver(const QString& id) {
    if (id == receiverId_ && !fields_.isEmpty()) return;
    receiverId_ = id;
    rebuild();
}

bool ReceiverOptions::hasField(const QString& key) const {
    for (const auto& field : fields_)
        if (field.key == key) return true;
    return false;
}

QVariant ReceiverOptions::value(const QString& key) const {
    QWidget* w = widgets_.value(key);
    if (w == nullptr) {
        for (const auto& field : fields_)
            if (field.key == key) return stored(field);
        return {};
    }
    if (auto* spin = qobject_cast<QSpinBox*>(w)) return spin->value();
    if (auto* spin = qobject_cast<QDoubleSpinBox*>(w)) return spin->value();
    if (auto* box = qobject_cast<QCheckBox*>(w)) return box->isChecked();
    if (auto* combo = qobject_cast<QComboBox*>(w)) return combo->currentData();
    if (auto* edit = qobject_cast<QLineEdit*>(w)) return edit->text();
    // A path row is a container; its line edit is the value.
    if (auto* edit = w->findChild<QLineEdit*>()) return edit->text();
    return {};
}

QString ReceiverOptions::textValue(const QString& key) const {
    return value(key).toString();
}

void ReceiverOptions::setValue(const QString& key, const QVariant& v) {
    QWidget* w = widgets_.value(key);
    if (w == nullptr) return;
    const QSignalBlocker block(w);
    if (auto* spin = qobject_cast<QSpinBox*>(w)) spin->setValue(v.toInt());
    else if (auto* spin = qobject_cast<QDoubleSpinBox*>(w)) spin->setValue(v.toDouble());
    else if (auto* box = qobject_cast<QCheckBox*>(w)) box->setChecked(v.toBool());
    else if (auto* combo = qobject_cast<QComboBox*>(w)) {
        const int index = combo->findData(v.toString());
        if (index >= 0) combo->setCurrentIndex(index);
    } else if (auto* edit = w->findChild<QLineEdit*>()) edit->setText(v.toString());
    store(key, value(key));
}

void ReceiverOptions::applyTo(ReceiverRequest& request) const {
    for (const auto& field : fields_) request.extras.insert(field.key, value(field.key));
}

void ReceiverOptions::setRunning(bool running) {
    running_ = running;
    for (QWidget* w : widgets_) w->setEnabled(!running);
}

QVariant ReceiverOptions::stored(const DeviceField& field) const {
    QVariant saved = storedSettings().value(QStringLiteral("receiver/%1/%2").arg(receiverId_, field.key));
    if (!saved.isValid()) {
        const QString legacy = legacyKey(receiverId_, field.key);
        if (!legacy.isEmpty()) saved = storedSettings().value(legacy);
    }
    if (saved.isValid()) {
        if (field.type == DeviceFieldType::Choice) {
            const QString text = saved.toString();
            if (field.options.contains(text)) return text;
        } else {
            return saved;
        }
    }
    return field.defaultValue;
}

void ReceiverOptions::store(const QString& key, const QVariant& v) {
    storedSettings().setValue(QStringLiteral("receiver/%1/%2").arg(receiverId_, key), v);
}

QWidget* ReceiverOptions::makeField(const DeviceField& field) {
    const QVariant initial = stored(field);
    const QString key = field.key;

    if (field.type == DeviceFieldType::Boolean) {
        auto* box = new QCheckBox(nadir::tr(field.label));
        box->setChecked(initial.toBool());
        if (!field.note.isEmpty()) box->setToolTip(nadir::tr(field.note));
        connect(box, &QCheckBox::toggled, this, [this, key](bool on) {
            store(key, on);
            emit changed();
        });
        widgets_.insert(key, box);
        return box;
    }

    if (field.type == DeviceFieldType::Integer || field.type == DeviceFieldType::Decimal) {
        QWidget* w = nullptr;
        if (field.type == DeviceFieldType::Integer) {
            auto* spin = new QSpinBox;
            spin->setRange(int(field.minimum), int(field.maximum));
            spin->setSingleStep(int(std::max(1.0, field.step)));
            spin->setValue(initial.toInt());
            if (!field.suffix.isEmpty()) spin->setSuffix(QLatin1Char(' ') + nadir::tr(field.suffix));
            connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, key](int v) {
                store(key, v);
                emit changed();
            });
            w = spin;
        } else {
            auto* spin = new QDoubleSpinBox;
            spin->setRange(field.minimum, field.maximum);
            spin->setDecimals(field.decimals);
            spin->setSingleStep(field.step);
            spin->setValue(initial.toDouble());
            if (!field.suffix.isEmpty()) spin->setSuffix(QLatin1Char(' ') + nadir::tr(field.suffix));
            connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, key](double v) {
                store(key, v);
                emit changed();
            });
            w = spin;
        }
        if (!field.note.isEmpty()) w->setToolTip(nadir::tr(field.note));
        widgets_.insert(key, w);
        return w;
    }

    if (field.type == DeviceFieldType::Choice) {
        auto* combo = new QComboBox;
        for (int i = 0; i < field.options.size(); ++i) {
            const QString shown = i < field.optionLabels.size() ? nadir::tr(field.optionLabels.at(i))
                                                                : field.options.at(i);
            combo->addItem(shown, field.options.at(i));
        }
        const int at = combo->findData(initial.toString());
        combo->setCurrentIndex(at >= 0 ? at : 0);
        if (!field.note.isEmpty()) combo->setToolTip(nadir::tr(field.note));
        connect(combo, &QComboBox::currentIndexChanged, this, [this, key, combo](int) {
            store(key, combo->currentData());
            emit changed();
        });
        widgets_.insert(key, combo);
        return combo;
    }

    if (field.type == DeviceFieldType::FilePath) {
        auto* row = new QWidget;
        auto* lay = new QHBoxLayout(row);
        lay->setContentsMargins(0, 0, 0, 0);
        lay->setSpacing(6);
        auto* edit = new QLineEdit(initial.toString());
        edit->setPlaceholderText(nadir::tr(field.label));
        auto* browse = new QPushButton(QStringLiteral("…"));
        browse->setFixedWidth(34);
        lay->addWidget(edit, 1);
        lay->addWidget(browse);
        if (!field.note.isEmpty()) edit->setToolTip(nadir::tr(field.note));
        connect(edit, &QLineEdit::editingFinished, this, [this, key, edit] {
            store(key, edit->text().trimmed());
            emit changed();
        });
        connect(browse, &QPushButton::clicked, this, [this, edit, field] {
            auto* host = qobject_cast<QWidget*>(parent());
            const QString path = QFileDialog::getOpenFileName(host, nadir::tr_("Select baseband recording"),
                                                              edit->text(),
                                                              nadir::tr_("Baseband (*.wav *.cs16 *.cs8 *.cu8 *.s16 *.s8 *.u8 *.c16 *.c8);;"
                                                                         "WAV (*.wav);;Raw I/Q int16 (*.cs16 *.s16 *.c16);;"
                                                                         "Raw I/Q int8 (*.cs8 *.s8 *.c8);;Raw I/Q uint8 (*.cu8 *.u8);;"
                                                                         "All files (*.*)"));
            if (path.isEmpty()) return;
            edit->setText(path);
            store(field.key, path);
            emit changed();
        });
        widgets_.insert(key, row);
        return row;
    }

    auto* edit = new QLineEdit(initial.toString());
    if (field.secret) edit->setEchoMode(QLineEdit::Password);
    if (!field.note.isEmpty()) edit->setToolTip(nadir::tr(field.note));
    connect(edit, &QLineEdit::editingFinished, this, [this, key, edit] {
        store(key, edit->text().trimmed());
        emit changed();
    });
    widgets_.insert(key, edit);
    return edit;
}

void ReceiverOptions::rebuild() {
    for (QWidget* w : rowWidgets_) {
        fieldLayout_->removeWidget(w);
        w->deleteLater();
    }
    rowWidgets_.clear();
    widgets_.clear();
    fields_ = nadir::PluginRegistry::instance().receiverFields(receiverId_);

    int row = firstRow_;
    for (const auto& field : fields_) {
        QWidget* w = makeField(field);
        if (field.type == DeviceFieldType::Boolean) {
            fieldLayout_->addWidget(w, row, 0, 1, 2);
            rowWidgets_ << w;
        } else {
            auto* caption = nadirstation::ui::label(nadir::tr(field.label), "FieldLabel");
            fieldLayout_->addWidget(caption, row, 0, Qt::AlignVCenter);
            fieldLayout_->addWidget(w, row, 1);
            rowWidgets_ << caption << w;
        }
        ++row;
    }
    setRunning(running_);
}
