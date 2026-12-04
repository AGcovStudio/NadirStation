// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// Finds and loads plugins, and owns them for as long as the application runs.
//
// Qt's QPluginLoader is the mechanism: every plugin is a shared library exporting one QObject that
// also implements IPipelinePlugin, IReceiverPlugin or IStagePlugin. The registry scans a folder,
// checks the ABI number, and keeps the loader alive, so a plugin is never unloaded while one of its
// objects is still in use.
//
// A plugin that fails to load is not fatal: amateurs run this on machines where a driver DLL is
// missing, and the rest of the chain still works. The reason is kept so Settings can show it.

#include <nadir/core/Export.h>

#include <nadir/sdk/IDspStage.h>
#include <nadir/sdk/IPipeline.h>
#include <nadir/sdk/IReceiver.h>

#include <algorithm>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>
#include <memory>

class QPluginLoader;

namespace nadir {

class NADIR_CORE_API PluginRegistry {
public:
    static PluginRegistry& instance();

    // Default: <application dir>/plugins, which is where CMake puts them.
    void setSearchPaths(const QStringList& paths);
    QStringList searchPaths() const { return searchPaths_; }

    // Loads every plugin found. Safe to call twice: already loaded files are skipped.
    void scan();
    // A single file, for a plugin the operator picked in Settings.
    bool loadFile(const QString& path, QString* error = nullptr);

    QList<sdk::PipelineInfo> pipelines() const { return pipelineInfo_; }
    QList<sdk::ReceiverInfo> receivers() const {
        QList<sdk::ReceiverInfo> sorted = receiverInfo_;
        std::sort(sorted.begin(), sorted.end(),
                  [](const sdk::ReceiverInfo& a, const sdk::ReceiverInfo& b) { return a.order < b.order; });
        return sorted;
    }
    // The settings a receiver declared, for the panel to draw. Empty for an unknown id.
    QList<sdk::DeviceField> receiverFields(const QString& id) const { return receiverFields_.value(id); }
    sdk::ReceiverInfo receiverInfo(const QString& id) const;
    QList<sdk::StageInfo> stages() const { return stageInfo_; }
    // The declared contract of one stage, or an empty record when no plugin provides it.
    sdk::StageInfo stageInfo(const QString& id) const { return stageDetails_.value(id); }

    // nullptr when no plugin provides the id. The handle frees the object through the plugin that
    // created it, so a plugin built with a static runtime still gets its own delete.
    class PipelineHandle {
    public:
        PipelineHandle() = default;
        PipelineHandle(sdk::IPipelinePlugin* owner, sdk::IPipeline* pipeline) : owner_(owner), pipeline_(pipeline) {}
        PipelineHandle(PipelineHandle&& other) noexcept { swap(other); }
        PipelineHandle& operator=(PipelineHandle&& other) noexcept { PipelineHandle tmp(std::move(other)); swap(tmp); return *this; }
        ~PipelineHandle() { if (owner_ && pipeline_) owner_->destroyPipeline(pipeline_); }
        explicit operator bool() const { return pipeline_ != nullptr; }
        sdk::IPipeline* get() const { return pipeline_; }
        sdk::IPipeline* operator->() const { return pipeline_; }
    private:
        void swap(PipelineHandle& other) noexcept {
            std::swap(owner_, other.owner_);
            std::swap(pipeline_, other.pipeline_);
        }
        sdk::IPipelinePlugin* owner_ = nullptr;
        sdk::IPipeline* pipeline_ = nullptr;
    };

    class ReceiverHandle {
    public:
        ReceiverHandle() = default;
        ReceiverHandle(sdk::IReceiverPlugin* owner, sdk::IReceiver* receiver) : owner_(owner), receiver_(receiver) {}
        ReceiverHandle(ReceiverHandle&& other) noexcept { swap(other); }
        ReceiverHandle& operator=(ReceiverHandle&& other) noexcept { ReceiverHandle tmp(std::move(other)); swap(tmp); return *this; }
        ~ReceiverHandle() { if (owner_ && receiver_) owner_->destroyReceiver(receiver_); }
        explicit operator bool() const { return receiver_ != nullptr; }
        sdk::IReceiver* get() const { return receiver_; }
        sdk::IReceiver* operator->() const { return receiver_; }
    private:
        void swap(ReceiverHandle& other) noexcept {
            std::swap(owner_, other.owner_);
            std::swap(receiver_, other.receiver_);
        }
        sdk::IReceiverPlugin* owner_ = nullptr;
        sdk::IReceiver* receiver_ = nullptr;
    };

    class StageHandle {
    public:
        StageHandle() = default;
        StageHandle(sdk::IStagePlugin* owner, sdk::IDspStage* stage) : owner_(owner), stage_(stage) {}
        StageHandle(StageHandle&& other) noexcept { swap(other); }
        StageHandle& operator=(StageHandle&& other) noexcept { StageHandle tmp(std::move(other)); swap(tmp); return *this; }
        ~StageHandle() { if (owner_ && stage_) owner_->destroyStage(stage_); }
        explicit operator bool() const { return stage_ != nullptr; }
        sdk::IDspStage* get() const { return stage_; }
        sdk::IDspStage* operator->() const { return stage_; }
    private:
        void swap(StageHandle& other) noexcept {
            std::swap(owner_, other.owner_);
            std::swap(stage_, other.stage_);
        }
        sdk::IStagePlugin* owner_ = nullptr;
        sdk::IDspStage* stage_ = nullptr;
    };

    PipelineHandle createPipeline(const QString& id) const;
    ReceiverHandle createReceiver(const QString& id) const;
    StageHandle createStage(const QString& id) const;

    // "plugins/pipe_fy2.so: built for SDK 2, this is 1" -- shown in Settings, one line each.
    QStringList loadErrors() const { return errors_; }

private:
    PluginRegistry() = default;
    bool adopt(QPluginLoader* loader, const QString& path);
    void addPipelineHooks(sdk::IPipelinePlugin* plugin, QPluginLoader* loader);
    void addReceiverHooks(sdk::IReceiverPlugin* plugin, QPluginLoader* loader);
    void addStageHooks(sdk::IStagePlugin* plugin, QPluginLoader* loader);

    struct PipelineHook { sdk::IPipelinePlugin* plugin = nullptr; QString id; };
    struct ReceiverHook { sdk::IReceiverPlugin* plugin = nullptr; QString id; };
    struct StageHook { sdk::IStagePlugin* plugin = nullptr; QString id; };

    QStringList searchPaths_;
    QStringList scanned_;
    QStringList errors_;
    QList<QPluginLoader*> loaders_;
    QHash<QString, PipelineHook> pipelineHooks_;
    QHash<QString, ReceiverHook> receiverHooks_;
    QHash<QString, StageHook> stageHooks_;
    QList<sdk::PipelineInfo> pipelineInfo_;
    QList<sdk::ReceiverInfo> receiverInfo_;
    QHash<QString, QList<sdk::DeviceField>> receiverFields_;
    QList<sdk::StageInfo> stageInfo_;
    QHash<QString, sdk::StageInfo> stageDetails_;
};

}  // namespace nadir
