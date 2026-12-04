// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// One adapter for all five inputs.
//
// The drivers were written as QObjects with their own setters. Rather than force them into one
// shape (which would have changed five files and every call site), this adapter keeps their
// setters and exposes the plugin interface around them: the host sees IReceiver, the driver stays
// exactly as it was.
//
// The three per-driver pieces are free functions below, so a new input is a pair of overloads and
// one small plugin class -- not a new adapter.

#include "drivers/hackrfreceiver.h"
#include "drivers/plutoreceiver.h"
#include "drivers/rtlsdrreceiver.h"
#include "drivers/satdumpreceiver.h"
#include "drivers/wavreceiver.h"

#include <nadir/sdk/IReceiver.h>

#include <QObject>
#include <memory>
#include <utility>

namespace nadir::sdr {

// The values the panel collected, under the keys this plugin declared in fields(). They win over
// the named request fields, which stay as the fallback for callers that do not render a panel --
// a command-line replay, a tool, the recording tests. A driver therefore reads one place for each
// of its own settings and the host never learns what they mean.
inline QVariant extra(const nadir::sdk::ReceiverRequest& request, const char* key) {
    const auto it = request.extras.constFind(QString::fromLatin1(key));
    return it == request.extras.constEnd() ? QVariant() : *it;
}

inline bool extraBool(const nadir::sdk::ReceiverRequest& request, const char* key, bool fallback) {
    const QVariant value = extra(request, key);
    return value.isValid() ? value.toBool() : fallback;
}

inline int extraInt(const nadir::sdk::ReceiverRequest& request, const char* key, int fallback) {
    const QVariant value = extra(request, key);
    return value.isValid() ? value.toInt() : fallback;
}

inline QString extraText(const nadir::sdk::ReceiverRequest& request, const char* key,
                         const QString& fallback) {
    const QVariant value = extra(request, key);
    return value.isValid() ? value.toString() : fallback;
}

inline void applySettings(PlutoReceiver& receiver, const nadir::sdk::ReceiverRequest& request) {
    receiver.setUsb(extraBool(request, "usb", request.usb));
    receiver.setDcBlocking(request.dcBlocking);
    receiver.setFrequencyShift(request.frequencyShiftHz);
    receiver.setParameters(request.frequencyHz, request.sampleRate, request.bandwidthHz, request.gainDb);
}

inline void applySettings(RtlSdrReceiver& receiver, const nadir::sdk::ReceiverRequest& request) {
    receiver.setDcBlocking(request.dcBlocking);
    receiver.setFrequencyShift(request.frequencyShiftHz);
    receiver.setParameters(request.frequencyHz, request.sampleRate, request.bandwidthHz, request.gainDb,
                           static_cast<unsigned>(extraInt(request, "deviceIndex", request.deviceIndex)),
                           extraBool(request, "biasTee", request.autoBiasTee));
}

inline void applySettings(HackRfReceiver& receiver, const nadir::sdk::ReceiverRequest& request) {
    receiver.setDcBlocking(request.dcBlocking);
    receiver.setFrequencyShift(request.frequencyShiftHz);
    receiver.setParameters(request.frequencyHz, request.sampleRate, request.bandwidthHz, request.gainDb,
                           static_cast<unsigned>(extraInt(request, "deviceIndex", request.deviceIndex)),
                           extraBool(request, "antennaPower", request.antennaPower));
    if (request.extras.contains(QStringLiteral("lna"))) {
        receiver.setGainStages({extraBool(request, "amplifier", request.rfAmplifier),
                                static_cast<unsigned>(extraInt(request, "lna", request.lnaGainDb)),
                                static_cast<unsigned>(extraInt(request, "vga", request.vgaGainDb))});
    } else if (request.gainStagesSet) {
        receiver.setGainStages({request.rfAmplifier, static_cast<unsigned>(request.lnaGainDb),
                                static_cast<unsigned>(request.vgaGainDb)});
    }
}

inline void applySettings(SatDumpReceiver&, const nadir::sdk::ReceiverRequest&) {
    // The options are passed to start(), which takes them by value.
}

inline void applySettings(WavReceiver& receiver, const nadir::sdk::ReceiverRequest& request) {
    receiver.setDcBlocking(request.dcBlocking);
    receiver.setFilePath(extraText(request, "path", request.filePath));
    // The panel offers names, not numbers; a caller that knows the factor sets it directly.
    const QString speed = extraText(request, "speed", QString());
    const double factor = speed == QLatin1String("realtime") ? 1.0
                        : speed == QLatin1String("4x")       ? 4.0
                        : speed == QLatin1String("max")      ? 1.0e9
                                                             : request.playbackFactor;
    receiver.setPlaybackFactor(factor);
    const QString fraction = extraText(request, "fraction", QString());
    receiver.setFraction(fraction.isEmpty() ? request.fraction : fraction.toDouble());
    receiver.setRawFallbackRate(request.rawFallbackRate);
}

inline bool startReceiver(PlutoReceiver& receiver, const nadir::sdk::ReceiverRequest& request) {
    const QString address = extraText(request, "address", request.address);
    if (!address.isEmpty()) receiver.setIp(address);
    return receiver.start();
}

inline bool startReceiver(RtlSdrReceiver& receiver, const nadir::sdk::ReceiverRequest&) {
    return receiver.start();
}

inline bool startReceiver(HackRfReceiver& receiver, const nadir::sdk::ReceiverRequest&) {
    return receiver.start();
}

inline bool startReceiver(SatDumpReceiver& receiver, const nadir::sdk::ReceiverRequest& request) {
    SatDumpReceiver::Options options;
    options.host = extraText(request, "host", request.address);
    options.port = static_cast<quint16>(extraInt(request, "port", request.port));
    options.device = extraInt(request, "device", request.deviceIndex);
    options.sampleRate = request.sampleRate;
    options.frequency = request.frequencyHz;
    options.shift = request.frequencyShiftHz;
    options.dcBlocking = request.dcBlocking;
    receiver.start(options);
    return true;
}

inline bool startReceiver(WavReceiver& receiver, const nadir::sdk::ReceiverRequest&) {
    return receiver.prepare() && receiver.start();
}

// The parts of a driver the host may call while it runs.
inline void setGainLive(PlutoReceiver& receiver, double gainDb) { receiver.setGainLive(gainDb); }
inline void setGainLive(RtlSdrReceiver& receiver, double gainDb) {
    // RTL-SDR applies a gain change at the next start; keep the request path the same for both.
    (void)receiver; (void)gainDb;
}
inline void setGainLive(HackRfReceiver&, double) {
    // HackRF takes its gain at start; the panel's live slider only affects the next start.
}
inline void setGainLive(SatDumpReceiver&, double) {}
inline void setGainLive(WavReceiver&, double) {}

inline quint64 droppedSamples(const PlutoReceiver& receiver) { return receiver.overflowCount(); }
inline quint64 droppedSamples(const RtlSdrReceiver& receiver) { return receiver.droppedSamples(); }
inline quint64 droppedSamples(const HackRfReceiver&) { return 0; }
inline quint64 droppedSamples(const SatDumpReceiver&) { return 0; }
inline quint64 droppedSamples(const WavReceiver&) { return 0; }

template <typename Receiver>
// Not final: one entry of the PlutoSDR plugin derives from it to force the USB backend, which is a
// property of the list entry rather than a control on the panel.
class ReceiverAdapter : public nadir::sdk::IReceiver {
public:
    explicit ReceiverAdapter(nadir::sdk::ReceiverRequest request) : request_(std::move(request)) {}
    ~ReceiverAdapter() override { stop(); }

    QString id() const override { return id_; }
    QString displayName() const override { return name_; }
    nadir::sdk::ReceiverCaps caps() const override { return caps_; }

    void setCallbacks(Callbacks callbacks) override {
        callbacks_ = std::move(callbacks);
        connectSignals();
    }

    bool open(const nadir::sdk::ReceiverRequest& request) override {
        request_ = request;
        return true;
    }

    bool start() override {
        if (running_) return true;
        receiver_ = std::make_unique<Receiver>();
        connectSignals();
        applySettings(*receiver_, request_);
        receiver_->setSpectrumSettings(request_.fftSize, spectrumWindow());
        if (!startReceiver(*receiver_, request_)) {
            receiver_.reset();
            return false;
        }
        running_ = receiver_->isRunning();
        return running_;
    }

    void stop() override {
        if (!receiver_) return;
        receiver_->stop();
        receiver_.reset();
        running_ = false;
    }

    bool isRunning() const override { return running_; }
    double sampleRate() const override { return receiver_ ? receiver_->sampleRate() : request_.sampleRate; }
    double frequencyHz() const override {
        // A file input has no tuned frequency; report what the panel asked for.
        if constexpr (requires(const Receiver& r) { r.frequencyHz(); }) {
            return receiver_ ? receiver_->frequencyHz() : request_.frequencyHz;
        }
        return request_.frequencyHz;
    }

    void setGainLive(double gainDb) override {
        request_.gainDb = gainDb;
        if (receiver_) nadir::sdr::setGainLive(*receiver_, gainDb);
    }

    void setSpectrumSettings(std::size_t fftSize, int window) override {
        request_.fftSize = fftSize;
        request_.spectrumWindow = window;
        if (receiver_) receiver_->setSpectrumSettings(fftSize, spectrumWindow());
    }

    quint64 droppedSamples() const override { return receiver_ ? nadir::sdr::droppedSamples(*receiver_) : 0; }

    int fileFormat() const override {
        if constexpr (requires(const Receiver& r) { r.format(); }) {
            return receiver_ ? static_cast<int>(receiver_->format()) : -1;
        }
        return -1;
    }
    QString rateSource() const override {
        if constexpr (requires(const Receiver& r) { r.rateSource(); }) {
            return receiver_ ? receiver_->rateSource() : QString();
        }
        return {};
    }

    // Set by the plugin before the host sees it.
    void describe(QString id, QString name, nadir::sdk::ReceiverCaps caps) {
        id_ = std::move(id);
        name_ = std::move(name);
        caps_ = caps;
    }

private:
    nadirstation::dsp::SpectrumWindow spectrumWindow() const {
        return static_cast<nadirstation::dsp::SpectrumWindow>(request_.spectrumWindow);
    }

    void connectSignals() {
        if (!receiver_ || connected_) return;
        connected_ = true;
        auto* context = receiver_.get();
        // Samples go straight to the host's ingress queue on the driver's own thread; the rest is
        // queued to the thread the driver lives in, which is the one that built it.
        QObject::connect(context, &Receiver::samplesReady, context, [this](const auto& block) {
            if (callbacks_.samples) callbacks_.samples(block);
        }, Qt::DirectConnection);
        if constexpr (requires { &Receiver::metricsReady; }) {
            QObject::connect(context, &Receiver::metricsReady, context,
                             [this](float snr, float peak, float average, double rate) {
                                 if (callbacks_.metrics) callbacks_.metrics(snr, peak, average, rate);
                             });
        }
        if constexpr (requires { &Receiver::spectrumReady; }) {
            QObject::connect(context, &Receiver::spectrumReady, context,
                             [this](const std::vector<float>& db, double rate) {
                                 if (callbacks_.spectrum) callbacks_.spectrum(db, rate);
                             });
        }
        QObject::connect(context, &Receiver::statusMessage, context, [this](const QString& text) {
            if (callbacks_.status) callbacks_.status(text);
        });
        QObject::connect(context, &Receiver::deviceConnected, context, [this](bool yes) {
            if (callbacks_.connected) callbacks_.connected(yes);
        });
        if constexpr (requires { &Receiver::finished; }) {
            QObject::connect(context, &Receiver::finished, context, [this] {
                running_ = false;
                if (callbacks_.finished) callbacks_.finished();
            });
        }
        if constexpr (requires { &Receiver::sampleRateChanged; }) {
            QObject::connect(context, &Receiver::sampleRateChanged, context, [this](double rate) {
                if (callbacks_.sampleRateChanged) callbacks_.sampleRateChanged(rate);
            });
        }
    }

    QString id_;
    QString name_;
    nadir::sdk::ReceiverCaps caps_;
    nadir::sdk::ReceiverRequest request_;
    Callbacks callbacks_;
    std::unique_ptr<Receiver> receiver_;
    bool running_ = false;
    bool connected_ = false;
};

}  // namespace nadir::sdr
