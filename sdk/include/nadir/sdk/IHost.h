// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The services a plugin may use. The host (the application) implements this and hands it to the
// pipeline at configure() time; a plugin never links against the application, so this interface is
// the only way it can reach the log, the product folder or the displays.

#include "Events.h"
#include "Types.h"

#include <QByteArray>
#include <QImage>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <memory>

namespace nadir::sdk {

// Topic names for event(), so a page can subscribe without the interface knowing what a FY-4
// transport stream or a GVAR telemetry block is. Payload types are declared with
// Q_DECLARE_METATYPE in the header that defines them and carried as QVariant.
namespace topic {
inline constexpr auto kDiagnostics = "diagnostics.snapshot";   // nadir::sdk::diag::Snapshot
inline constexpr auto kFy4State = "fy4.snapshot";              // nadir::sdk::fy4::Snapshot
inline constexpr auto kGvarTelemetry = "gvar.telemetry";       // nadir::sdk::gvar::TelemetryView
inline constexpr auto kTelemetryBlock = "telemetry.block";     // QByteArray, FY-2 status block
inline constexpr auto kDocPayload = "doc.payload";             // DocPayload
inline constexpr auto kOrbitAttitude = "doc.orbit";            // QByteArray
inline constexpr auto kSatelliteIdentity = "doc.identity";     // SatelliteIdentity
inline constexpr auto kCalibration2 = "calibration.block";     // QByteArray
inline constexpr auto kManam = "manam.update";                 // ManamUpdate
inline constexpr auto kGgakFrames = "ggak.frames";             // QByteArray, raw 224-byte frames
inline constexpr auto kGgakStatus = "ggak.status";             // GgakStatus
inline constexpr auto kGk2aLive = "gk2a.preview";              // LivePreview
inline constexpr auto kPolarProgress = "polar.progress";       // QJsonObject
inline constexpr auto kDemodSnr = "demod.snr";                 // QVector3D-like: {snr, peak, average}
}  // namespace topic

// A status line for the log pane and the status bar. The host decides where it lands and adds the
// timestamp; a plugin only says what happened.
class IHost {
public:
    virtual ~IHost() = default;

    virtual void status(Level level, const QString& text) = 0;
    // The same line, also written to the run log. status() only puts it on the status bar, which is
    // what a per-block message wants; a completed observation or a failure wants both.
    virtual void log(const QString& text) = 0;

    // Where products go. sessionDirectory() creates <root>/<satellite>/<UTC stamp>/ on first call
    // and returns the same path for the rest of the session.
    virtual QString outputRoot() const = 0;
    virtual QString sessionDirectory() = 0;

    // Constellation view: the demodulated symbols of the latest block.
    virtual void constellation(const SampleBlockPtr& symbols) = 0;

    // The lock badge and the counters beside it.
    virtual void statistics(int lock, int goodFrames, int badFrames, float softQuality,
                            float carrierOffsetHz) = 0;

    // Image list. `preview` is a quicklook refreshed during reception, `images` a finished product.
    virtual void imagePreview(const QString& stamp, const QStringList& paths) = 0;
    virtual void images(const QString& stamp, const QStringList& paths) = 0;
    // An in-memory image that is not written to disk (GK-2A HRIT live quicklook).
    virtual void liveImage(const QString& stamp, const QImage& image, const QString& info) = 0;

    // Frame export: a null/empty directory means the operator has it switched off, and the plugin
    // should not spend time serialising.
    virtual bool exportFrames() const = 0;
    virtual void archiveFrame(const QString& name, const QByteArray& data) = 0;

    // Page-specific payloads, see topic above.
    virtual void event(const QString& topic, const QVariant& payload) = 0;

    // Free-form diagnostics for the decoder page, built by the plugin because only it knows what
    // its stages are.
    virtual void diagnostics(const QVariant& snapshot) = 0;

    // Resolved at configure() time and constant for the session.
    virtual QString satelliteName() const = 0;
    virtual QString gk2aKeyPath() const = 0;
    virtual bool frameExportEnabled() const = 0;
};

}  // namespace nadir::sdk
