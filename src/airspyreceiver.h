#pragma once

#include <QThread>
#include <QList>
#include <atomic>
#include <complex>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>
#include "iqmetatypes.h"
#include "spectrumtap.h"

class AirspyReceiver final : public QObject {
    Q_OBJECT
public:
    struct Parameters {
        double frequencyHz;
        double sampleRate;
        double shiftHz;
        int gain;
        bool sensitivity;
        bool bias;
        bool dcBlocking;
    };

    ~AirspyReceiver() override;
    void start(Parameters parameters);
    void stop();
    bool isRunning() const { return running_.load(); }
    double sampleRate() const { return parameters_.sampleRate; }
    double frequencyHz() const { return parameters_.frequencyHz; }
    void setGainLive(int gain) { gain_.store(gain); }
    void setSpectrumSettings(std::size_t size, nadirstation::dsp::SpectrumWindow window);

signals:
    void samplesReady(const std::shared_ptr<std::vector<std::complex<float>>>& samples);
    void spectrumReady(const std::vector<float>& db, double sampleRate);
    void metricsReady(float snr, float peakSnr, float avgSnr1s, double sampleRate);
    void ratesDetected(const QList<int>& ratesKHz);
    void statusMessage(const QString& text);
    void deviceConnected(bool connected);
    void finished();

private:
    using Samples = std::vector<std::complex<float>>;
    void run();
    QString receive();
    int enqueue(const float* iq, int count, std::uint64_t dropped);

    Parameters parameters_{};
    std::unique_ptr<QThread> thread_;
    std::atomic<bool> running_{false};
    std::atomic<int> gain_{0};
    std::atomic<std::size_t> fftSize_{2048};
    std::atomic<nadirstation::dsp::SpectrumWindow> fftWindow_{nadirstation::dsp::SpectrumWindow::Hann};
    std::mutex queueMutex_;
    std::condition_variable queueReady_;
    std::deque<std::shared_ptr<Samples>> queue_;
    std::size_t queuedSamples_ = 0;
    std::uint64_t queueDrops_ = 0;
    std::uint64_t usbDrops_ = 0;
};
