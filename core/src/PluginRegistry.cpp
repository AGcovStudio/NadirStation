// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include <nadir/core/PluginRegistry.h>

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QPluginLoader>
#include <QJsonObject>

namespace nadir {

PluginRegistry& PluginRegistry::instance() {
    static PluginRegistry registry;
    return registry;
}

void PluginRegistry::setSearchPaths(const QStringList& paths) {
    searchPaths_ = paths;
}

void PluginRegistry::scan() {
    if (searchPaths_.isEmpty()) {
        searchPaths_.append(QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("plugins")));
    }
    const QStringList filters =
#ifdef Q_OS_WIN
        {QStringLiteral("*.dll")};
#elif defined(Q_OS_MACOS)
        {QStringLiteral("*.dylib")};
#else
        {QStringLiteral("*.so")};
#endif

    for (const auto& path : searchPaths_) {
        QDir dir(path);
        if (!dir.exists()) continue;
        for (const auto& entry : dir.entryInfoList(filters, QDir::Files, QDir::Name)) {
            const auto file = entry.absoluteFilePath();
            if (scanned_.contains(file)) continue;
            scanned_.append(file);
            loadFile(file);
        }
    }
}

bool PluginRegistry::loadFile(const QString& path, QString* error) {
    auto* loader = new QPluginLoader(path);
    // Keep the plugin loaded even when no object of it is alive: a pipeline is created and destroyed
    // per reception, and reloading the library between passes costs seconds on a spinning disk.
    loader->setLoadHints(QLibrary::PreventUnloadHint);

    const auto instance = loader->instance();
    if (!instance) {
        const auto why = QStringLiteral("%1: %2").arg(QFileInfo(path).fileName(), loader->errorString());
        errors_.append(why);
        if (error) *error = why;
        delete loader;
        return false;
    }

    if (adopt(loader, path)) {
        loaders_.append(loader);
        return true;
    }

    const auto why = QStringLiteral("%1: not a Nadir Station plugin").arg(QFileInfo(path).fileName());
    errors_.append(why);
    if (error) *error = why;
    loader->unload();
    delete loader;
    return false;
}

bool PluginRegistry::adopt(QPluginLoader* loader, const QString& path) {
    QObject* instance = loader->instance();
    bool adopted = false;

    const auto checkAbi = [path, this](int abi, const char* kind) {
        if (abi == sdk::kAbiVersion) return true;
        errors_.append(QStringLiteral("%1: %2 built for SDK %3, this build speaks %4")
                           .arg(QFileInfo(path).fileName(), QString::fromLatin1(kind))
                           .arg(abi).arg(sdk::kAbiVersion));
        return false;
    };

    if (auto* pipelines = qobject_cast<sdk::IPipelinePlugin*>(instance)) {
        if (!checkAbi(pipelines->abiVersion(), "pipeline")) return false;
        addPipelineHooks(pipelines, loader);
        adopted = true;
    }
    if (auto* receivers = qobject_cast<sdk::IReceiverPlugin*>(instance)) {
        if (!checkAbi(receivers->abiVersion(), "receiver")) return false;
        addReceiverHooks(receivers, loader);
        adopted = true;
    }
    if (auto* stages = qobject_cast<sdk::IStagePlugin*>(instance)) {
        if (!checkAbi(stages->abiVersion(), "stage")) return false;
        addStageHooks(stages, loader);
        adopted = true;
    }
    return adopted;
}

void PluginRegistry::addPipelineHooks(sdk::IPipelinePlugin* plugin, QPluginLoader*) {
    for (const auto& info : plugin->pipelines()) {
        if (pipelineHooks_.contains(info.id)) {
            errors_.append(QStringLiteral("pipeline %1: already provided, %2 ignored").arg(info.id, info.name));
            continue;
        }
        pipelineHooks_.insert(info.id, PipelineHook{plugin, info.id});
        pipelineInfo_.append(info);
    }
}

void PluginRegistry::addReceiverHooks(sdk::IReceiverPlugin* plugin, QPluginLoader*) {
    for (const auto& info : plugin->receivers()) {
        if (receiverHooks_.contains(info.id)) {
            errors_.append(QStringLiteral("receiver %1: already provided, %2 ignored").arg(info.id, info.name));
            continue;
        }
        receiverHooks_.insert(info.id, ReceiverHook{plugin, info.id});
        receiverInfo_.append(info);
        receiverFields_.insert(info.id, plugin->fields(info.id));
    }
}

void PluginRegistry::addStageHooks(sdk::IStagePlugin* plugin, QPluginLoader*) {
    for (const auto& info : plugin->stages()) {
        // Last one wins on purpose: a separate stage plugin is how a replacement for a stage the
        // DSP library already provides gets loaded.
        stageHooks_.insert(info.id, StageHook{plugin, info.id});
        stageDetails_.insert(info.id, info);
        bool replaced = false;
        for (auto& existing : stageInfo_) {
            if (existing.id == info.id) { existing = info; replaced = true; break; }
        }
        if (!replaced) stageInfo_.append(info);
    }
}

PluginRegistry::PipelineHandle PluginRegistry::createPipeline(const QString& id) const {
    const auto hook = pipelineHooks_.constFind(id);
    if (hook == pipelineHooks_.constEnd()) return {};
    auto* pipeline = hook->plugin->createPipeline(hook->id);
    if (!pipeline) return {};
    return PipelineHandle(hook->plugin, pipeline);
}

sdk::ReceiverInfo PluginRegistry::receiverInfo(const QString& id) const {
    for (const auto& info : receiverInfo_)
        if (info.id == id) return info;
    return {};
}

PluginRegistry::ReceiverHandle PluginRegistry::createReceiver(const QString& id) const {
    const auto hook = receiverHooks_.constFind(id);
    if (hook == receiverHooks_.constEnd()) return {};
    auto* receiver = hook->plugin->createReceiver(hook->id);
    if (!receiver) return {};
    return ReceiverHandle(hook->plugin, receiver);
}

PluginRegistry::StageHandle PluginRegistry::createStage(const QString& id) const {
    const auto hook = stageHooks_.constFind(id);
    if (hook == stageHooks_.constEnd()) return {};
    auto* stage = hook->plugin->createStage(hook->id);
    if (!stage) return {};
    return StageHandle(hook->plugin, stage);
}

}  // namespace nadir
