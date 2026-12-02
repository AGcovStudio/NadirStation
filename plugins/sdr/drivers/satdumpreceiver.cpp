#include "satdumpreceiver.h"
#include <nadir/dsp/SpectrumTap.h>

#include <QCborArray>
#include <QCborValue>
#include <QDeadlineTimer>
#include <QTcpSocket>
#include <QtEndian>
#include <bit>
#include <cmath>
#include <limits>

namespace {
// SatDump remote SDR control protocol. The TCP length is big-endian; the
// server's numeric payloads are little-endian. Source descriptors use CBOR.
enum Packet : char {
    SourceList = 1, OpenSource = 2, CloseSource = 3, Iq = 5, RateFeedback = 6,
    StartSource = 7, StopSource = 8, Tune = 9, SetRate = 12, SetBits = 13
};
constexpr qsizetype kMaxPacket = 8 * 1024 * 1024;

QByteArray wireNumber(quint64 number) {
    QByteArray wire(8, Qt::Uninitialized);
    qToLittleEndian(number, wire.data());
    return wire;
}

bool sendPacket(QTcpSocket& socket, Packet type, const QByteArray& payload = {}) {
    QByteArray message(4, Qt::Uninitialized);
    qToBigEndian<quint32>(quint32(payload.size() + 1), message.data());
    message.append(type);
    message.append(payload);
    if (socket.write(message) != message.size()) return false;
    return socket.bytesToWrite() == 0 || socket.waitForBytesWritten(400);
}

QByteArray receivePacket(QTcpSocket& socket, QByteArray& buffer, const std::atomic<bool>& running,
                         int timeoutMs) {
    const QDeadlineTimer deadline(timeoutMs);
    while (running.load() && !deadline.hasExpired()) {
        if (buffer.size() >= 4) {
            const auto size = qsizetype(qFromBigEndian<quint32>(buffer.constData()));
            if (size < 1 || size > kMaxPacket) {
                socket.abort();
                return {};
            }
            if (buffer.size() >= 4 + size) {
                auto packet = buffer.mid(4, size);
                buffer.remove(0, 4 + size);
                return packet;
            }
        }
        if (socket.bytesAvailable() == 0) {
            if (socket.state() == QAbstractSocket::UnconnectedState) return {};
            if (!socket.waitForReadyRead(75)) continue;
        }
        const auto bytes = socket.read(kMaxPacket + 4 - buffer.size());
        if (bytes.isEmpty()) return {};
        buffer += bytes;
    }
    return {};
}

std::shared_ptr<std::vector<std::complex<float>>> unpackIq(const QByteArray& packet) {
    if (packet.size() < 10) return {};
    const int depth = static_cast<unsigned char>(packet[1]);
    if (depth != 8 && depth != 16 && depth != 32) return {};
    const auto count = qFromLittleEndian<quint32>(packet.constData() + 6);
    const int sampleBytes = depth / 8;
    if (count == 0 || 10 + quint64(count) * quint64(2 * sampleBytes) != quint64(packet.size())) return {};
    const auto scale = std::bit_cast<float>(qFromLittleEndian<quint32>(packet.constData() + 2));
    if (depth != 32 && (!std::isfinite(scale) || scale <= 0.0f)) return {};
    const char* bytes = packet.constData() + 10;
    auto samples = std::make_shared<std::vector<std::complex<float>>>(count);
    for (auto& sample : *samples) {
        if (depth == 32) {
            const auto re = std::bit_cast<float>(qFromLittleEndian<quint32>(bytes));
            const auto im = std::bit_cast<float>(qFromLittleEndian<quint32>(bytes + 4));
            sample = {std::isfinite(re) ? re : 0.f, std::isfinite(im) ? im : 0.f};
        } else if (depth == 16) {
            sample = {qFromLittleEndian<qint16>(bytes) / scale, qFromLittleEndian<qint16>(bytes + 2) / scale};
        } else {
            sample = {static_cast<qint8>(bytes[0]) / scale, static_cast<qint8>(bytes[1]) / scale};
        }
        bytes += 2 * sampleBytes;
    }
    return samples;
}
}

SatDumpReceiver::~SatDumpReceiver() { stop(); }

void SatDumpReceiver::start(Options options) {
    if (running_.exchange(true)) return;
    if (worker_.joinable()) worker_.join();
    frequencyHz_ = options.frequency;
    sampleRate_.store(options.sampleRate);
    worker_ = std::thread([this, options = std::move(options)] { run(options); });
}

void SatDumpReceiver::stop() {
    running_.store(false);
    if (worker_.joinable()) worker_.join();
}

void SatDumpReceiver::run(const Options& options) {
    const auto done = [this](const QString& message) {
        if (running_.exchange(false) && !message.isEmpty()) emit statusMessage(message);
        emit deviceConnected(false);
        emit finished();
    };
    QTcpSocket socket;
    socket.setReadBufferSize(kMaxPacket + 4);
    socket.connectToHost(options.host, options.port);
    if (!socket.waitForConnected(1800) || !sendPacket(socket, SourceList)) {
        done(QStringLiteral("SatDump server connection failed. Check the host and port."));
        return;
    }
    QByteArray buffer;
    const auto list = receivePacket(socket, buffer, running_, 2500);
    if (list.isEmpty() || list[0] != SourceList) {
        done(QStringLiteral("SatDump server did not return its SDR list."));
        return;
    }
    QCborParserError cborError;
    const auto response = QCborValue::fromCbor(list.mid(1), &cborError);
    const auto devices = response.toArray();
    if (cborError.error != QCborError::NoError || options.device < 0 || options.device >= devices.size()
        || !devices[options.device].isMap()) {
        done(QStringLiteral("SatDump server does not offer SDR index %1 (%2 available).")
            .arg(options.device).arg(devices.size()));
        return;
    }
    const auto descriptor = devices[options.device].toCbor();
    if (!running_.load() ||
        !sendPacket(socket, OpenSource, descriptor) ||
        !sendPacket(socket, SetBits, QByteArray(1, char(16))) ||
        !sendPacket(socket, SetRate, wireNumber(quint64(std::llround(options.sampleRate)))) ||
        !sendPacket(socket, Tune, wireNumber(std::bit_cast<quint64>(options.frequency + options.shift))) ||
        !sendPacket(socket, StartSource)) {
        done(QStringLiteral("SatDump server configuration failed."));
        return;
    }

    nadirstation::dsp::SpectrumTap spectrum;
    nadirstation::dsp::DcBlocker dcBlocker;
    nadirstation::dsp::FrequencyShifter shifter;
    double rate = 0.0;
    const auto setRate = [&](double next) {
        if (rate == next || next < 1000.0 || next > 100000000.0 || !std::isfinite(next)) return;
        rate = next;
        sampleRate_.store(rate);
        dcBlocker.configure(options.dcBlocking, rate);
        shifter.configure(options.shift, rate);
        spectrum.reset();
        emit sampleRateChanged(rate);
    };
    setRate(options.sampleRate);
    bool receivedIq = false;
    QDeadlineTimer noIq(5000);
    while (running_.load() && !noIq.hasExpired()) {
        const auto packet = receivePacket(socket, buffer, running_, 450);
        if (packet.isEmpty()) {
            if (socket.state() == QAbstractSocket::UnconnectedState || noIq.hasExpired()) break;
            continue;
        }
        if (packet[0] == RateFeedback && packet.size() == 9)
            setRate(double(qFromLittleEndian<quint64>(packet.constData() + 1)));
        if (packet[0] != Iq || rate == 0.0) continue;
        auto samples = unpackIq(packet);
        if (!samples) continue;
        noIq = QDeadlineTimer(5000);
        if (!receivedIq) {
            receivedIq = true;
            emit deviceConnected(true);
            emit statusMessage(QStringLiteral("SatDump SDR %1 receiving at %2 MS/s.")
                .arg(options.device).arg(rate / 1e6, 0, 'f', 3));
        }
        dcBlocker.process(samples->data(), samples->size());
        shifter.process(samples->data(), samples->size());
        spectrum.feed(*samples, rate, fftSize_.load(),
                      static_cast<nadirstation::dsp::SpectrumWindow>(fftWindow_.load()),
                      [this, rate](const auto& result) { emit spectrumReady(result.db, rate); });
        emit samplesReady(samples);
    }
    if (socket.state() != QAbstractSocket::UnconnectedState) {
        sendPacket(socket, StopSource);
        sendPacket(socket, CloseSource);
    }
    done(receivedIq ? QStringLiteral("SatDump SDR data stream ended.") :
                      QStringLiteral("SatDump server sent no IQ. Check its SDR and supported sample rates."));
}
