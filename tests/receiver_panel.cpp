// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The receive panel, built from what the plugins declare.
//
// This is the check that keeps "a new SDR is a new DLL" true: the Input list has to be the registry's
// order, every declared field has to become a row, and a value has to survive the round trip through
// the widget. If a device's rows were still hard-coded in the window, the row count below would not
// follow fields() any more, and this test is where that shows up first.

#include <nadir/core/PluginRegistry.h>

#include "receiveroptions.h"

#include <QApplication>
#include <QDir>
#include <QGridLayout>
#include <QStringList>
#include <QWidget>

#include <cstdio>

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("  %s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++failures;
}

// The rows go into the panel's own grid. Items, not rows: a grid keeps its row count after a
// widget is taken out, and a checkbox is one item where a labelled field is two.
int rowCount(QGridLayout* grid) { return grid == nullptr ? 0 : grid->count(); }

int expectedItems(const QList<nadir::sdk::DeviceField>& fields) {
    int items = 0;
    for (const auto& field : fields)
        items += field.type == nadir::sdk::DeviceFieldType::Boolean ? 1 : 2;
    return items;
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    auto& registry = nadir::PluginRegistry::instance();
    registry.setSearchPaths({QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"))});
    registry.scan();
    for (const auto& error : registry.loadErrors()) std::printf("  plugin: %s\n", qPrintable(error));

    const auto receivers = registry.receivers();
    check(receivers.size() >= 6, "the five input plugins publish their entries");

    // The order is the one the panel has always shown. A plugin added later sorts after these.
    const QStringList expected{QStringLiteral("pluto"), QStringLiteral("rtlsdr"), QStringLiteral("file"),
                               QStringLiteral("hackrf"), QStringLiteral("pluto-usb"), QStringLiteral("satdump")};
    QStringList actual;
    for (const auto& info : receivers) actual << info.id;
    check(actual.mid(0, expected.size()) == expected, "the Input list keeps its order");

    for (const auto& info : receivers) {
        QWidget host;
        auto* form = new QGridLayout(&host);
        ReceiverOptions options(form);
        options.setReceiver(info.id);
        const auto fields = registry.receiverFields(info.id);
        check(rowCount(form) == expectedItems(fields),
              qPrintable(QStringLiteral("%1: %2 row(s) for %3 declared field(s)")
                             .arg(info.id).arg(rowCount(form)).arg(fields.size())));
        for (const auto& field : fields) {
            check(options.hasField(field.key),
                  qPrintable(QStringLiteral("%1: %2 has a widget").arg(info.id, field.key)));
            check(options.value(field.key).toString() == field.defaultValue.toString(),
                  qPrintable(QStringLiteral("%1: %2 starts at its default").arg(info.id, field.key)));
        }
    }

    // A value typed into a row comes back, and an unknown receiver has nothing to draw.
    {
        QWidget host;
        auto* form = new QGridLayout(&host);
        ReceiverOptions options(form);
        options.setReceiver(QStringLiteral("file"));
        options.setValue(QStringLiteral("path"), QStringLiteral("/tmp/recording.cs16"));
        check(options.textValue(QStringLiteral("path")) == QStringLiteral("/tmp/recording.cs16"),
              "a file path survives the widget");
        // Put it back: the panel stores what it is given, and a test that leaves a path behind
        // makes the next run's default check fail for a reason that has nothing to do with the code.
        options.setValue(QStringLiteral("path"), QString());
        options.setReceiver(QStringLiteral("no-such-receiver"));
        check(rowCount(form) == 0 && !options.hasField(QStringLiteral("path")),
              "an unknown receiver has no rows");
    }

    std::printf(failures == 0 ? "\nall checks passed\n" : "\n%d check(s) failed\n", failures);
    return failures == 0 ? 0 : 1;
}
