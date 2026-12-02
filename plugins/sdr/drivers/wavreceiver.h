#pragma once

#include <QObject>
#include <QString>
#include <atomic>
#include <complex>
#include <memory>
#include <thread>
#include <vector>
#include <algorithm>
#include <QtGlobal>
#include <nadir/core/IqFile.h>
#include <nadir/dsp/Dsp.h>
#include <nadir/sdk/IqMetaTypes.h>

// Plays a recording into the decoder: a 2-channel 16-bit PCM WAV, or a headerless interleaved I/Q
// file (.cs16 signed 16-bit, .cs8 signed 8-bit, .cu8 unsigned 8-bit as written by rtl_sdr).
class WavReceiver : public QObject {
    Q_OBJECT
public:
    // Shared with the application: reading a recording is not plugin-specific (nadir::iqfile).
    using Format = nadir::iqfile::Format;
    static Format formatForPath(const QString& path) { return nadir::iqfile::formatForPath(path); }
    static bool isRawIq(const QString& path) { return nadir::iqfile::isRawIq(path); }
    static const char* formatName(Format f) { return nadir::iqfile::formatName(f); }
    static double rateFromSidecar(const QString& path) { return nadir::iqfile::rateFromSidecar(path); }
    static double rateFromName(const QString& path) { return nadir::iqfile::rateFromName(path); }
    static double occupiedBandwidthHz(const QString& path, double sampleRate) {
        return nadir::iqfile::occupiedBandwidthHz(path, sampleRate);
    }

    explicit WavReceiver(QObject* parent = nullptr);
    ~WavReceiver() override;

    void setDcBlocking(bool enabled) { dcBlocking_ = enabled; }
    void setFilePath(const QString& path) { filePath_ = path; }
    void setPlaybackFactor(double factor) { playbackFactor_ = factor > 0.0 ? factor : 1.0; }
    // 1.0 = full file, 0.5 = first half, 0.25 = first quarter.
    void setFraction(double fraction) { fraction_ = std::clamp(fraction, 0.01, 1.0); }
    // Rate used for a raw I/Q file that does not state its own (the Sample Rate box).
    void setRawFallbackRate(double hz) { rawFallbackRate_ = hz; }
    void setSpectrumSettings(std::size_t fftSize, nadirstation::dsp::SpectrumWindow window) {
        fftSize_.store(fftSize); fftWindow_.store(static_cast<int>(window));
    }

    bool prepare();
    bool start();
    void stop();
    bool isRunning() const { return running_.load(); }
    double sampleRate() const { return sampleRate_; }
    Format format() const { return format_; }
    // Where the sample rate came from: "WAV header", "sidecar", "file name" or "Sample Rate box".
    QString rateSource() const { return rateSource_; }
    qint64 totalFrames() const { return totalFrames_; }

signals:
    void samplesReady(const std::shared_ptr<std::vector<std::complex<float>>>& samples);
    void metricsReady(float snr, float peakSnr, float avgSnr1s, double sampleRate);
    void spectrumReady(const std::vector<float>& db, double sampleRate);
    void statusMessage(const QString& text);
    void deviceConnected(bool connected);
    void finished();

private:
    bool openWav();
    bool openRaw();
    void run();

    QString filePath_;
    double playbackFactor_ = 1.0;
    double fraction_ = 1.0;
    double sampleRate_ = 0.0;
    double rawFallbackRate_ = 2500000.0;
    Format format_ = Format::Wav;
    QString rateSource_;
    qint64 dataOffset_ = 0;
    qint64 totalFrames_ = 0;
    qint64 frameBytes_ = 0;
    qint64 endFrame_ = 0;
    std::atomic<bool> running_{false};
    std::atomic<std::size_t> fftSize_{2048};
    std::atomic<int> fftWindow_{static_cast<int>(nadirstation::dsp::SpectrumWindow::Hann)};
    bool prepared_ = false;
    bool dcBlocking_ = false;
    std::thread worker_;
};
