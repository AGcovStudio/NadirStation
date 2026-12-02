// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The plumbing every output stage shares: where its files go and what they are called.
//
// An output is a stage like any other -- it is only the last one, and it writes instead of handing
// data on. That is what makes a chain in JSON able to end in "write the bits to a file" without the
// chain builder knowing anything about files, and what a node editor would draw as a sink.
//
// The folder is under the session directory the host creates for the reception, so an output never
// guesses where products belong. Everything a stage can be told is in its JSON params:
//
//   "dir":       subfolder of the session ("output")
//   "name":      base name ("block")
//   "extension": file extension ("bin"); the dot is optional
//   "append":    true writes one file, false one file per block
//   "digits":    width of the sequence number in a per-block file name (5)

#include <nadir/sdk/IDspStage.h>
#include <nadir/sdk/IHost.h>

#include <QByteArray>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QString>

#include <memory>

namespace nadir::outputs {

struct Target {
    QString folder = QStringLiteral("output");
    QString base = QStringLiteral("block");
    QString extension = QStringLiteral("bin");
    bool append = false;
    int digits = 5;

    static Target from(const QJsonObject& params, const char* base, const char* extension) {
        Target t;
        t.folder = params.value(QStringLiteral("dir")).toString(t.folder);
        t.base = params.value(QStringLiteral("name")).toString(QString::fromLatin1(base));
        t.extension = params.value(QStringLiteral("extension")).toString(QString::fromLatin1(extension));
        t.append = params.value(QStringLiteral("append")).toBool(false);
        t.digits = params.value(QStringLiteral("digits")).toInt(5);
        while (t.extension.startsWith(QLatin1Char('.'))) t.extension.remove(0, 1);
        return t;
    }
};

// Opens one file per block, or a single file appended to. A failed write is reported once: a disk
// that filled up would otherwise produce a status line per block.
class Writer {
public:
    void begin(nadir::sdk::IHost* host, Target target) {
        host_ = host;
        target_ = std::move(target);
        index_ = 0;
        blocks_ = 0;
        failed_ = false;
    }

    QString directory() const {
        if (!host_) return {};
        const QString path = QDir(host_->sessionDirectory()).filePath(target_.folder);
        QDir().mkpath(path);
        return path;
    }

    QString pathFor(quint64 index) const {
        QString name = target_.base;
        if (!target_.append) name += QLatin1Char('_') + QString::number(index).rightJustified(target_.digits, QLatin1Char('0'));
        name += QLatin1Char('.') + target_.extension;
        return QDir(directory()).filePath(name);
    }

    bool write(const QByteArray& data) {
        ++blocks_;
        if (!host_) return false;
        if (!file_) {
            path_ = pathFor(++index_);
            file_ = std::make_unique<QFile>(path_);
            const auto mode = target_.append ? (QIODevice::WriteOnly | QIODevice::Append) : QIODevice::WriteOnly;
            if (!file_->open(mode)) {
                report(QStringLiteral("cannot write %1").arg(path_));
                file_.reset();
                return false;
            }
        }
        if (file_->write(data) != data.size()) {
            report(QStringLiteral("write failed in %1").arg(path_));
            file_->close();
            file_.reset();
            return false;
        }
        if (target_.append) {
            // A text product is read while reception runs; waiting for close() would hide the
            // last minutes of it until the operator stops.
            file_->flush();
        } else {
            file_->close();
            file_.reset();
        }
        return true;
    }

    void close() {
        if (file_) {
            file_->flush();
            file_->close();
            file_.reset();
        }
    }

    QString lastPath() const { return path_; }
    quint64 blocks() const { return blocks_; }

private:
    void report(const QString& text) {
        if (failed_ || !host_) return;
        failed_ = true;
        host_->status(nadir::sdk::Level::Error, QStringLiteral("output: %1").arg(text));
    }

    nadir::sdk::IHost* host_ = nullptr;
    Target target_;
    std::unique_ptr<QFile> file_;
    QString path_;
    quint64 index_ = 0;
    quint64 blocks_ = 0;
    bool failed_ = false;
};

// The bits buffer keeps one bit per byte; a file wants them packed. Bit order is a parameter
// because the two conventions both exist in the wild and neither is "the" answer.
inline QByteArray packBits(const std::vector<std::uint8_t>& bits, bool msbFirst) {
    QByteArray out;
    out.resize(static_cast<qsizetype>((bits.size() + 7) / 8));
    out.fill('\0');
    for (std::size_t i = 0; i < bits.size(); ++i) {
        if (!bits[i]) continue;
        const std::size_t byte = i / 8;
        const int shift = msbFirst ? 7 - int(i % 8) : int(i % 8);
        out[static_cast<qsizetype>(byte)] = char(std::uint8_t(out.at(static_cast<qsizetype>(byte))) | (1u << shift));
    }
    return out;
}

// The one place the "append a newline if there is none" rule lives: a text product whose last line
// has no terminator must not run into the next block's first line.
inline void appendLine(QByteArray& target, const QByteArray& data) {
    target += data;
    if (!target.isEmpty() && !target.endsWith('\n')) target += '\n';
}

}  // namespace nadir::outputs
