#include "nadirstationdecoder.h"

#include <nadir/core/JsonPipeline.h>
#include <QCoreApplication>
#include <future>
#include <QImageWriter>
#include <cstring>
#include <QFileInfo>
#include "des.h"
#include "lritadd.h"
#include "dsp.h"
#include "imageproducts.h"
#include "svissrsoft.h"
#include "PictureCycle.h"
#include "SvissrLink.h"
#include "gvarengine.h"
#include "goessd.h"
#include "runtime_logger.h"
#include <QCoreApplication>
#include <QDateTime>
#include <QTimeZone>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDir>
#include <QFile>
#include <QStringList>
#include <QtGlobal>
#include <algorithm>
#include <limits>
#include <map>
#include <bit>
#include <exception>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>
#include <numeric>
#include <functional>
#include <iterator>
#include <unordered_map>
#include <atomic>
#include <chrono>
#include <QScopeGuard>

// Wall-clock seconds spent in the main stages of the FY-2 chain, for measuring the real-time margin.
// 0 demodulator, 1 frame locker, 2 decodeFrame (sector checks, soft stage, line assembly),
// 3 soft-decision stage alone (inside 2). Read by the tools; a few clock reads per block, nothing more.
namespace nadirstation {
std::atomic<double> g_stageSeconds[4] = {0.0, 0.0, 0.0, 0.0};
}
namespace {
inline void addStageTime(int slot, std::chrono::steady_clock::time_point since) {
    const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - since).count();
    nadirstation::g_stageSeconds[slot].fetch_add(s, std::memory_order_relaxed);
}
}


namespace {
// Lossless PNG at a light zlib level (Qt quality 80): a 9164 x 5076 VIS image is written in 0.76 s
// instead of 2.2 s, for files about 14 % larger. The end-of-image product set is a dozen such
// files, written on the decoder thread.
bool savePng(const QImage& image, const QString& path) {
    QImageWriter writer(path, "png");
    writer.setQuality(80);
    return writer.write(image);
}
}  // namespace

NadirStationDecoder::NadirStationDecoder(QObject* parent) : QObject(parent) {
    // The S-VISSR receiver reports what a page used to subscribe to as a signal. This is the whole
    // glue between a link that knows nothing about windows and the windows that show it.
    svissr_.sink.log = [this](const QString& line) { nadirstation::log::write(line); };
    svissr_.sink.status = [this](const QString& line) { emit statusMessage(line); };
    svissr_.sink.archiveFrame = [this](const QString& name, const std::uint8_t* data, qsizetype size) {
        writeFrameArchive(name, data, size);
    };
    svissr_.sink.telemetry = [this](const QByteArray& block) { emit telemetryUpdated(block); };
    svissr_.sink.docPayload = [this](const QByteArray& payload, bool crcPassed) {
        emit docPayloadUpdated(payload, crcPassed);
    };
    svissr_.sink.identity = [this](int id, double longitude, int confirmations, bool confirmed) {
        emit satelliteIdentityUpdated(id, longitude, confirmations, confirmed);
    };
    svissr_.sink.orbitAttitude = [this](const QByteArray& block) { emit orbitAttitudeUpdated(block); };
    svissr_.sink.manamProgress = [this](int revision, int groups) { emit manamProgress(revision, groups); };
    svissr_.sink.manamComplete = [this](int revision, const QByteArray& schedule) {
        emit manamUpdated(revision, schedule);
    };
    svissr_.sink.manamReset = [this] { emit manamReset(); };
    svissr_.sink.calibration = [this](const QByteArray& block) { emit calibration2Updated(block); };
    svissr_.sink.calibrationReset = [this] { emit calibration2Reset(); };
    svissr_.sink.beginSession = [this] { beginObservation(); return sessionDir_; };
    qRegisterMetaType<nadirstation::diag::Snapshot>("nadirstation::diag::Snapshot");
    qRegisterMetaType<nadirstation::fy4hrit::Snapshot>("nadirstation::fy4hrit::Snapshot");
    // Every link reports its symbol SNR through this signal; the Decoder page's demodulator stage
    // reads the last value from here instead of each link keeping a copy for it.
    connect(this, &NadirStationDecoder::demodSnrMetricsReady, this,
            [this](float snr, float, float) { diagSnrDb_.store(snr, std::memory_order_relaxed); }, Qt::DirectConnection);
    ingressTimer_ = new QTimer(this);
    ingressTimer_->setInterval(5);
    ingressTimer_->setTimerType(Qt::PreciseTimer);
    connect(ingressTimer_, &QTimer::timeout, this, [this]{
        if(!((isHrit()||isGvar()||isGoesSd()||isFy4Hrit()||isElektroHrit()||isPolar()) && hritDspRunningNow())) drainQueuedSamplesLimited(8);
        if(isHrit())publishHritPreview();
        if(isElektro())publishElektro();
        if(isGvar())publishGvarUpdates();
        if(isGoesSd())publishGoesSdUpdates();
        if(isFy4Hrit())publishFy4Updates();
    });
}

void NadirStationDecoder::setOutputRoot(const QString& root) {
    outputRoot_ = root;
    QDir().mkpath(outputRoot_);
    configureGk2aProducts();
}

void NadirStationDecoder::configurePsk() {
    pskDemod_.setQpsk(isHrit());
    // HRIT: the link decoder (Viterbi, sync, Reed-Solomon) runs on its own thread so a busy machine
    // does not overflow the IQ queue and drop blocks of samples.
    hritDecoder_.setAsync(isHrit());
    hritDecoder_.reset(); hritAssembler_.reset(); hritAssembler_.setStrict(true); hritAssembler_.setLossTolerant(true);
    hritFilesCompleted_=0;
    hritIqSamples_=0;
    lastHritProgressStatusMs_=0;
    if(hritImages_)hritImages_->reset();
    if(isGvar()){
        // GVAR has its own BPSK chain, block deframer and image assembler (gvarengine.h).
        if(!gvar_)gvar_=std::make_unique<nadirstation::gvar::Engine>();
        gvar_->setOutputRoot(outputRoot_);
        gvar_->setFrameSink(frameExport_ ? [this](const QByteArray& data) {
            writeFrameArchive(QStringLiteral("gvar_blocks.bin"), reinterpret_cast<const std::uint8_t*>(data.constData()), data.size());
        } : nadirstation::gvar::Engine::FrameSink{});
        gvar_->configure(sampleRate_,symbolRate_,rrcAlpha_,pllBandwidth_);
        gvar_->reset();
    }
    if(isGoesSd()){
        if(!goessd_)goessd_=std::make_unique<nadirstation::goessd::Engine>();
        goessd_->setOutputRoot(outputRoot_);
        goessd_->setFrameSink(frameExport_ ? [this](const QByteArray& data) {
            writeFrameArchive(QStringLiteral("goes_sd_imager.bin"), reinterpret_cast<const std::uint8_t*>(data.constData()), data.size());
        } : nadirstation::goessd::Engine::FrameSink{});
        goessd_->configure(sampleRate_);
        goessd_->reset();
    }
    if(isFy4Hrit()){
        // FY-4C HRIT: DVB-S2 receiver with its own matched filter, PLHEADER tracking and LDPC (fy4hrit.h).
        // FY-4B HRIT-II (6 MSym/s, QPSK 8/9) has its own engine (fy4bhrit.h); the two share one interface
        const bool wantB=isFy4bHrit();
        if(fy4_ && (fy4_->linkName()==QStringLiteral("FY-4B HRIT-II"))!=wantB) fy4_.reset();
        if(!fy4_){ if(wantB) fy4_=std::make_unique<nadirstation::fy4bhrit::Engine>(); else fy4_=std::make_unique<nadirstation::fy4hrit::Engine>(); }
        fy4_->setOutputRoot(outputRoot_);
        fy4_->configure(sampleRate_,symbolRate_);
        fy4LastSnapshotMs_=0;
    }
    // HRIT runs on its own QPSK demodulator (polyphase matched filter, works from 1.5 samples a
    // symbol); see processHritSamples().
    if (isHrit() && sampleRate_ >= 1.05 * symbolRate_)
        hritDemod_.configure(static_cast<float>(sampleRate_), static_cast<float>(symbolRate_),
                             rrcAlpha_, kHritCarrierLoopBw, kHritTimingLoopBw);
    // PskDemod upsamples rates below three samples/symbol before timing recovery. Reject only
    // rates that cannot contain the configured RRC signal bandwidth, rather than requiring 2 sps.
    const double minimumRate = symbolRate_ * (1.0 + static_cast<double>(rrcAlpha_));
    // FY-2 S-VISSR is unfiltered rectangular NRZ: integrate-and-dump is its matched filter (about
    // 0.4 dB better than an RRC in simulation). Other BPSK links are RRC-shaped.
    // ELEKTRO-L HRIT: offset-QPSK demodulator and the 8-hypothesis link decoder on its own thread.
    elektroHrit_.setAsync(false);
    elektroHrit_.setOffsetPairing(isElektroHrit());
    elektroHrit_.reset();
    if (isElektroHrit()) {
        elektroHrit_.setAsync(true);
        elektroOqpsk_.setOffsetQ(true);
        elektroOqpsk_.setAcquisition(kElektroAcqBlocks, kElektroAcqMaxHz);
        if (sampleRate_ >= 1.6 * symbolRate_)
            elektroOqpsk_.configure(static_cast<float>(sampleRate_), static_cast<float>(symbolRate_), rrcAlpha_,
                                    kElektroCarrierLoopBw, kElektroTimingLoopBw);
    }
    configurePolar();
    if (isMeteorLrpt()) meteorLrpt_.configure(sampleRate_);
    pskDemod_.setRectangularPulse(!isHrit() && !isGk2a() && !isGgak() && !isElektro() && fy2RectMatched_);
    if (sampleRate_ >= minimumRate)
        pskDemod_.configure(static_cast<float>(sampleRate_), static_cast<float>(symbolRate_), rrcAlpha_, pllBandwidth_);
}

void NadirStationDecoder::setSampleRate(double sampleRate) {
    std::unique_lock<std::mutex> dspGuard(hritDspMutex_, std::defer_lock);
    if (hritDspRunningNow()) dspGuard.lock();
    // Any rate from 1 kS/s. This used to ignore everything up to 100 kS/s, so a 60 kS/s recording
    // was decoded as if it were still at the previous rate (2.5 MS/s) and nothing locked.
    if (sampleRate > 1000.0) {
        const bool changed = std::fabs(sampleRate_ - sampleRate) > 0.5;
        sampleRate_ = sampleRate;
        if (changed) lowRateReported_ = false;
        // Metrics are emitted periodically while receiving.  Do NOT rebuild the
        // demodulator (filters, AGC, carrier and timing loops) when the rate is unchanged: that would
        // reset the carrier/timing loops every 100 ms and destroy lock.
        if (changed) {
            configurePsk();
            if (isGk2a()) resetGk2aLinkForRetune();
        }
    }
}

void NadirStationDecoder::setSymbolRate(double symbolRate) {
    std::unique_lock<std::mutex> dspGuard(hritDspMutex_, std::defer_lock);
    if (hritDspRunningNow()) dspGuard.lock();
    if (!(symbolRate > 1000.0)) return;
    const bool wasGk2a = isGk2a();
    const bool changed = std::fabs(symbolRate_ - symbolRate) > 0.5;
    symbolRate_ = symbolRate;
    if (!changed) return;
    // Reconfigure and drop anything already accumulated: the RRC filter, the input decimation and
    // the timing loop all scale with the symbol rate, so samples buffered at the old rate would
    // be interpreted with the new filters and produce a constellation that means nothing.
    lowRateReported_ = false;
    configurePsk();
    pskDemod_.reset();
    dspAccumulator_.clear();
    displayAccumulator_.clear();
    displaySamplesSinceUpdate_ = 0;
    if (wasGk2a || isGk2a()) resetGk2aLinkForRetune();
}

void NadirStationDecoder::setDemodParameters(float rrcAlpha, float pllBandwidth) {
    std::unique_lock<std::mutex> dspGuard(hritDspMutex_, std::defer_lock);
    if (hritDspRunningNow()) dspGuard.lock();
    rrcAlpha_ = std::clamp(rrcAlpha, 0.05f, 1.0f);
    pllBandwidth_ = std::clamp(pllBandwidth, 0.0005f, 0.25f);
    configurePsk();
    if (isGk2a()) resetGk2aLinkForRetune();
}

void NadirStationDecoder::setIngressBackpressureEnabled(bool enabled) {
    ++ingressBackpressureEpoch_;
    ingressBackpressureEnabled_.store(enabled, std::memory_order_release);
    if (!enabled) ingressCv_.notify_all();
}

void NadirStationDecoder::resetGk2aLinkForRetune() {
    // A rate or loop change invalidates recovered symbols and assembled frames.
    gk2aLritLink_.reset();
    hritDecoder_.reset(); hritAssembler_.reset(); hritAssembler_.setStrict(true); hritAssembler_.setLossTolerant(true);
    if(hritImages_)hritImages_->reset();
    lock_ = 0;
}

QString NadirStationDecoder::spacecraftFolder() const {
    // The folder name is the spacecraft, so a directory listing says what produced its contents.
    // UNKNOWN rather than an empty string when nothing is selected: a session that starts before
    // the operator picks a satellite must still land somewhere findable.
    const QString name = satelliteName_.trimmed();
    if (name.isEmpty()) return QStringLiteral("UNKNOWN");
    if (name.compare(QStringLiteral("GK-2A"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("GK-2A");
    if (name.compare(QStringLiteral("FY-2G"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("FY-2G");
    if (name.compare(QStringLiteral("FY-2H"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("FY-2H");
    if (name.contains(QStringLiteral("ELEKTRO"), Qt::CaseInsensitive))
        return QStringLiteral("ELEKTRO-L");
    if (name.startsWith(QStringLiteral("MetOp"), Qt::CaseInsensitive)) return QStringLiteral("MetOp");
    if (name.startsWith(QStringLiteral("METEOR"), Qt::CaseInsensitive)) return QStringLiteral("METEOR");
    return name;
}

void NadirStationDecoder::beginObservation() {
    frameFiles_.clear();
    const QString stamp = QDateTime::currentDateTimeUtc().toString("yyyyMMdd_HHmmss_zzz");
    // <root>/<spacecraft>/<timestamp>/...
    const QString spacecraftDir = QDir(outputRoot_).filePath(spacecraftFolder());
    sessionDir_ = QDir(spacecraftDir).filePath(stamp);
    // GK-2A HRIT, GOES GVAR and the polar passes write their own products, straight into <root>/<spacecraft>/<observation time>/
    // (the engines create that folder when something is saved). A session folder made here would only stay empty.
    const QString folder = spacecraftFolder();
    // MetOp / METEOR passes go to <root>/<MetOp|METEOR>/<AHRPT|HRPT>_<first line time>/ (finalizePolarPass).
    const bool ownsItsFolders = folder == QStringLiteral("GK-2A HRIT") || folder == QStringLiteral("GOES GVAR") || folder == QStringLiteral("GOES SD") || folder == QStringLiteral("FY-4C HRIT") || folder == QStringLiteral("FY-4B HRIT") || isPolar();
    if (!ownsItsFolders) {
        QDir().mkpath(spacecraftDir);
        QDir().mkpath(sessionDir_);
    }
    observationFinalized_ = false;
    svissr_.configure(outputRoot_, folder, sourceLabel_, sampleRate_);
}

void NadirStationDecoder::resetDecoderState() {
    resetPipelineDiag();
    // The selected chain starts from scratch, and the selection itself is re-evaluated: the rate
    // and the spacecraft may both have moved since it was made.
    if (pipeline_) {
        pipeline_->stop();
        pipeline_->reset();
    }
    if (jsonPipeline_) {
        jsonPipeline_->stop();
        jsonPipeline_->reset();
    }
    pipelineDirty_ = true;
    if (isMeteorLrpt()) {
        meteorLrptImages_ = {};
        meteorLrptPreviewAt_ = 0;
        meteorLrptMoment2_ = meteorLrptMoment4_ = 0.0;
    }
    svissr_.reset();
    svissr_.configure(outputRoot_, spacecraftFolder(), sourceLabel_, sampleRate_);
    gk2aLritProducts_.reset();
    goodFrames_ = badFrames_ = 0;
    lock_ = 0;
    softQuality_ = 0.0f;
    carrierOffsetHz_ = 0.0f;
    nrzmLastBit_ = 0;
    nrzmLastReliability_ = 255;
    configurePsk();
    dspAccumulator_.clear();
    displayAccumulator_.clear();
    displaySamplesSinceUpdate_ = 0;
    firstDspWindow_ = true;
    {
        std::lock_guard<std::mutex> lock(ingressMutex_);
        ingressQueue_.clear();
        ingressQueuedSamples_ = 0;
    }
    ingressCv_.notify_all();
    lastConstellationEmitMs_ = 0;
    lastHritNoFrameStatusMs_ = 0;
    lastStatsEmitMs_ = 0;
    lastDspLogMs_ = 0;
    lastSnrMetricEmitMs_ = 0;
    peakDemodSnr_ = 0.0f;
    hritSnrY1_ = hritSnrY2_ = 0.0;
    demodSnrHistory_.clear();
    observationFinalized_ = false;
    // Start every session with fresh streaming demodulator and decoder state.
    gk2aLritLink_.reset();
    gk2aStreamMs_ = 0;
    gk2aStreamMsExact_ = 0.0;
    hritDecoder_.reset(); hritAssembler_.reset(); hritAssembler_.setStrict(true); hritAssembler_.setLossTolerant(true);
    if(hritImages_)hritImages_->reset();
    pskDemod_.reset();
    hritDemod_.reset();
    if(gvar_&&isGvar())gvar_->reset();
    if(goessd_&&isGoesSd())goessd_->reset();
    if(fy4_&&isFy4Hrit())fy4_->reset();
    resetGgak();
    elektroLrit_.reset();
    elektroLrit_.setRescueEnabled(true);
    elektroHrit_.reset();
    elektroOqpsk_.reset();
    resetPolar();
    elektroAssembler_.reset();
    elektroAssembler_.setStrict(true);
    elektroAssembler_.setLossTolerant(true);
    elektroSnrY1_ = elektroSnrY2_ = 0.0;
    elektroStreamMs_ = elektroLastGoodMs_ = elektroLastReacqMs_ = 0.0;
    elektroGoodSeen_ = 0;
    elektroReacq_ = 0;
    elektroEverLocked_ = false;
    elektroProgressMs_ = 0;
    elektroFiles_ = 0;
    if (isElektro()) {
        const QString service = isElektroHrit() ? QStringLiteral("HRIT") : QStringLiteral("LRIT");
        elektroProducts_ = std::make_unique<nadirstation::elektro::XritProducts>(service);
    }
}

void NadirStationDecoder::setEnabled(bool enabled) {
    try {
        setEnabledImpl(enabled);
    } catch (const std::exception& e) {
        // An exception leaving a slot on the decoder thread would end the process (std::terminate)
        // with nothing in the log; it is recorded here and the decoder is left stopped.
        enabled_ = false;
        stopping_ = false;
        nadirstation::log::write(QStringLiteral("decoder setEnabled(%1) failed: %2")
            .arg(enabled ? QStringLiteral("true") : QStringLiteral("false"), QString::fromLocal8Bit(e.what())));
        nadirstation::log::flush();
        emit statusMessage(QStringLiteral("Error while starting / stopping the decoder: %1").arg(QString::fromLocal8Bit(e.what())));
    } catch (...) {
        enabled_ = false;
        stopping_ = false;
        nadirstation::log::write(QStringLiteral("decoder setEnabled(%1) failed with a non-standard exception")
            .arg(enabled ? QStringLiteral("true") : QStringLiteral("false")));
        nadirstation::log::flush();
    }
}

void NadirStationDecoder::setEnabledImpl(bool enabled) {
    // A ported chain flushes its observation on stop, so it is told before the queue drains.
    if (!enabled) {
        if (pipeline_) pipeline_->stop();
        if (jsonPipeline_) jsonPipeline_->stop();
    }
    if (enabled) {
        stopping_ = false;
        nadirstation::log::setArmed(1, true);
        resetDecoderState();
        beginObservation();
            enabled_ = true;
        if (isHrit() || isGvar() || isGoesSd() || isFy4Hrit() || isElektroHrit() || isPolar()) startHritDsp();
        if (ingressTimer_ && !ingressTimer_->isActive()) ingressTimer_->start();
        nadirstation::log::write(QStringLiteral(
            "Decoder enabled; inputRate=%1 decimation=%2 demodRate=%3 samples/symbol=%4")
            .arg(sampleRate_, 0, 'f', 0)
            .arg(pskDemod_.inputDecimation())
            .arg(pskDemod_.sampleRate(), 0, 'f', 0)
            .arg(pskDemod_.sampleRate() / pskDemod_.symbolRate(), 0, 'f', 3));
        if (isMeteorLrpt()) {
            emit statusMessage(QStringLiteral("METEOR LRPT: OQPSK 72 ksym/s, soft Viterbi and Reed–Solomon."));
        } else if (isPolar())
            emit statusMessage(isMetop()
                ? QStringLiteral("MetOp AHRPT: QPSK 2.33 Msym/s, soft-decision Viterbi + RS, waiting for AVHRR lines…")
                : QStringLiteral("METEOR HRPT: PM / Manchester 665.4 kbit/s, soft-decision matched filter, waiting for MSU-MR lines…"));
        else if (isElektro())
            emit statusMessage(isElektroHrit()
                ? QStringLiteral("ELEKTRO-L HRIT: OQPSK 1.15 Msym/s, soft-decision Viterbi + RS, waiting for CADUs…")
                : QStringLiteral("ELEKTRO-L LRIT: BPSK 294 ksym/s, soft-decision Viterbi + RS, waiting for CADUs…"));
        else
        emit statusMessage(isFy4bHrit() ? QStringLiteral("FY-4B HRIT-II: DVB-S2 QPSK 8/9 6.0 MSym/s, LDPC soft decoding with structure priors, waiting for PLHEADER…")
                           : isFy4Hrit() ? QStringLiteral("FY-4C HRIT: DVB-S2 8PSK 3/4 %1 MSym/s, LDPC soft decoding with rescue, waiting for PLHEADER…").arg(symbolRate_ / 1e6, 0, 'f', 1)
                           : isGoesSd() ? QStringLiteral("GOES SD: imager 2.6208 Mbit/s + sounder 40 kbit/s, soft-decision, waiting for sync…")
                           : isGvar() ? QStringLiteral("GOES GVAR: BPSK 2.111 Msym/s, soft-decision block sync + soft pixel recovery, waiting for GVAR sync…")
                           : isHrit() ? QStringLiteral("GK-2A HRIT: QPSK 3 Msym/s, soft-decision decoding, waiting for CADUs / VIS segments…") : QStringLiteral("FY-2G S-VISSR: 660 kbit/s BPSK→NRZ-M, waiting for S-VISSR PN sync…"));
        return;
    }

    if (enabled_.load()) {
        nadirstation::log::write(QStringLiteral("Decoder stopping: refusing new IQ, draining %1 queued samples")
            .arg(static_cast<qulonglong>(ingressQueuedSamples_.load())));
        // Refuse new IQ first, so the drain below empties what is queued and then ends even while
        // a receiver keeps delivering; wake a capture thread that is waiting on backpressure.
        stopping_ = true;
        ingressCv_.notify_all();
        if (ingressTimer_) ingressTimer_->stop();
        stopHritDsp();
        drainQueuedSamples();
        enabled_ = false;
        ingressCv_.notify_all();
        nadirstation::log::setArmed(1, false);   // building the final products can take a while; not a hang
        finishDecoding();
        frameFiles_.clear();
        stopping_ = false;
        nadirstation::log::write(QStringLiteral("Decoder stopped"));
        nadirstation::log::flush();
    } else {
        enabled_ = false;
        emit statusMessage(QStringLiteral("FY-2G decoder stopped."));
    }
}

void NadirStationDecoder::processSamples(const std::shared_ptr<std::vector<std::complex<float>>>& samples) {
    if (!samples || samples->empty() || samples->size()>MAX_INGRESS_SAMPLES || !enabled_.load() || stopping_.load()) return;

    std::unique_lock<std::mutex> lock(ingressMutex_);
    if (ingressBackpressureEnabled_.load(std::memory_order_acquire)) {
        constexpr std::size_t HIGH_WATER = 4u * 1024u * 1024u;
        const bool wasFull=ingressQueuedSamples_.load(std::memory_order_relaxed)>HIGH_WATER;
        const auto waitStarted=std::chrono::steady_clock::now();
        ingressCv_.wait(lock, [this] {
            return !enabled_.load() || stopping_.load() ||
                   !ingressBackpressureEnabled_.load(std::memory_order_acquire) ||
                   ingressQueuedSamples_.load(std::memory_order_relaxed) <= HIGH_WATER;
        });
        if(wasFull){
            const auto now=std::chrono::steady_clock::now();
            static thread_local auto lastWarning=std::chrono::steady_clock::time_point{};
            const auto waitMs=std::chrono::duration_cast<std::chrono::milliseconds>(now-waitStarted).count();
            if(waitMs>0) ingressWaitMs_.fetch_add(uint64_t(waitMs), std::memory_order_relaxed);
            if(waitMs>=20 && (lastWarning.time_since_epoch().count()==0 || now-lastWarning>std::chrono::seconds(5))){
                nadirstation::log::write(QStringLiteral("IQ ingress backpressure: receiver waited %1 ms; live SDR buffers may overflow if DSP falls behind").arg(waitMs));
                lastWarning=now;
            }
        }
    }
    if (!enabled_.load() || stopping_.load()) return;

    // With backpressure the capture thread is held at the high-water mark, so this cannot be reached.
    // Without it -- a harness that has not enabled it, or an operator who has turned it off -- the
    // queue is the only thing standing between a DSP that has fallen behind and unbounded growth.
    // A nine-minute run in exactly that state reached 4.9 GB, at about 9 MB a second, and stopped
    // producing files. Samples that cannot be processed in time are worth less than the memory they
    // are held in: the newest ones describe the present and the oldest describe a past that has
    // already been missed.
    while (ingressQueuedSamples_ + samples->size() > MAX_INGRESS_SAMPLES && !ingressQueue_.empty()) {
        const std::size_t dropped = ingressQueue_.front() ? ingressQueue_.front()->size() : 0;
        ingressQueue_.pop_front();
        ingressDroppedSamples_.fetch_add(dropped, std::memory_order_relaxed);
        ingressQueuedSamples_ -= std::min<std::size_t>(ingressQueuedSamples_, dropped);
        if (!ingressDropReported_) {
            ingressDropReported_ = true;
            nadirstation::log::write(QStringLiteral(
                "decoder ingress over %1 samples with backpressure off; the oldest blocks are being "
                "dropped rather than held").arg(static_cast<qulonglong>(MAX_INGRESS_SAMPLES)));
            nadirstation::log::flush();
        }
    }
    ingressQueue_.push_back(samples);
    ingressQueuedSamples_ += samples->size();
    if (hritDspRunning_) dspCv_.notify_one();
}


void NadirStationDecoder::drainQueuedSamples() {
    drainQueuedSamplesLimited(std::numeric_limits<std::size_t>::max());
}

void NadirStationDecoder::drainQueuedSamplesLimited(std::size_t maxBlocks) {
    // Drain all currently available capture blocks. The capture thread can keep
    // appending while the DSP worker is busy; it never touches dspAccumulator_.
    nadirstation::log::beat(1);
    for (std::size_t blockIndex=0;blockIndex<maxBlocks;++blockIndex) {
        nadirstation::log::beat(1);
        std::shared_ptr<std::vector<std::complex<float>>> block;
        {
            std::lock_guard<std::mutex> lock(ingressMutex_);
            if (ingressQueue_.empty()) break;
            block = std::move(ingressQueue_.front());
            ingressQueue_.pop_front();
            ingressQueuedSamples_ -= std::min<std::size_t>(ingressQueuedSamples_, block ? block->size() : 0);
        }
        ingressCv_.notify_one();
        if (block && !block->empty()) {
            // With the dedicated DSP thread running (HRIT, GVAR, GOES SD, ELEKTRO HRIT, polar), that
            // thread processes blocks under hritDspMutex_. A caller draining here at the same time
            // would run processSamplesCore concurrently with it, so take the same lock.
            std::unique_lock<std::mutex> dspGuard(hritDspMutex_, std::defer_lock);
            if (hritDspRunningNow()) dspGuard.lock();
            processSamplesCore(block);
        }
    }
}

void NadirStationDecoder::processSamplesCore(const std::shared_ptr<std::vector<std::complex<float>>>& samples) {
    if (!samples || samples->empty()) return;
    // Decoder page: signal time, DSP time and a snapshot of every stage, whichever branch returns below.
    const auto tDiag = std::chrono::steady_clock::now();
    const auto diagGuard = qScopeGuard([this, n = samples->size(), tDiag] {
        pipelineTick(n, std::chrono::duration<double>(std::chrono::steady_clock::now() - tDiag).count());
    });
    static quint64 blockCounter = 0;
    const quint64 ingressId = ++blockCounter;

    // A ported downlink runs entirely inside its plugin; the chains below are the ones still here.
    if (pipelineDirty_.load(std::memory_order_relaxed)) selectPipeline();
    if (auto* active = activePipeline()) {
        active->process(samples);
        return;
    }

    // Advance signal time before the GK-2A carrier-search early return below. Reacquisition runs
    // through that branch; advancing the clock only after a winner existed froze time at the loss
    // point, so the reopened search could never age or publish fresh link state.
    if (isGk2a() && sampleRate_ > 0.0) {
        gk2aStreamMsExact_ += static_cast<double>(samples->size()) * 1000.0 / sampleRate_;
        gk2aStreamMs_ = static_cast<qint64>(std::llround(gk2aStreamMsExact_));
    }

    if(isFy4Hrit()) {
        try { processFy4Samples(*samples); }
        catch(const std::exception& e){ emit statusMessage(QStringLiteral("%1 error: %2").arg(fy4_ ? fy4_->linkName() : QStringLiteral("FY-4 HRIT"), QString::fromUtf8(e.what()))); }
        return;
    }
    if (isMeteorLrpt()) {
        processMeteorLrpt(*samples);
        return;
    }
    if(isGoesSd()) {
        try { processGoesSdSamples(*samples); }
        catch(const std::exception& e){ emit statusMessage(QStringLiteral("GOES SD error: %1").arg(QString::fromUtf8(e.what()))); }
        return;
    }
    if(isGvar()) {
        try { processGvarSamples(*samples); }
        catch(const std::exception& e){ emit statusMessage(QStringLiteral("GVAR error: %1").arg(QString::fromUtf8(e.what()))); }
        return;
    }
    if(isPolar()) {
        try { processPolarSamples(*samples); }
        catch(const std::exception& e){ emit statusMessage(QStringLiteral("HRPT error: %1").arg(QString::fromUtf8(e.what()))); }
        return;
    }
    if(isElektro()) {
        try { processElektroSamples(*samples); }
        catch(const std::exception& e){ emit statusMessage(QStringLiteral("ELEKTRO-L error: %1").arg(QString::fromUtf8(e.what()))); }
        return;
    }
    if(isHrit()) {
        try { processHritSamples(*samples); }
        catch(const std::exception& e){ emit statusMessage(QStringLiteral("HRIT error: %1").arg(QString::fromUtf8(e.what()))); }
        return;
    }
    if (isGgak()) {
        try {
            processGgakSamples(*samples);
        } catch (const std::exception& e) {
            nadirstation::log::write(QStringLiteral("GGAK exception: %1").arg(QString::fromUtf8(e.what())));
        }
        return;
    }

    const double minimumPskRate = symbolRate_ * (1.0 + static_cast<double>(rrcAlpha_));
    if (sampleRate_ < minimumPskRate) {
        if (!lowRateReported_) {
            lowRateReported_ = true;
            const QString msg = QStringLiteral("Sample rate %1 kS/s is below the %2 kS/s the RRC signal bandwidth needs; cannot demodulate. Use a recording with a higher sample rate.")
                .arg(sampleRate_ / 1e3, 0, 'f', 1).arg(minimumPskRate / 1e3, 0, 'f', 1);
            nadirstation::log::write(msg);
            emit statusMessage(msg);
        }
        return;
    }

    try {
        // IMPORTANT: this is a streaming demodulator. Its carrier measurement, AGC, matched
        // filter, carrier and timing loops live in pskDemod_ and keep their state across every
        // IQ block. We do NOT restart acquisition at a block boundary.
        const auto tDemod = std::chrono::steady_clock::now();
        const auto demod = pskDemod_.process(*samples);
        addStageTime(0, tDemod);
        carrierOffsetHz_ = demod.carrierOffsetHz;
        if (!demod.symbols.empty()) fy2TimingQuality_ = demod.timingQuality;
        if (!demod.symbols.empty()) {
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            if (lastSnrMetricEmitMs_ == 0 || nowMs - lastSnrMetricEmitMs_ >= 100) {
                // From the constellation's covariance, not from its fourth moment.
                //
                // The M2M4 estimator that used to be here assumes independent samples. These come
                // out of a matched filter, which correlates the noise: correlation leaves the
                // second moment alone and raises the fourth, and M2M4 reads that rise as more
                // noise. On a test recording it reported 13.25 dB where the noise floor puts
                // the answer at 17.73 -- the noise overestimated by 2.7 times, the signal
                // underestimated at the same time, so the error nearly doubles instead of partly
                // cancelling.
                //
                // A BPSK constellation occupies one real axis whatever the carrier phase, and the
                // noise is circular, so the covariance is S*u*u^T + sigma^2*I and its eigenvalues
                // are S + sigma^2 and sigma^2. Both quantities are then second moments, which the
                // filter does not bias the way it biases a fourth, and neither needs the signal
                // axis to be known -- so this also survives a carrier phase that is still settling.
                // An average over a few dozen symbols is dominated by which few they were, and a
                // rank-one signal can look smeared in one. Below this the estimate would say more
                // about the block length than about the signal, so nothing is reported and the
                // interface keeps its previous value.
                constexpr std::size_t kMinSymbolsForSnr = 256;
                if (demod.symbols.size() >= kMinSymbolsForSnr) {
                double c11 = 0.0, c22 = 0.0, c12 = 0.0;
                for (const auto& symbol : demod.symbols) {
                    c11 += static_cast<double>(symbol.real()) * symbol.real();
                    c22 += static_cast<double>(symbol.imag()) * symbol.imag();
                    c12 += static_cast<double>(symbol.real()) * symbol.imag();
                }
                const double n = static_cast<double>(demod.symbols.size());
                c11 /= n;
                c22 /= n;
                c12 /= n;
                const double half = 0.5 * (c11 + c22);
                const double spread = std::sqrt(0.25 * (c11 - c22) * (c11 - c22) + c12 * c12);
                const double lambdaMin = std::max(0.0, half - spread);
                const double lambdaMax = half + spread;
                const double signal = std::max(0.0, lambdaMax - lambdaMin);
                const double noise = 2.0 * lambdaMin;
                const float snr = signal > 0.0 && noise > 0.0
                    ? static_cast<float>(std::max(0.0, 10.0 * std::log10(signal / noise))) : 0.0f;
                peakDemodSnr_ = std::max(peakDemodSnr_, snr);
                demodSnrHistory_.push_back({nowMs, snr});
                while (!demodSnrHistory_.empty() && nowMs - demodSnrHistory_.front().first > 1000)
                    demodSnrHistory_.pop_front();
                double sum = 0.0;
                for (const auto& item : demodSnrHistory_) sum += item.second;
                const float average = demodSnrHistory_.empty() ? snr
                    : static_cast<float>(sum / demodSnrHistory_.size());
                emit demodSnrMetricsReady(snr, peakDemodSnr_, average);
                }
                lastSnrMetricEmitMs_ = nowMs;
            }
        }
        softQuality_ = demod.soft.empty()
            ? 0.0f
            : std::accumulate(demod.soft.begin(), demod.soft.end(), 0.0f)
                / static_cast<float>(demod.soft.size());

        publishConstellation(demod.symbols);

        // Which service this is decides everything downstream. GK-2A LRIT and FY-2 S-VISSR are
        // not two settings of one chain; they are different codes, and feeding one to the other's
        // deframer is why GK-2A never reported a lock.
        if (isGk2a()) {
            processGk2aSymbols(demod.symbols);
            const qint64 nowGk = QDateTime::currentMSecsSinceEpoch();
            if (lastStatsEmitMs_ == 0 || nowGk - lastStatsEmitMs_ >= 100) {
                const auto s0 = gk2aLritLink_.stats();
emit decodeStats(lock_, static_cast<int>(s0.cadusWithSync),
                                 static_cast<int>(s0.cadusAssembled - s0.cadusWithGoodRs),
                                 softQuality_, carrierOffsetHz_);
                lastStatsEmitMs_ = nowGk;
            }
            return;
        }

        // The frame locker is continuous across blocks; feed it
        // the newly recovered differential bits without any window-boundary reset.
        std::vector<uint8_t> bits;
        std::vector<uint8_t> bitReliability;
        std::vector<float> softSymbols;
        bits.reserve(demod.symbols.size());
        bitReliability.reserve(demod.symbols.size());
        softSymbols.reserve(demod.symbols.size());
        for (std::size_t i = 0; i < demod.symbols.size(); ++i) {
            const auto& sym = demod.symbols[i];
            const uint8_t hard = sym.real() < 0.0f ? 1u : 0u;
            const float soft = i < demod.soft.size() ? demod.soft[i] : 1.0f;
            const uint8_t currentReliability = static_cast<uint8_t>(std::clamp(
                static_cast<int>(std::lround(soft * 255.0f)), 0, 255));
            softSymbols.push_back(sym.real());
            bits.push_back(static_cast<uint8_t>(hard ^ nrzmLastBit_));
            bitReliability.push_back(std::min(currentReliability, nrzmLastReliability_));
            nrzmLastBit_ = hard;
            nrzmLastReliability_ = currentReliability;
        }
        if (!bits.empty())
            applySvissrUpdate(svissr_.submit(bits, bitReliability, &softSymbols, QDateTime::currentMSecsSinceEpoch()));

        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        if (lastDspLogMs_ == 0 || nowMs - lastDspLogMs_ >= 1000) {
            nadirstation::log::write(QStringLiteral(
                "FY2-PSK block=%1 n=%2 symbols=%3 bits=%4 CFO=%5 SNRQ=%6 TIMQ=%7")
                .arg(ingressId)
                .arg(static_cast<qulonglong>(samples->size()))
                .arg(static_cast<qulonglong>(demod.symbols.size()))
                .arg(static_cast<qulonglong>(bits.size()))
                .arg(carrierOffsetHz_, 0, 'f', 1)
                .arg(softQuality_, 0, 'f', 3)
                .arg(demod.timingQuality, 0, 'f', 3));
            lastDspLogMs_ = nowMs;
        }

        // Decoder statistics are GUI telemetry, not data-plane output. Cap
        // cross-thread notifications at 10 Hz instead of queueing one event per
        // IQ block (which can exceed 100 Hz on higher-rate Pluto streams).
        if (lastStatsEmitMs_ == 0 || nowMs - lastStatsEmitMs_ >= 100) {
            emit decodeStats(lock_, goodFrames_, badFrames_, softQuality_, carrierOffsetHz_);
            lastStatsEmitMs_ = nowMs;
        }
    } catch (const std::exception& e) {
        nadirstation::log::write(QStringLiteral("decoder exception: %1").arg(QString::fromUtf8(e.what())));
        emit statusMessage(QStringLiteral("FY-2G DSP exception: %1").arg(QString::fromUtf8(e.what())));
        emit decodeStats(lock_, goodFrames_, badFrames_, softQuality_, carrierOffsetHz_);
    } catch (...) {
        nadirstation::log::write(QStringLiteral("decoder unknown exception"));
        emit statusMessage(QStringLiteral("FY-2G DSP: unknown exception."));
        emit decodeStats(lock_, goodFrames_, badFrames_, softQuality_, carrierOffsetHz_);
    }
}
void NadirStationDecoder::publishConstellation(const std::vector<std::complex<float>>& symbols) {
    if (symbols.empty()) return;
    constellationBuffer_ = symbols;
    if (constellationBuffer_.size() > 1200)
        constellationBuffer_.erase(constellationBuffer_.begin(),
                                   constellationBuffer_.end() - static_cast<std::ptrdiff_t>(1200));
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (lastConstellationEmitMs_ == 0 || nowMs - lastConstellationEmitMs_ >= 25) {
        lastConstellationEmitMs_ = nowMs;
        emit symbolConstellation(std::make_shared<std::vector<std::complex<float>>>(
            constellationBuffer_));
    }
}

// Symbols in, products out: the whole GK-2A LRIT link is app/payload/gk2alink, which the pipeline
// plugin uses as well. What is left here is the part that belongs to the application -- which
// demodulator to reset, which window to tell about the images.
void NadirStationDecoder::processGk2aSymbols(const std::vector<std::complex<float>>& symbols) {
    // Stream time, not wall clock: a file is processed far faster than it played, so wall-clock
    // timeouts expire about seven times too slowly and a lost signal is never noticed.
    applyGk2aUpdate(gk2aLritLink_.feed(symbols, gk2aStreamMs_, carrierOffsetHz_, pskDemod_.sampleRate()));
}

void NadirStationDecoder::applyGk2aUpdate(const nadirstation::gk2a::LritLink::Update& update) {
    for (const auto& observation : update.observations) emit imageReady(observation.stamp, observation.products);
    for (const auto& preview : update.previews)
        emit imagePreviewReady(preview.first, QStringList{preview.second});
    lock_ = update.lock;

    if (!update.request.resetDemod) return;
    // The carrier loop is seeded before the reset: the offset the link chose is relative to the
    // estimate it kept while frames were still arriving, and reset() clears the loop's own state.
    pskDemod_.setInitialCarrierOffset(update.request.seedOffsetRad);
    pskDemod_.reset();
    gk2aLritLink_.reset();
    hritDecoder_.reset(); hritAssembler_.reset(); hritAssembler_.setStrict(true); hritAssembler_.setLossTolerant(true);
    if(hritImages_)hritImages_->reset();
}

// The product service writes and renders; the decoder only decides when an observation is over and
// says so on its signals, which is the same division a pipeline plugin will use.
// The receiver decides what happened; the decoder says it on its signals.
void NadirStationDecoder::applySvissrUpdate(const nadirstation::svissr::Receiver::Update& update) {
    goodFrames_ = update.goodFrames;
    badFrames_ = update.badFrames;
    lock_ = update.lock;
    observationFinalized_ = svissr_.observationFinalized();
    if (!update.previewPaths.isEmpty()) emit imagePreviewReady(update.previewStamp, update.previewPaths);
    if (!update.productsPaths.isEmpty()) emit imageReady(update.productsStamp, update.productsPaths);
}

void NadirStationDecoder::configureGk2aProducts() {
    // The service logs through the host's log, which is what the decoder's own lines always did.
    gk2aLritProducts_.log = [](const QString& line) { nadirstation::log::write(line); };
    gk2aLritProducts_.configure(outputRoot_, gk2aKeyPath_);
}

void NadirStationDecoder::flushGk2aProducts(bool final) {
    const auto update = gk2aLritProducts_.finish(final);
    if (update.completed) emit imageReady(update.stamp, update.products);
    if (!update.previewPath.isEmpty())
        emit imagePreviewReady(update.stamp, QStringList{update.previewPath});
}

void NadirStationDecoder::finishDecoding() {
    // A ported downlink closes its observation inside the plugin; nothing in the chains below
    // applies to it, and running them would finalize state that was never fed.
    if (auto* active = activePipeline()) {
        drainQueuedSamples();
        active->flush();
        return;
    }
    if (isMeteorLrpt()) {
        finishMeteorLrpt();
        return;
    }
    if(isPolar()) {
        drainQueuedSamples();
        metopDecoder_.drain([this](nadirstation::gk2a::Cadu&& c) {
            archiveCadu(c);
            if (c.rsOk && polarImager_) { avhrr_.feed(c.bytes.data(), *polarImager_); metopInstr_.feed(c.bytes.data()); }
        });
        if (isMetop()) {
            const auto& st = metopDecoder_.stats();
            nadirstation::log::write(QStringLiteral("MetOp AHRPT finished: RS ok %1 / sync %2, corrected %3, AVHRR lines %4, VCID 9 gaps %5")
                .arg(st.cadusWithGoodRs).arg(st.cadusWithSync).arg(st.cadusCorrected).arg(avhrr_.lines()).arg(0));
        } else {
            nadirstation::log::write(QStringLiteral("METEOR HRPT finished: frames %1 (flywheel %2), MSU-MR lines %3, carrier %4 Hz, SNR %5 dB")
                .arg(meteorDeframer_.frames()).arg(meteorDeframer_.flywheelFrames()).arg(msumr_.lines())
                .arg(meteorDemod_.carrierOffsetHz(), 0, 'f', 0).arg(meteorDemod_.snrDb(), 0, 'f', 1));
        }
        finalizePolarPass(QStringLiteral("reception ended"));
        return;
    }
    if(isElektro()) {
        drainQueuedSamples();
        finalizeElektro();
        return;
    }
    if(isGoesSd()) {
        drainQueuedSamples();
        finalizeGoesSdObservation();
        return;
    }
    if(isFy4Hrit()) {
        drainQueuedSamples();
        finalizeFy4Observation();
        return;
    }
    if(isGvar()) {
        drainQueuedSamples();
        // Reception ended: the observation in progress is written (false colour, five channels, JSON)
        // and handed to the image page.
        finalizeGvarObservation();
        return;
    }
    if(isHrit()) {
        drainQueuedSamples();
        hritDecoder_.drain([this](nadirstation::gk2a::Cadu&& frame){handleHritFrame(std::move(frame));});
        {
            const auto& st = hritDecoder_.stats();
            nadirstation::log::write(QStringLiteral("GK-2A HRIT finished: RS ok %1 / sync %2, corrected %3")
                .arg(st.cadusWithGoodRs).arg(st.cadusWithSync).arg(st.cadusCorrected));
        }
        // Reception or decoding has ended: whatever of the observation has arrived is written out
        // (five channels as received, L2 when all five are present, GK2A_Observation.json) and
        // imported into the image page, instead of waiting for a full disk that will not come.
        finalizeHritObservation();
        return;
    }
    drainQueuedSamples();
    // All complete input blocks have already gone through the persistent
    // demodulator. There is deliberately no second "offline" demodulation pass here.
    dspAccumulator_.clear();
    if (isGk2a()) {
        const auto& st = gk2aLritLink_.stats();
        nadirstation::log::write(QStringLiteral("GK-2A LRIT finished: RS ok %1 / sync %2, corrected %3")
            .arg(st.cadusWithGoodRs).arg(st.cadusWithSync).arg(st.cadusCorrected));
    }
    // Decoding has stopped, so the observation in progress is handed over. A reception that
    // captured eight strips of ten never completes and has no successor to push it out, so this is
    // the only end it has.
    flushGk2aProducts(true);
    applySvissrUpdate(svissr_.finish(true));
}

// ---------------------------------------------------------------------------------------------
// ELEKTRO-L GGAK
// ---------------------------------------------------------------------------------------------

void NadirStationDecoder::resetGgak() {
    ggakDemod_ = nadirstation::ggak::Demodulator{};
    ggakRateScaleLogged_ = 1.0;
    ggakDeframer_.reset();
    ggakGood_ = ggakBad_ = 0;
    ggakLastGoodMs_ = 0;
    ggakLastStatusMs_ = 0;
    ggakStreamMs_ = 0;
    ggakStreamMsExact_ = 0.0;
    ggakLoggedSync_ = -1;
    ggakLoggedTracking_ = false;
    ggakUnit_.reset();
    ggakUnitLogged_.clear();
}

void NadirStationDecoder::storeGgakFrame(const nadirstation::ggak::Frame& frame) {
    // <root>/ELEKTRO-L/GGAK/<UTC date of reception>/: the raw frames, a header log and the two
    // decoded instruments as CSV. Appended per frame; at 2.8 frames a second that is cheap.
    // The folder follows the reception date: filler frames carry 0x33 in every byte, including
    // the time field, which reads as March 2027 and split a live session over two folders.
    const QDateTime t = QDateTime::fromSecsSinceEpoch(static_cast<qint64>(frame.unixTime), QTimeZone::utc());
    const QString day = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd"));
    const QString dir = QDir(outputRoot_).filePath(QStringLiteral("ELEKTRO-L/GGAK/") + day);
    if (ggakDir_ != dir) {
        QDir().mkpath(dir);
        ggakDir_ = dir;
    }
    auto append = [&dir](const QString& name, const QByteArray& data, const QByteArray& header) {
        QFile f(QDir(dir).filePath(name));
        const bool fresh = !f.exists();
        if (!f.open(QIODevice::WriteOnly | QIODevice::Append)) return;
        if (fresh && !header.isEmpty()) f.write(header);
        f.write(data);
    };
    const QString received = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    const QString frameTime = frame.id == nadirstation::ggak::kIdFiller ? QString() : t.toString(Qt::ISODate);
    append(QStringLiteral("frames.csv"),
           QStringLiteral("%1,%2,%3,%4,%5,%6,%7\n").arg(received, frameTime).arg(frame.id)
               .arg(QString::fromLatin1(nadirstation::ggak::frameIdName(frame.id)).replace(',', ';'))
               .arg(frame.masterCounter).arg(frame.channelCounter).arg(frame.checksumOk ? 1 : 0).toUtf8(),
           QByteArrayLiteral("received_utc,frame_time_utc,id,instrument,master_counter,channel_counter,checksum_ok\n"));
    if (!frame.checksumOk) return;
    ggakUnit_.note(frame.id, true);
    {
        const std::string label = ggakUnit_.label();
        if (label != ggakUnitLogged_ && ggakUnit_.confidence() > 0) {
            ggakUnitLogged_ = label;
            nadirstation::log::write(QStringLiteral("GGAK: unit %1 (confidence %2 percent); %3")
                                 .arg(QString::fromStdString(label)).arg(ggakUnit_.confidence())
                                 .arg(QString::fromStdString(ggakUnit_.reason())));
        }
    }
    // ELEKTRO-L N4 instrument records (layouts measured, instrument names inferred): one CSV per
    // frame ID with the named fields and the record's raw bytes, for later analysis.
    if (const nadirstation::ggak::L4Layout* layout = nadirstation::ggak::l4Layout(frame.id)) {
        QByteArray rows;
        QByteArray header = "time_utc,record_index,counter";
        for (const auto& f : nadirstation::ggak::l4Fields())
            if (f.id == frame.id) header += QByteArray(",") + QByteArray(f.name).replace(' ', '_').replace('(', '_').replace(')', '_');
        header += ",record_hex\n";
        for (const auto& r : nadirstation::ggak::splitL4Records(frame)) {
            QString line = QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(r.unixTime * 1000.0), QTimeZone::utc()).toString(Qt::ISODateWithMs);
            line += QStringLiteral(",%1,%2").arg(r.index).arg(r.counter);
            for (const auto& f : nadirstation::ggak::l4Fields()) {
                if (f.id != frame.id) continue;
                const double v = nadirstation::ggak::l4FieldValue(r, f);
                line += QLatin1Char(',') + (std::isnan(v) ? QString() : QString::number(v, 'f', 0));
            }
            line += QLatin1Char(',') + QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(r.bytes.data()),
                                                                      static_cast<qsizetype>(r.bytes.size())).toHex());
            rows += line.toUtf8() + '\n';
        }
        Q_UNUSED(layout);
        if (!rows.isEmpty()) append(QStringLiteral("l4_id%1.csv").arg(frame.id), rows, header);
    }
    append(QStringLiteral("ggak.cadu"),
           QByteArray(reinterpret_cast<const char*>(frame.bytes.data()), nadirstation::ggak::kFrameBytes), {});
    if (frame.id == nadirstation::ggak::kIdSkl) {
        QByteArray rows;
        for (const auto& r : nadirstation::ggak::parseSkl(frame)) {
            QString line = QDateTime::fromSecsSinceEpoch(static_cast<qint64>(r.unixTime), QTimeZone::utc()).toString(Qt::ISODate);
            for (int c = 0; c < nadirstation::ggak::kSklChannels; ++c)
                line += QLatin1Char(',') + (std::isnan(r.value[static_cast<std::size_t>(c)]) ? QString()
                                                : QString::number(r.value[static_cast<std::size_t>(c)], 'g', 8));
            for (int c = 0; c < 11; ++c) line += QLatin1Char(',') + QString::number(r.raw[static_cast<std::size_t>(c)]);
            rows += line.toUtf8() + '\n';
        }
        QByteArray header = "time_utc";
        for (int c = 0; c < nadirstation::ggak::kSklChannels; ++c) header += ",skl" + QByteArray::number(c + 1);
        for (int c = 0; c < 11; ++c) header += ",raw" + QByteArray::number(c + 3);
        append(QStringLiteral("skl.csv"), rows, header + '\n');
    } else if (frame.id == nadirstation::ggak::kIdSkif) {
        QByteArray rows;
        for (const auto& r : nadirstation::ggak::parseSkif(frame)) {
            rows += QStringLiteral("%1,%2,%3,%4,%5,%6,%7\n")
                        .arg(QDateTime::fromSecsSinceEpoch(static_cast<qint64>(r.unixTime), QTimeZone::utc()).toString(Qt::ISODate))
                        .arg(r.recordId).arg(r.position)
                        .arg(QString::fromLatin1(nadirstation::ggak::skifChannelName(r.channel)))
                        .arg(r.raw).arg(r.value, 0, 'g', 8)
                        .arg(nadirstation::ggak::skifScalingUncertain(r.channel) ? 1 : 0).toUtf8();
        }
        append(QStringLiteral("skif.csv"), rows,
               QByteArrayLiteral("time_utc,record_id,position,channel,raw,value,scaling_uncertain\n"));
    }
}

void NadirStationDecoder::processGgakSamples(const std::vector<std::complex<float>>& iq) {
    if (iq.empty() || sampleRate_ <= 0.0) return;
    ggakDemod_.configure(sampleRate_);
    // The demodulator's own rate, which differs from sampleRate_ when the source declared the wrong
    // one (see Demodulator::coarseSearch); stream time follows the samples as they really are.
    ggakStreamMsExact_ += static_cast<double>(iq.size()) * 1000.0 / ggakDemod_.sampleRate();
    ggakStreamMs_ = static_cast<qint64>(std::llround(ggakStreamMsExact_));
    const std::vector<float> soft = ggakDemod_.process(iq);
    if (ggakDemod_.stats().rateScale != ggakRateScaleLogged_) {
        ggakRateScaleLogged_ = ggakDemod_.stats().rateScale;
        nadirstation::log::write(QStringLiteral("GGAK: the source says %1 MS/s but the signal fits %2 MS/s "
                                        "(the file header is probably wrong); decoding at %2 MS/s")
                             .arg(sampleRate_ / 1e6, 0, 'f', 3).arg(ggakDemod_.sampleRate() / 1e6, 0, 'f', 3));
        emit statusMessage(QStringLiteral("GGAK: the file's stated sample rate %1 MS/s does not match the signal; demodulated at %2 MS/s")
                               .arg(sampleRate_ / 1e6, 0, 'f', 3).arg(ggakDemod_.sampleRate() / 1e6, 0, 'f', 3));
    }

    std::vector<std::uint8_t> bits(soft.size());
    for (std::size_t i = 0; i < soft.size(); ++i) bits[i] = soft[i] > 0.0f ? 1u : 0u;
    std::vector<std::array<std::uint8_t, nadirstation::ggak::kFrameBytes>> frames;
    ggakDeframer_.push(bits, frames);

    QByteArray block;
    for (const auto& raw : frames) {
        const nadirstation::ggak::Frame frame = nadirstation::ggak::parseFrame(raw.data());
        if (frame.checksumOk) {
            writeFrameArchive(QStringLiteral("ggak_frames.bin"), raw.data(), qsizetype(raw.size()));
            ++ggakGood_;
            ggakLastGoodMs_ = ggakStreamMs_;
        } else {
            ++ggakBad_;
        }
        storeGgakFrame(frame);
        block.append(reinterpret_cast<const char*>(raw.data()), nadirstation::ggak::kFrameBytes);
    }
    if (!block.isEmpty()) emit ggakFrames(block);

    // No good frame for 20 s of signal while a carrier is being tracked: look for the carrier again.
    if (ggakDemod_.stats().carrierFound && ggakStreamMs_ - ggakLastGoodMs_ > 20000) {
        ggakDemod_.requestSearch();
        ggakLastGoodMs_ = ggakStreamMs_;
        nadirstation::log::write(QStringLiteral("GGAK: no valid frame for 20 s; searching for the carrier again"));
    }

    publishConstellation(ggakDemod_.lastSymbols());
    {
        // Acquisition and sync changes go to the runtime log, so a session can be reviewed later.
        const auto& st = ggakDemod_.stats();
        if (st.tracking != ggakLoggedTracking_) {
            ggakLoggedTracking_ = st.tracking;
            nadirstation::log::write(st.tracking
                ? QStringLiteral("GGAK: carrier acquired at %1 Hz (signal %2 dB above noise); tracking")
                      .arg(st.coarseOffsetHz, 0, 'f', 1).arg(st.carrierToNoiseDb, 0, 'f', 1)
                : QStringLiteral("GGAK: searching for the carrier"));
        }
        const int sync = ggakDeframer_.state();
        if (sync != ggakLoggedSync_) {
            ggakLoggedSync_ = sync;
            nadirstation::log::write(QStringLiteral("GGAK: frame sync %1; carrier %2 Hz, Eb/N0 %3 dB, modulation index %4 deg, "
                                            "%5 sym/s, frames ok %6, checksum errors %7")
                                 .arg(sync == 2 ? QStringLiteral("locked") : sync == 1 ? QStringLiteral("candidate") : QStringLiteral("searching"))
                                 .arg(st.coarseOffsetHz + st.pllOffsetHz, 0, 'f', 1).arg(st.snrDb, 0, 'f', 1)
                                 .arg(st.modulationIndexDeg, 0, 'f', 0).arg(st.symbolsPerSecond, 0, 'f', 1)
                                 .arg(ggakGood_).arg(ggakBad_));
        }
    }
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (ggakLastStatusMs_ == 0 || now - ggakLastStatusMs_ >= 200) {
        ggakLastStatusMs_ = now;
        const auto& st = ggakDemod_.stats();
        const int state = ggakDeframer_.state();
        lock_ = state == 2 ? 100 : (state == 1 ? 50 : 0);
        carrierOffsetHz_ = static_cast<float>(st.coarseOffsetHz + st.pllOffsetHz);
        emit ggakStatus(state, st.coarseOffsetHz + st.pllOffsetHz, st.carrierToNoiseDb, st.carrierFound,
                        st.snrDb, ggakGood_, ggakBad_, ggakDir_);
        emit decodeStats(lock_, static_cast<int>(ggakGood_), static_cast<int>(ggakBad_),
                         static_cast<float>(std::clamp(st.snrDb / 20.0, 0.0, 1.0)), carrierOffsetHz_);
        emit demodSnrMetricsReady(static_cast<float>(st.snrDb), static_cast<float>(st.snrDb), static_cast<float>(st.snrDb));
    }
}

NadirStationDecoder::~NadirStationDecoder() { stopHritDsp(); }

bool NadirStationDecoder::hritDspRunningNow() {
    std::lock_guard<std::mutex> lock(ingressMutex_);
    return hritDspRunning_;
}

void NadirStationDecoder::startHritDsp() {
    stopHritDsp();
    // Created before the thread exists, so the event-loop timer never reads a pointer being built.
    if (isHrit() && !hritImages_) hritImages_ = std::make_unique<nadirstation::gk2a::HritImages>();
    {
        std::lock_guard<std::mutex> lock(ingressMutex_);
        dspStop_ = false;
        hritDspRunning_ = true;
    }
    hritDspThread_ = std::thread([this] { hritDspLoop(); });
}

void NadirStationDecoder::stopHritDsp() {
    if (!hritDspThread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(ingressMutex_);
        dspStop_ = true;
        hritDspRunning_ = false;
    }
    dspCv_.notify_all();
    hritDspThread_.join();
}

void NadirStationDecoder::hritDspLoop() {
    for (;;) {
        std::shared_ptr<std::vector<std::complex<float>>> block;
        {
            std::unique_lock<std::mutex> lock(ingressMutex_);
            // Heartbeat for the hang watchdog. The DSP thread replaces the timer drain for HRIT,
            // so without this beat the watchdog reports a false 'decoder thread not responding'.
            nadirstation::log::beat(1);
            dspCv_.wait_for(lock, std::chrono::milliseconds(500), [this] { return !ingressQueue_.empty() || dspStop_; });
            // Leave only once everything queued before the stop has been processed.
            if (ingressQueue_.empty()) { if (dspStop_) return; continue; }
            block = std::move(ingressQueue_.front());
            ingressQueue_.pop_front();
            ingressQueuedSamples_ -= std::min<std::size_t>(ingressQueuedSamples_, block ? block->size() : 0);
        }
        ingressCv_.notify_one();
        if (block && !block->empty()) {
            std::lock_guard<std::mutex> guard(hritDspMutex_);
            processSamplesCore(block);
        }
    }
}
