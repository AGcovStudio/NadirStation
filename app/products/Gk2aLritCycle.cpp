// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// GK-2A LRIT products, moved out of the decoder. See Gk2aLritCycle.h for the boundary.

#include "Gk2aLritCycle.h"

#include "des.h"
#include "lritadd.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QStringList>

#include <algorithm>
#include <cstring>

namespace nadirstation::products {

namespace {

// The operator's key file: a two-byte big-endian count, then ten-byte entries of a two-byte
// big-endian index and eight key bytes. Same layout the streaming tool reads.
std::map<int, std::array<std::uint8_t, 8>> loadGk2aKeys(const QString& path) {
    std::map<int, std::array<std::uint8_t, 8>> keys;
    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) return keys;
    const QByteArray bytes = in.readAll();
    in.close();
    if (bytes.size() < 2) return keys;
    const int count = (static_cast<std::uint8_t>(bytes[0]) << 8)
                      | static_cast<std::uint8_t>(bytes[1]);
    for (int i = 0; i < count; ++i) {
        const int at = 2 + i * 10;
        if (at + 10 > bytes.size()) break;
        std::array<std::uint8_t, 8> key{};
        std::memcpy(key.data(), bytes.constData() + at + 2, 8);
        keys[(static_cast<std::uint8_t>(bytes[at]) << 8)
             | static_cast<std::uint8_t>(bytes[at + 1])] = key;
    }
    return keys;
}

// The strip number, from the last field of the file name: IMG_<mode>_<seq>_<channel>_<date>_<time>_<NN>.
// Returns -1 when the name does not carry one, because a strip placed at a guessed row would be
// worse than one not placed.
int stripIndexFromName(const QString& fileName) {
    const QString stem = QFileInfo(fileName).completeBaseName();
    const QStringList parts = stem.split('_');
    if (parts.size() < 2) return -1;
    bool ok = false;
    const int value = parts.last().toInt(&ok);
    return ok && value > 0 ? value - 1 : -1;
}


// The first JPEG start marker in a payload, or the end when there is none.
std::size_t jpegStartOf(const std::vector<std::uint8_t>& payload) {
    for (std::size_t i = 0; i + 3 <= payload.size() && i < 4096; ++i)
        if (payload[i] == 0xFF && payload[i + 1] == 0xD8 && payload[i + 2] == 0xFF) return i;
    return payload.size();
}


// The number of segments the disk is split into, from the segmentation record.
//
// Type 128 carries the image sequence number, the total segment count and the line number; the
// files received read 01 0a 00 01, so sequence 1 of 10. Reading it rather than assuming ten means a
// service that changed its segmentation still assembles, and the assumption that used to be here
// was right only by coincidence of the present geometry.
int totalSegmentsOf(const std::vector<std::uint8_t>& file) {
    std::uint32_t totalHeader = 0;
    if (file.size() >= 8)
        totalHeader = (static_cast<std::uint32_t>(file[4]) << 24)
                      | (static_cast<std::uint32_t>(file[5]) << 16)
                      | (static_cast<std::uint32_t>(file[6]) << 8)
                      | static_cast<std::uint32_t>(file[7]);
    if (totalHeader == 0 || totalHeader > file.size()) totalHeader = file.size();
    std::size_t pos = 0;
    while (pos + 3 <= totalHeader) {
        const std::uint8_t type = file[pos];
        const std::uint16_t len = static_cast<std::uint16_t>((file[pos + 1] << 8) | file[pos + 2]);
        if (len < 3 || pos + len > totalHeader) break;
        if (type == 128 && pos + 5 <= file.size()) {
            // type, length, image sequence number, total segment number, line number -- four
            // bytes, each a byte. Reading the last two as one sixteen-bit number gives 0x010A for
            // the first strip: the sequence number shifted up eight, with the real count below it.
            return static_cast<int>(file[pos + 4]);
        }
        pos += len;
    }
    return 0;
}

}  // namespace

void Gk2aLritCycle::writeAdditional(const nadirstation::gk2a::LritFile& file,
                                    const std::vector<std::uint8_t>& payload,
                                    const QString& rawPath, const QString& keyName) {
    // What the payload is decides the file it is written as, because the point of writing it at all
    // is that it can be read. The raw file beside it stays untouched -- it is what the satellite
    // sent, and the content is derived from it rather than replacing it.
    // JPEG, PNG and GIF. The reference checks PNG and GIF by name and this project checked JPEG and
    // PNG, so a chart sent as a GIF would have been filed as .bin and shown as hexadecimal -- the
    // content arriving, being written, and being unreadable.
    auto looksLikeImage = [](const std::vector<std::uint8_t>& b) {
        if (b.size() < 5) return false;
        const bool jpeg = b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF;
        const bool png = b[0] == 0x89 && b[1] == 0x50 && b[2] == 0x4E && b[3] == 0x47;
        const bool gif = b[0] == 'G' && b[1] == 'I' && b[2] == 'F';
        return jpeg || png || gif;
    };
    const bool image = looksLikeImage(payload);

    std::size_t end = payload.size();
    while (end > 0 && (payload[end - 1] == 0x00 || payload[end - 1] == 0x20)) --end;
    std::size_t printable = 0;
    for (std::size_t i = 0; i < end; ++i) {
        const std::uint8_t ch = payload[i];
        if (ch == 0x0A || ch == 0x0D || ch == 0x09 || (ch >= 32 && ch < 127)) ++printable;
    }
    // Readable content is text whatever its category. Content in ANT is text because the category
    // says what ANT carries -- the reference writes it as text without looking, and that is
    // knowledge about the service rather than a guess about the bytes.
    const bool text = (end > 0 && printable * 10 >= end * 9) ||
                      nadirstation::gk2a::lritAddCategory(file.fileName) == "ANT";

    QString contentPath;
    if (text) {
        contentPath = rawPath + QStringLiteral(".txt");
        QFile out(contentPath);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(reinterpret_cast<const char*>(payload.data()), static_cast<qint64>(end));
            out.close();
        }
    } else if (image) {
        // Written in the format it arrived in, not re-encoded. The bytes are what the satellite sent,
        // and converting them would lose the difference between what came in and what was drawn from
        // it -- as well as turning a GIF into a PNG, which is not what a chart sent as a GIF should
        // be filed as.
        const bool jpeg = payload.size() > 3 && payload[0] == 0xFF && payload[1] == 0xD8;
        const bool png = payload.size() > 4 && payload[0] == 0x89 && payload[1] == 0x50;
        contentPath = rawPath
                      + (jpeg ? QStringLiteral(".jpg")
                              : (png ? QStringLiteral(".png") : QStringLiteral(".gif")));

        std::vector<std::uint8_t> bytes = payload;
        // Only a JPEG gets an end marker put back, and only a JPEG has one to miss. The last
        // segment of a reception ends mid-scan as a matter of course; a GIF or PNG that is short is
        // short, and appending someone else's terminator would be inventing data.
        if (jpeg && !(bytes.size() >= 2 && bytes[bytes.size() - 2] == 0xFF
                      && bytes[bytes.size() - 1] == 0xD9)) {
            bytes.push_back(0xFF);
            bytes.push_back(0xD9);
        }
        QFile out(contentPath);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<qint64>(bytes.size()));
            out.close();
        } else {
            contentPath.clear();
        }
    }
    if (contentPath.isEmpty()) {
        contentPath = rawPath + QStringLiteral(".bin");
        QFile out(contentPath);
        if (out.open(QIODevice::WriteOnly)) {
            out.write(reinterpret_cast<const char*>(payload.data()),
                      static_cast<qint64>(payload.size()));
            out.close();
        }
    }

    note(QStringLiteral("GK-2A additional data %1: %2 bytes, key %3, written as %4")
        .arg(QFileInfo(rawPath).fileName())
        .arg(payload.size())
        .arg(keyName)
        .arg(text ? QStringLiteral("text")
                  : (image ? QStringLiteral("an image") : QStringLiteral("bytes"))));
}

Gk2aLritCycle::Update Gk2aLritCycle::finish(bool final) {
    Update update;
    if (pendingReady_.isEmpty()) return {};

    if (!final) return {};

    // Keep partial reception data in memory, but only publish the calibrated enhanced image.
    QStringList products;
    if (!disk_.isNull() && !observationDir_.isEmpty()) {
        const nadirstation::gk2a::DiskGeometry geometry =
            nadirstation::gk2a::measureDisk(disk_, navigation_);
        if (!navigation_.valid)
            note(QStringLiteral(
                "GK-2A: missing/invalid LRIT GEOS navigation record; raw disk only, no geolocated products"));
        products = nadirstation::gk2a::renderObservationProducts(disk_, calibration_, geometry,
                                                         observationDir_,
                                                         QStringLiteral("GK2A"));
    }

    if (products.isEmpty()) {
        note(QStringLiteral(
            "GK-2A: nothing to hand over for %1; no product could be rendered")
            .arg(pendingReady_));
    } else {
        update.completed = true;
        update.stamp = pendingReady_;
        update.products = products;
        note(QStringLiteral("GK-2A: handing over %1, %2 product(s), %3 of %4 strips")
            .arg(pendingReady_).arg(products.size())
            .arg(strips_.size()).arg(pendingExpected_));
    }
    pendingReady_.clear();
    pendingExpected_ = 0;
}

Gk2aLritCycle::Update Gk2aLritCycle::submit(const nadirstation::gk2a::LritFile& file) {
    Update update;
    if (outputRoot_.isEmpty() || file.bytes.empty()) return update;

    const nadirstation::gk2a::LritKind kind = nadirstation::gk2a::lritKindOf(file.primary.fileTypeCode);
    if (kind == nadirstation::gk2a::LritKind::Unknown) {
        note(QStringLiteral("GK-2A: ignoring unsupported LRIT file type %1 (%2)")
            .arg(file.primary.fileTypeCode).arg(QString::fromStdString(file.fileName)));
        return update;
    }

    const std::string name = file.fileName.empty() ? std::string("unnamed.lrit") : file.fileName;

    // ADD/GTS/text/key records belong to their own service tree, not the image pipeline.
    // Preserve the transmitted LRIT first, then decrypt and decode its data field for the ADD
    // reader. This path used to be unreachable because all non-image file types returned above.
    if (kind != nadirstation::gk2a::LritKind::Image) {
        if (!keysLoaded_) {
            keysLoaded_ = true;
            keys_ = loadGk2aKeys(keyPath_);
            note(QStringLiteral("GK-2A: %1 decryption keys from %2")
                .arg(keys_.size()).arg(keyPath_));
        }

        QString safeName = QFileInfo(QString::fromStdString(name)).fileName();
        if (safeName.isEmpty() || safeName == QStringLiteral(".") || safeName == QStringLiteral(".."))
            safeName = QStringLiteral("unnamed.lrit");
        const std::string relative = nadirstation::gk2a::lritRelativePath(
            safeName.toStdString(), kind, QStringLiteral("GK-2A").toStdString(), {});
        const QString rawPath = QDir(outputRoot_).filePath(QString::fromStdString(relative));
        if (!QDir().mkpath(QFileInfo(rawPath).absolutePath())) {
            note(QStringLiteral("GK-2A ADD: cannot create folder for %1").arg(rawPath));
            return update;
        }
        QFile rawFile(rawPath);
        if (!rawFile.open(QIODevice::WriteOnly) ||
            rawFile.write(reinterpret_cast<const char*>(file.bytes.data()),
                          static_cast<qint64>(file.bytes.size())) !=
                static_cast<qint64>(file.bytes.size())) {
            note(QStringLiteral("GK-2A ADD: cannot save raw LRIT file %1").arg(rawPath));
            return update;
        }
        rawFile.close();

        if (file.dataOffset > file.bytes.size()) {
            note(QStringLiteral("GK-2A ADD: invalid data offset %1 in %2-byte file %3")
                .arg(file.dataOffset).arg(file.bytes.size()).arg(rawPath));
            return update;
        }
        std::vector<std::uint8_t> payload(
            file.bytes.begin() + static_cast<std::ptrdiff_t>(file.dataOffset), file.bytes.end());
        if (payload.empty()) {
            note(QStringLiteral("GK-2A ADD: empty data field in %1").arg(rawPath));
            return update;
        }
        QString keyName = QStringLiteral("(not encrypted)");
        if (file.encrypted) {
            const auto found = keys_.find(static_cast<int>(file.encryptionKey));
            if (found == keys_.end()) {
                note(QStringLiteral(
                    "GK-2A ADD: saved raw %1, but no decryption key %2 is available")
                    .arg(rawPath).arg(file.encryptionKey));
                return update;
            }
            keyName = QStringLiteral("index %1").arg(file.encryptionKey);
            const std::size_t pad = (8 - payload.size() % 8) % 8;
            payload.resize(payload.size() + pad, 0x00);
            std::vector<std::uint8_t> plain(payload.size(), 0);
            const auto subkeys = nadirstation::crypto::desKeySchedule(found->second.data());
            nadirstation::crypto::desEcbDecrypt(payload.data(), plain.data(), payload.size(), subkeys);
            payload.swap(plain);
        }
        writeAdditional(file, payload, rawPath, keyName);
        note(QStringLiteral("GK-2A ADD: received type %1 %2 -> %3")
            .arg(file.primary.fileTypeCode).arg(QString::fromStdString(name)).arg(rawPath));
        return update;
    }

    // Keys are loaded once, on first use, because the decoder has no other reason to touch the
    // filesystem at construction and a station that never sees this service should not read them.
    if (!keysLoaded_) {
        keysLoaded_ = true;
        keys_ = loadGk2aKeys(keyPath_);
        note(QStringLiteral("GK-2A: %1 decryption keys from %2")
            .arg(keys_.size()).arg(keyPath_));
    }

    // The layout is the one the service defines: imagery under a folder per
    // observation, additional data under ADD/<category>/. One function decides it so the two
    // cannot drift apart.
    // The folder is named after the observation, taken from the file name, and only falls back to
    // the current time when the name carries no date. A folder named after when the receiver
    // happened to write the file is not the same thing and is not what a reader expects.
    std::string stamp;
    {
        const QString qname = QString::fromStdString(name);
        const QStringList parts = qname.split('_');
        for (int i = 0; i + 1 < parts.size(); ++i) {
            const QString& a = parts[i];
            const QString& b = parts[i + 1];
            if (a.size() == 8 && b.size() == 6
                && a.toLongLong() > 0 && b.toLongLong() >= 0) {
                stamp = (a + "_" + b).toStdString();
                break;
            }
        }
    }
    if (stamp.empty())
        stamp = QDateTime::currentDateTimeUtc()
                    .toString(QStringLiteral("yyyyMMdd_hhmmss")).toStdString();
    const QString qstamp = QString::fromStdString(stamp);
    // Start a clean assembly as soon as the first strip of a new observation arrives.
    // Previously the strip was copied into the previous disk before the timestamp switch
    // was handled, and the strip-index set survived the handoff. That made the next preview
    // include stale pixels and could prevent its first packet from being emitted as new.
    if (activeStamp_ != qstamp) {
        // The previous observation ends here, with whatever it managed to fill.
        if (!activeStamp_.isEmpty()) {
            const Update previous = finish(true);
            if (previous.completed) {
                update.completed = true;
                update.stamp = previous.stamp;
                update.products = previous.products;
            }
        }
        disk_ = QImage();
        strips_.clear();
        calibration_ = nadirstation::gk2a::Calibration{};
        navigation_ = nadirstation::gk2a::LritNavigation{};
        observationDir_.clear();
        pendingExpected_ = 0;
        activeStamp_ = qstamp;
    }
    ++files_;
    note(QStringLiteral("GK-2A received image LRIT segment %1 (%2 bytes; kept in memory)")
        .arg(QString::fromStdString(name)).arg(file.bytes.size()));

    // The payload from the announced header length onwards, decrypted if the file says so. The
    // specification puts the padding in for the cipher's block alignment, which is why it is
    // applied here and not treated as part of the data.
    //
    // This sits above the file type rather than below it. It used to be under a return that skipped
    // every non-image file, so additional data was written encrypted and the page that reads it
    // showed ciphertext: for a reader asking for the observation schedule, a block of random
    // bytes. The encryption belongs to the service, not to what the payload contains.
    // The offset comes from the file's own header, and the file comes off the air, so it is
    // checked against the buffer before it is used to index it. A corrupt or mis-assembled file
    // gives an offset past the end, and slicing there is an access violation -- which is what the
    // crash log recorded, twice, after nine strips and while the tenth was being handled.
    if (file.dataOffset > file.bytes.size()) {
        note(QStringLiteral("GK-2A: %1 announces its data at %2 but is only %3 bytes")
            .arg(name.c_str()).arg(file.dataOffset).arg(file.bytes.size()));
        return update;
    }
    std::vector<std::uint8_t> payload(
        file.bytes.begin() + static_cast<std::ptrdiff_t>(file.dataOffset), file.bytes.end());
    if (payload.empty()) return update;
    QString keyName = QStringLiteral("(not encrypted)");
    if (file.encrypted) {
        const auto found = keys_.find(static_cast<int>(file.encryptionKey));
        if (found == keys_.end()) {
            note(QStringLiteral("GK-2A: no key for index %1, so %2 stays encrypted")
                .arg(file.encryptionKey).arg(name.c_str()));
            return update;
        }
        keyName = QStringLiteral("index %1").arg(file.encryptionKey);
        const std::size_t pad = (8 - payload.size() % 8) % 8;
        for (std::size_t i = 0; i < pad; ++i) payload.push_back(0x00);
        std::vector<std::uint8_t> plain(payload.size(), 0);
        const auto subkeys = nadirstation::crypto::desKeySchedule(found->second.data());
        nadirstation::crypto::desEcbDecrypt(payload.data(), plain.data(), payload.size(), subkeys);
        payload.swap(plain);
    }

    // The first image file of an observation carries the count-to-kelvin table, and every image
    // file of the same observation carries the same one, so the first is kept. Taken here rather
    // than from whichever file arrived first, because it arrives in an image's annotation record
    // and a file that is not an image does not carry one.
    if (!calibration_.usable())
        calibration_ = nadirstation::gk2a::calibrationFromLrit(file.bytes);
    const nadirstation::gk2a::LritNavigation navigation = nadirstation::gk2a::navigationFromLrit(file.bytes);
    if (navigation.valid) {
        if (!navigation_.valid) {
            navigation_ = navigation;
            note(QStringLiteral("GK-2A navigation record: GEOS(%1) CFAC %2 LFAC %3 COFF %4 LOFF %5")
                .arg(navigation.subLonDeg).arg(navigation.cfac).arg(navigation.lfac).arg(navigation.coff).arg(navigation.loff));
        } else if (navigation_.cfac != navigation.cfac ||
                   navigation_.lfac != navigation.lfac ||
                   navigation_.coff != navigation.coff ||
                   navigation_.loff != navigation.loff ||
                   std::fabs(navigation_.subLonDeg - navigation.subLonDeg) > 1e-6) {
            note(QStringLiteral(
                "GK-2A: conflicting LRIT navigation records within one disk; suppressing geolocation"));
            navigation_.valid = false;
        }
    }

    // The JPEG, and its end marker if the reception did not capture it. A file that ends mid-scan
    // is the normal case rather than a fault, and Qt refuses such a file outright.
    const std::size_t at = jpegStartOf(payload);
    if (at >= payload.size()) {
        note(QStringLiteral("GK-2A: no JPEG in %1").arg(name.c_str()));
        return update;
    }
    if (payload.size() < 2 || payload[payload.size() - 2] != 0xFF
        || payload[payload.size() - 1] != 0xD9) {
        payload.push_back(0xFF);
        payload.push_back(0xD9);
    }
    QImage strip;
    strip.loadFromData(payload.data() + static_cast<std::ptrdiff_t>(at),
                       static_cast<int>(payload.size() - at), "JPEG");
    if (strip.isNull()) {
        // The four numbers that separate a wrong key from a short file. The index comes from a
        // header record, and a record assembled across a loss can yield a real key that is the
        // wrong one -- which decrypts to noise that is not a JPEG and looks exactly like
        // truncation from here.
        note(QStringLiteral(
            "GK-2A: %1 did not decode as JPEG (key index %2, encrypted %3, header %4, payload %5)")
            .arg(name.c_str()).arg(file.encryptionKey)
            .arg(file.encrypted ? QStringLiteral("yes") : QStringLiteral("no"))
            .arg(file.dataOffset).arg(payload.size()));
        return update;
    }
    strip = strip.convertToFormat(QImage::Format_Grayscale8);

    // Assemble strips in memory. Incomplete fragments are never written as LRIT or PNG files.
    // The disk height comes from the file's own segmentation record rather than from a constant,
    // but a count that cannot be right is not used: the specification fixes the full disk at 2200
    // lines, so a count that does not divide into that is a misread, and taking it would produce a
    // disk of the wrong shape -- which is how a correct strip came out as a preview nobody could
    // see.
    constexpr int kFullDiskLines = 2200;
    const int segments = totalSegmentsOf(file.bytes);
    int stripCount = 10;
    if (segments > 0 && strip.height() > 0
        && kFullDiskLines % strip.height() == 0
        && segments == kFullDiskLines / strip.height()) {
        stripCount = segments;
    } else if (segments > 0) {
        note(QStringLiteral("GK-2A: segment record says %1, which does not fit a %2 "
                                        "line disk in strips of %3; using %4")
            .arg(segments).arg(kFullDiskLines).arg(strip.height())
            .arg(strip.height() > 0 ? kFullDiskLines / strip.height() : 10));
    }
    // Allocated once, and cleared only at that moment. The clear used to run on every strip, so
    // each arriving strip wiped the ones already placed and then wrote itself: the log counted
    // eight strips assembled while the picture held one, because the count and the pixels were
    // kept in different places and only the count was right.
    if (disk_.isNull() || disk_.width() != strip.width()
        || disk_.height() != strip.height() * stripCount) {
        disk_ = QImage(strip.width(), strip.height() * stripCount, QImage::Format_Grayscale8);
        disk_.fill(0);
    }
    if (disk_.isNull()) return update;
    const int index = stripIndexFromName(QString::fromStdString(name));
    bool newStrip = false;
    if (index >= 0 && index * strip.height() < disk_.height()) {
        newStrip = strips_.insert(index).second;
        for (int row = 0; row < strip.height(); ++row) {
            const int target = index * strip.height() + row;
            if (target >= disk_.height()) break;
            std::copy(strip.constScanLine(row), strip.constScanLine(row) + strip.width(),
                      disk_.scanLine(target));
        }
    }

    observationDir_ = QDir(outputRoot_).filePath(QStringLiteral("GK-2A/")
        + QString::fromStdString(stamp));

    // The list entry is not cheap -- it loads the products and generates the regional ones -- so
    // it is made once per observation. A different stamp means the previous observation is done
    // and this strip starts a new one, which is the only end a partial reception ever sees:
    // waiting for a complete disk would leave the list empty, because eight strips of ten is the
    // normal case rather than an edge one.
    pendingReady_ = qstamp;
    pendingExpected_ = stripCount;

    // Keep the small live preview separate from the product/image list. The latter only receives
    // the completed enhanced product through imageReady; this temporary file exists solely because
    // imagePreviewReady carries paths for the UI to load. Show only the contiguous prefix from
    // the top of the disk, so the live image visibly grows downward. Out-of-order strips stay
    // assembled in memory and become visible when the gap above them arrives.
    if (newStrip && !strips_.empty()) {
        int contiguousStrips = 0;
        while (strips_.find(contiguousStrips) != strips_.end())
            ++contiguousStrips;
        const int height = std::min(contiguousStrips * strip.height(), disk_.height());
        if (height > 0) {
            const QImage preview = disk_.copy(0, 0, disk_.width(), height)
                .scaled(480, 480, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            const QString previewDir = QDir(outputRoot_).filePath(QStringLiteral("live_preview"));
            if (QDir().mkpath(previewDir)) {
                const QString previewPath = QDir(previewDir).filePath(QStringLiteral("GK2A_IR.png"));
                if (preview.save(previewPath))
                    update.previewPath = previewPath;
                    update.stamp = qstamp;
            }
        }
    }
    // And when the disk is complete, it is handed over straight away rather than waiting for the
    // next observation to push it out.
    if (stripCount > 0 && static_cast<int>(strips_.size()) >= stripCount) {
        const Update done = finish(true);
        if (done.completed) {
            update.completed = true;
            update.stamp = done.stamp;
            update.products = done.products;
        }
    }
    note(QStringLiteral("GK-2A: strip %1 of %2, %3 strips assembled")
        .arg(index + 1).arg(stripCount).arg(strips_.size()));
    return update;
}

void Gk2aLritCycle::configure(const QString& outputRoot, const QString& keyPath) {
    outputRoot_ = outputRoot;
    keyPath_ = keyPath;
    keysLoaded_ = false;
    keys_.clear();
}

void Gk2aLritCycle::reset() {
    disk_ = QImage();
    strips_.clear();
    calibration_ = nadirstation::gk2a::Calibration{};
    navigation_ = nadirstation::gk2a::LritNavigation{};
    observationDir_.clear();
    activeStamp_.clear();
    pendingReady_.clear();
    pendingExpected_ = 0;
    files_ = 0;
}

}  // namespace nadirstation::products
