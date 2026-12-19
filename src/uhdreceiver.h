#pragma once

#include <QObject>
#include <QString>
#include <atomic>
#include <thread>
#include "iqmetatypes.h"
#include "spectrumtap.h"

class UhdReceiver : public QObject {
    Q_OBJECT
public:
    struct Limits {
        static constexpr double minSampleRate = 200000.0;
        static constexpr double maxSampleRate = 61440000.0;
        static constexpr double maxShiftFraction = 0.45;
        static constexpr double minGainDb = 0.0;
        static constexpr double maxGainDb = 76.0;
    };

    struct Parameters {
        double frequencyHz, sampleRate, bandwidthHz, gainDb, frequencyShiftHz;
        QString serial;
        bool secondChannel, sharedAntenna, eightBitWire, dcBlocking;
    };

    explicit UhdReceiver(QObject* parent = nullptr);
    ~UhdReceiver() override;
    void start(const Parameters& parameters);
    void stop();
    bool isRunning() const { return running_.load(); }
    double sampleRate() const { return sampleRate_.load(); }
    double frequencyHz() const { return frequencyHz_.load(); }
    void setGainLive(double gain) { gainDb_.store(gain); }
    void setSpectrumSettings(std::size_t fftSize, nadirstation::dsp::SpectrumWindow window);

signals:
    void samplesReady(const std::shared_ptr<std::vector<std::complex<float>>>& samples);
    void spectrumReady(const std::vector<float>& db, double sampleRate);
    void sampleRateChanged(double sampleRate);
    void statusMessage(const QString& text);
    void deviceConnected(bool connected);
    void finished();

private:
    void run(const Parameters& parameters);

    std::atomic<bool> running_{false};
    std::atomic<double> sampleRate_{0.0}, frequencyHz_{0.0}, gainDb_{0.0};
    std::atomic<std::size_t> fftSize_{2048};
    std::atomic<nadirstation::dsp::SpectrumWindow> window_{nadirstation::dsp::SpectrumWindow::Hann};
    std::thread worker_;
};
