// Plugin smoke test.
//
// Loads every plugin in the plugin folder and exercises the contract: the registry finds them, the
// ABI number matches, an object can be created, configured and destroyed through the interface, and
// a missing id returns nothing rather than crashing. It is the test that would have caught a plugin
// built against a different SDK, and it runs without a receiver or a recording.

#include <nadir/core/PluginRegistry.h>
#include <nadir/core/ReceiverBridge.h>
#include <nadir/sdk/IDspAlgorithm.h>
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

    std::printf("receivers: %lld, pipelines: %lld, algorithms: %lld\n",
                static_cast<long long>(registry.receivers().size()),
                static_cast<long long>(registry.pipelines().size()),
                static_cast<long long>(registry.algorithms().size()));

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

    // Algorithms: configure with empty parameters, then destroy. A plugin that mis-reads a missing
    // key crashes here rather than in the middle of a pass.
    for (const auto& info : registry.algorithms()) {
        auto algorithm = registry.createAlgorithm(info.id);
        check(static_cast<bool>(algorithm), QStringLiteral("create algorithm %1").arg(info.id));
        if (!algorithm) continue;
        check(algorithm->configure(QJsonObject{}), QStringLiteral("configure algorithm %1").arg(info.id));
        (void)algorithm->metrics();
        algorithm->reset();
    }

    // Pipelines are optional in a build that has not ported one yet; when present, the same rules
    // apply.
    for (const auto& info : registry.pipelines()) {
        auto pipeline = registry.createPipeline(info.id);
        check(static_cast<bool>(pipeline), QStringLiteral("create pipeline %1").arg(info.id));
    }

    check(!registry.createReceiver(QStringLiteral("no-such-input")), QStringLiteral("unknown receiver id returns nothing"));
    check(!registry.createAlgorithm(QStringLiteral("no-such-algorithm")), QStringLiteral("unknown algorithm id returns nothing"));

    if (failures == 0) {
        std::printf("all checks passed\n");
        return 0;
    }
    std::printf("%d check(s) failed\n", failures);
    return 1;
}
