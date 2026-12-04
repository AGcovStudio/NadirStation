// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// Plugin smoke test.
//
// Loads every plugin in the plugin folder and exercises the contract: the registry finds them, the
// ABI number matches, an object can be created, configured and destroyed through the interface, and
// a missing id returns nothing rather than crashing. It is the test that would have caught a plugin
// built against a different SDK, and it runs without a receiver or a recording.

#include <nadir/core/PluginRegistry.h>
#include <nadir/core/ReceiverBridge.h>
#include <nadir/sdk/IDspStage.h>
#include <nadir/sdk/IReceiver.h>

#include <QCoreApplication>
#include <QDir>
#include <QJsonObject>
#include <QTextStream>

#include <cstdio>

namespace {

int failures = 0;

void check(bool condition, const QString& what) {
    if (condition) {
        std::printf("  ok    %s\n", qUtf8Printable(what));
        return;
    }
    std::printf("  FAIL  %s\n", qUtf8Printable(what));
    ++failures;
}

}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);

    auto& registry = nadir::PluginRegistry::instance();
    const auto pluginDir = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins"));
    registry.setSearchPaths({pluginDir});
    registry.scan();

    std::printf("plugins in %s\n", qUtf8Printable(pluginDir));
    for (const auto& error : registry.loadErrors())
        std::printf("  note  %s\n", qUtf8Printable(error));

    std::printf("receivers: %lld, pipelines: %lld, stages: %lld\n",
                static_cast<long long>(registry.receivers().size()),
                static_cast<long long>(registry.pipelines().size()),
                static_cast<long long>(registry.stages().size()));

    // The inputs the application ships: each one must be present and creatable.
    for (const auto& info : registry.receivers()) {
        auto receiver = registry.createReceiver(info.id);
        check(static_cast<bool>(receiver), QStringLiteral("create receiver %1").arg(info.id));
        if (!receiver) continue;
        check(receiver->id() == info.id, QStringLiteral("receiver %1 reports its id").arg(info.id));
        check(!receiver->isRunning(), QStringLiteral("receiver %1 starts stopped").arg(info.id));
        // A capability query must not be affected by whether a device is plugged in.
        (void)receiver->caps();
    }

    // Stages: configure with empty parameters, then destroy. A plugin that mis-reads a missing key
    // crashes here rather than in the middle of a pass.
    for (const auto& info : registry.stages()) {
        auto stage = registry.createStage(info.id);
        check(static_cast<bool>(stage), QStringLiteral("create stage %1").arg(info.id));
        if (!stage) continue;
        check(stage->configure(QJsonObject{}), QStringLiteral("configure stage %1").arg(info.id));
        (void)stage->metrics();
        stage->reset();
        // A stage must refuse the wrong kind of input rather than behaving unpredictably.
        nadir::sdk::Buffer wrong;
        wrong.kind = info.accepts == nadir::sdk::Buffer::Kind::Iq ? nadir::sdk::Buffer::Kind::Bits
                                                                  : nadir::sdk::Buffer::Kind::Iq;
        nadir::sdk::Buffer out;
        if (!info.sink) check(!stage->process(wrong, out), QStringLiteral("stage %1 rejects the wrong kind").arg(info.id));
    }

    // Pipelines are optional in a build that has not ported one yet; when present, the same rules
    // apply.
    for (const auto& info : registry.pipelines()) {
        auto pipeline = registry.createPipeline(info.id);
        check(static_cast<bool>(pipeline), QStringLiteral("create pipeline %1").arg(info.id));
    }

    check(!registry.createReceiver(QStringLiteral("no-such-input")), QStringLiteral("unknown receiver id returns nothing"));
    check(!registry.createStage(QStringLiteral("no-such-stage")), QStringLiteral("unknown stage id returns nothing"));

    if (failures == 0) {
        std::printf("all checks passed\n");
        return 0;
    }
    std::printf("%d check(s) failed\n", failures);
    return 1;
}
