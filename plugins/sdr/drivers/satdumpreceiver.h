#pragma once

#include <nadir/dsp/Dsp.h>
#include <nadir/sdk/IqMetaTypes.h>
#include <QObject>
#include <QString>
#include <atomic>
#include <thread>

class SatDumpReceiver : public QObject {
    Q_OBJECT
public:
    struct Options {
        QString host;
        quint16 port = 5656;
        int device = 0;
        double sampleRate = 0.0;
        double frequency = 0.0;
        double shift = 0.0;
        bool dcBlocking = false;
    };

    ~SatDumpReceiver() override;
    void start(Options options);
    void stop();
    bool isRunning() const { return running_.load(); }
    double sampleRate() const { return sampleRate_.load(); }
    double frequencyHz() const { return frequencyHz_; }
    void setSpectrumSettings(std::size_t points, nadirstation::dsp::SpectrumWindow window) {
        fftSize_.store(points);
        fftWindow_.store(static_cast<int>(window));
    }

signals:
    void samplesReady(const std::shared_ptr<std::vector<std::complex<float>>>& samples);
    void spectrumReady(const std::vector<float>& db, double sampleRate);
    void sampleRateChanged(double sampleRate);
    void statusMessage(const QString& text);
    void deviceConnected(bool connected);
    void finished();

private:
    void run(const Options& options);

    std::atomic<bool> running_{false};
    std::atomic<double> sampleRate_{0.0};
    std::atomic<std::size_t> fftSize_{2048};
    std::atomic<int> fftWindow_{static_cast<int>(nadirstation::dsp::SpectrumWindow::Hann)};
    double frequencyHz_ = 0.0;
    std::thread worker_;
};
