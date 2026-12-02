// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// IQ outputs: keep what came in, before any of it was decoded.
//
//   output.iq.wav   16-bit stereo WAV, one file, header patched when the stream ends
//   output.iq.cs16  the same samples as a raw interleaved file, for tools that take either
//
// A chain that starts at a receiver can record with these; a chain fed from a recording can cut a
// section out of it without a second program. The WAV is the useful one: every editor and every
// analysis tool opens it, and the sample rate travels inside the file instead of in its name.

#include "OutputSink.h"

#include <nadir/sdk/IDspStage.h>

#include <QJsonObject>
#include <QObject>

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace {

using nadir::sdk::Buffer;
using nadir::sdk::IDspStage;
using nadir::sdk::StageInfo;
using nadir::sdk::StageRole;
using nadir::outputs::Target;

// 16-bit signed, two channels. The RIFF sizes are not known until the last block, so a placeholder
// is written and patched in finish(); a player that opens the file mid-reception still reads the
// data that is there.
class WavStage final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("output.iq.wav"); }

    void attach(nadir::sdk::IHost* host) override { host_ = host; }

    bool configure(const QJsonObject& p) override {
        target_ = Target::from(p, "iq", "wav");
        target_.append = true;
        sampleRate_ = p.value(QStringLiteral("sampleRate")).toDouble(0.0);
        if (sampleRate_ <= 0.0) sampleRate_ = p.value(QStringLiteral("sessionSampleRate")).toDouble(0.0);
        if (sampleRate_ <= 0.0) sampleRate_ = 1000000.0;   // last resort: say so in the log below
        return true;
    }

    void reset() override { close(); }

    bool process(const Buffer& in, Buffer& out) override {
        out.clear();
        out.kind = Buffer::Kind::None;
        if (in.kind != Buffer::Kind::Iq || in.iq.empty() || !host_) return in.kind == Buffer::Kind::Iq;
        // A RIFF header states its sizes in 32 bits, so a recording stops at 4 GB rather than
        // wrapping the field and producing a file no player can open.
        if (frames_ + in.iq.size() > 0xFFFFFFFFull / 4) {
            fail(QStringLiteral("recording reached 4 GB; the WAV format cannot hold more than that"));
            close();
            return false;
        }
        if (!open()) return false;
        QByteArray block(static_cast<qsizetype>(in.iq.size() * 4), '\0');
        char* p = block.data();
        for (std::size_t i = 0; i < in.iq.size(); ++i) {
            const qint16 re = toInt16(in.iq[i].real());
            const qint16 im = toInt16(in.iq[i].imag());
            std::memcpy(p + 4 * i, &re, 2);        // memcpy: a QByteArray is not an int16 array
            std::memcpy(p + 4 * i + 2, &im, 2);
        }
        if (file_->write(block) != block.size()) {
            fail(QStringLiteral("write failed"));
            return false;
        }
        frames_ += in.iq.size();
        return true;
    }

    void finish() override { close(); }

    QJsonObject metrics() const override {
        return {{QStringLiteral("frames"), static_cast<qint64>(frames_)}, {QStringLiteral("path"), path_}};
    }

private:
    static qint16 toInt16(float v) {
        const float clamped = std::clamp(v, -1.0f, 1.0f);
        return static_cast<qint16>(clamped * 32767.0f);
    }

    bool open() {
        if (file_) return true;
        const QString dir = QDir(host_->sessionDirectory()).filePath(target_.folder);
        QDir().mkpath(dir);
        path_ = QDir(dir).filePath(target_.base + QLatin1Char('.') + target_.extension);
        file_ = std::make_unique<QFile>(path_);
        if (!file_->open(QIODevice::WriteOnly)) {
            fail(QStringLiteral("cannot write %1").arg(path_));
            file_.reset();
            return false;
        }
        // 44-byte canonical PCM header: RIFF, fmt (16, PCM, 2 channels), data. Sizes are filled in
        // by close().
        QByteArray header(44, '\0');
        auto put32 = [&header](int at, quint32 v) {
            header[at] = char(v & 0xff); header[at + 1] = char((v >> 8) & 0xff);
            header[at + 2] = char((v >> 16) & 0xff); header[at + 3] = char((v >> 24) & 0xff);
        };
        auto put16 = [&header](int at, quint16 v) {
            header[at] = char(v & 0xff); header[at + 1] = char((v >> 8) & 0xff);
        };
        header.replace(0, 4, "RIFF");
        header.replace(8, 4, "WAVE");
        header.replace(12, 4, "fmt ");
        put32(16, 16);
        put16(20, 1);                       // PCM
        put16(22, 2);                       // channels
        put32(24, quint32(sampleRate_));
        put32(28, quint32(sampleRate_ * 2 * 2));   // byte rate
        put16(32, 4);                       // block align
        put16(34, 16);                      // bits per sample
        header.replace(36, 4, "data");
        if (file_->write(header) != header.size()) {
            fail(QStringLiteral("write failed for %1").arg(path_));
            return false;
        }
        host_->status(nadir::sdk::Level::Info,
                      QStringLiteral("recording IQ to %1 (%2 sym/s)").arg(path_).arg(sampleRate_, 0, 'f', 0));
        return true;
    }

    void close() {
        if (!file_) return;
        const quint32 dataBytes = quint32(frames_ * 4);
        const quint32 riffSize = 36 + dataBytes;
        file_->seek(4);
        QByteArray v(4, '\0');
        for (int i = 0; i < 4; ++i) v[i] = char((riffSize >> (8 * i)) & 0xff);
        file_->write(v);
        file_->seek(40);
        for (int i = 0; i < 4; ++i) v[i] = char((dataBytes >> (8 * i)) & 0xff);
        file_->write(v);
        file_->flush();
        file_->close();
        file_.reset();
    }

    void fail(const QString& text) {
        if (host_) host_->status(nadir::sdk::Level::Error, QStringLiteral("output: %1").arg(text));
    }

    nadir::sdk::IHost* host_ = nullptr;
    Target target_;
    std::unique_ptr<QFile> file_;
    QString path_;
    double sampleRate_ = 1000000.0;
    quint64 frames_ = 0;
};

// The raw form: no header, so the sample rate has to be stated by whoever reads it. Kept because
// several command-line tools in tools/ take exactly this.
class Cs16Stage final : public IDspStage {
public:
    QString id() const override { return QStringLiteral("output.iq.cs16"); }
    void attach(nadir::sdk::IHost* host) override { host_ = host; }
    bool configure(const QJsonObject& p) override {
        Target t = Target::from(p, "iq", "cs16");
        t.append = true;
        writer_.begin(host_, t);
        return true;
    }
    void reset() override { writer_.close(); }
    void finish() override { writer_.close(); }
    bool process(const Buffer& in, Buffer& out) override {
        out.clear();
        out.kind = Buffer::Kind::None;
        if (in.kind != Buffer::Kind::Iq) return false;
        QByteArray block(static_cast<qsizetype>(in.iq.size() * 4), '\0');
        char* p = block.data();
        for (std::size_t i = 0; i < in.iq.size(); ++i) {
            const qint16 re = static_cast<qint16>(std::clamp(in.iq[i].real(), -1.0f, 1.0f) * 32767.0f);
            const qint16 im = static_cast<qint16>(std::clamp(in.iq[i].imag(), -1.0f, 1.0f) * 32767.0f);
            std::memcpy(p + 4 * i, &re, 2);
            std::memcpy(p + 4 * i + 2, &im, 2);
        }
        writer_.write(block);
        return true;
    }
    QJsonObject metrics() const override { return {{QStringLiteral("blocks"), static_cast<qint64>(writer_.blocks())}}; }

private:
    nadir::sdk::IHost* host_ = nullptr;
    nadir::outputs::Writer writer_;
};

class IqOutputPlugin final : public QObject, public nadir::sdk::IStagePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.stage/1.0")
    Q_INTERFACES(nadir::sdk::IStagePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<StageInfo> stages() const override {
        using Kind = Buffer::Kind;
        return {
            {QStringLiteral("output.iq.wav"), NADIR_TEXT("Record IQ to WAV"),
             NADIR_TEXT("16-bit stereo, sample rate from params or the session"),
             Kind::Iq, Kind::None, true, StageRole::Output},
            {QStringLiteral("output.iq.cs16"), NADIR_TEXT("Record IQ to cs16"),
             NADIR_TEXT("raw interleaved 16-bit, no header"),
             Kind::Iq, Kind::None, true, StageRole::Output},
        };
    }

    IDspStage* createStage(const QString& id) override {
        if (id == QLatin1String("output.iq.wav")) return new WavStage;
        if (id == QLatin1String("output.iq.cs16")) return new Cs16Stage;
        return nullptr;
    }

    void destroyStage(IDspStage* stage) override { delete stage; }
};

}  // namespace

#include "out_iq.moc"
