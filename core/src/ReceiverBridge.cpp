// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include <nadir/core/ReceiverBridge.h>

#include <utility>

namespace nadir {

ReceiverBridge::ReceiverBridge(QString receiverId, QObject* parent)
    : QObject(parent), receiverId_(std::move(receiverId)) {}

bool ReceiverBridge::available() const {
    for (const auto& info : PluginRegistry::instance().receivers()) {
        if (info.id == receiverId_) return true;
    }
    return false;
}

QString ReceiverBridge::errorText() const {
    if (available()) return {};
    return QStringLiteral("the %1 plugin is not loaded (%2)")
        .arg(receiverId_, PluginRegistry::instance().loadErrors().join(QStringLiteral("; ")));
}

void ReceiverBridge::setParameters(double frequencyHz, double sampleRate, double bandwidthHz, double gainDb) {
    request_.frequencyHz = frequencyHz;
    request_.sampleRate = sampleRate;
    request_.bandwidthHz = bandwidthHz;
    request_.gainDb = gainDb;
}

void ReceiverBridge::setParameters(double frequencyHz, double sampleRate, double bandwidthHz, double gainDb,
                                   unsigned deviceIndex, bool biasTeeOrAntennaPower) {
    setParameters(frequencyHz, sampleRate, bandwidthHz, gainDb);
    request_.deviceIndex = static_cast<int>(deviceIndex);
    // The same argument means Bias-T on an RTL-SDR and antenna power on a HackRF; each driver reads
    // the one it uses.
    request_.autoBiasTee = biasTeeOrAntennaPower;
    request_.antennaPower = biasTeeOrAntennaPower;
}

void ReceiverBridge::setGainStages(bool amplifier, unsigned lna, unsigned vga) {
    request_.gainStagesSet = true;
    request_.rfAmplifier = amplifier;
    request_.lnaGainDb = static_cast<int>(lna);
    request_.vgaGainDb = static_cast<int>(vga);
}

void ReceiverBridge::setFraction(double fraction) {
    // 1.0 = the whole file; the driver clamps to its own range.
    request_.playbackFactor = request_.playbackFactor <= 0.0 ? 1.0 : request_.playbackFactor;
    request_.fraction = fraction;
}

void ReceiverBridge::setSpectrumSettings(std::size_t points, nadirstation::dsp::SpectrumWindow window) {
    request_.fftSize = points;
    request_.spectrumWindow = static_cast<int>(window);
    if (receiver_) receiver_->setSpectrumSettings(points, request_.spectrumWindow);
}

void ReceiverBridge::setGainLive(double gainDb) {
    request_.gainDb = gainDb;
    if (receiver_) receiver_->setGainLive(gainDb);
}

bool ReceiverBridge::ensureReceiver() {
    if (receiver_) return true;
    receiver_ = PluginRegistry::instance().createReceiver(receiverId_);
    if (!receiver_) {
        emit statusMessage(errorText());
        return false;
    }
    sdk::IReceiver::Callbacks callbacks;
    callbacks.samples = [this](const sdk::SampleBlockPtr& block) { emit samplesReady(block); };
    callbacks.metrics = [this](float snr, float peak, float average, double rate) {
        emit metricsReady(snr, peak, average, rate);
    };
    callbacks.spectrum = [this](const std::vector<float>& db, double rate) { emit spectrumReady(db, rate); };
    callbacks.status = [this](const QString& text) { emit statusMessage(text); };
    callbacks.connected = [this](bool yes) { emit deviceConnected(yes); };
    callbacks.sampleRateChanged = [this](double rate) { emit sampleRateChanged(rate); };
    callbacks.finished = [this] { emit finished(); };
    receiver_->setCallbacks(std::move(callbacks));
    receiver_->open(request_);
    return true;
}

bool ReceiverBridge::prepare() {
    if (!ensureReceiver()) return false;
    receiver_->open(request_);
    // A file input reads its header during open(); the live drivers have nothing to prepare.
    return true;
}

bool ReceiverBridge::start() {
    if (!ensureReceiver()) return false;
    receiver_->open(request_);
    return receiver_->start();
}

bool ReceiverBridge::start(const QString& host, quint16 port, int device, double sampleRate,
                           double frequencyHz, double shift, bool dcBlocking) {
    setServer(host, port, device);
    request_.sampleRate = sampleRate;
    request_.frequencyHz = frequencyHz;
    request_.frequencyShiftHz = shift;
    request_.dcBlocking = dcBlocking;
    return start();
}

void ReceiverBridge::stop() {
    if (receiver_) receiver_->stop();
}

bool ReceiverBridge::isRunning() const { return receiver_ && receiver_->isRunning(); }
bool ReceiverBridge::readyToStart() const { return !isRunning(); }
double ReceiverBridge::sampleRate() const { return receiver_ ? receiver_->sampleRate() : request_.sampleRate; }
double ReceiverBridge::frequencyHz() const { return receiver_ ? receiver_->frequencyHz() : request_.frequencyHz; }
quint64 ReceiverBridge::droppedSamples() const { return receiver_ ? receiver_->droppedSamples() : 0; }
int ReceiverBridge::fileFormat() const { return receiver_ ? receiver_->fileFormat() : -1; }
QString ReceiverBridge::rateSource() const { return receiver_ ? receiver_->rateSource() : QString(); }

}  // namespace nadir
