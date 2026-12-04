// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The application's view of one input.
//
// It presents the same signals and the same setters the five drivers had, so the pages above it did
// not have to learn a new vocabulary when the drivers moved into plugins. Underneath it loads the
// plugin by id and forwards; when the plugin is missing the bridge reports why and simply stays
// stopped, which is what an operator sees when a driver's own DLL is not installed.

#include <nadir/core/PluginRegistry.h>
#include <nadir/sdk/IqMetaTypes.h>
#include <nadir/dsp/Dsp.h>
#include <nadir/sdk/IReceiver.h>

#include <nadir/core/Export.h>

#include <QObject>
#include <QString>
#include <complex>
#include <cstddef>
#include <memory>
#include <vector>

namespace nadir {

class NADIR_CORE_API ReceiverBridge : public QObject {
    Q_OBJECT
public:
    explicit ReceiverBridge(QString receiverId, QObject* parent = nullptr);

    QString receiverId() const { return receiverId_; }
    bool available() const;
    QString errorText() const;

    // Settings, kept until start(): the panel changes several of them in a row and the device is
    // opened once, at the end.
    void setParameters(double frequencyHz, double sampleRate, double bandwidthHz, double gainDb);
    void setParameters(double frequencyHz, double sampleRate, double bandwidthHz, double gainDb,
                       unsigned deviceIndex, bool biasTeeOrAntennaPower);
    void setGainStages(bool amplifier, unsigned lna, unsigned vga);
    void setIp(const QString& ip) { request_.address = ip; }
    void setUsb(bool usb) { request_.usb = usb; }
    void setDcBlocking(bool enabled) { request_.dcBlocking = enabled; }
    // What the source panel collected, under the keys the selected plugin declared. The bridge does
    // not interpret them; it only carries them to a driver that asked for them.
    void setExtras(const QVariantMap& extras) { request_.extras = extras; }
    void setFrequencyShift(double hz) { request_.frequencyShiftHz = hz; }
    void setFilePath(const QString& path) { request_.filePath = path; }
    void setPlaybackFactor(double factor) { request_.playbackFactor = factor > 0.0 ? factor : 1.0; }
    void setFraction(double fraction);
    void setRawFallbackRate(double hz) { request_.rawFallbackRate = hz; }
    void setSpectrumSettings(std::size_t points, nadirstation::dsp::SpectrumWindow window);
    void setGainLive(double gainDb);
    void setServer(const QString& host, quint16 port, int device) {
        request_.address = host;
        request_.port = port;
        request_.deviceIndex = device;
    }

    // File input: reads the header, so sampleRate() and fileFormat() are known before start().
    bool prepare();

    bool start();
    // SatDump: the options used to be a struct at the call site; they are the request's fields now.
    bool start(const QString& host, quint16 port, int device, double sampleRate,
               double frequencyHz, double shift, bool dcBlocking);
    void stop();

    bool isRunning() const;
    bool readyToStart() const;
    double sampleRate() const;
    double frequencyHz() const;
    quint64 droppedSamples() const;

    int fileFormat() const;
    QString rateSource() const;

signals:
    void samplesReady(const std::shared_ptr<std::vector<std::complex<float>>>& samples);
    void metricsReady(float snr, float peak, float average, double sampleRate);
    void spectrumReady(const std::vector<float>& db, double sampleRate);
    void statusMessage(const QString& text);
    void deviceConnected(bool connected);
    void sampleRateChanged(double sampleRate);
    void finished();

private:
    bool ensureReceiver();

    QString receiverId_;
    sdk::ReceiverRequest request_;
    PluginRegistry::ReceiverHandle receiver_;
};

}  // namespace nadir
