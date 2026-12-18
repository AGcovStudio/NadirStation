#include "airspyreceiver.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QStringList>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <numeric>
#include <type_traits>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
using namespace std::chrono_literals;
struct airspy_device;
enum SampleType { Float32Iq = 0 };
struct Transfer {
    airspy_device* device;
    void* ctx;
    void* samples;
    int sampleCount;
    std::uint64_t droppedSamples;
    SampleType type;
};
using Callback = int (*)(Transfer*);

// The libairspy C ABI is loaded at runtime, so other inputs need no Airspy runtime.
class AirspyLibrary {
public:
    ~AirspyLibrary() {
#ifdef Q_OS_WIN
        if (module_) FreeLibrary(module_);
#endif
    }

    bool load() {
        const auto configured = qEnvironmentVariable("NADIRSTATION_AIRSPY_DLL");
#ifdef Q_OS_WIN
        const QDir app(QCoreApplication::applicationDirPath());
        const QStringList paths{configured, app.filePath("drivers/airspy/airspy.dll"),
                                app.filePath("airspy.dll"), app.filePath("libairspy.dll")};
        for (const auto& path : paths) {
            if (path.isEmpty()) continue;
            const auto absolute = QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()).toStdWString();
            module_ = LoadLibraryExW(absolute.c_str(), nullptr,
                                    LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
            if (module_) return true;
        }
        return false;
#else
        for (const auto& name : QStringList{configured, QStringLiteral("libairspy.so.0"),
                                          QStringLiteral("airspy")}) {
            if (name.isEmpty()) continue;
            library_.setFileName(name);
            if (library_.load()) return true;
        }
        return false;
#endif
    }

    template<class Fn> bool resolve(Fn& fn, const char* name) {
#ifdef Q_OS_WIN
        fn = std::bit_cast<Fn>(GetProcAddress(module_, name));
#else
        fn = reinterpret_cast<Fn>(library_.resolve(name));
#endif
        return fn != nullptr;
    }

private:
#ifdef Q_OS_WIN
    HMODULE module_ = nullptr;
#else
    QLibrary library_;
#endif
};

struct Api {
    int (*open)(airspy_device**);
    int (*close)(airspy_device*);
    int (*rates)(airspy_device*, std::uint32_t*, std::uint32_t);
    int (*type)(airspy_device*, SampleType);
    int (*rate)(airspy_device*, std::uint32_t);
    int (*frequency)(airspy_device*, std::uint32_t);
    int (*linearity)(airspy_device*, std::uint8_t);
    int (*sensitivity)(airspy_device*, std::uint8_t);
    int (*bias)(airspy_device*, std::uint8_t);
    int (*packing)(airspy_device*, std::uint8_t);
    int (*start)(airspy_device*, Callback, void*);
    int (*stop)(airspy_device*);
    int (*streaming)(airspy_device*);
    const char* (*errorName)(int);

    bool resolve(AirspyLibrary& lib) {
        lib.resolve(packing, "airspy_set_packing");
        lib.resolve(errorName, "airspy_error_name");
        return lib.resolve(open, "airspy_open") && lib.resolve(close, "airspy_close") &&
               lib.resolve(rates, "airspy_get_samplerates") && lib.resolve(type, "airspy_set_sample_type") &&
               lib.resolve(rate, "airspy_set_samplerate") && lib.resolve(frequency, "airspy_set_freq") &&
               lib.resolve(linearity, "airspy_set_linearity_gain") && lib.resolve(sensitivity, "airspy_set_sensitivity_gain") &&
               lib.resolve(bias, "airspy_set_rf_bias") && lib.resolve(start, "airspy_start_rx") &&
               lib.resolve(stop, "airspy_stop_rx") && lib.resolve(streaming, "airspy_is_streaming");
    }

    QString error(int code) const {
        return errorName ? QStringLiteral("%1 (%2)").arg(QString::fromLatin1(errorName(code))).arg(code)
                         : QString::number(code);
    }
};
}

AirspyReceiver::~AirspyReceiver() { stop(); }

void AirspyReceiver::setSpectrumSettings(std::size_t size, nadirstation::dsp::SpectrumWindow window) {
    fftSize_.store(size);
    fftWindow_.store(window);
}

void AirspyReceiver::start(Parameters parameters) {
    stop();
    parameters_ = parameters;
    gain_ = parameters.gain;
    queue_.clear();
    queuedSamples_ = queueDrops_ = usbDrops_ = 0;
    running_ = true;
    thread_.reset(QThread::create([this] { run(); }));
    thread_->start();
}

void AirspyReceiver::stop() {
    {
        std::lock_guard lock(queueMutex_);
        running_ = false;
    }
    queueReady_.notify_one();
    if (thread_) {
        thread_->wait();
        thread_.reset();
    }
}

int AirspyReceiver::enqueue(const float* iq, int count, std::uint64_t dropped) {
    if (!running_) return -1;
    if (!iq || count <= 0) return 0;
    // Copy before returning. libairspy owns and reuses the interleaved float buffer.
    auto samples = std::make_shared<Samples>(static_cast<std::size_t>(count));
    static_assert(std::is_trivially_copyable_v<std::complex<float>>);
    std::memcpy(static_cast<void*>(samples->data()), iq, samples->size() * sizeof(std::complex<float>));
    {
        std::lock_guard lock(queueMutex_);
        usbDrops_ += dropped;
        // Keep capture moving if the consumer stalls. Bound the queue to about 100 ms.
        const auto limit = static_cast<std::size_t>(parameters_.sampleRate / 10.0);
        while (!queue_.empty() && queuedSamples_ + samples->size() > limit) {
            const auto size = queue_.front()->size();
            queuedSamples_ -= size;
            queueDrops_ += size;
            queue_.pop_front();
        }
        queuedSamples_ += samples->size();
        queue_.push_back(std::move(samples));
    }
    queueReady_.notify_one();
    return 0;
}

void AirspyReceiver::run() {
    const auto status = receive();
    running_ = false;
    if (!status.isEmpty()) emit statusMessage(status);
    emit deviceConnected(false);
    emit finished();
}

QString AirspyReceiver::receive() {
    AirspyLibrary library;
    if (!library.load()) {
        return QStringLiteral("Airspy runtime unavailable. Install libairspy or set NADIRSTATION_AIRSPY_DLL to the x64 airspy.dll.");
    }
    Api api{};
    if (!api.resolve(library)) return QStringLiteral("The Airspy runtime is missing the libairspy receive API.");

    airspy_device* handle = nullptr;
    int rc = api.open(&handle);
    if (rc != 0 || !handle) {
        return QStringLiteral("Cannot open Airspy R2: %1. Check USB, WinUSB on Windows, and close other SDR apps.")
            .arg(api.error(rc));
    }
    const std::unique_ptr<airspy_device, decltype(api.close)> device(handle, api.close);

    std::uint32_t count = 0;
    rc = api.rates(handle, &count, 0);
    if (rc != 0 || count == 0 || count > 256)
        return QStringLiteral("Could not read Airspy sample rates: %1.").arg(api.error(rc));
    std::vector<std::uint32_t> rates(count);
    if ((rc = api.rates(handle, rates.data(), count)) != 0)
        return QStringLiteral("Could not read Airspy sample rates: %1.").arg(api.error(rc));

    QList<int> ratesKHz;
    QStringList rateLabels;
    std::sort(rates.begin(), rates.end());
    rates.erase(std::unique(rates.begin(), rates.end()), rates.end());
    for (const auto rate : rates) {
        if (rate > 0 && rate <= 61440000 && rate % 1000 == 0) ratesKHz.append(int(rate / 1000));
        rateLabels.append(QString::number(rate / 1e6, 'g', 7));
    }
    emit ratesDetected(ratesKHz);
    const auto rate = static_cast<std::uint32_t>(std::llround(parameters_.sampleRate));
    if (std::find(rates.begin(), rates.end(), rate) == rates.end()) {
        return QStringLiteral("Airspy R2 does not offer %1 MS/s. Available rates: %2 MS/s.")
            .arg(rate / 1e6, 0, 'g', 7).arg(rateLabels.join(QStringLiteral(", ")));
    }

    const auto setGain = parameters_.sensitivity ? api.sensitivity : api.linearity;
    const auto fail = [&api](const QString& step, int code) {
        return QStringLiteral("Airspy %1 failed: %2.").arg(step, api.error(code));
    };
    if ((rc = api.type(handle, Float32Iq)) != 0) return fail(QStringLiteral("IQ format"), rc);
    if ((rc = api.rate(handle, rate)) != 0) return fail(QStringLiteral("sample rate"), rc);
    if ((rc = api.frequency(handle, std::uint32_t(std::llround(parameters_.frequencyHz + parameters_.shiftHz)))) != 0)
        return fail(QStringLiteral("tuning"), rc);
    int gain = gain_.load();
    if ((rc = setGain(handle, std::uint8_t(gain))) != 0) return fail(QStringLiteral("gain"), rc);
    if (api.packing && (rc = api.packing(handle, 1)) != 0)
        emit statusMessage(QStringLiteral("Airspy USB packing unavailable: %1.").arg(api.error(rc)));
    if (!running_) return {};
    if ((rc = api.bias(handle, parameters_.bias ? 1 : 0)) != 0) return fail(QStringLiteral("bias tee"), rc);

    const auto callback = [](Transfer* transfer) -> int {
        return static_cast<AirspyReceiver*>(transfer->ctx)->enqueue(
            static_cast<const float*>(transfer->samples), transfer->sampleCount, transfer->droppedSamples);
    };
    rc = api.start(handle, callback, this);
    if (rc != 0) {
        api.bias(handle, 0);
        return fail(QStringLiteral("start RX"), rc);
    }
    emit deviceConnected(true);
    emit statusMessage(QStringLiteral("Airspy R2 connected · %1 MS/s · %2 MHz")
                           .arg(rate / 1e6, 0, 'f', 3).arg(parameters_.frequencyHz / 1e6, 0, 'f', 3));

    nadirstation::dsp::SpectrumTap spectrum;
    nadirstation::dsp::DcBlocker dc;
    nadirstation::dsp::FrequencyShifter shifter;
    dc.configure(parameters_.dcBlocking, rate);
    shifter.configure(parameters_.shiftHz, rate);
    using Clock = std::chrono::steady_clock;
    auto lastIq = Clock::now();
    auto nextCheck = lastIq;
    auto lastMetric = lastIq - 1s;
    std::deque<std::pair<Clock::time_point, float>> history;
    float peak = -120.0f;
    std::uint64_t reportedDrops = 0;
    QString endStatus;
    while (running_) {
        std::shared_ptr<Samples> samples;
        std::uint64_t drops;
        {
            std::unique_lock lock(queueMutex_);
            queueReady_.wait_until(lock, nextCheck, [this] { return !running_ || !queue_.empty(); });
            if (!running_) break;
            if (!queue_.empty()) {
                samples = std::move(queue_.front());
                queue_.pop_front();
                queuedSamples_ -= samples->size();
            }
            drops = queueDrops_ + usbDrops_;
        }
        const auto now = Clock::now();
        if (samples) {
            lastIq = now;
            dc.process(samples->data(), samples->size());
            shifter.process(samples->data(), samples->size());
            spectrum.feed(*samples, rate, fftSize_.load(), fftWindow_.load(),
                [&](const nadirstation::dsp::SpectrumResult& result) {
                    emit spectrumReady(result.db, rate);
                    if (now - lastMetric < 100ms) return;
                    lastMetric = now;
                    const float snr = result.snrDb;
                    peak = std::max(peak, snr);
                    history.emplace_back(now, snr);
                    while (now - history.front().first > 1s) history.pop_front();
                    const float sum = std::accumulate(history.begin(), history.end(), 0.f,
                        [](float value, const auto& sample) { return value + sample.second; });
                    emit metricsReady(snr, peak, sum / float(history.size()), rate);
                });
            emit samplesReady(samples);
        }
        if (now < nextCheck) continue;
        nextCheck = now + 100ms;
        if (api.streaming(handle) != 1 || now - lastIq > 5s) {
            endStatus = QStringLiteral("Airspy IQ stream stopped or stalled. Check the USB cable and port.");
            break;
        }
        if (const int nextGain = gain_.load(); nextGain != gain) {
            gain = nextGain;
            if ((rc = setGain(handle, std::uint8_t(gain))) != 0) emit statusMessage(fail(QStringLiteral("gain"), rc));
        }
        if (drops > reportedDrops) {
            if (reportedDrops == 0)
                emit statusMessage(QStringLiteral("Airspy IQ samples lost. Check USB bandwidth and system load."));
            reportedDrops = drops;
        }
    }
    api.bias(handle, 0);
    api.stop(handle);
    return endStatus;
}
