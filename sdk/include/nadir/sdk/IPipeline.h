// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// A complete receive chain for one downlink: demodulation, frame sync, FEC, products.
//
// The host calls, in order: configure(), start(), process() for every block of baseband, flush()
// when the stream ends, stop(). A pipeline owns all of its state and may not touch the GUI, the
// settings file or the receiver: everything it needs arrives through configure(), everything it
// produces leaves through IHost.

#include "IHost.h"
#include "Types.h"

#include <QJsonObject>
#include <QString>

namespace nadir::sdk {

class IPipeline {
public:
    virtual ~IPipeline() = default;

    // Stable id, also the name the satellite table refers to: "fy2-svissr", "gk2a-hrit", ...
    virtual QString id() const = 0;
    // Human-readable link name for the Decoder page: "GK-2A HRIT".
    virtual QString linkName() const = 0;

    // `host` stays valid until the pipeline is destroyed. Called again on a retune, before start().
    virtual void configure(IHost* host, const SessionConfig& config) = 0;

    // Whether this chain decodes the selected downlink. The host asks every pipeline when a
    // satellite is chosen; symbol rate is the discriminator the application already dispatches on,
    // so a pipeline states the rates it accepts (and may add a name test for the services that
    // share one).
    virtual bool matches(const SessionConfig& config) const = 0;

    virtual void start() = 0;
    // Flush what is in flight, write the products of the observation, and return with no worker
    // still using `host`.
    virtual void stop() = 0;
    virtual void reset() = 0;

    // Called on the host's DSP thread, never concurrently with itself. May be called after stop()
    // while the ingress queue drains, so an implementation has to tolerate that.
    virtual void process(const SampleBlockPtr& block) = 0;

    // End of stream (file playback finished): close the observation like stop() does, without
    // tearing the chain down.
    virtual void flush() = 0;

    // A short JSON summary for the settings/diagnostics display: symbol rate, modulation, FEC.
    virtual QJsonObject describe() const { return {}; }
};

// Each pipeline plugin exports this. Qt's plugin loader returns it as a QObject that also
// implements this interface; the host uses create/destroy rather than delete, so the object is
// freed by the DLL that allocated it even when the runtimes do not share a heap.
class IPipelinePlugin {
public:
    virtual ~IPipelinePlugin() = default;
    virtual int abiVersion() const = 0;
    virtual QList<PipelineInfo> pipelines() const = 0;
    virtual IPipeline* createPipeline(const QString& id) = 0;
    virtual void destroyPipeline(IPipeline* pipeline) = 0;
};

}  // namespace nadir::sdk

Q_DECLARE_INTERFACE(nadir::sdk::IPipelinePlugin, "org.agcovstudio.nadirstation.pipeline/1.0")
