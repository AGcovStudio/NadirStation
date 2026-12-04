// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// A receive chain described as data.
//
// When a downlink is a plain sequence of well-known stages -- filter, carrier loop, timing, decoder
// -- there is no reason for it to be code: the chain is a JSON file naming the stages in order. A
// downlink that needs its own bookkeeping (frame sync with a scrambler, product assembly, a rescue
// path) stays a plugin, because pretending that is "just wiring" would produce a worse version of
// the same code.
//
// The file:
//
//   {
//     "id": "lrit-bpsk",
//     "name": "LRIT BPSK chain",
//     "note": "BPSK 128 kbaud, rate-1/2 K=7",
//     "match": { "satellite": "GK-2A", "symbolRate": 128000 },
//     "stages": [
//       { "id": "fir.rrc",     "params": { "alpha": 0.5, "span": 8 } },
//       { "id": "agc.power",   "params": {} },
//       { "id": "timing.gardner", "params": { "samplesPerSymbol": 4 } },
//       { "id": "costas.bpsk", "params": { "loopBandwidth": 0.01 } },
//       { "id": "fec.viterbi.r12", "params": {} }
//     ]
//   }
//
// Every stage states what it accepts and what it produces; the chain is checked against the
// registry before the first block, so a mis-wired file says which stage does not fit instead of
// failing silently somewhere in the middle.

#include <nadir/core/Export.h>

#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IPipeline.h>

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <vector>
#include <optional>

namespace nadir {

struct StageSpec {
    QString id;
    QJsonObject params;
};

struct NADIR_CORE_API JsonPipelineSpec {
    QString id;
    QString name;
    QString note;
    QString path;              // where it was read from, for the log
    QString matchSatellite;    // empty: any spacecraft
    double matchSymbolRate = 0.0;   // 0: any rate
    QVector<StageSpec> stages;

    // nullptr-safe parse: returns nothing and fills `error` on a malformed file.
    static std::optional<JsonPipelineSpec> fromJson(const QByteArray& json, const QString& origin, QString* error);
    static std::optional<JsonPipelineSpec> fromFile(const QString& path, QString* error);

    bool matches(const nadir::sdk::SessionConfig& config) const;
};

// Every *.json in `directory`, sorted by name. Files that do not parse are skipped and reported in
// `errors`, so one bad file cannot stop the others from loading.
NADIR_CORE_API QVector<JsonPipelineSpec> loadJsonPipelines(const QString& directory, QStringList* errors);

class NADIR_CORE_API JsonPipeline final : public nadir::sdk::IPipeline {
public:
    explicit JsonPipeline(JsonPipelineSpec spec);

    QString id() const override { return spec_.id; }
    QString linkName() const override { return spec_.name; }
    bool matches(const nadir::sdk::SessionConfig& config) const override { return spec_.matches(config); }

    void configure(nadir::sdk::IHost* host, const nadir::sdk::SessionConfig& config) override;
    void start() override;
    void stop() override;
    void reset() override;
    void process(const nadir::sdk::SampleBlockPtr& block) override;
    void flush() override;
    QJsonObject describe() const override;

private:
    // Builds the stages and checks the chain; reports every problem through the host. Called once,
    // at configure().
    void buildStages();

    JsonPipelineSpec spec_;
    nadir::sdk::IHost* host_ = nullptr;
    nadir::sdk::SessionConfig config_;
    std::vector<nadir::PluginRegistry::StageHandle> stages_;
    nadir::sdk::Buffer first_;
    nadir::sdk::Buffer second_;
    bool built_ = false;
    bool started_ = false;
    quint64 blocks_ = 0;
};

}  // namespace nadir
