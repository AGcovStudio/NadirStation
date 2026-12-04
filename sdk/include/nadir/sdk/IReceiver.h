// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// A baseband source: an SDR, a network stream or a recording.
//
// All five existing inputs share the same shape -- open, start, push blocks, report a spectrum --
// so the interface is that shape and nothing else. Callbacks fire on the driver's own thread; the
// host marshals them, so a plugin does not need to know which thread it is on.

#include "Types.h"

#include <QString>
#include <functional>
#include <vector>

namespace nadir::sdk {

class IReceiver {
public:
    virtual ~IReceiver() = default;

    virtual QString id() const = 0;             // "pluto", "rtlsdr", "hackrf", "satdump", "wav"
    virtual QString displayName() const = 0;
    virtual ReceiverCaps caps() const = 0;

    struct Callbacks {
        std::function<void(const SampleBlockPtr&)> samples;
        std::function<void(float snr, float peak, float average, double sampleRate)> metrics;
        std::function<void(const std::vector<float>& db, double sampleRate)> spectrum;
        std::function<void(const QString&)> status;
        std::function<void(bool)> connected;
        std::function<void(double)> sampleRateChanged;
        std::function<void()> finished;
    };

    // Set once, before start().
    virtual void setCallbacks(Callbacks callbacks) = 0;

    // Applies the request. Returns false and reports why when a device is missing or the parameters
    // are out of range; the host then leaves the input stopped rather than starting half configured.
    virtual bool open(const ReceiverRequest& request) = 0;
    virtual bool start() = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;

    virtual double sampleRate() const = 0;
    virtual double frequencyHz() const = 0;

    // Live adjustments, ignored by drivers that cannot make them.
    virtual void setGainLive(double) {}
    virtual void setSpectrumSettings(std::size_t, int) {}
    // Samples lost since start(), for the status line.
    virtual quint64 droppedSamples() const { return 0; }

    // File inputs only: the container format (nadir::iqfile::Format) and where its sample rate came
    // from ("WAV header", "sidecar", "file name"). -1 / empty for a live device.
    virtual int fileFormat() const { return -1; }
    virtual QString rateSource() const { return {}; }
};

class IReceiverPlugin {
public:
    virtual ~IReceiverPlugin() = default;
    virtual int abiVersion() const = 0;
    virtual QList<ReceiverInfo> receivers() const = 0;
    // The settings this receiver wants in the panel, in the order they should appear. Empty is the
    // normal answer for a device with nothing to configure. The host draws them, stores them under
    // "receiver/<id>/<key>" and passes them back in ReceiverRequest::extras -- which is what lets a
    // new SDR be a new DLL and nothing else.
    virtual QList<DeviceField> fields(const QString& receiverId) const { Q_UNUSED(receiverId); return {}; }
    virtual IReceiver* createReceiver(const QString& id) = 0;
    virtual void destroyReceiver(IReceiver* receiver) = 0;
};

}  // namespace nadir::sdk

Q_DECLARE_INTERFACE(nadir::sdk::IReceiverPlugin, "org.agcovstudio.nadirstation.receiver/1.0")
