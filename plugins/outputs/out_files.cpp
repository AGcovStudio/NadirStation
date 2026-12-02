// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// File outputs: the bytes a chain ends with, written where the session keeps its products.
//
// Four sinks, one per shape of "the data is done":
//
//   output.file   raw bytes, one file per block (or one appended file)
//   output.bits   the bit buffer packed into octets, for a chain that stops before the framer
//   output.text   text products, appended, with a header line and a newline between blocks
//   output.jsonl  one JSON object per block, so a chain can be inspected without a hex editor
//
// They are ordinary DSP stages that declare themselves as outputs: accepts a payload, produces
// nothing. A JSON chain names one as its last line; a node editor would draw it as a sink.

#include "OutputSink.h"

#include <nadir/core/I18n.h>
#include <nadir/sdk/IDspStage.h>

#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>

#include <vector>

namespace {

using nadir::sdk::Buffer;
using nadir::sdk::IDspStage;
using nadir::sdk::StageInfo;
using nadir::sdk::StageRole;
using nadir::outputs::Target;
using nadir::outputs::Writer;

// The common wiring of a sink: hold the host from attach(), the writer from configure().
class SinkStage : public IDspStage {
public:
    void attach(nadir::sdk::IHost* host) override { host_ = host; }
    bool process(const Buffer&, Buffer& out) override {
        out.clear();
        out.kind = Buffer::Kind::None;
        return true;
    }
    void finish() override { writer_.close(); }

protected:
    nadir::sdk::IHost* host_ = nullptr;
    Writer writer_;
};

class FileStage final : public SinkStage {
public:
    QString id() const override { return QStringLiteral("output.file"); }
    bool configure(const QJsonObject& p) override {
        writer_.begin(host_, Target::from(p, "block", "bin"));
        return true;
    }
    void reset() override { writer_.close(); }
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bytes) return false;
        writer_.write(QByteArray(reinterpret_cast<const char*>(in.bytes.data()),
                                 static_cast<qsizetype>(in.bytes.size())));
        return SinkStage::process(in, out);
    }
    QJsonObject metrics() const override {
        return {{QStringLiteral("files"), static_cast<qint64>(writer_.blocks())},
                {QStringLiteral("last"), writer_.lastPath()}};
    }
};

class BitsStage final : public SinkStage {
public:
    QString id() const override { return QStringLiteral("output.bits"); }
    bool configure(const QJsonObject& p) override {
        msbFirst_ = p.value(QStringLiteral("bitOrder")).toString(QStringLiteral("msb"))
                    != QLatin1String("lsb");
        writer_.begin(host_, Target::from(p, "bits", "bin"));
        return true;
    }
    void reset() override { writer_.close(); }
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bits) return false;
        writer_.write(nadir::outputs::packBits(in.bytes, msbFirst_));
        return SinkStage::process(in, out);
    }
    QJsonObject metrics() const override {
        return {{QStringLiteral("files"), static_cast<qint64>(writer_.blocks())}};
    }

private:
    bool msbFirst_ = true;
};

// A text product: the line terminator is added once per block, not once per line, because a block
// may hold a whole page of them and the last one is the only one that can be unterminated.
class TextStage final : public SinkStage {
public:
    QString id() const override { return QStringLiteral("output.text"); }
    bool configure(const QJsonObject& p) override {
        Target target = Target::from(p, "text", "txt");
        target.append = p.value(QStringLiteral("append")).toBool(true);
        // Force the single-file behaviour: a text product split over 900 files is not a product.
        if (!p.contains(QStringLiteral("append"))) target.append = true;
        header_ = p.value(QStringLiteral("header")).toString().toUtf8();
        writer_.begin(host_, target);
        return true;
    }
    void reset() override { writer_.close(); }
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bytes) return false;
        QByteArray block;
        // The header belongs to a file that does not exist yet, which is also true of a file left
        // behind by an earlier run -- appending to it must not repeat the column names.
        // The header belongs to the first block of a file that did not exist. Asking the file
        // itself is not enough: it is open and buffered, so its size on disk is still zero while
        // the first block sits in the stream.
        const QString path = writer_.pathFor(0);
        const bool fresh = writer_.blocks() == 0 && (!QFileInfo::exists(path) || QFileInfo(path).size() == 0);
        if (fresh && !header_.isEmpty()) {
            block = header_;
            if (!block.endsWith('\n')) block += '\n';
        }
        block.append(reinterpret_cast<const char*>(in.bytes.data()), static_cast<qsizetype>(in.bytes.size()));
        if (!block.isEmpty() && !block.endsWith('\n')) block += '\n';
        writer_.write(block);
        return SinkStage::process(in, out);
    }

private:
    QByteArray header_;
};

// One object per block: where it went, how big it was, and the first bytes of it. The hex is
// capped -- a 4 MB block would otherwise double the size of the file it is describing.
class JsonlStage final : public SinkStage {
public:
    QString id() const override { return QStringLiteral("output.jsonl"); }
    bool configure(const QJsonObject& p) override {
        Target target = Target::from(p, "blocks", "jsonl");
        target.append = true;
        hexLimit_ = p.value(QStringLiteral("hexLimit")).toInt(256);
        writer_.begin(host_, target);
        return true;
    }
    void reset() override { writer_.close(); }
    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Bytes && in.kind != Buffer::Kind::Bits) return false;
        const auto size = static_cast<qsizetype>(in.bytes.size());
        QJsonObject row;
        row.insert(QStringLiteral("index"), static_cast<qint64>(writer_.blocks() + 1));
        row.insert(QStringLiteral("utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs));
        row.insert(QStringLiteral("kind"), QString::fromLatin1(nadir::sdk::kindName(in.kind)));
        row.insert(QStringLiteral("bytes"), static_cast<qint64>(size));
        row.insert(QStringLiteral("hex"),
                   QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(in.bytes.data()),
                                                  std::min<qsizetype>(size, hexLimit_)).toHex()));
        writer_.write(QJsonDocument(row).toJson(QJsonDocument::Compact) + '\n');
        return SinkStage::process(in, out);
    }

private:
    int hexLimit_ = 256;
};

// Ends a chain without writing anything: a bench chain still needs a declared sink, and "throw the
// result away" is a legitimate one when what is being measured is the chain, not the data.
class NullStage final : public SinkStage {
public:
    QString id() const override { return QStringLiteral("output.null"); }
    bool configure(const QJsonObject&) override { return true; }
    void reset() override {}
    bool process(const Buffer& in, Buffer& out) override {
        blocks_ += static_cast<quint64>(in.bytes.size());
        return SinkStage::process(in, out);
    }
    QJsonObject metrics() const override { return {{QStringLiteral("elements"), static_cast<qint64>(blocks_)}}; }

private:
    quint64 blocks_ = 0;
};

class FileOutputPlugin final : public QObject, public nadir::sdk::IStagePlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.stage/1.0")
    Q_INTERFACES(nadir::sdk::IStagePlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<StageInfo> stages() const override {
        using Kind = Buffer::Kind;
        return {
            {QStringLiteral("output.file"), NADIR_TEXT("Write bytes to a file"),
             NADIR_TEXT("one file per block, or one appended file; dir, name, extension, append"),
             Kind::Bytes, Kind::None, true, StageRole::Output},
            {QStringLiteral("output.bits"), NADIR_TEXT("Write bits to a file"),
             NADIR_TEXT("packs one-bit-per-byte to octets; bitOrder msb or lsb"),
             Kind::Bits, Kind::None, true, StageRole::Output},
            {QStringLiteral("output.text"), NADIR_TEXT("Write text"),
             NADIR_TEXT("appends text products with a header and line terminators"),
             Kind::Bytes, Kind::None, true, StageRole::Output},
            {QStringLiteral("output.jsonl"), NADIR_TEXT("Write JSON lines"),
             NADIR_TEXT("one object per block: time, size, first bytes as hex"),
             Kind::Bytes, Kind::None, true, StageRole::Output},
            {QStringLiteral("output.null"), NADIR_TEXT("Discard"),
             NADIR_TEXT("counts what arrived and drops it; ends a bench chain"),
             Kind::Bytes, Kind::None, true, StageRole::Output},
        };
    }

    IDspStage* createStage(const QString& id) override {
        if (id == QLatin1String("output.file")) return new FileStage;
        if (id == QLatin1String("output.bits")) return new BitsStage;
        if (id == QLatin1String("output.text")) return new TextStage;
        if (id == QLatin1String("output.jsonl")) return new JsonlStage;
        if (id == QLatin1String("output.null")) return new NullStage;
        return nullptr;
    }

    void destroyStage(IDspStage* stage) override { delete stage; }
};

}  // namespace

#include "out_files.moc"
