// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// ELEKTRO-L GGAK space-weather telemetry, as a pipeline plugin.
//
// Moved out of NadirStationDecoder::processGgakSamples and its state members, unchanged in what it
// computes: the demodulator finds the 5 kBd PM/BPSK carrier at 1693 MHz, the deframer cuts 224-byte
// frames, and every frame is appended to frames.csv (plus skl.csv, skif.csv and the L4 records)
// under <root>/ELEKTRO-L/GGAK/<day>/.
//
// The move is what makes the seam visible: the plugin owns its demods, counters and log throttles,
// and reaches the outside world only through IHost.

#include "ggak.h"

#include <nadir/core/I18n.h>
#include <nadir/sdk/Events.h>
#include <nadir/sdk/IPipeline.h>

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QObject>
#include <QTimeZone>

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

class GgakPipeline final : public QObject, public nadir::sdk::IPipeline {
    Q_OBJECT
public:
    QString id() const override { return QStringLiteral("elektro-ggak"); }
    QString linkName() const override { return QStringLiteral("ELEKTRO-L GGAK"); }

    bool matches(const nadir::sdk::SessionConfig& config) const override {
        // The GGAK service is selected by name; its symbol rate (5 kBd) is unique in the table, but
        // the name is what the operator picked, so it is the test that cannot confuse two services.
        return config.satelliteName.contains(QStringLiteral("GGAK"), Qt::CaseInsensitive);
    }

    void configure(nadir::sdk::IHost* host, const nadir::sdk::SessionConfig& config) override {
        host_ = host;
        sampleRate_ = config.sampleRate;
        reset();
    }

    void start() override { reset(); }
    void stop() override { flushFiles(); }
    void reset() override {
        demod_ = nadirstation::ggak::Demodulator{};
        deframer_.reset();
        good_ = bad_ = 0;
        lastGoodMs_ = 0;
        lastStatusMs_ = 0;
        streamMs_ = 0;
        streamMsExact_ = 0.0;
        rateScaleLogged_ = 1.0;
        loggedSync_ = -1;
        loggedTracking_ = false;
        unit_ = nadirstation::ggak::UnitIdentifier{};
        unitLogged_.clear();
        dir_.clear();
        carrierOffsetHz_ = 0.0;
    }

    void flush() override { flushFiles(); }

    void process(const nadir::sdk::SampleBlockPtr& block) override {
        if (!block || block->empty() || !host_ || sampleRate_ <= 0.0) return;
        demod_.configure(sampleRate_);
        // Stream time follows the rate the demodulator settled on, which differs from the source's
        // when a file states the wrong one.
        streamMsExact_ += static_cast<double>(block->size()) * 1000.0 / demod_.sampleRate();
        streamMs_ = static_cast<qint64>(std::llround(streamMsExact_));

        const std::vector<float> soft = demod_.process(*block);
        if (demod_.stats().rateScale != rateScaleLogged_) {
            rateScaleLogged_ = demod_.stats().rateScale;
            host_->status(nadir::sdk::Level::Warn,
                          QStringLiteral("GGAK: the source says %1 MS/s but the signal fits %2 MS/s "
                                         "(the file header is probably wrong); decoding at %2 MS/s")
                              .arg(sampleRate_ / 1e6, 0, 'f', 3)
                              .arg(demod_.sampleRate() / 1e6, 0, 'f', 3));
        }

        std::vector<std::uint8_t> bits(soft.size());
        for (std::size_t i = 0; i < soft.size(); ++i) bits[i] = soft[i] > 0.0f ? 1u : 0u;
        std::vector<std::array<std::uint8_t, nadirstation::ggak::kFrameBytes>> frames;
        deframer_.push(bits, frames);

        QByteArray batch;
        for (const auto& raw : frames) {
            const auto frame = nadirstation::ggak::parseFrame(raw.data());
            if (frame.checksumOk) {
                host_->archiveFrame(QStringLiteral("ggak_frames.bin"),
                                    QByteArray(reinterpret_cast<const char*>(raw.data()),
                                               static_cast<qsizetype>(raw.size())));
                ++good_;
                lastGoodMs_ = streamMs_;
            } else {
                ++bad_;
            }
            storeFrame(frame);
            batch.append(reinterpret_cast<const char*>(raw.data()), nadirstation::ggak::kFrameBytes);
        }
        if (!batch.isEmpty()) host_->event(nadir::sdk::topic::kGgakFrames, batch);

        // No valid frame for 20 s of signal while a carrier is tracked: search again.
        if (demod_.stats().carrierFound && streamMs_ - lastGoodMs_ > 20000) {
            demod_.requestSearch();
            lastGoodMs_ = streamMs_;
            host_->status(nadir::sdk::Level::Info,
                          QStringLiteral("GGAK: no valid frame for 20 s; searching for the carrier again"));
        }

        host_->constellation(std::make_shared<nadir::sdk::SampleBlock>(demod_.lastSymbols()));
        logStateChanges();
        publishStatus();
    }

    QJsonObject describe() const override {
        QJsonObject o;
        o.insert(QStringLiteral("modulation"), QStringLiteral("PM/BPSK"));
        o.insert(QStringLiteral("symbolRate"), 5000.0);
        o.insert(QStringLiteral("frameBytes"), nadirstation::ggak::kFrameBytes);
        return o;
    }

private:
    void publishStatus() {
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        if (lastStatusMs_ != 0 && now - lastStatusMs_ < 200) return;
        lastStatusMs_ = now;
        const auto& st = demod_.stats();
        const int state = deframer_.state();

        nadir::sdk::GgakStatus status;
        status.syncState = state;
        status.carrierOffsetHz = st.coarseOffsetHz + st.pllOffsetHz;
        status.carrierToNoiseDb = st.carrierToNoiseDb;
        status.carrierFound = st.carrierFound;
        status.snrDb = st.snrDb;
        status.goodFrames = good_;
        status.badFrames = bad_;
        status.outputDir = dir_;
        host_->event(nadir::sdk::topic::kGgakStatus, QVariant::fromValue(status));

        carrierOffsetHz_ = status.carrierOffsetHz;
        // The SNR meter on the Live page reads this; the demodulator reports one figure for the
        // whole block, so peak and average are the same number.
        host_->event(nadir::sdk::topic::kDemodSnr,
                     QVariantList{static_cast<float>(st.snrDb), static_cast<float>(st.snrDb),
                                  static_cast<float>(st.snrDb)});
        host_->statistics(state == 2 ? 100 : (state == 1 ? 50 : 0), static_cast<int>(good_),
                          static_cast<int>(bad_), static_cast<float>(std::clamp(st.snrDb / 20.0, 0.0, 1.0)),
                          carrierOffsetHz_);
    }

    void logStateChanges() {
        const auto& st = demod_.stats();
        if (st.tracking != loggedTracking_) {
            loggedTracking_ = st.tracking;
            host_->status(nadir::sdk::Level::Info,
                          st.tracking
                              ? QStringLiteral("GGAK: carrier acquired at %1 Hz (signal %2 dB above noise); tracking")
                                    .arg(st.coarseOffsetHz, 0, 'f', 1).arg(st.carrierToNoiseDb, 0, 'f', 1)
                              : QStringLiteral("GGAK: searching for the carrier"));
        }
        const int sync = deframer_.state();
        if (sync != loggedSync_) {
            loggedSync_ = sync;
            host_->status(nadir::sdk::Level::Info,
                          QStringLiteral("GGAK: frame sync %1; carrier %2 Hz, Eb/N0 %3 dB, index %4 deg, "
                                         "%5 sym/s, frames ok %6, checksum errors %7")
                              .arg(sync == 2 ? QStringLiteral("locked") : sync == 1 ? QStringLiteral("candidate")
                                                                                   : QStringLiteral("searching"))
                              .arg(st.coarseOffsetHz + st.pllOffsetHz, 0, 'f', 1)
                              .arg(st.snrDb, 0, 'f', 1)
                              .arg(st.modulationIndexDeg, 0, 'f', 0)
                              .arg(st.symbolsPerSecond, 0, 'f', 1)
                              .arg(good_).arg(bad_));
        }
    }

    // <root>/ELEKTRO-L/GGAK/<day of reception>/: raw frames and one CSV per instrument. Appended
    // per frame; at 2.8 frames a second that is cheap. The day is the day of reception, not the
    // frame time: filler frames carry 0x33 in every byte, which reads as March 2027 and once split
    // a live session over two folders.
    void storeFrame(const nadirstation::ggak::Frame& frame) {
        const QDateTime t = QDateTime::fromSecsSinceEpoch(static_cast<qint64>(frame.unixTime), QTimeZone::utc());
        const QString day = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd"));
        const QString dir = QDir(host_->outputRoot()).filePath(QStringLiteral("ELEKTRO-L/GGAK/") + day);
        if (dir_ != dir) {
            QDir().mkpath(dir);
            dir_ = dir;
        }
        const auto append = [&dir](const QString& name, const QByteArray& data, const QByteArray& header) {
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

        unit_.note(frame.id, true);
        const std::string label = unit_.label();
        if (label != unitLogged_ && unit_.confidence() > 0) {
            unitLogged_ = label;
            host_->status(nadir::sdk::Level::Info,
                          QStringLiteral("GGAK: unit %1 (confidence %2 percent); %3")
                              .arg(QString::fromStdString(label)).arg(unit_.confidence())
                              .arg(QString::fromStdString(unit_.reason())));
        }

        if (nadirstation::ggak::l4Layout(frame.id)) {
            QByteArray rows;
            QByteArray header = "time_utc,record_index,counter";
            for (const auto& f : nadirstation::ggak::l4Fields())
                if (f.id == frame.id)
                    header += QByteArray(",") + QByteArray(f.name).replace(' ', '_').replace('(', '_').replace(')', '_');
            header += ",record_hex\n";
            for (const auto& r : nadirstation::ggak::splitL4Records(frame)) {
                QString line = QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(r.unixTime * 1000.0), QTimeZone::utc())
                                   .toString(Qt::ISODateWithMs);
                line += QStringLiteral(",%1,%2").arg(r.index).arg(r.counter);
                for (const auto& f : nadirstation::ggak::l4Fields()) {
                    if (f.id != frame.id) continue;
                    const double v = nadirstation::ggak::l4FieldValue(r, f);
                    line += QLatin1Char(',') + (std::isnan(v) ? QString() : QString::number(v, 'f', 0));
                }
                line += QLatin1Char(',') + QString::fromLatin1(
                    QByteArray(reinterpret_cast<const char*>(r.bytes.data()),
                               static_cast<qsizetype>(r.bytes.size())).toHex());
                rows += line.toUtf8() + '\n';
            }
            if (!rows.isEmpty()) append(QStringLiteral("l4_id%1.csv").arg(frame.id), rows, header);
        }

        append(QStringLiteral("ggak.cadu"),
               QByteArray(reinterpret_cast<const char*>(frame.bytes.data()), nadirstation::ggak::kFrameBytes), {});

        if (frame.id == nadirstation::ggak::kIdSkl) {
            QByteArray rows;
            for (const auto& r : nadirstation::ggak::parseSkl(frame)) {
                QString line = QDateTime::fromSecsSinceEpoch(static_cast<qint64>(r.unixTime), QTimeZone::utc())
                                   .toString(Qt::ISODate);
                for (int c = 0; c < nadirstation::ggak::kSklChannels; ++c)
                    line += QLatin1Char(',') + (std::isnan(r.value[static_cast<std::size_t>(c)])
                                                    ? QString()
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
                            .arg(QDateTime::fromSecsSinceEpoch(static_cast<qint64>(r.unixTime), QTimeZone::utc())
                                     .toString(Qt::ISODate))
                            .arg(r.recordId).arg(r.position)
                            .arg(QString::fromLatin1(nadirstation::ggak::skifChannelName(r.channel)))
                            .arg(r.raw).arg(r.value, 0, 'g', 8)
                            .arg(nadirstation::ggak::skifScalingUncertain(r.channel) ? 1 : 0).toUtf8();
            }
            append(QStringLiteral("skif.csv"), rows,
                   QByteArrayLiteral("time_utc,record_id,position,channel,raw,value,scaling_uncertain\n"));
        }
    }

    void flushFiles() { /* every file is opened per append and closed; nothing is held open */ }

    nadir::sdk::IHost* host_ = nullptr;
    double sampleRate_ = 6000000.0;
    nadirstation::ggak::Demodulator demod_;
    nadirstation::ggak::Deframer deframer_;
    nadirstation::ggak::UnitIdentifier unit_;
    quint64 good_ = 0, bad_ = 0;
    qint64 streamMs_ = 0;
    double streamMsExact_ = 0.0;
    double rateScaleLogged_ = 1.0;
    qint64 lastGoodMs_ = 0;
    qint64 lastStatusMs_ = 0;
    int loggedSync_ = -1;
    bool loggedTracking_ = false;
    std::string unitLogged_;
    QString dir_;
    double carrierOffsetHz_ = 0.0;
};

class GgakPlugin final : public QObject, public nadir::sdk::IPipelinePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.pipeline/1.0")
    Q_INTERFACES(nadir::sdk::IPipelinePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::PipelineInfo> pipelines() const override {
        return {{QStringLiteral("elektro-ggak"), QStringLiteral("ELEKTRO-L GGAK"),
                 QStringLiteral("PM/BPSK 5 kBd space-weather telemetry at 1693 MHz")}};
    }

    nadir::sdk::IPipeline* createPipeline(const QString& id) override {
        if (id != QStringLiteral("elektro-ggak")) return nullptr;
        return new GgakPipeline;
    }

    void destroyPipeline(nadir::sdk::IPipeline* pipeline) override { delete pipeline; }
};

}  // namespace

#include "pipe_ggak.moc"
