#include "uhdreceiver.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QLibrary>
#include <QStringList>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <type_traits>

namespace {
// Public UHD C ABI, loaded at runtime so the Windows MinGW build can also use
// Ettus's MSVC-built runtime. No C++ UHD objects cross the library boundary.
struct Usrp;
struct RxStream;
struct Metadata;
struct Subdevice;
struct StreamArgs {
    char* cpuFormat;
    char* wireFormat;
    char* args;
    std::size_t* channels;
    int channelCount;
};
struct StreamCommand {
    int mode;
    std::size_t sampleCount;
    bool now;
    std::int64_t seconds;
    double fraction;
};
struct TuneRequest { double frequency; int rfPolicy; double rf; int dspPolicy; double dsp; char* args; };
struct TuneResult { double clippedRf, targetRf, actualRf, targetDsp, actualDsp; };

struct Uhd {
    QLibrary library;
    int (*lastError)(char*, std::size_t);
    int (*makeUsrp)(Usrp**, const char*);
    int (*freeUsrp)(Usrp**);
    int (*makeSubdev)(Subdevice**, const char*);
    int (*freeSubdev)(Subdevice**);
    int (*setSubdev)(Usrp*, Subdevice*, std::size_t);
    int (*setRate)(Usrp*, double, std::size_t);
    int (*getRate)(Usrp*, std::size_t, double*);
    int (*setFrequency)(Usrp*, TuneRequest*, std::size_t, TuneResult*);
    int (*getFrequency)(Usrp*, std::size_t, double*);
    int (*setBandwidth)(Usrp*, double, std::size_t);
    int (*setGain)(Usrp*, double, std::size_t, const char*);
    int (*setAntenna)(Usrp*, const char*, std::size_t);
    int (*makeStream)(RxStream**);
    int (*freeStream)(RxStream**);
    int (*getStream)(Usrp*, StreamArgs*, RxStream*);
    int (*issue)(RxStream*, const StreamCommand*);
    int (*recv)(RxStream*, void**, std::size_t, Metadata**, double, bool, std::size_t*);
    int (*makeMetadata)(Metadata**);
    int (*freeMetadata)(Metadata**);
    int (*errorCode)(Metadata*, int*);
    int (*metadataError)(Metadata*, char*, std::size_t);

    Uhd() {
        QStringList paths;
        const auto override = qEnvironmentVariable("NADIRSTATION_UHD_DLL");
        if (!override.isEmpty()) {
            paths << QFileInfo(override).absoluteFilePath();
        } else {
#ifdef Q_OS_WIN
            paths << QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("uhd.dll"))
                  << QDir(qEnvironmentVariable("ProgramFiles")).filePath(QStringLiteral("UHD/bin/uhd.dll"));
#else
            paths << QStringLiteral("uhd");
#endif
        }
        for (const auto& path : paths) {
            library.setFileName(path);
            if (library.load()) break;
        }
        if (!library.isLoaded()) {
            throw std::runtime_error(QStringLiteral("Cannot load UHD. Install the Ettus UHD runtime or set "
                "NADIRSTATION_UHD_DLL to the UHD library. %1").arg(library.errorString()).toStdString());
        }
        const auto bind = [this](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(library.resolve(name));
            if (!fn) throw std::runtime_error(QStringLiteral("UHD library is missing %1").arg(QString::fromLatin1(name)).toStdString());
        };
        bind(lastError, "uhd_get_last_error");
        bind(makeUsrp, "uhd_usrp_make");
        bind(freeUsrp, "uhd_usrp_free");
        bind(makeSubdev, "uhd_subdev_spec_make");
        bind(freeSubdev, "uhd_subdev_spec_free");
        bind(setSubdev, "uhd_usrp_set_rx_subdev_spec");
        bind(setRate, "uhd_usrp_set_rx_rate");
        bind(getRate, "uhd_usrp_get_rx_rate");
        bind(setFrequency, "uhd_usrp_set_rx_freq");
        bind(getFrequency, "uhd_usrp_get_rx_freq");
        bind(setBandwidth, "uhd_usrp_set_rx_bandwidth");
        bind(setGain, "uhd_usrp_set_rx_gain");
        bind(setAntenna, "uhd_usrp_set_rx_antenna");
        bind(makeStream, "uhd_rx_streamer_make");
        bind(freeStream, "uhd_rx_streamer_free");
        bind(getStream, "uhd_usrp_get_rx_stream");
        bind(issue, "uhd_rx_streamer_issue_stream_cmd");
        bind(recv, "uhd_rx_streamer_recv");
        bind(makeMetadata, "uhd_rx_metadata_make");
        bind(freeMetadata, "uhd_rx_metadata_free");
        bind(errorCode, "uhd_rx_metadata_error_code");
        bind(metadataError, "uhd_rx_metadata_strerror");
    }

    void check(int status, const char* action) const {
        if (status == 0) return;
        std::array<char, 1024> message{};
        lastError(message.data(), message.size());
        throw std::runtime_error(QStringLiteral("%1 (UHD error %2): %3")
            .arg(QString::fromLatin1(action)).arg(status).arg(QString::fromUtf8(message.data())).toStdString());
    }
};

struct Session {
    Uhd& api;
    Usrp* usrp = nullptr;
    RxStream* stream = nullptr;
    Metadata* metadata = nullptr;
    Subdevice* subdevice = nullptr;
    bool started = false;
    ~Session() {
        if (started) {
            const StreamCommand stop{'o', 0, true, 0, 0.0};
            api.issue(stream, &stop);
        }
        if (metadata) api.freeMetadata(&metadata);
        if (stream) api.freeStream(&stream);
        if (subdevice) api.freeSubdev(&subdevice);
        if (usrp) api.freeUsrp(&usrp);
    }
};
} // namespace

UhdReceiver::UhdReceiver(QObject* parent) : QObject(parent) {}
UhdReceiver::~UhdReceiver() { stop(); }

void UhdReceiver::setSpectrumSettings(std::size_t fftSize, nadirstation::dsp::SpectrumWindow window) {
    fftSize_.store(fftSize);
    window_.store(window);
}

void UhdReceiver::start(const Parameters& parameters) {
    if (running_.exchange(true)) return;
    if (worker_.joinable()) worker_.join();
    gainDb_.store(parameters.gainDb);
    sampleRate_.store(0.0);
    frequencyHz_.store(0.0);
    try {
        worker_ = std::thread([this, parameters] { run(parameters); });
    } catch (const std::exception& ex) {
        running_.store(false);
        emit statusMessage(QStringLiteral("USRP B210: %1").arg(QString::fromUtf8(ex.what())));
        emit finished();
    }
}

void UhdReceiver::stop() {
    running_.store(false);
    if (worker_.joinable()) worker_.join();
}

void UhdReceiver::run(const Parameters& p) {
    try {
        Uhd api;
        Session s{api};
        QByteArray device = "type=b200";
        if (!p.serial.isEmpty()) device += ",serial=" + p.serial.toLatin1();
        api.check(api.makeUsrp(&s.usrp, device.constData()), "Open USRP B210");
        // Select a single physical frontend and map it to streamer channel 0.
        // This allows the B210's single-channel master clock range.
        api.check(api.makeSubdev(&s.subdevice, p.secondChannel ? "A:B" : "A:A"), "Select B210 RX frontend");
        api.check(api.setSubdev(s.usrp, s.subdevice, 0), "Apply B210 RX frontend");
        constexpr std::size_t channel = 0;
        api.check(api.setRate(s.usrp, p.sampleRate, channel), "Set B210 sample rate");
        double rate = 0.0;
        api.check(api.getRate(s.usrp, channel, &rate), "Read B210 sample rate");
        if (!std::isfinite(rate) || rate <= 0.0)
            throw std::runtime_error("UHD reported an invalid B210 sample rate.");
        api.check(api.setBandwidth(s.usrp, p.bandwidthHz > 0.0 ? p.bandwidthHz : rate, channel), "Set B210 bandwidth");
        api.check(api.setAntenna(s.usrp, p.sharedAntenna ? "TX/RX" : "RX2", channel), "Set B210 antenna");
        char noArgs[] = "";
        TuneRequest tune{p.frequencyHz + p.frequencyShiftHz, 'A', 0.0, 'A', 0.0, noArgs};
        TuneResult result{};
        api.check(api.setFrequency(s.usrp, &tune, channel, &result), "Tune B210");
        double tunedFrequency = 0.0;
        api.check(api.getFrequency(s.usrp, channel, &tunedFrequency), "Read B210 frequency");
        if (!std::isfinite(tunedFrequency) || tunedFrequency <= 0.0)
            throw std::runtime_error("UHD reported an invalid B210 frequency.");
        const double shiftHz = p.frequencyShiftHz == 0.0 ? 0.0 : tunedFrequency - p.frequencyHz;
        if (std::abs(shiftHz) >= Limits::maxShiftFraction * rate)
            throw std::runtime_error("The frequency shift is outside the actual B210 sample-rate range.");
        double gain = gainDb_.load();
        api.check(api.setGain(s.usrp, gain, channel, ""), "Set B210 gain");
        api.check(api.makeStream(&s.stream), "Create B210 streamer");
        api.check(api.makeMetadata(&s.metadata), "Create B210 RX metadata");
        char cpu[] = "fc32", sc8[] = "sc8", sc16[] = "sc16";
        std::size_t channels[] = {channel};
        StreamArgs args{cpu, p.eightBitWire ? sc8 : sc16, noArgs, channels, 1};
        api.check(api.getStream(s.usrp, &args, s.stream), "Configure B210 stream");
        if (running_.load()) {
            const StreamCommand start{'a', 0, true, 0, 0.0};
            api.check(api.issue(s.stream, &start), "Start B210 stream");
            s.started = true;
            frequencyHz_.store(tunedFrequency - shiftHz);
            sampleRate_.store(rate);
            emit sampleRateChanged(rate);
            emit deviceConnected(true);
            emit statusMessage(QStringLiteral("USRP B210 receiving at %1 MS/s").arg(rate / 1e6, 0, 'f', 3));
        }

        nadirstation::dsp::SpectrumTap tap;
        nadirstation::dsp::DcBlocker dc;
        nadirstation::dsp::FrequencyShifter shift;
        dc.configure(p.dcBlocking, rate);
        shift.configure(shiftHz, rate);
        auto lastSample = std::chrono::steady_clock::now();
        auto lastOverflow = lastSample - std::chrono::seconds(2);
        while (running_.load()) {
            const double nextGain = gainDb_.load();
            if (gain != nextGain) {
                api.check(api.setGain(s.usrp, nextGain, channel, ""), "Update B210 gain");
                gain = nextGain;
            }
            auto block = std::make_shared<std::vector<std::complex<float>>>(65536);
            void* buffers[] = {block->data()};
            std::size_t count = 0;
            api.check(api.recv(s.stream, buffers, block->size(), &s.metadata, 0.1, false, &count), "Receive B210 samples");
            int code = 0;
            api.check(api.errorCode(s.metadata, &code), "Read B210 RX status");
            const auto now = std::chrono::steady_clock::now();
            if (code == 8) {
                if (now - lastOverflow >= std::chrono::seconds(1)) {
                    emit statusMessage(QStringLiteral("USRP B210 samples lost (UHD stream overflow)."));
                    lastOverflow = now;
                }
            } else if (code != 0 && code != 1) {
                std::array<char, 512> message{};
                api.metadataError(s.metadata, message.data(), message.size());
                throw std::runtime_error(message.data());
            }
            if (count > 0) {
                lastSample = now;
                block->resize(count);
                dc.process(block->data(), count);
                shift.process(block->data(), count);
                tap.feed(*block, rate, fftSize_.load(), window_.load(),
                         [this, rate](const auto& spectrum) { emit spectrumReady(spectrum.db, rate); });
                emit samplesReady(block);
            } else if (now - lastSample >= std::chrono::seconds(5)) {
                throw std::runtime_error("No samples received for five seconds. Check the USB connection and UHD firmware.");
            }
        }
    } catch (const std::exception& ex) {
        if (running_.load()) emit statusMessage(QStringLiteral("USRP B210: %1").arg(QString::fromUtf8(ex.what())));
    }
    running_.store(false);
    emit deviceConnected(false);
    emit finished();
}
