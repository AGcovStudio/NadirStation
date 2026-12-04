// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The DSP module itself.
//
// It holds no stage of its own: it concatenates the tables from stages/ and answers the host. The
// split exists because one file with every stage in it stops being readable at about the size this
// module reached, and because the registration line belongs next to the class it registers.

#include "StageRegistry.h"

#include <nadir/sdk/Types.h>

#include <QObject>

#include <vector>

class DspStagePlugin final : public QObject, public nadir::sdk::IStagePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.stage/1.0")
    Q_INTERFACES(nadir::sdk::IStagePlugin)
public:
    DspStagePlugin() {
        nadir::dspstages::addFilters(entries_);
        nadir::dspstages::addTiming(entries_);
        nadir::dspstages::addCarrier(entries_);
        nadir::dspstages::addMapping(entries_);
        nadir::dspstages::addFec(entries_);
        nadir::dspstages::addFraming(entries_);
        nadir::dspstages::addDemodulators(entries_);
    }

    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::StageInfo> stages() const override {
        QList<nadir::sdk::StageInfo> list;
        list.reserve(static_cast<qsizetype>(entries_.size()));
        for (const auto& entry : entries_) list.append(entry.info);
        return list;
    }

    nadir::sdk::IDspStage* createStage(const QString& id) override {
        // Last registration wins, which is how a separate plugin replaces one stage: the registry
        // keeps the entry it was given last and this loop finds the same one.
        nadir::sdk::IDspStage* made = nullptr;
        for (const auto& entry : entries_) {
            if (entry.info.id == id) made = entry.create();
        }
        return made;
    }

    void destroyStage(nadir::sdk::IDspStage* stage) override { delete stage; }

private:
    std::vector<nadir::dspstages::Entry> entries_;
};

#include "DspPlugin.moc"
