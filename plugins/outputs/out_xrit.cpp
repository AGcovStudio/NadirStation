// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// xRIT outputs: the CGMS LRIT/HRIT file format as the end of a chain.
//
//   output.xrit.file   splits the byte stream into whole xRIT files and writes them
//   output.xrit.image  expands an image file's data field and writes it as a PNG
//
// Both walk the stream the same way -- a primary header says how long the header and the data field
// are, so a file is length-delimited and needs no separator -- and both hold the tail of an
// incomplete file until the next block completes it. A reception cut mid-file therefore leaves one
// partial file in memory and nothing half-written on disk.
//
// The image path deliberately does not calibrate: it expands the field to its native bit depth and
// maps that to 8 bits. Calibrated products belong to the pipeline that knows the instrument; this is
// the "did the link deliver a picture" view, and the raw file is kept next to it when asked.

#include "OutputSink.h"
#include "elektroxrit.h"

#include <nadir/sdk/IDspStage.h>

#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonObject>
#include <QObject>
#include <QStringList>

#include <algorithm>
#include <cstdint>
#include <vector>

namespace {

using nadir::sdk::Buffer;
using nadir::sdk::IDspStage;
using nadir::sdk::StageInfo;
using nadir::sdk::StageRole;
using nadir::outputs::Target;

std::uint32_t be32(const std::uint8_t* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3];
}

std::uint64_t be64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v = (v << 8) | p[i];
    return v;
}

// Common stream splitting and folder resolution.
class XritStageBase : public IDspStage {
public:
    void attach(nadir::sdk::IHost* host) override { host_ = host; }

    void reset() override {
        pending_.clear();
        offset_ = 0;
    }

    bool process(const Buffer& in, Buffer& out) override {
        out.clear();
        out.kind = Buffer::Kind::None;
        if (in.kind != Buffer::Kind::Bytes) return false;
        pending_.append(reinterpret_cast<const char*>(in.bytes.data()), static_cast<qsizetype>(in.bytes.size()));
        // A stream that never yields a valid header must not grow without bound.
        if (pending_.size() - offset_ > (64 << 20)) {
            pending_.clear();
            offset_ = 0;
        }
        split();
        return true;
    }

protected:
    virtual void onFile(const std::vector<std::uint8_t>& file) = 0;

    QString directory() {
        const QString dir = QDir(host_->sessionDirectory()).filePath(target_.folder);
        QDir().mkpath(dir);
        return dir;
    }

    void begin(nadir::sdk::IHost* host, const QJsonObject& p, const char* base, const char* extension) {
        host_ = host;
        target_ = Target::from(p, base, extension);
        target_.append = true;
    }

    nadir::sdk::IHost* host_ = nullptr;
    Target target_;
    QByteArray pending_;
    // How much of pending_ has already been consumed. Removing from the front of a QByteArray
    // memmoves the rest, so a stream arriving in many small blocks would copy itself once per block;
    // the offset defers that until the consumed part is worth reclaiming.
    qsizetype offset_ = 0;
    quint64 files_ = 0;
    quint64 failed_ = 0;

private:
    void split() {
        const auto* base = reinterpret_cast<const std::uint8_t*>(pending_.constData());
        while (pending_.size() - offset_ >= 16) {
            const auto* b = base + offset_;
            const std::uint32_t headerLength = be32(b + 4);
            const std::uint64_t dataBits = be64(b + 8);
            // A header that does not describe a file this program can read means the stream is not
            // xRIT here (or it lost alignment): drop the byte and resynchronise on the next one.
            if (headerLength < 16 || headerLength > (1u << 24)) {
                ++offset_;
                continue;
            }
            const std::uint64_t total = headerLength + (dataBits + 7) / 8;
            if (total > (64ull << 20)) {
                pending_.clear();
                offset_ = 0;
                return;
            }
            if (std::uint64_t(pending_.size() - offset_) < total) break;   // wait for the rest
            std::vector<std::uint8_t> file(b, b + total);
            offset_ += static_cast<qsizetype>(total);
            onFile(file);
        }
        // Reclaim the consumed prefix once it is at least a quarter of the buffer.
        if (offset_ > 0 && (offset_ > (1 << 20) || offset_ * 4 > pending_.size())) {
            pending_.remove(0, offset_);
            offset_ = 0;
        }
    }
};

class XritFileStage final : public XritStageBase {
public:
    QString id() const override { return QStringLiteral("output.xrit.file"); }
    bool configure(const QJsonObject& p) override {
        begin(host_, p, "xrit", "xrit");
        return true;
    }
    QJsonObject metrics() const override {
        return {{QStringLiteral("files"), static_cast<qint64>(files_)}};
    }

protected:
    void onFile(const std::vector<std::uint8_t>& bytes) override {
        const auto header = nadirstation::elektro::parseXrit(bytes);
        if (!header.valid) { ++failed_; return; }
        QString annotation;
        for (const QChar c : QString::fromStdString(header.annotation).trimmed()) {
            const bool safe = c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('-')
                              || c == QLatin1Char('.');
            annotation += safe ? c : QLatin1Char('_');
        }
        const QString stamp = header.time.isValid() ? header.time.toUTC().toString(QStringLiteral("yyyyMMdd_HHmmss"))
                                                    : QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss"));
        const QString name = annotation.isEmpty()
                   ? QStringLiteral("%1_t%2_%3").arg(target_.base).arg(header.fileType).arg(stamp)
                   : QStringLiteral("%1_%2").arg(target_.base, annotation);
        const QString path = QDir(directory()).filePath(name + QLatin1Char('.') + target_.extension);
        QFile out(path);
        if (!out.open(QIODevice::WriteOnly)) { ++failed_; return; }
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
        out.close();
        ++files_;
    }
};

class XritImageStage final : public XritStageBase {
public:
    QString id() const override { return QStringLiteral("output.xrit.image"); }
    bool configure(const QJsonObject& p) override {
        begin(host_, p, "xrit", "png");
        keepRaw_ = p.value(QStringLiteral("keepRaw")).toBool(false);
        return true;
    }
    QJsonObject metrics() const override {
        return {{QStringLiteral("images"), static_cast<qint64>(files_)},
                {QStringLiteral("failed"), static_cast<qint64>(failed_)}};
    }

protected:
    void onFile(const std::vector<std::uint8_t>& bytes) override {
        const auto header = nadirstation::elektro::parseXrit(bytes);
        if (!header.valid) { ++failed_; return; }
        // Text, GTS, key and mission files are not pictures; keep them when the operator asked for
        // everything, otherwise count them and move on.
        if (header.fileType != 0 || header.nc <= 0 || header.nl <= 0) {
            if (keepRaw_) writeRaw(bytes, header);
            return;
        }
        const std::size_t offset = std::min<std::size_t>(header.headerLength, bytes.size());
        std::vector<std::uint16_t> pixels;
        std::string error;
        if (!nadirstation::elektro::decompressImage(header, bytes.data() + offset, bytes.size() - offset,
                                                    pixels, error)) {
            ++failed_;
            if (keepRaw_) writeRaw(bytes, header);
            return;
        }
        const double scale = 255.0 / double((1u << std::min(header.nb, 16)) - 1u);
        QImage image(header.nc, header.nl, QImage::Format_Grayscale8);
        for (int y = 0; y < header.nl; ++y) {
            auto* row = image.scanLine(y);
            for (int x = 0; x < header.nc; ++x) {
                const auto value = static_cast<int>(pixels[std::size_t(y) * header.nc + x] * scale);
                row[x] = static_cast<uchar>(std::clamp(value, 0, 255));
            }
        }
        const QString stamp = header.time.isValid()
                                  ? header.time.toUTC().toString(QStringLiteral("yyyyMMdd_HHmm"))
                                  : QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmm"));
        // Segment bounds belong in the name: a channel can arrive as several files in the same
        // minute, and writing them to one name would keep only the last.
        const QString segments = header.hasSegment
                                     ? QStringLiteral("_s%1-%2").arg(header.firstSegment).arg(header.lastSegment)
                                     : QString();
        const QString path = QDir(directory())
                                 .filePath(QStringLiteral("%1_%2_ch%3%4.png")
                                               .arg(target_.base, stamp)
                                               .arg(header.channel, 2, 10, QLatin1Char('0'))
                                               .arg(segments));
        if (image.save(path, "PNG")) {
            ++files_;
            // Show it where the other products are shown: the Images page groups by observation.
            host_->images(stamp, QStringList{path});
        } else {
            ++failed_;
        }
        if (keepRaw_) writeRaw(bytes, header);
    }

private:
    void writeRaw(const std::vector<std::uint8_t>& bytes, const nadirstation::elektro::XritHeader& header) {
        const QString stamp = header.time.isValid() ? header.time.toUTC().toString(QStringLiteral("yyyyMMdd_HHmmss"))
                                                    : QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss"));
        const QString path = QDir(directory()).filePath(
            QStringLiteral("%1_t%2_%3.xrit").arg(target_.base).arg(header.fileType).arg(stamp));
        QFile out(path);
        if (!out.open(QIODevice::WriteOnly)) { ++failed_; return; }
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size()));
    }

    bool keepRaw_ = false;
};

class XritOutputPlugin final : public QObject, public nadir::sdk::IStagePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.stage/1.0")
    Q_INTERFACES(nadir::sdk::IStagePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<StageInfo> stages() const override {
        using Kind = Buffer::Kind;
        return {
            {QStringLiteral("output.xrit.file"), NADIR_TEXT("Write xRIT files"),
             NADIR_TEXT("splits the stream on its own headers, one file each"),
             Kind::Bytes, Kind::None, true, StageRole::Output},
            {QStringLiteral("output.xrit.image"), NADIR_TEXT("Write xRIT images"),
             NADIR_TEXT("expands an image data field to PNG; keepRaw also keeps the file"),
             Kind::Bytes, Kind::None, true, StageRole::Output},
        };
    }

    IDspStage* createStage(const QString& id) override {
        if (id == QLatin1String("output.xrit.file")) return new XritFileStage;
        if (id == QLatin1String("output.xrit.image")) return new XritImageStage;
        return nullptr;
    }

    void destroyStage(IDspStage* stage) override { delete stage; }
};

}  // namespace

#include "out_xrit.moc"
