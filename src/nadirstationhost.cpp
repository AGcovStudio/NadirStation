// The host side of the plugin boundary.
//
// NadirStationDecoder owns the ingress queue, the DSP thread and the GUI signals; a pipeline plugin
// is handed this object as IHost and reaches the outside world only through it. Keeping the
// implementation in its own file makes the surface a plugin can touch easy to review: everything
// here is either a signal the pages already had or a folder the operator already chose.

#include "nadirstationdecoder.h"

#include "runtime_logger.h"

#include <nadir/core/JsonPipeline.h>
#include <nadir/sdk/Events.h>

#include <QCoreApplication>

#include <QDateTime>
#include <QDir>
#include <QTimeZone>
#include <QVariant>

nadir::sdk::IPipeline* NadirStationDecoder::activePipeline() const {
    if (pipeline_) return pipeline_.get();
    return static_cast<nadir::sdk::IPipeline*>(jsonPipeline_.get());
}

void NadirStationDecoder::selectPipeline() {
    // Dropped first: configure() of the next candidate must not run beside a live chain.
    pipeline_ = {};
    pipelineDirty_ = false;

    nadir::sdk::SessionConfig config;
    config.satelliteName = satelliteName_;
    config.outputRoot = outputRoot_;
    config.frameExportDir = frameExport_ ? outputRoot_ : QString();
    config.gk2aKeyPath = gk2aKeyPath_;
    config.sourceLabel = sourceLabel_;
    config.sampleRate = sampleRate_;
    config.symbolRate = symbolRate_;
    config.rrcAlpha = rrcAlpha_;
    config.pllBandwidth = pllBandwidth_;

    auto& registry = nadir::PluginRegistry::instance();
    for (const auto& info : registry.pipelines()) {
        auto candidate = registry.createPipeline(info.id);
        if (!candidate) continue;
        if (!candidate->matches(config)) continue;
        candidate->configure(this, config);
        candidate->start();
        pipeline_ = std::move(candidate);
        nadirstation::log::write(QStringLiteral("Pipeline: %1 (%2)").arg(info.name, info.id));
        return;
    }

    // Nothing compiled claims this downlink: try the chains written as data.
    QStringList errors;
    const QString directory = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("pipelines"));
    for (const auto& spec : nadir::loadJsonPipelines(directory, &errors)) {
        if (!spec.matches(config)) continue;
        auto candidate = std::make_unique<nadir::JsonPipeline>(spec);
        candidate->configure(this, config);
        candidate->start();
        nadirstation::log::write(QStringLiteral("Pipeline: %1 (json %2)").arg(spec.name, spec.path));
        jsonPipeline_ = std::move(candidate);
        return;
    }
    for (const auto& error : errors) nadirstation::log::write(QStringLiteral("Pipeline file: %1").arg(error));
}

void NadirStationDecoder::status(nadir::sdk::Level level, const QString& text) {
    if (level != nadir::sdk::Level::Info) nadirstation::log::write(text);
    emit statusMessage(text);
}

QString NadirStationDecoder::sessionDirectory() {
    // <root>/<satellite>/<UTC stamp>/, created on first use and stable for the session.
    if (!sessionDir_.isEmpty()) return sessionDir_;
    QString folder = satelliteName_.isEmpty() ? QStringLiteral("Unknown") : satelliteName_;
    folder.replace(QLatin1Char('/'), QLatin1Char('-'));
    const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd_HHmmss"));
    sessionDir_ = QDir(outputRoot_).filePath(folder + QLatin1Char('/') + stamp);
    QDir().mkpath(sessionDir_);
    return sessionDir_;
}

void NadirStationDecoder::constellation(const nadir::sdk::SampleBlockPtr& symbols) {
    if (symbols) publishConstellation(*symbols);
}

void NadirStationDecoder::statistics(int lock, int goodFrames, int badFrames, float softQuality,
                                     float carrierOffsetHz) {
    lock_ = lock;
    carrierOffsetHz_ = carrierOffsetHz;
    softQuality_ = softQuality;
    emit decodeStats(lock, goodFrames, badFrames, softQuality, carrierOffsetHz);
}

void NadirStationDecoder::imagePreview(const QString& stamp, const QStringList& paths) {
    emit imagePreviewReady(stamp, paths);
}

void NadirStationDecoder::images(const QString& stamp, const QStringList& paths) {
    emit imageReady(stamp, paths);
}

void NadirStationDecoder::liveImage(const QString& stamp, const QImage& image, const QString& info) {
    emit hritLivePreviewReady(stamp, image, info);
}

void NadirStationDecoder::archiveFrame(const QString& name, const QByteArray& data) {
    if (!frameExport_) return;
    writeFrameArchive(name, reinterpret_cast<const std::uint8_t*>(data.constData()), data.size());
}

void NadirStationDecoder::diagnostics(const QVariant& snapshot) {
    if (snapshot.canConvert<nadirstation::diag::Snapshot>())
        emit pipelineSnapshot(snapshot.value<nadirstation::diag::Snapshot>());
}

void NadirStationDecoder::event(const QString& topic, const QVariant& payload) {
    if (topic == QLatin1String(nadir::sdk::topic::kGgakFrames)) {
        emit ggakFrames(payload.toByteArray());
        return;
    }
    if (topic == QLatin1String(nadir::sdk::topic::kGgakStatus)) {
        const auto status = payload.value<nadir::sdk::GgakStatus>();
        emit ggakStatus(status.syncState, status.carrierOffsetHz, status.carrierToNoiseDb, status.carrierFound,
                        status.snrDb, status.goodFrames, status.badFrames, status.outputDir);
        return;
    }
    if (topic == QLatin1String(nadir::sdk::topic::kDemodSnr)) {
        const auto values = payload.toList();
        if (values.size() == 3)
            emit demodSnrMetricsReady(values.at(0).toFloat(), values.at(1).toFloat(), values.at(2).toFloat());
        return;
    }
    if (topic == QLatin1String(nadir::sdk::topic::kDiagnostics)) {
        diagnostics(payload);
        return;
    }
    // A topic no page subscribes to yet is not an error: the pipeline that sent it is simply ahead
    // of the port.
}
