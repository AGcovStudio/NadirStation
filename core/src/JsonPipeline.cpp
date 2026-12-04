// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include <nadir/core/JsonPipeline.h>

#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IDspStage.h>
#include <nadir/sdk/IHost.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <cmath>

namespace nadir {

namespace {

nadir::sdk::Buffer::Kind kindFromName(const QString& name) {
    if (name == QLatin1String("iq")) return nadir::sdk::Buffer::Kind::Iq;
    if (name == QLatin1String("soft")) return nadir::sdk::Buffer::Kind::Soft;
    if (name == QLatin1String("bits")) return nadir::sdk::Buffer::Kind::Bits;
    if (name == QLatin1String("bytes")) return nadir::sdk::Buffer::Kind::Bytes;
    return nadir::sdk::Buffer::Kind::None;
}

}  // namespace

namespace sdk {
const char* kindName(Buffer::Kind kind) {
    switch (kind) {
    case Buffer::Kind::Iq: return "iq";
    case Buffer::Kind::Soft: return "soft";
    case Buffer::Kind::Bits: return "bits";
    case Buffer::Kind::Bytes: return "bytes";
    case Buffer::Kind::None: break;
    }
    return "none";
}
}  // namespace sdk

std::optional<JsonPipelineSpec> JsonPipelineSpec::fromJson(const QByteArray& json, const QString& origin,
                                                           QString* error) {
    QJsonParseError parseError{};
    const auto doc = QJsonDocument::fromJson(json, &parseError);
    if (!doc.isObject()) {
        if (error) *error = QStringLiteral("%1: %2").arg(origin, parseError.errorString());
        return std::nullopt;
    }
    const auto root = doc.object();

    JsonPipelineSpec spec;
    spec.path = origin;
    spec.id = root.value(QStringLiteral("id")).toString();
    spec.name = root.value(QStringLiteral("name")).toString(spec.id);
    spec.note = root.value(QStringLiteral("note")).toString();
    if (spec.id.isEmpty()) {
        if (error) *error = QStringLiteral("%1: no id").arg(origin);
        return std::nullopt;
    }

    const auto match = root.value(QStringLiteral("match")).toObject();
    spec.matchSatellite = match.value(QStringLiteral("satellite")).toString();
    spec.matchSymbolRate = match.value(QStringLiteral("symbolRate")).toDouble(0.0);

    const auto stages = root.value(QStringLiteral("stages")).toArray();
    if (stages.isEmpty()) {
        if (error) *error = QStringLiteral("%1: no stages").arg(origin);
        return std::nullopt;
    }
    for (const auto& value : stages) {
        const auto object = value.toObject();
        StageSpec stage;
        stage.id = object.value(QStringLiteral("id")).toString();
        stage.params = object.value(QStringLiteral("params")).toObject();
        if (stage.id.isEmpty()) {
            if (error) *error = QStringLiteral("%1: a stage has no id").arg(origin);
            return std::nullopt;
        }
        spec.stages.append(stage);
    }
    return spec;
}

std::optional<JsonPipelineSpec> JsonPipelineSpec::fromFile(const QString& path, QString* error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("%1: cannot be read").arg(path);
        return std::nullopt;
    }
    return fromJson(file.readAll(), path, error);
}

bool JsonPipelineSpec::matches(const nadir::sdk::SessionConfig& config) const {
    if (matchSatellite.isEmpty() && matchSymbolRate <= 0.0) return false;   // a bench chain, never selected
    if (!matchSatellite.isEmpty()
        && !config.satelliteName.contains(matchSatellite, Qt::CaseInsensitive)) return false;
    if (matchSymbolRate > 0.0 && std::abs(config.symbolRate - matchSymbolRate) > 1.0) return false;
    return true;
}

QVector<JsonPipelineSpec> loadJsonPipelines(const QString& directory, QStringList* errors) {
    QVector<JsonPipelineSpec> out;
    QDir dir(directory);
    if (!dir.exists()) return out;
    for (const auto& entry : dir.entryInfoList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
        QString error;
        auto spec = JsonPipelineSpec::fromFile(entry.absoluteFilePath(), &error);
        if (!spec) {
            if (errors) errors->append(error);
            continue;
        }
        out.append(*spec);
    }
    return out;
}

JsonPipeline::JsonPipeline(JsonPipelineSpec spec) : spec_(std::move(spec)) {}

void JsonPipeline::configure(nadir::sdk::IHost* host, const nadir::sdk::SessionConfig& config) {
    host_ = host;
    config_ = config;
    built_ = false;
    stages_.clear();
    buildStages();
}

void JsonPipeline::buildStages() {
    stages_.clear();
    built_ = true;

    auto& registry = PluginRegistry::instance();
    nadir::sdk::Buffer::Kind carried = nadir::sdk::Buffer::Kind::Iq;

    for (const auto& spec : spec_.stages) {
        const auto info = registry.stageInfo(spec.id);
        if (info.id.isEmpty()) {
            if (host_) host_->status(nadir::sdk::Level::Error,
                                     QStringLiteral("pipeline %1: no stage named %2").arg(spec_.id, spec.id));
            built_ = false;
            return;
        }
        if (info.role == nadir::sdk::StageRole::Output && !info.sink) {
            if (host_) host_->status(nadir::sdk::Level::Error,
                                     QStringLiteral("pipeline %1: %2 is an output but is not marked as a sink")
                                         .arg(spec_.id, spec.id));
            built_ = false;
            return;
        }
        if (!info.sink && info.accepts != carried) {
            if (host_) host_->status(nadir::sdk::Level::Error,
                                     QStringLiteral("pipeline %1: %2 takes %3 but the chain carries %4")
                                         .arg(spec_.id, spec.id, kindName(info.accepts), kindName(carried)));
            built_ = false;
            return;
        }

        auto stage = registry.createStage(spec.id);
        if (!stage) {
            if (host_) host_->status(nadir::sdk::Level::Error,
                                     QStringLiteral("pipeline %1: %2 could not be created").arg(spec_.id, spec.id));
            built_ = false;
            return;
        }
        if (host_) stage->attach(host_);
        // The session facts a stage may need (a filter needs the rates, a recorder needs the sample
        // rate) are handed to every stage, so a chain file does not have to restate them per stage
        // and cannot disagree with the receiver about them.
        QJsonObject params = spec.params;
        if (!params.contains(QStringLiteral("sampleRate")))
            params.insert(QStringLiteral("sampleRate"), config_.sampleRate);
        if (!params.contains(QStringLiteral("symbolRate")))
            params.insert(QStringLiteral("symbolRate"), config_.symbolRate);
        if (!params.contains(QStringLiteral("satellite")))
            params.insert(QStringLiteral("satellite"), config_.satelliteName);
        if (!params.contains(QStringLiteral("sessionSampleRate")))
            params.insert(QStringLiteral("sessionSampleRate"), config_.sampleRate);
        if (!stage->configure(params)) {
            if (host_) host_->status(nadir::sdk::Level::Error,
                                     QStringLiteral("pipeline %1: %2 rejected its parameters")
                                         .arg(spec_.id, spec.id));
            built_ = false;
            return;
        }
        carried = info.produces;
        stages_.push_back(std::move(stage));
    }

    if (host_)
        host_->status(nadir::sdk::Level::Info,
                      QStringLiteral("pipeline %1: %2 stages, output %3")
                          .arg(spec_.id).arg(stages_.size()).arg(kindName(carried)));
}

void JsonPipeline::start() {
    started_ = true;
    blocks_ = 0;
}

void JsonPipeline::stop() {
    started_ = false;
}

void JsonPipeline::reset() {
    for (auto& stage : stages_) stage->reset();
    first_.clear();
    second_.clear();
    blocks_ = 0;
}

void JsonPipeline::process(const nadir::sdk::SampleBlockPtr& block) {
    if (!built_ || !block || block->empty()) return;
    ++blocks_;

    first_.kind = nadir::sdk::Buffer::Kind::Iq;
    first_.iq = *block;
    nadir::sdk::Buffer* current = &first_;
    nadir::sdk::Buffer* next = &second_;

    for (auto& stage : stages_) {
        next->clear();
        if (!stage->process(*current, *next)) return;   // the stage already reported; drop the block
        std::swap(current, next);
    }
}

void JsonPipeline::flush() {
    // Output stages may hold a file open (a WAV header cannot be written before the length is
    // known); give every stage the end-of-stream notification as it is declared.
    for (auto& stage : stages_) stage->finish();
}

QJsonObject JsonPipeline::describe() const {
    QJsonObject o;
    o.insert(QStringLiteral("file"), spec_.path);
    o.insert(QStringLiteral("stages"), static_cast<int>(spec_.stages.size()));
    o.insert(QStringLiteral("blocks"), static_cast<qint64>(blocks_));
    QJsonArray chain;
    for (const auto& stage : spec_.stages) chain.append(stage.id);
    o.insert(QStringLiteral("chain"), chain);
    return o;
}

}  // namespace nadir
