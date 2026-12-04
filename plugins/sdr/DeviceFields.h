// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The small builders an SDR plugin uses to describe its panel.
//
// A driver declares what it needs and the host draws it. That is the whole reason a new SDR can be
// a new DLL: without this, every new device meant a new widget, a new settings key and a new branch
// in the main window. With it, the plugin adds a `fields()` that returns four of these.
//
// The label is interface text and goes through NADIR_TEXT, so tools/extract_strings.py finds it and
// the language file can translate it even though the widget is created by the host.

#include <nadir/sdk/IReceiver.h>

namespace nadir::sdr {

inline sdk::DeviceField number(const char* key, const QString& label, double value, double minimum,
                               double maximum, double step, int decimals = 0,
                               const QString& suffix = QString()) {
    sdk::DeviceField field;
    field.key = QString::fromLatin1(key);
    field.label = label;
    field.type = decimals > 0 ? sdk::DeviceFieldType::Decimal : sdk::DeviceFieldType::Integer;
    field.defaultValue = value;
    field.minimum = minimum;
    field.maximum = maximum;
    field.step = step;
    field.decimals = decimals;
    field.suffix = suffix;
    return field;
}

inline sdk::DeviceField flag(const char* key, const QString& label, bool value,
                             const QString& note = QString()) {
    sdk::DeviceField field;
    field.key = QString::fromLatin1(key);
    field.label = label;
    field.type = sdk::DeviceFieldType::Boolean;
    field.defaultValue = value;
    field.note = note;
    return field;
}

inline sdk::DeviceField text(const char* key, const QString& label, const QString& value,
                             const QString& note = QString(), bool secret = false) {
    sdk::DeviceField field;
    field.key = QString::fromLatin1(key);
    field.label = label;
    field.type = sdk::DeviceFieldType::Text;
    field.defaultValue = value;
    field.note = note;
    field.secret = secret;
    return field;
}

inline sdk::DeviceField path(const char* key, const QString& label, const QString& value,
                             const QString& note = QString()) {
    sdk::DeviceField field;
    field.key = QString::fromLatin1(key);
    field.label = label;
    field.type = sdk::DeviceFieldType::FilePath;
    field.defaultValue = value;
    field.note = note;
    return field;
}

// `values` is what the driver receives; `labels` is what the operator reads. Pass the same list
// twice when the values are already readable.
inline sdk::DeviceField choice(const char* key, const QString& label, const QStringList& values,
                               const QStringList& labels, const QString& value,
                               const QString& note = QString()) {
    sdk::DeviceField field;
    field.key = QString::fromLatin1(key);
    field.label = label;
    field.type = sdk::DeviceFieldType::Choice;
    field.defaultValue = value;
    field.options = values;
    field.optionLabels = labels;
    field.note = note;
    return field;
}

// The value of a preference list built as "0,8,16,...,40": the option text and the value are the
// same number, which is what a gain stage wants.
inline QStringList numberedSteps(int first, int last, int step) {
    QStringList out;
    for (int value = first; value <= last; value += step) out << QString::number(value);
    return out;
}

}  // namespace nadir::sdr
