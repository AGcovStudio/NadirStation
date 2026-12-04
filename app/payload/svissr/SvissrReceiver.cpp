// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// FY-2 S-VISSR above the demodulator. See SvissrReceiver.h for the boundary.
//
// The body below was moved out of NadirStationDecoder unchanged, apart from the way it reports:
// the emit statements became Sink callbacks and the runtime log became a callback too. Keeping it
// verbatim is the point -- this is bit-level code that took a year of recordings to get right, and
// the only thing a move may change is who is listening.

#include "SvissrReceiver.h"

#include "Calibration2.h"

#include "PictureCycle.h"
#include "imageproducts.h"
#include "svissrsoft.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace nadirstation::svissr {

namespace {

// Stage timing fed the decoder page's "where did the block go" table. A receiver used outside the
// application has nowhere to put it, so it is measured and dropped; the numbers stay comparable
// because they come from the same two clocks.
void addStageTime(int slot, std::chrono::steady_clock::time_point since) {
    (void)slot;
    (void)since;
}

struct DecodedSector {
    uint32_t id = 0;
    std::vector<uint8_t> dataBits;
    uint16_t receivedCrc = 0;
    uint16_t calculatedCrc = 0;
    bool crcOk = false;
    bool idOk = false;
    bool fillerOk = false;
    int fillerErrors = 0;
    bool strongFiller = false;   // the known-zero filler is far from random: the sector is aligned
    bool softRecovered = false;  // payload replaced by the soft-decision estimate
};

QString observationManifestPath(const QDir& directory) {
    const QString current = directory.filePath(QStringLiteral("FY2_Observation.json"));
    if (QFile::exists(current)) return current;
    return directory.filePath(QStringLiteral("MGAS_Observation.json"));   // older observation folders
}

// Lossless PNG at a light zlib level (Qt quality 80): a 9164 x 5076 VIS image is written in 0.76 s
// instead of 2.2 s, for files about 14 % larger. The end-of-image product set is a dozen such files.
bool savePng(const QImage& image, const QString& path) {
    QImageWriter writer(path, "png");
    writer.setQuality(80);
    return writer.write(image);
}

// The S-VISSR frame format and the locker that finds frames live in app/payload/svissr; the
// constants are shared so the parser and the locker cannot disagree about a frame's length.
using nadirstation::svissr::SVISSR_DATA_BITS;
using nadirstation::svissr::SVISSR_IR_SAMPLES;
using nadirstation::svissr::SVISSR_SCAN_LINES;
using nadirstation::svissr::SVISSR_VIS_SAMPLES;
using nadirstation::svissr::MAX_SECTOR_FILLER_ERRORS;
using nadirstation::svissr::MAX_SECTOR_ID_BIT_ERRORS;
using nadirstation::svissr::MIN_TRUSTED_SECTORS;
constexpr std::size_t SVISSR_SYNC_BITS = 10000;
// The sync marker is still exact. Inside an acquired frame, permit more local
// noise in the known zero-fill and sector ID so usable scan lines survive weak
// fades. The DOC sector remains mandatory; other sectors are blanked separately
// when they fail these checks.
// Soft-decision path (only when the demodulator's symbol values come with the frame).
// See svissrsoft.h: the sector's known-zero filler, read from the symbols, tells an aligned sector
// from anything else long after the 16-bit IDs stopped being readable.
// The soft path switches on only when the average filler is dirtier than kSoftEngageFiller
// (about two per cent differential bit errors); cleaner frames go through the unchanged hard path.
constexpr int SOFT_ENGAGE_MEAN_FILLER = 40;


struct SectorSpec { int idBits; int dataBits; int totalBits; uint32_t expectedId; const char* name; };

constexpr std::array<SectorSpec, 13> makeSectorSpecs() {
    return {{
        {16, 18328, 20408, 0x0000, "DOC"},
        {16, 18328, 20408, 0x1111, "IR1_H"},
        {16, 18328, 20408, 0x2222, "IR2_H"},
        {16, 18328, 20408, 0x4444, "IR3_H"},
        {12, 54984, 57060, 0x06DB, "VIS1"},
        {12, 54984, 57060, 0x0B6D, "VIS2"},
        {12, 54984, 57060, 0x0DB6, "VIS3"},
        {12, 54984, 57060, 0x0FFF, "VIS4"},
        {16, 4582, 6662, 0x8888, "IR1_L"},
        {16, 4582, 6662, 0x9999, "IR2_L"},
        {16, 4582, 6662, 0xAAAA, "IR3_L"},
        {16, 22910, 24990, 0xBBBB, "IR4"},
        {0, 0, 0, 0, "END"}
    }};
}
constexpr auto SECTORS = makeSectorSpecs();


bool readBcdByte(const std::vector<uint8_t>& bytes, std::size_t offset, int& value) {
    if (offset >= bytes.size()) return false;
    const uint8_t byte = bytes[offset];
    const int hi = (byte >> 4) & 0x0F;
    const int lo = byte & 0x0F;
    if (hi > 9 || lo > 9) return false;
    value = hi * 10 + lo;
    return true;
}

bool readBcd2(const std::vector<uint8_t>& bytes, std::size_t offset, int& value) {
    int high = 0;
    int low = 0;
    if (!readBcdByte(bytes, offset, high) || !readBcdByte(bytes, offset + 1, low)) return false;
    value = high * 100 + low;
    return true;
}

const std::vector<uint16_t>& crcFlipSyndromes(int length) {
    static std::unordered_map<int, std::vector<uint16_t>> cache;
    const auto it = cache.find(length);
    if (it != cache.end()) return it->second;

    std::vector<uint16_t> out(static_cast<std::size_t>(length));
    auto update = [](uint16_t crc, uint8_t bit) {
        const bool msb = (crc & 0x8000u) != 0;
        crc = static_cast<uint16_t>(crc << 1);
        if (msb ^ (bit != 0)) crc ^= 0x1021u;
        return crc;
    };
    uint16_t c = update(0, 1);
    out[static_cast<std::size_t>(length - 1)] = c;
    for (int pos = length - 2; pos >= 0; --pos) {
        c = update(c, 0);
        out[static_cast<std::size_t>(pos)] = c;
    }
    return cache.emplace(length, std::move(out)).first->second;
}

uint16_t crc16Local(const std::vector<uint8_t>& bits) {
    uint16_t crc = 0;
    for (const uint8_t bit : bits) {
        const bool msb = (crc & 0x8000u) != 0;
        crc = static_cast<uint16_t>(crc << 1);
        if (msb ^ (bit != 0)) crc ^= 0x1021u;
    }
    return crc;
}

bool correctSectorCrc(std::vector<uint8_t>& segment, int idBits, int dataBits,
                      const std::vector<uint8_t>& reliability, std::size_t dataStart,
                      uint16_t received, int& correctedBits) {
    correctedBits = 0;
    uint16_t calc = crc16Local(segment);
    if (calc == received) return true;
    if (segment.size() <= static_cast<std::size_t>(idBits)) return false;

    const auto& synd = crcFlipSyndromes(static_cast<int>(segment.size()));
    const uint16_t target = static_cast<uint16_t>(calc ^ received);

    // One-bit correction, restricted to data bits so a valid sector ID is never changed.
    // CRC-16 syndromes are not a unique locator over these long S-VISSR
    // sectors. Correct one bit only when its syndrome identifies exactly one
    // data position.
    int candidate = -1;
    int singleMatches = 0;
    const int dataEnd = idBits + dataBits;
    for (int pos = idBits; pos < dataEnd; ++pos) {
        if (synd[static_cast<std::size_t>(pos)] != target) continue;
        candidate = pos;
        ++singleMatches;
    }
    if (singleMatches == 1) {
        segment[static_cast<std::size_t>(candidate)] ^= 1u;
        if (crc16Local(segment) == received) {
            correctedBits = 1;
            return true;
        }
        segment[static_cast<std::size_t>(candidate)] ^= 1u;
    }

    // A single wrong hard decision in the BPSK stream flips two adjacent
    // differential (NRZM) bits. Only try that physically constrained pattern;
    // searching arbitrary low-confidence pairs can CRC-match unrelated data.
    //
    // Both positions must lie inside the data field. The CRC segment continues
    // past it with the zero pad bits that byte-align a non-multiple-of-eight
    // payload, and those bits were transmitted as zero: "correcting" one of them
    // is not a correction at all, it rewrites a bit the link defined. It also
    // changes the frame the CRC is verified over, so the match that follows
    // proves nothing. The old bound (dataPos + 1 < dataBits) let p2 land on the
    // first pad bit; measured on a four-bit payload with one pad bit, a three-bit
    // error pattern written {data0, data1, pad} is reported as a clean two-bit
    // correction because single-bit syndromes for positions 0, 1 and 2 are
    // distinct while the pair (0, pad) is the only pair that reproduces the
    // target. Sectors with a two-bit pad -- IR1_L, IR2_L, IR3_L, IR4 and all four
    // VIS sectors -- are the ones this reached.
    constexpr uint8_t MAX_RELIABILITY = 248; // 0.973 on a 0..255 scale.
    int first = -1;
    int second = -1;
    int pairMatches = 0;
    for (int dataPos = 0; dataPos + 2 <= dataBits; ++dataPos) {
        const std::size_t relPos = dataStart + static_cast<std::size_t>(dataPos);
        if (relPos + 1 >= reliability.size() ||
            reliability[relPos] >= MAX_RELIABILITY ||
            reliability[relPos + 1] >= MAX_RELIABILITY)
            continue;
        const int p1 = idBits + dataPos;
        const int p2 = p1 + 1;
        if ((synd[static_cast<std::size_t>(p1)] ^ synd[static_cast<std::size_t>(p2)]) != target)
            continue;
        first = p1;
        second = p2;
        if (++pairMatches > 1) return false;
    }
    if (pairMatches == 1) {
        segment[static_cast<std::size_t>(first)] ^= 1u;
        segment[static_cast<std::size_t>(second)] ^= 1u;
        if (crc16Local(segment) == received) {
            correctedBits = 2;
            return true;
        }
        segment[static_cast<std::size_t>(first)] ^= 1u;
        segment[static_cast<std::size_t>(second)] ^= 1u;
    }
    return false;
}

}  // namespace

uint8_t Receiver::getBit(const QByteArray& data, std::size_t bitPos) {
    const std::size_t bytePos = bitPos / 8;
    const int shift = 7 - static_cast<int>(bitPos % 8);
    return static_cast<uint8_t>((static_cast<unsigned char>(data[static_cast<qsizetype>(bytePos)]) >> shift) & 1u);
}

uint32_t Receiver::readBits(const QByteArray& data, std::size_t bitPos, int bitCount) {
    uint32_t v = 0;
    for (int i = 0; i < bitCount; ++i) v = (v << 1) | getBit(data, bitPos + static_cast<std::size_t>(i));
    return v;
}

uint16_t Receiver::crc16_1021(const std::vector<uint8_t>& bits) {
    uint16_t crc = 0;
    for (const uint8_t bit : bits) {
        const bool msb = (crc & 0x8000u) != 0;
        crc = static_cast<uint16_t>(crc << 1);
        if (msb ^ (bit != 0)) crc ^= 0x1021u;
    }
    return crc;
}

QVector<quint16> Receiver::unpackSamples(const std::vector<uint8_t>& bits, int count, int bitsPerSample) {
    QVector<quint16> out;
    out.resize(count);
    std::size_t p = 0;
    const uint32_t mask = (1u << bitsPerSample) - 1u;
    for (int i = 0; i < count; ++i) {
        uint32_t v = 0;
        for (int b = 0; b < bitsPerSample && p < bits.size(); ++b, ++p) v = (v << 1) | bits[p];
        out[i] = static_cast<quint16>(v & mask);
    }
    return out;
}

void Receiver::appendBitsToByteArray(const std::vector<uint8_t>& bits, QByteArray& out) {
    uint8_t cur = 0;
    int n = 0;
    for (const auto b : bits) {
        cur = static_cast<uint8_t>((cur << 1) | (b & 1u));
        if (++n == 8) {
            out.append(static_cast<char>(cur));
            cur = 0;
            n = 0;
        }
    }
}

QDateTime Receiver::parseDocTime(const std::vector<uint8_t>& doc) {
    // DOC payload begins with the 126-byte S/C + CDAS status block. Per the
    // S-VISSR2.0 Table 8, year is bytes 18-19 (1-based), followed by month,
    // day, hour, minute and second in bytes 20-24.
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (readBcd2(doc, 17, year) && readBcdByte(doc, 19, month) &&
        readBcdByte(doc, 20, day) && readBcdByte(doc, 21, hour) &&
        readBcdByte(doc, 22, minute) && readBcdByte(doc, 23, second)) {
        if (year < 100) year += 2000;
        if (year >= 1970 && year <= 2199 && month >= 1 && month <= 12 &&
            day >= 1 && day <= 31 && hour < 24 && minute < 60 && second < 60) {
            const QDate date(year, month, day);
            const QTime time(hour, minute, second);
            if (date.isValid() && time.isValid())
                return QDateTime(date, time, QTimeZone::utc());
        }
    }
    return {};
}

int Receiver::parseReportedLineNumber(const std::vector<uint8_t>& doc) {
    // DOC Table 8 uses BCD bytes 5-6 for Picture-Flag Set Line Number and
    // bytes 9-10 for Scan Count (1-based byte numbers within the DOC payload).
    // Image position is Scan Count - Set Line Number; expose it as 1-based.
    int setLine = 0;
    int scanCount = 0;
    if (readBcd2(doc, 4, setLine) && readBcd2(doc, 8, scanCount)) {
        const int line = scanCount - setLine + 1;
        if (line >= 1 && line <= SVISSR_SCAN_LINES) return line;
        // During scans with the picture flag already active, a zero set-line
        // marker can occur in legacy DOC records; the raw scan count is useful.
        if (setLine == 0 && scanCount >= 1 && scanCount <= SVISSR_SCAN_LINES) return scanCount;
    }
    return -1;
}

namespace {
// The S-VISSR downlink is scrambled with a 15-bit shift-register sequence (x^15 + x^14 + 1, seeded
// with the documented start value). The first SVISSR_SYNC_BITS bits belong to the synchronisation
// field; the mask for the data part of a frame is what follows, packed most significant bit first.
const std::array<uint8_t, SVISSR_DATA_BITS / 8>& svissrScrambleMask() {
    static const std::array<uint8_t, SVISSR_DATA_BITS / 8> mask = [] {
        std::array<uint8_t, SVISSR_DATA_BITS / 8> m{};
        uint32_t reg = 0x339Fu;   // 0b011001110011111
        const auto step = [&reg]() {
            const uint32_t feedback = ((reg >> 14) ^ (reg >> 13)) & 1u;
            reg = ((reg << 1) | feedback) & 0x7FFFu;
            return feedback;
        };
        for (std::size_t i = 0; i < SVISSR_SYNC_BITS; ++i) step();
        for (auto& byte : m) {
            uint32_t v = 0;
            for (int k = 0; k < 8; ++k) v = (v << 1) | step();
            byte = static_cast<uint8_t>(v);
        }
        return m;
    }();
    return mask;
}

// Cumulative parity of the descrambling mask: the data bits of a frame are the first difference of
// (symbol xor this table), so (symbol xor table) is the running parity the soft decoder works on.
const std::vector<uint8_t>& svissrRunningMask() {
    static const std::vector<uint8_t> table = [] {
        const auto& mask = svissrScrambleMask();
        std::vector<uint8_t> t(SVISSR_DATA_BITS);
        uint8_t acc = 0;
        for (std::size_t k = 0; k < SVISSR_DATA_BITS; ++k) {
            const uint8_t byte = static_cast<uint8_t>(mask[k / 8] ^ (((k / 8) & 1) ? 0xFFu : 0x00u));
            acc ^= static_cast<uint8_t>((byte >> (7 - (k % 8))) & 1u);
            t[k] = acc;
        }
        return t;
    }();
    return table;
}
}  // namespace

QByteArray Receiver::derandomize(const QByteArray& frame) const {
    // XOR with the scrambling mask; every odd-numbered byte is also complemented.
    const auto& mask = svissrScrambleMask();
    QByteArray result = frame;
    const int n = std::min(static_cast<int>(result.size()), static_cast<int>(mask.size()));
    for (int i = 0; i < n; ++i) {
        const uint8_t flip = (i & 1) ? 0xFFu : 0x00u;
        result[i] = static_cast<char>(static_cast<uint8_t>(result[i]) ^ mask[static_cast<std::size_t>(i)] ^ flip);
    }
    return result;
}

bool Receiver::parseFrame(const QByteArray& raw, const std::vector<uint8_t>& reliability,
                            uint64_t syncSymbolPosition, Line& line, QString* detail,
                            const std::vector<float>* soft) {
    if (raw.size() * 8 != static_cast<int>(SVISSR_DATA_BITS) ||
        reliability.size() != SVISSR_DATA_BITS) return false;
    std::size_t pos = 0;
    std::array<DecodedSector, 12> sectors{};
    int goodCrc = 0;
    int totalCrc = 0;
    int correctedTotal = 0;
    QStringList sectorReport;
    std::array<std::size_t, 12> sectorStart{};

    for (int si = 0; si < 12; ++si) {
        const auto& spec = SECTORS[static_cast<std::size_t>(si)];
        sectorStart[static_cast<std::size_t>(si)] = pos;
        sectors[static_cast<std::size_t>(si)].id = readBits(raw, pos, spec.idBits);
        const uint32_t receivedId = sectors[static_cast<std::size_t>(si)].id;
        const int idBitErrors = std::popcount(receivedId ^ spec.expectedId);
        sectors[static_cast<std::size_t>(si)].idOk = idBitErrors <= MAX_SECTOR_ID_BIT_ERRORS;
        pos += static_cast<std::size_t>(spec.idBits);
        auto& dst = sectors[static_cast<std::size_t>(si)].dataBits;
        dst.resize(static_cast<std::size_t>(spec.dataBits));
        for (int b = 0; b < spec.dataBits; ++b) dst[static_cast<std::size_t>(b)] = getBit(raw, pos + static_cast<std::size_t>(b));
        pos += static_cast<std::size_t>(spec.dataBits);

        sectors[static_cast<std::size_t>(si)].receivedCrc = static_cast<uint16_t>(readBits(raw, pos, 16));

        // The 2048-bit sector filler is defined as all zeroes. It is a second,
        // local quality check that remains useful when a few payload bit errors
        // make the long sector CRC fail. At 2048 bits, tolerate up to 160 bad
        // filler bits (7.8% BER); a larger count indicates a false frame/poor
        // demodulation and the sector is not safe to render.
        auto& sector = sectors[static_cast<std::size_t>(si)];
        const std::size_t fillerStart = pos + 16;
        for (std::size_t b = 0; b < 2048; ++b)
            sector.fillerErrors += getBit(raw, fillerStart + b);
        sector.fillerOk = sector.fillerErrors <= MAX_SECTOR_FILLER_ERRORS;

        // S-VISSR CRC is over the sector ID + data, not the data field alone.
        // IMPORTANT: pos currently points immediately after the data field and
        // before the 16-bit received CRC. The sector ID therefore starts at
        //   pos - dataBits - idBits
        // not at pos - dataBits - idBits - 16. The latter underflowed on the
        // first sector (DOC) and caused an access violation exactly when the
        // first valid frame was decoded.
        std::vector<uint8_t> crcSegment;
        const int dataPaddingBits = (8 - (spec.dataBits % 8)) % 8;
        crcSegment.reserve(static_cast<std::size_t>(spec.idBits + spec.dataBits + dataPaddingBits));
        const std::size_t sectorIdStart = pos - static_cast<std::size_t>(spec.dataBits) - static_cast<std::size_t>(spec.idBits);
        if (sectorIdStart + static_cast<std::size_t>(spec.idBits + spec.dataBits) > raw.size() * 8ULL) {
            if (detail) *detail = QStringLiteral("sector %1 CRC data range out of bounds").arg(spec.name);
            return false;
        }
        for (int b = 0; b < spec.idBits; ++b)
            crcSegment.push_back(static_cast<uint8_t>((spec.expectedId >> (spec.idBits - 1 - b)) & 1u));
        crcSegment.insert(crcSegment.end(), dst.begin(), dst.end());
        // The short IR low-bit planes and IR4 are stored in a byte-packed
        // sample array. Their final sample leaves six payload bits in the last
        // byte, so two zero pad bits participate in the transmitted CRC.
        crcSegment.insert(crcSegment.end(), static_cast<std::size_t>(dataPaddingBits), 0u);

        int corrected = 0;
        int dataCorrected = 0;
        const uint16_t rawCalculatedCrc = crc16Local(crcSegment);
        sector.crcOk = sector.idOk && sector.fillerOk &&
            correctSectorCrc(crcSegment, spec.idBits, spec.dataBits,
                             reliability, sectorIdStart + static_cast<std::size_t>(spec.idBits),
                             sectors[static_cast<std::size_t>(si)].receivedCrc, dataCorrected);
        corrected += dataCorrected;
        sectors[static_cast<std::size_t>(si)].calculatedCrc = crc16_1021(crcSegment);
        sectorReport.push_back(QStringLiteral("%1[id=%2/%3 crc=%4/%5 fill=%6]")
            .arg(QString::fromLatin1(spec.name))
            .arg(sector.idOk ? QStringLiteral("ok") : QStringLiteral("bad"))
            .arg(QString::number(receivedId, 16).rightJustified(spec.idBits / 4, QLatin1Char('0')))
            .arg(QString::number(rawCalculatedCrc, 16).rightJustified(4, QLatin1Char('0')))
            .arg(QString::number(sector.receivedCrc, 16).rightJustified(4, QLatin1Char('0')))
            .arg(sector.fillerErrors));
        if (corrected > 0) {
            dst.assign(crcSegment.begin() + spec.idBits,
                       crcSegment.begin() + spec.idBits + spec.dataBits);
            correctedTotal += corrected;
        }
        ++totalCrc;
        if (sectors[static_cast<std::size_t>(si)].crcOk) ++goodCrc;
        pos += 16 + 2048; // CRC + documented fill field.
    }

    if (pos != SVISSR_DATA_BITS) return false;

    // DOC telemetry is useful when its sector ID and filler agree. Row-number
    // authority is stricter below: the DOC CRC must also pass, otherwise the
    // row is inferred from PN-sync spacing instead of dropping image data.
    const bool docTrusted = sectors[0].idOk && sectors[0].fillerOk;
    QByteArray telemetryPacked;
    if (docTrusted) {
        appendBitsToByteArray(sectors[0].dataBits, telemetryPacked);
        sink.telemetry(telemetryPacked.left(126));
        sink.docPayload(telemetryPacked, sectors[0].crcOk);
        // The DOC S/C status block carries an 8-bit satellite ID at word 90.
        // The following constants block carries the subsatellite longitude
        // (DOC bytes 147-150, signed 32-bit millidegrees). These are independent
        // identity indicators. Only CRC-accepted DOCs may advance confirmation.
        if (sectors[0].crcOk && telemetryPacked.size() >= 150) {
            const int id = static_cast<quint8>(telemetryPacked[89]);
            const quint32 longitudeWord =
                (quint32(static_cast<quint8>(telemetryPacked[146])) << 24) |
                (quint32(static_cast<quint8>(telemetryPacked[147])) << 16) |
                (quint32(static_cast<quint8>(telemetryPacked[148])) << 8) |
                quint32(static_cast<quint8>(telemetryPacked[149]));
            const auto signedLongitude = static_cast<int32_t>(longitudeWord);
            const double longitude = static_cast<double>(signedLongitude) / 1000.0;
            // S/C IDs are the FY-2 flight-unit numbers: 08=G and 09=H.
            const bool gMatch = id == 8 && std::abs(longitude - 99.2) <= 1.0;
            const bool hMatch = id == 9 && std::abs(longitude - 79.0) <= 1.0;
            if (gMatch || hMatch) {
                if (satelliteIdentityCandidateId_ == id &&
                    std::abs(satelliteIdentityCandidateLongitude_ - longitude) <= 0.05) {
                    ++satelliteIdentityConfirmations_;
                } else {
                    satelliteIdentityCandidateId_ = id;
                    satelliteIdentityCandidateLongitude_ = longitude;
                    satelliteIdentityConfirmations_ = 1;
                }
                sink.identity(id, longitude, satelliteIdentityConfirmations_,
                                               satelliteIdentityConfirmations_ >= 5);
            } else {
                satelliteIdentityCandidateId_ = -1;
                satelliteIdentityConfirmations_ = 0;
                sink.identity(id, longitude, 0, false);
            }
        }
    }

    // ---- soft-decision stage ------------------------------------------------------------------
    // Below about 6 dB the link makes several errors in every 16-bit sector ID, so the hard path
    // throws away frames that are well aligned, and it passes the damaged payload of every sector
    // on as it is. The 2048-bit known-zero filler of a sector says whether the sector is aligned
    // far more reliably than 16 ID bits can, and the symbols behind the bits let the payload be
    // estimated instead of copied. Both steps are skipped for clean frames.
    int softRecoveredSectors = 0;
    bool softEngaged = false;
    if (soft && soft->size() == SVISSR_DATA_BITS) {
        int fillerSum = 0;
        for (int si = 1; si < 12; ++si) fillerSum += sectors[static_cast<std::size_t>(si)].fillerErrors;
        softEngaged = fillerSum > SOFT_ENGAGE_MEAN_FILLER * 11;
    }
    if (softEngaged) {
        std::array<nadirstation::svissrsoft::SectorGeometry, 12> geometry{};
        std::array<nadirstation::svissrsoft::SectorIo, 12> io{};
        for (std::size_t si = 0; si < 12; ++si) {
            geometry[si] = {SECTORS[si].idBits, SECTORS[si].dataBits, SECTORS[si].expectedId};
            io[si].start = sectorStart[si];
            io[si].crcOk = sectors[si].crcOk;
            io[si].dataBits = &sectors[si].dataBits;
        }
        const auto tSoft = std::chrono::steady_clock::now();
        const auto outcome = nadirstation::svissrsoft::run(soft->data(), svissrRunningMask().data(),
                                                           geometry.data(), io);
        addStageTime(3, tSoft);
        softRecoveredSectors = outcome.recoveredSectors;
        if (outcome.accepted) {
            // Relax the ID check where the filler vouches for the sector. The DOC stays strict:
            // its CRC decides the row number, and a damaged counter is worse than none.
            for (std::size_t si = 1; si < 12; ++si) {
                sectors[si].strongFiller = io[si].strong;
                sectors[si].softRecovered = io[si].recovered;
                if (io[si].strong) { sectors[si].idOk = true; sectors[si].fillerOk = true; }
            }
        }
    }

    int trustedSectors = 0;
    for (const auto& sector : sectors)
        if (sector.idOk && sector.fillerOk) ++trustedSectors;

    // The frame includes the 2-byte DOC sector ID before this payload:
    // full-frame byte 193 is the group ID, and full-frame
    // byte 196 is the start of the subcommunication data.
    // Assemble products using that framing after DOC ID/filler checks.
    if (docTrusted && telemetryPacked.size() >= 832) {
        // The orbit/attitude block occupies 128 bytes in each of the 25
        // subcommutation groups. Only CRC-accepted DOC sectors contribute;
        // this prevents a damaged transmission from being presented as live
        // navigation telemetry.
        constexpr int ORBIT_ATTITUDE_OFFSET = 194 + 100;
        constexpr int ORBIT_ATTITUDE_CHUNK_BYTES = 128;
        const int orbitGroup = static_cast<quint8>(telemetryPacked[191]) & 0x1f;
        if (sectors[0].crcOk && orbitGroup < 25 &&
            telemetryPacked.size() >= ORBIT_ATTITUDE_OFFSET + ORBIT_ATTITUDE_CHUNK_BYTES) {
            if (!orbitAttitudeChunkSeen_[static_cast<std::size_t>(orbitGroup)]) {
                orbitAttitudeChunkSeen_[static_cast<std::size_t>(orbitGroup)] = true;
                orbitAttitudeChunks_[static_cast<std::size_t>(orbitGroup)] =
                    telemetryPacked.mid(ORBIT_ATTITUDE_OFFSET, ORBIT_ATTITUDE_CHUNK_BYTES);
                ++orbitAttitudeGroupsSeen_;
            }
            if (orbitAttitudeGroupsSeen_ == 25) {
                QByteArray block;
                block.reserve(3200);
                for (const auto& chunk : orbitAttitudeChunks_) block.append(chunk);
                sink.orbitAttitude(block);
                orbitAttitudeChunkSeen_.fill(false);
                orbitAttitudeGroupsSeen_ = 0;
            }
        }

        const int revision = (static_cast<quint8>(telemetryPacked[26]) << 8) | static_cast<quint8>(telemetryPacked[27]);
        if (revision != manamRevision_) {
            manamRevision_ = revision;
            manamGroupCount_ = 0;
            manamGroupMask_ = 0;
            lastCompleteManam_.clear();
            manamChunkSeen_.fill(false);
            manamChunkScores_.fill(-1);
            for (auto& chunk : manamChunks_) chunk.clear();
        }
        const int group = static_cast<quint8>(telemetryPacked[191]) & 0x1f;
        constexpr int MANAM_OFFSET = 194 + 228;
        constexpr int MANAM_BYTES = 410;
        if (group < 25 && telemetryPacked.size() >= MANAM_OFFSET + MANAM_BYTES) {
            const QByteArray chunk = telemetryPacked.mid(MANAM_OFFSET, MANAM_BYTES);
            int score = 0;
            for (int line = 0; line < 5; ++line) {
                const int base = line * 82;
                if (static_cast<quint8>(chunk[base + 80]) == '\r' && static_cast<quint8>(chunk[base + 81]) == '\n') score += 4;
                for (int c = 0; c < 80; ++c) {
                    const auto ch = static_cast<quint8>(chunk[base + c]);
                    if (ch == 0 || ch == '\t' || (ch >= 0x20 && ch <= 0x7e)) ++score;
                }
            }
            if (!manamChunkSeen_[static_cast<std::size_t>(group)]) {
                manamChunkSeen_[static_cast<std::size_t>(group)] = true;
                ++manamGroupCount_;
            }
            manamGroupMask_ |= (quint32(1) << group);
            if (score > manamChunkScores_[static_cast<std::size_t>(group)]) {
                manamChunkScores_[static_cast<std::size_t>(group)] = score;
                manamChunks_[static_cast<std::size_t>(group)] = chunk;
            }
            sink.manamProgress(revision, static_cast<int>(manamGroupMask_));
            if (manamGroupCount_ == 25) {
                QByteArray complete; complete.reserve(10250);
                for (const auto& block : manamChunks_) complete.append(block);
                if (complete != lastCompleteManam_) {
                    lastCompleteManam_ = complete;
                    sink.manamComplete(revision, complete);
                }
            }
        }
    }

    // Calibration-2 is part of the subcommunication group beginning
    // at full-frame byte 196, or DOC payload byte 194 after its 2-byte sector
    // ID is removed above. Collect its 1024-byte region from up to eight
    // sequential transmissions per group; repeat_id is not used.
    constexpr int CALIBRATION_GROUP_OFFSET = 194 + 894;
    constexpr int CALIBRATION_GROUP_BYTES = 1024;
    if (docTrusted && telemetryPacked.size() >=
            CALIBRATION_GROUP_OFFSET + CALIBRATION_GROUP_BYTES) {
        const int group = static_cast<quint8>(telemetryPacked[191]) & 0x1f;
        if (group < 25 && calibrationCopyCounts_[static_cast<std::size_t>(group)] < 8) {
            bool groupWasPresent = false;
            for (const bool seen : calibrationCopySeen_[static_cast<std::size_t>(group)])
                groupWasPresent = groupWasPresent || seen;
            const int copyIndex = calibrationCopyCounts_[static_cast<std::size_t>(group)]++;
            calibrationCopySeen_[static_cast<std::size_t>(group)][static_cast<std::size_t>(copyIndex)] = true;
            calibrationCopies_[static_cast<std::size_t>(group)][static_cast<std::size_t>(copyIndex)] =
                telemetryPacked.mid(CALIBRATION_GROUP_OFFSET, CALIBRATION_GROUP_BYTES);
            if (!groupWasPresent) ++calibrationGroupsSeen_;

            if (calibrationGroupsSeen_ == 25) {
                calibrationBlock_.resize(25 * CALIBRATION_GROUP_BYTES);
                for (int g = 0; g < 25; ++g) {
                    const auto& seen = calibrationCopySeen_[static_cast<std::size_t>(g)];
                    const auto& copies = calibrationCopies_[static_cast<std::size_t>(g)];
                    int copyCount = 0;
                    int firstCopy = -1;
                    for (int r = 0; r < 8; ++r) if (seen[static_cast<std::size_t>(r)]) {
                        if (firstCopy < 0) firstCopy = r;
                        ++copyCount;
                    }
                    for (int b = 0; b < CALIBRATION_GROUP_BYTES; ++b) {
                        quint8 result = static_cast<quint8>(copies[static_cast<std::size_t>(firstCopy)][b]);
                        for (int bit = 0; bit < 8; ++bit) {
                            int ones = 0;
                            for (int r = 0; r < 8; ++r)
                                if (seen[static_cast<std::size_t>(r)] &&
                                    (static_cast<quint8>(copies[static_cast<std::size_t>(r)][b]) & (1u << bit))) ++ones;
                            if (ones * 2 > copyCount) result |= static_cast<quint8>(1u << bit);
                            else if (ones * 2 < copyCount) result &= static_cast<quint8>(~(1u << bit));
                        }
                        calibrationBlock_[g * CALIBRATION_GROUP_BYTES + b] = static_cast<char>(result);
                    }
                }
                std::array<QVector<float>, 5> decodedLuts;
                if (nadirstation::decodeCalibration2(calibrationBlock_, decodedLuts)) {
                    const bool newlyReady = !calibrationLutReady_;
                    calibrationLuts_ = std::move(decodedLuts);
                    calibrationLutReady_ = true;
                    calibrationSource_ = QStringLiteral("live");
                    // Persist this block so a later low-SNR pass that loses some
                    // of the 25 groups can still calibrate.
                    rememberValidatedCalibrationBlock(calibrationBlock_);
                    if (newlyReady) {
                        sink.calibration(calibrationBlock_);
                        note(QStringLiteral("FY-2 Calibration-2 LUT ready from all 25 DOC groups; up to eight sequential copies per group majority-merged"));
                        status(QStringLiteral("FY-2 IR calibration table received (25/25 groups); brightness-temperature products can be made for this image."));
                        // Calibration may arrive after the image's Picture Flag
                        // has ended. In that case, convert the preserved native
                        // count rasters and publish a refreshed imageReady event.
                        writeCalibrationProductsToSession();
                    }
                } else {
                    calibrationLutReady_ = false;
                    calibrationSource_.clear();
                    note(QStringLiteral("FY-2 Calibration-2 block failed physical-range validation; falling back to a validated or bundled table"));
                    // Do not leave the observation without a table: drop to the
                    // validated copy or the bundled one.
                    loadFallbackCalibration();
                }
            }
        }
    }
    if (trustedSectors < MIN_TRUSTED_SECTORS) {
        if (detail) *detail = QStringLiteral("Too few trusted sectors: %1/12 (at least %2/12 needed): %3")
            .arg(trustedSectors).arg(MIN_TRUSTED_SECTORS)
            .arg(sectorReport.join(QLatin1Char(' ')));
        return false;
    }
    // Sector IDs are short headers and can be damaged while the following
    // image payload is still usable. Preserve that payload when its known-zero
    // filler confirms alignment; only mask the sector when the filler itself
    // indicates that the payload boundary may be corrupted.
    for (std::size_t si = 1; si < sectors.size(); ++si) {
        if (!sectors[si].fillerOk)
            std::fill(sectors[si].dataBits.begin(), sectors[si].dataBits.end(), 0u);
    }

    std::vector<uint8_t> doc;
    if (docTrusted) {
        QByteArray docPacked;
        appendBitsToByteArray(sectors[0].dataBits, docPacked);
        doc.assign(docPacked.begin(), docPacked.end());
    }
    int reported = docTrusted ? parseReportedLineNumber(doc) : -1;
    bool estimatedLine = false;
    // A plausible BCD value is not enough to steer row placement at weak SNR:
    // the DOC header/filler can survive while the counter bits are damaged.
    // Only CRC-accepted DOC payloads are allowed to vote on the line counter.
    const bool documentCounterValid = sectors[0].crcOk && reported >= 1 && reported <= SVISSR_SCAN_LINES;
    const int reportedDocLineNumber = documentCounterValid ? reported : -1;
    if (documentCounterValid) {
        docLineContinuityWindow_.push_back(reportedDocLineNumber);
        while (docLineContinuityWindow_.size() > 8) docLineContinuityWindow_.pop_front();
    }
    const auto addPeriodEstimate = [&](double measuredPeriod) {
        constexpr double nominal = 401408.0;
        if (!(measuredPeriod >= nominal * 0.98 && measuredPeriod <= nominal * 1.02)) return;
        lineSymbolPeriodHistory_.push_back(measuredPeriod);
        while (lineSymbolPeriodHistory_.size() > 31) lineSymbolPeriodHistory_.pop_front();
        std::vector<double> periods(lineSymbolPeriodHistory_.begin(), lineSymbolPeriodHistory_.end());
        const auto mid = periods.begin() + static_cast<std::ptrdiff_t>(periods.size() / 2);
        std::nth_element(periods.begin(), mid, periods.end());
        lineSymbolPeriodEstimate_ = *mid;
        lineSymbolPeriodObservations_ = static_cast<int>(lineSymbolPeriodHistory_.size());
    };
    // Use counter differences only after two CRC-accepted DOC records. This
    // gives an independent multi-frame check of the PN-derived line period,
    // without ever treating one readable DOC counter as the image origin.
    if (documentCounterValid && lastReliableDocSyncSymbolPosition_ > 0 &&
        syncSymbolPosition > lastReliableDocSyncSymbolPosition_ &&
        reportedDocLineNumber > lastReliableDocLineNumber_) {
        const int docSteps = reportedDocLineNumber - lastReliableDocLineNumber_;
        if (docSteps <= 100) {
            const double docPeriod = static_cast<double>(
                syncSymbolPosition - lastReliableDocSyncSymbolPosition_) / static_cast<double>(docSteps);
            addPeriodEstimate(docPeriod);
        }
    }
    if (documentCounterValid) {
        lastReliableDocSyncSymbolPosition_ = syncSymbolPosition;
        lastReliableDocLineNumber_ = reportedDocLineNumber;
    }
    int intervalLine = -1;
    if (lastAcceptedSyncSymbolPosition_ > 0 && syncSymbolPosition > lastAcceptedSyncSymbolPosition_) {
        // fengyun_svissr_fix's symbol_gap is one physical scan-line period;
        // time_gap is its symbol-count tolerance. Compute the elapsed line
        // count from PN sync positions, including frames lost during fades.
        constexpr double FY2_LINE_SYMBOL_GAP = 401408.0;
        constexpr double FY2_LINE_SYMBOL_TOLERANCE = 600.0;
        const uint64_t delta = syncSymbolPosition - lastAcceptedSyncSymbolPosition_;
        const uint64_t steps = std::max<uint64_t>(1, static_cast<uint64_t>(
            std::llround(static_cast<double>(delta) / lineSymbolPeriodEstimate_)));
        const double measuredPeriod = static_cast<double>(delta) / static_cast<double>(steps);
        const double nominal = static_cast<double>(steps) * lineSymbolPeriodEstimate_;
        const double residual = std::fabs(static_cast<double>(delta) - nominal);
        const double tolerance = lineSymbolPeriodObservations_ < 3
            ? lineSymbolPeriodEstimate_ * 0.02 * static_cast<double>(steps)
            : FY2_LINE_SYMBOL_TOLERANCE * static_cast<double>(steps);
        if (steps <= 100 && residual <= tolerance &&
            std::fabs(measuredPeriod - lineSymbolPeriodEstimate_) <= FY2_LINE_SYMBOL_GAP * 0.02) {
            // Keep a rolling robust estimate. An EMA initialized from the first
            // accepted interval let one noisy early interval bias every later
            // row calculation; the median lets a run of good PN intervals win.
            addPeriodEstimate(measuredPeriod);
            const int candidate = lastReportedLine_ + static_cast<int>(steps);
            if (candidate >= 1 && candidate <= SVISSR_SCAN_LINES)
                intervalLine = candidate;
        }
    }
    const bool hadDocAnchor = docCounterSeen_;
    if (reported < 1 || reported > SVISSR_SCAN_LINES || !documentCounterValid) {
        // A DOC sector can pass its sector ID/filler checks while a few status
        // bits still corrupt the BCD counter. Keep the scan continuous when we
        // have an immediately preceding valid counter; the next good DOC value
        // resynchronizes this estimate.
        // Before the visible Earth scan begins, valid S-VISSR frames can carry
        // black-space samples while the DOC line counter is unset. Keep every
        // structurally valid frame in stream order until the counter appears.
        reported = sequenceLineNumber_;
        // The FY2X line-fix pipeline uses the nominal 401408-symbol scan
        // interval after PN synchronization. Use the measured interval to
        // account for whole frames lost during a fade; otherwise a damaged
        // DOC counter would compress subsequent scan rows upward.
        if (intervalLine > 0) reported = intervalLine;
        estimatedLine = true;
    } else if (pictureCycleActive_ && intervalLine > 0) {
        // Inside a Picture Flag cycle, keep rows relative to the cycle start.
        // Using the first readable DOC value as the image origin makes one bad
        // low-SNR frame shift the whole quicklook. PN-sync spacing accumulates
        // across accepted frames and accounts for any missed lines.
        reported = intervalLine;
        estimatedLine = reportedDocLineNumber != reported;
    } else {
        // If the DOC counter becomes valid only after black-space scan frames,
        // it may restart at line 1 while our sequential image already contains
        // those leading frames. Offset the valid DOC counter to keep the Earth
        // edge after the preceding black rows instead of sorting it to the top.
        if (!pictureCycleActive_ && !docCounterSeen_ && sequenceLineNumber_ > reported)
            lineNumberOffset_ = sequenceLineNumber_ - reported;
        docCounterSeen_ = true;
        if (lineNumberOffset_ != 0) {
            reported = std::clamp(reported + lineNumberOffset_, 1, SVISSR_SCAN_LINES);
            estimatedLine = true;
        }
    }
    // DOC's BCD fields can occasionally decode to a different but plausible
    // line (for example 79 followed by 70). Once anchored, prefer the measured
    // PN interval when it is within the configured symbol tolerance.
    if ((pictureCycleActive_ || hadDocAnchor) && intervalLine > 0 && reported != intervalLine) {
        note(QStringLiteral("line interval correction DOC=%1 -> %2 sync_delta=%3")
            .arg(reported).arg(intervalLine)
            .arg(static_cast<qulonglong>(syncSymbolPosition - lastAcceptedSyncSymbolPosition_)));
        reported = intervalLine;
        estimatedLine = true;
    }
    // A valid DOC counter may become stuck on an old lock or jump to a new
    // numbering origin. Re-anchor it only when the current value ends an
    // uninterrupted +1 run of at least six samples in the eight-sample window.
    // A run earlier in the window is stale evidence if the newest value jumped.
    // The target row comes from PN-sync timing when available, otherwise from
    // the already-locked sequential row. This makes the correction auditable
    // and prevents a single plausible but corrupt BCD value from moving rows.
    if (!pictureCycleActive_ && hadDocAnchor && documentCounterValid && docLineContinuityWindow_.size() == 8) {
        int trailingIncrementRun = 1;
        for (std::size_t i = 1; i < docLineContinuityWindow_.size(); ++i) {
            if (docLineContinuityWindow_[i] == docLineContinuityWindow_[i - 1] + 1) {
                ++trailingIncrementRun;
            } else {
                trailingIncrementRun = 1;
            }
        }
        if (trailingIncrementRun >= 6) {
            const int targetLine = intervalLine > 0 ? intervalLine : lastReportedLine_ + 1;
            if (targetLine >= 1 && targetLine <= SVISSR_SCAN_LINES) {
                const int candidateOffset = targetLine - reportedDocLineNumber;
                if (candidateOffset != lineNumberOffset_) {
                    note(QStringLiteral(
                        "line counter recalibrated after 8-sample continuity: increments=%1 old_offset=%2 new_offset=%3 raw=%4 target=%5")
                        .arg(trailingIncrementRun - 1).arg(lineNumberOffset_).arg(candidateOffset)
                        .arg(reportedDocLineNumber).arg(targetLine));
                    lineNumberOffset_ = candidateOffset;
                    reported = targetLine;
                    estimatedLine = true;
                }
            }
        }
    }
    line.lineNumber = reported;
    line.syncSymbolPosition = syncSymbolPosition;
    line.reportedDocLineNumber = reportedDocLineNumber;
    line.lineNumberEstimated = estimatedLine;
    line.documentCounterValid = documentCounterValid;
    line.scanMode = docTrusted && doc.size() > 0 ? doc[0] : -1;
    line.scanStatus = docTrusted && doc.size() > 1 ? doc[1] : -1;
    line.frameFlag = docTrusted && doc.size() > 2 ? doc[2] : -1;
    line.pictureFlag = docTrusted && doc.size() > 3 ? doc[3] : -1;
    readBcd2(doc, 4, line.setLine);
    readBcd2(doc, 6, line.resetLine);
    readBcd2(doc, 8, line.scanCount);
    sequenceLineNumber_ = reported + 1;
    lastReportedLine_ = reported;
    if (syncSymbolPosition > lastAcceptedSyncSymbolPosition_)
        lastAcceptedSyncSymbolPosition_ = syncSymbolPosition;
    // BCD-valid time can still contain a flipped bit. Only a CRC-accepted DOC
    // may supply an observation timestamp or influence the manifest time span.
    line.time = docTrusted && sectors[0].crcOk ? parseDocTime(doc) : QDateTime{};
    line.valid = true;
    line.crcGood = goodCrc;
    line.crcTotal = totalCrc;
    line.crcCorrected = correctedTotal;

    const auto& ir1h = sectors[1].dataBits;
    const auto& ir2h = sectors[2].dataBits;
    const auto& ir3h = sectors[3].dataBits;
    const auto& vis1 = sectors[4].dataBits;
    const auto& vis2 = sectors[5].dataBits;
    const auto& vis3 = sectors[6].dataBits;
    const auto& vis4 = sectors[7].dataBits;
    const auto& ir1l = sectors[8].dataBits;
    const auto& ir2l = sectors[9].dataBits;
    const auto& ir3l = sectors[10].dataBits;
    const auto& ir4 = sectors[11].dataBits;
    line.irValid = {{sectors[1].idOk && sectors[1].fillerOk && sectors[8].idOk && sectors[8].fillerOk,
                     sectors[2].idOk && sectors[2].fillerOk && sectors[9].idOk && sectors[9].fillerOk,
                     sectors[3].idOk && sectors[3].fillerOk && sectors[10].idOk && sectors[10].fillerOk,
                     sectors[11].idOk && sectors[11].fillerOk}};

    const auto ir1H = unpackSamples(ir1h, SVISSR_IR_SAMPLES, 8);
    const auto ir2H = unpackSamples(ir2h, SVISSR_IR_SAMPLES, 8);
    const auto ir3H = unpackSamples(ir3h, SVISSR_IR_SAMPLES, 8);
    const auto ir1L = unpackSamples(ir1l, SVISSR_IR_SAMPLES, 2);
    const auto ir2L = unpackSamples(ir2l, SVISSR_IR_SAMPLES, 2);
    const auto ir3L = unpackSamples(ir3l, SVISSR_IR_SAMPLES, 2);
    line.ir[0].resize(SVISSR_IR_SAMPLES);
    line.ir[1].resize(SVISSR_IR_SAMPLES);
    line.ir[2].resize(SVISSR_IR_SAMPLES);
    const auto ir4Raw = unpackSamples(ir4, SVISSR_IR_SAMPLES, 10);
    for (int i = 0; i < SVISSR_IR_SAMPLES; ++i) {
        // FY-2 infrared samples are transmitted inverted. They are un-inverted
        // before storing the channel and the calibration LUT is reversed to match,
        // so the 10-bit samples stay in the calibrated count domain.
        line.ir[0][i] = static_cast<quint16>(1023u - ((ir1H[i] << 2) | ir1L[i]));
        line.ir[1][i] = static_cast<quint16>(1023u - ((ir2H[i] << 2) | ir2L[i]));
        line.ir[2][i] = static_cast<quint16>(1023u - ((ir3H[i] << 2) | ir3L[i]));
    }
    line.ir[3].resize(SVISSR_IR_SAMPLES);
    for (int i = 0; i < SVISSR_IR_SAMPLES; ++i)
        line.ir[3][i] = static_cast<quint16>(1023u - ir4Raw[i]);
    line.vis[0] = unpackSamples(vis1, SVISSR_VIS_SAMPLES, 6);
    line.vis[1] = unpackSamples(vis2, SVISSR_VIS_SAMPLES, 6);
    line.vis[2] = unpackSamples(vis3, SVISSR_VIS_SAMPLES, 6);
    line.vis[3] = unpackSamples(vis4, SVISSR_VIS_SAMPLES, 6);

    int goodIds = 0;
    for (const auto& sector : sectors) if (sector.idOk) ++goodIds;
    if (detail) *detail = QStringLiteral("line=%1%2 ID=%3/12 trusted=%4/12 CRC=%5/%6 · corrected bits=%7%8")
        .arg(line.lineNumber).arg(estimatedLine ? QStringLiteral("(estimated)") : QString())
        .arg(goodIds).arg(trustedSectors).arg(goodCrc).arg(totalCrc).arg(correctedTotal)
        .arg(softEngaged ? QStringLiteral(" · soft sectors=%1").arg(softRecoveredSectors) : QString());
    return true;
}

bool Receiver::decodeFrame(const DeframedFrame& frame, Line& line, QString* detail) {
    // No per-frame log lines here: at 100 lines a minute they pushed the useful history out of the
    // 30 MiB runtime log within hours (the ACCEPT/REJECT line below says what happened to the frame).
    const QByteArray raw = derandomize(frame.bits);
    const bool accepted = parseFrame(raw, frame.reliability, frame.syncSymbolPosition, line, detail,
                                     frame.soft.empty() ? nullptr : &frame.soft);
    if (accepted)
        archive(QStringLiteral("svissr_frames.bin"), raw);
    return accepted;
}

// Publishes a symbol set to the constellation display, on the same cadence whether it comes from the
// ordinary path or from the carrier search. While the search is running there is no winner, and the
// constellation is the most useful thing it can show -- an attempt at the wrong offset draws a
// rotating constellation and an empty band draws noise.

void Receiver::processBitsWithDeframer(const std::vector<uint8_t>& bits,
                                       const std::vector<uint8_t>& reliability,
                                       FrameLocker& locker,
                                         const std::vector<float>* soft) {
    if (bits.empty()) return;

    const auto tLock = std::chrono::steady_clock::now();
    const auto frames = locker.consume(bits, reliability, soft);
    addStageTime(1, tLock);

    bool anyAccepted = false;
    for (const auto& f : frames) {
        Line l;
        QString d;
        const auto tFrame = std::chrono::steady_clock::now();
        const bool frameOk = decodeFrame(f, l, &d);
        addStageTime(2, tFrame);
        if (frameOk) {
            anyAccepted = true;
            lastGoodSyncSymbol_ = std::max(lastGoodSyncSymbol_, f.syncSymbolPosition);
            polarityHint_ = 0;
            if (l.pictureFlag == 0xff && !pictureCycleActive_) {
                startPictureCycle(l);
                pictureCycleActive_ = true;
            }
            if (l.pictureFlag == 0 && pictureCycleActive_) {
                ++pictureOffFrameCount_;
                if (pictureOffFrameCount_ <= 3) {
                    note(QStringLiteral("picture OFF candidate %1/3 line=%2%3 scan=%4 reset=%5")
                        .arg(pictureOffFrameCount_).arg(l.lineNumber)
                        .arg(l.lineNumberEstimated ? QStringLiteral("(estimated)") : QString())
                        .arg(l.scanCount < 0 ? QStringLiteral("unavailable") : QString::number(l.scanCount))
                        .arg(l.resetLine < 0 ? QStringLiteral("unavailable") : QString::number(l.resetLine)));
                }
            } else {
                pictureOffFrameCount_ = 0;
            }
            // Some valid DOC blocks carry FFFF in the BCD scan counter. A
            // stable OFF flag after an ON cycle is enough to finalize; require
            // three consecutive accepted DOC frames to reject a one-frame glitch.
            const bool pictureEnded = pictureCycleActive_ && l.pictureFlag == 0 &&
                pictureOffFrameCount_ >= 3;
            if (pictureEnded) {
                ++goodFrames_;
                lastGoodFrameMs_ = QDateTime::currentMSecsSinceEpoch();
                note(QStringLiteral("picture OFF confirmed; finalizing at line=%1 scan=%2 reset=%3")
                    .arg(l.lineNumber)
                    .arg(l.scanCount < 0 ? QStringLiteral("unavailable") : QString::number(l.scanCount))
                    .arg(l.resetLine < 0 ? QStringLiteral("unavailable") : QString::number(l.resetLine)));
                finishPictureCycle();
                continue; // The OFF/reset line belongs to the gap between images.
            }
            // A repeat is the same frame seen twice, which the sync position identifies. The line
            // number is no good for this since renumberLinesBySync(): the stored lines carry the
            // renumbered value and this one still the raw DOC reading, so real new lines were
            // counted as repeats (6 of 72 frames reported at 2.5 dB although 71 decoded).
            const bool duplicateLine = std::any_of(
                recentLines_.begin(), recentLines_.end(),
                [&](const Line& oldLine) {
                    return l.syncSymbolPosition != 0
                        ? oldLine.syncSymbolPosition == l.syncSymbolPosition
                        : oldLine.lineNumber == l.lineNumber;
                });
            if (!duplicateLine) ++goodFrames_;
            feedLine(std::move(l));
            status(QStringLiteral("S-VISSR lock: %1").arg(d));
            note(QStringLiteral("ACCEPT %1").arg(d));
        } else {
            ++badFrames_;
            note(QStringLiteral("REJECT frame: %1").arg(d));
        }
    }

    // Sync state for the badge: 100 = a line passed its checks in the last few seconds (green),
    // 50 = the deframer holds the sync marker but lines are failing (yellow), 0 = searching (red).
    // It used to be raised and never lowered, so after a fade the badge kept saying LOCK.
    // The hold is counted in the signal's own symbols, five scan lines, not in wall-clock time:
    // a file played back faster than real time covers many lines in three seconds.
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const double holdSymbols = 5.0 * lineSymbolPeriodEstimate_;
    const uint64_t here = locker.symbolsSeen();
    if (anyAccepted) {
        lock_ = 100;
        lastGoodFrameMs_ = nowMs;
    } else if (lastGoodSyncSymbol_ != 0 && here >= lastGoodSyncSymbol_ &&
               static_cast<double>(here - lastGoodSyncSymbol_) <= holdSymbols) {
        lock_ = 100;
    } else if (locker.locked()) {
        lock_ = 50;
    } else {
        lock_ = 0;
    }
}

void Receiver::startPictureCycle(Line& firstLine) {
    // The DOC Picture Flag marks the meaningful image interval. Drop any
    // leading off-picture scan rows while retaining the live demod and frame locker.
    const bool newSession = sessionDir_.isEmpty() || observationFinalized_;
    recentLines_.clear();
    sequenceLineNumber_ = 1;
    lastBuiltLine_ = 0;
    lastReportedLine_ = 0;
    lineNumberOffset_ = 0;
    docCounterSeen_ = false;
    docLineContinuityWindow_.clear();
    lastReliableDocSyncSymbolPosition_ = 0;
    lastReliableDocLineNumber_ = -1;
    // decodeFrame() has already assigned a line number before we discover the
    // Picture Flag. That number can belong to the preceding off-picture gap
    // (e.g. ~1930), while the next frame starts from 1 after this reset. Put
    // this boundary frame at row 1; subsequent rows advance from the measured
    // PN-sync intervals, so an early DOC count cannot shift the image origin.
    firstLine.lineNumber = 1;
    firstLine.lineNumberEstimated = true;
    sequenceLineNumber_ = 2;
    lastReportedLine_ = 1;
    // The boundary frame is a local row-1 anchor only. Do not derive the DOC
    // offset from it; low-SNR damage to this single counter must not shift the
    // rest of the image. Later rows are numbered by accumulated PN-sync gaps.
    lastAcceptedSyncSymbolPosition_ = firstLine.syncSymbolPosition;
    lineSymbolPeriodEstimate_ = 401408.0;
    lineSymbolPeriodHistory_.clear();
    lineSymbolPeriodObservations_ = 0;
    pictureOffFrameCount_ = 0;
    if (newSession) ensureSession();
    observationFinalized_ = false;
    note(QStringLiteral("picture flag ON; started image cycle in %1").arg(sessionDir_));
    status(QStringLiteral("New image started: DOC Picture Flag ON; reception continues."));
}

void Receiver::finishPictureCycle() {
    // This closes the image/session only. Pluto capture and the continuous
    // demodulator stay active so the following scan cycle can be acquired.
    //
    // Building the final products (line repair, calibration, colour tables, regional products, a
    // dozen large PNGs) takes 30-60 s. That used to be spent on the decoder thread with the input
    // queue held; the holding is the host's business now, and the host is told when a picture ends
    // so it can decide for itself whether to keep feeding.
    const auto finalStart = std::chrono::steady_clock::now();
    completeImage(true);
    const auto finalMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - finalStart).count();
    note(QStringLiteral("image products built in %1 s").arg(finalMs / 1000.0, 0, 'f', 1));
    observationFinalized_ = true;
    pictureCycleActive_ = false;
    recentLines_.clear();
    sequenceLineNumber_ = 1;
    lastBuiltLine_ = 0;
    lastReportedLine_ = 0;
    lineNumberOffset_ = 0;
    docCounterSeen_ = false;
    docLineContinuityWindow_.clear();
    lastReliableDocSyncSymbolPosition_ = 0;
    lastReliableDocLineNumber_ = -1;
    lastAcceptedSyncSymbolPosition_ = 0;
    lineSymbolPeriodEstimate_ = 401408.0;
    lineSymbolPeriodHistory_.clear();
    lineSymbolPeriodObservations_ = 0;
    status(QStringLiteral("Picture Flag ended: the image was saved; receiving and waiting for the next one."));
    resetManamAssembly();
    // Calibration-2 is a repeated telemetry table and can finish after the
    // image cycle. Keep its assembled groups for the rest of this receive run.
}

void Receiver::resetManamAssembly() {
    manamRevision_ = -1;
    manamGroupCount_ = 0;
    manamGroupMask_ = 0;
    lastCompleteManam_.clear();
    manamChunkSeen_.fill(false);
    manamChunkScores_.fill(-1);
    for (auto& chunk : manamChunks_) chunk.clear();
    sink.manamReset();
    note(QStringLiteral("MANAM assembly reset after image cycle finalization"));
}

void Receiver::resetCalibrationAssembly() {
    for (auto& group : calibrationCopies_)
        for (auto& repeat : group) repeat.clear();
    for (auto& group : calibrationCopySeen_) group.fill(false);
    calibrationCopyCounts_.fill(0);
    for (auto& lut : calibrationLuts_) lut.clear();
    calibrationBlock_.clear();
    calibrationGroupsSeen_ = 0;
    calibrationLutReady_ = false;
    calibrationSource_.clear();
    sink.calibrationReset();
    // A new observation starts by trying to receive the live table, but a table
    // is always made available so a low-SNR pass can still produce brightness
    // temperatures. loadFallbackCalibration() prefers a block that was validated
    // in an earlier run and falls back to the copy bundled with the station.
    loadFallbackCalibration();
}

QString Receiver::calibrationBackupPath() const {
    if (outputRoot_.isEmpty()) return {};
    return QDir(outputRoot_).filePath(QStringLiteral("FY2_Calibration2_validated.bin"));
}

void Receiver::rememberValidatedCalibrationBlock(const QByteArray& block) {
    constexpr int expectedBytes = 25 * 1024;
    if (block.size() != expectedBytes) return;
    validatedCalibrationBlock_ = block;
    const QString path = calibrationBackupPath();
    if (path.isEmpty()) return;
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    file.write(block);
    file.close();
}

bool Receiver::loadFallbackCalibration() {
    constexpr int expectedBytes = 25 * 1024;
    QStringList candidates;
    const QString userBackup = calibrationBackupPath();
    if (!userBackup.isEmpty()) candidates << userBackup;
    // Factory copy shipped with the station, used when the user has no validated
    // block yet and the live table could not be received.
    candidates << QCoreApplication::applicationDirPath() +
        QStringLiteral("/resources/orbits/fy2_calibration2_backup.bin");

    for (int index = 0; index < candidates.size(); ++index) {
        QFile file(candidates.at(index));
        if (!file.open(QIODevice::ReadOnly)) continue;
        const QByteArray block = file.readAll();
        file.close();
        if (block.size() != expectedBytes) continue;
        std::array<QVector<float>, 5> decodedLuts;
        if (!nadirstation::decodeCalibration2(block, decodedLuts)) continue;
        calibrationLuts_ = std::move(decodedLuts);
        calibrationBlock_ = block;
        validatedCalibrationBlock_ = block;
        // calibrationGroupsSeen_ is the count actually received this observation
        // and is reported as such; the fallback marks readiness, not reception,
        // so the reported provenance stays honest.
        calibrationLutReady_ = true;
        calibrationSource_ = index == 0 ? QStringLiteral("backup") : QStringLiteral("factory");
        note(QStringLiteral(
            "FY-2 Calibration-2 LUT loaded from %1 (%2); brightness temperatures available "
            "even if the live 25-group table is not received")
            .arg(calibrationSource_, candidates.at(index)));
        status(calibrationSource_ == QStringLiteral("backup")
            ? QStringLiteral("FY-2 IR calibration table: using this station's validated backup.")
            : QStringLiteral("FY-2 IR calibration table: using the built-in copy (25/25 groups not yet received)."));
        return true;
    }
    return false;
}

void Receiver::writeCalibrationProductsToSession() {
    if (!calibrationLutReady_ || !observationFinalized_ || sessionDir_.isEmpty()) return;
    QDir dir(sessionDir_);
    const std::array<QString, 4> thermalNames{
        QStringLiteral("CH4_IR1_TBB_0p01K.png"), QStringLiteral("CH5_IR2_TBB_0p01K.png"),
        QStringLiteral("CH3_IR3_TBB_0p01K.png"), QStringLiteral("CH2_IR4_TBB_0p01K.png")};
    const std::array<QString, 4> displayNames{
        QStringLiteral("CH4_IR1_TBB_Enhanced.png"), QStringLiteral("CH5_IR2_TBB_Enhanced.png"),
        QStringLiteral("CH3_IR3_TBB_Enhanced.png"), QStringLiteral("CH2_IR4_TBB_Enhanced.png")};
    QStringList paths;
    QFile manifestFile(observationManifestPath(dir));
    QJsonObject manifest;
    if (manifestFile.open(QIODevice::ReadOnly | QIODevice::Text))
        manifest = QJsonDocument::fromJson(manifestFile.readAll()).object();
    manifestFile.close();
    for (const QJsonValue& value : manifest.value(QStringLiteral("products")).toArray()) {
        const QString path = value.toObject().value(QStringLiteral("absolute_path")).toString();
        if (!path.isEmpty() && QFileInfo::exists(path)) paths.append(path);
    }

    auto addProduct = [&](const QString& name) {
        const QString path = dir.filePath(name);
        if (!paths.contains(path)) paths.append(path);
        QJsonObject item;
        item[QStringLiteral("path")] = name;
        item[QStringLiteral("absolute_path")] = QFileInfo(path).absoluteFilePath();
        QJsonArray products = manifest.value(QStringLiteral("products")).toArray();
        bool present = false;
        for (const QJsonValue& value : products)
            if (value.toObject().value(QStringLiteral("path")).toString() == name) present = true;
        if (!present) products.append(item);
        manifest[QStringLiteral("products")] = products;
    };

    int generated = 0;
    for (int channel = 0; channel < 4; ++channel) {
        QImage counts = finalizedIrCounts10_[static_cast<std::size_t>(channel)];
        if (counts.isNull()) continue;
        counts = counts.convertToFormat(QImage::Format_Grayscale16);
        QImage tbb(counts.size(), QImage::Format_Grayscale16);
        QImage display(counts.size(), QImage::Format_Grayscale8);
        tbb.fill(0);
        display.fill(0);
        const auto& lut = calibrationLuts_[static_cast<std::size_t>(channel + 1)];
        for (int y = 0; y < counts.height(); ++y) {
            const auto* source = reinterpret_cast<const quint16*>(counts.constScanLine(y));
            auto* temperatures = reinterpret_cast<quint16*>(tbb.scanLine(y));
            uchar* shown = display.scanLine(y);
            for (int x = 0; x < counts.width(); ++x) {
                const int dn = source[x];
                if (dn >= lut.size()) continue;
                const float kelvin = lut[dn];
                if (!std::isfinite(kelvin) || kelvin < 100.0f || kelvin > 500.0f) continue;
                temperatures[x] = static_cast<quint16>(qRound(kelvin * 100.0f));
                shown[x] = static_cast<uchar>(qBound(0,
                    qRound((330.0f - kelvin) * 255.0f / 150.0f), 255));
            }
        }
        tbb = nadirstation::products::repairMissingLinesMedian(tbb, 2);
        // This in-memory calibration raster uses 0 as its unfilled-pixel
        // sentinel; unlike published regional rasters it does not use 65535.
        tbb = nadirstation::products::medianBlurPreservingFormat(tbb, 3, nullptr, false, 0);
        display = nadirstation::products::repairMissingLines(display, 8);
        display = nadirstation::products::medianBlurPreservingFormat(display, 3);
        if (savePng(tbb, dir.filePath(thermalNames[static_cast<std::size_t>(channel)]))) {
            addProduct(thermalNames[static_cast<std::size_t>(channel)]);
            ++generated;
        }
        if (savePng(display, dir.filePath(displayNames[static_cast<std::size_t>(channel)]))) {
            addProduct(displayNames[static_cast<std::size_t>(channel)]);
            ++generated;
        }
        if (channel == 0) {
            const QString colorName = QStringLiteral("CH4_IR1_Longwave_ColorEnhanced.png");
            const QImage color = nadirstation::products::longwaveIrColorEnhancement(tbb);
            if (savePng(color, dir.filePath(colorName))) addProduct(colorName);
        }
    }
    if (generated == 0) return;

    QFile rawCalibration(dir.filePath(QStringLiteral("FY2_Calibration2.bin")));
    if (rawCalibration.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        rawCalibration.write(calibrationBlock_);
        rawCalibration.close();
    }
    QJsonObject calibration;
    calibration[QStringLiteral("ready")] = true;
    calibration[QStringLiteral("groups_received")] = calibrationGroupsSeen_;
    calibration[QStringLiteral("table_source")] = calibrationSource_;
    calibration[QStringLiteral("groups_expected")] = 25;
    calibration[QStringLiteral("infrared_unit")] = QStringLiteral("K");
    calibration[QStringLiteral("temperature_encoding")] = QStringLiteral("uint16 grayscale; value in 0.01 K, zero is no data");
    manifest[QStringLiteral("radiometric_calibration")] = calibration;
    manifestFile.setFileName(dir.filePath(QStringLiteral("FY2_Observation.json")));
    if (manifestFile.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        manifestFile.write(QJsonDocument(manifest).toJson(QJsonDocument::Indented));
        manifestFile.close();
        QFile::remove(dir.filePath(QStringLiteral("MGAS_Observation.json")));
    }
    QFile calibrationJson(dir.filePath(QStringLiteral("FY2_RadiometricCalibration.json")));
    if (calibrationJson.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        QJsonObject lutDocument;
        lutDocument[QStringLiteral("groups_received")] = calibrationGroupsSeen_;
        lutDocument[QStringLiteral("table_source")] = calibrationSource_;
        lutDocument[QStringLiteral("groups_expected")] = 25;
        lutDocument[QStringLiteral("infrared_unit")] = QStringLiteral("K");
        QJsonArray allLuts;
        for (const auto& lut : calibrationLuts_) {
            QJsonArray values;
            for (float value : lut) values.append(value);
            allLuts.append(values);
        }
        lutDocument[QStringLiteral("luts_vis_ir1_ir2_ir3_ir4")] = allLuts;
        calibrationJson.write(QJsonDocument(lutDocument).toJson(QJsonDocument::Indented));
        calibrationJson.close();
    }
    note(QStringLiteral("late Calibration-2 arrived; wrote %1 TBB/display rasters from preserved counts").arg(generated));
    publishProducts(QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs), paths);
}

void Receiver::feedLine(Line&& line) {
    if (!line.valid || line.lineNumber < 1 || line.lineNumber > SVISSR_SCAN_LINES) return;
    const bool logLine = (line.lineNumber % 25 == 0);
    if (logLine) {
        note(QStringLiteral("feedLine line=%1 recentBefore=%2").arg(line.lineNumber).arg(recentLines_.size()));
    }
    recentLines_.push_back(std::move(line));
    // Every line is placed by its PN-sync time against a line number agreed by the DOC counters
    // (renumberLinesBySync), then the list is sorted and one line kept per number.
    renumberLinesBySync();
    if (recentLines_.size() > SVISSR_SCAN_LINES + 16)
        recentLines_.erase(recentLines_.begin(), recentLines_.begin() + static_cast<std::ptrdiff_t>(recentLines_.size() - SVISSR_SCAN_LINES));

    // Keep real-time work tiny: only a downscaled preview is built while receiving.
    // Full-size CH products are generated once, when decoding is stopped or the
    // complete 2291-line scan has arrived.
    completeImage(false);
}

void Receiver::renumberLinesBySync() {
    // Reconcile accumulated row numbers against a rolling PN-sync grid. Each
    // accepted frame contributes a vote for the grid origin; a single bad
    // early interval cannot shift the entire image, and CRC-valid DOC counter
    // deltas help refine the rolling line-period estimate in parseFrame().
    const auto quality = [](const Line& l) {
        // lineNumber is cycle-relative after Picture Flag ON; reportedDocLineNumber
        // remains the original telemetry counter and can therefore differ by design.
        const bool hasDocCounter = l.documentCounterValid && l.lineNumber >= 1;
        return (hasDocCounter ? 100000 : 0) + l.crcGood * 100 + (l.lineNumberEstimated ? 0 : 1);
    };
    const auto sortAndDedupe = [&] {
        std::stable_sort(recentLines_.begin(), recentLines_.end(), [&](const Line& a, const Line& b) {
            if (a.lineNumber != b.lineNumber) return a.lineNumber < b.lineNumber;
            return quality(a) > quality(b);
        });
        recentLines_.erase(std::unique(recentLines_.begin(), recentLines_.end(), [](const Line& a, const Line& b) {
            return a.lineNumber == b.lineNumber;
        }), recentLines_.end());
    };
    const double period = lineSymbolPeriodEstimate_;
    if (recentLines_.size() < 2 || lineSymbolPeriodObservations_ < 3 || !(period > 300000.0 && period < 500000.0)) {
        sortAndDedupe();
        return;
    }
    uint64_t ref = std::numeric_limits<uint64_t>::max();
    for (const auto& l : recentLines_)
        if (l.syncSymbolPosition > 0) ref = std::min(ref, l.syncSymbolPosition);
    if (ref == std::numeric_limits<uint64_t>::max()) { sortAndDedupe(); return; }

    std::vector<long long> steps(recentLines_.size(), -1);
    std::map<int, int> votes;
    for (std::size_t i = 0; i < recentLines_.size(); ++i) {
        const auto& l = recentLines_[i];
        if (l.syncSymbolPosition < ref) continue;
        const double d = static_cast<double>(l.syncSymbolPosition - ref) / period;
        const long long k = std::llround(d);
        if (std::fabs(d - static_cast<double>(k)) > 0.05) continue;   // not on the line grid
        steps[i] = k;
        if (l.lineNumber >= 1 && l.lineNumber <= SVISSR_SCAN_LINES)
            ++votes[l.lineNumber - static_cast<int>(k)];
    }
    int n0 = 0, best = 0, total = 0;
    for (const auto& [value, count] : votes) {
        total += count;
        if (count > best) { best = count; n0 = value; }
    }
    // Require a multi-frame consensus before re-numbering a row on the grid.
    if (best < 3) { sortAndDedupe(); return; }

    long long minNumber = std::numeric_limits<long long>::max();
    for (std::size_t i = 0; i < recentLines_.size(); ++i)
        if (steps[i] >= 0) minNumber = std::min(minNumber, n0 + steps[i]);
    // Frames before the counter starts (black space ahead of the Earth scan) keep their order
    // ahead of line 1, as the sequential numbering did.
    const long long offset = minNumber < 1 ? 1 - minNumber : 0;
    for (std::size_t i = 0; i < recentLines_.size(); ++i) {
        if (steps[i] < 0) continue;
        auto& l = recentLines_[i];
        const long long number = n0 + steps[i] + offset;
        l.lineNumber = static_cast<int>(std::clamp<long long>(number, 1, SVISSR_SCAN_LINES + 1));
        l.lineNumberEstimated = offset != 0 || !(l.documentCounterValid && l.reportedDocLineNumber == l.lineNumber);
    }
    recentLines_.erase(std::remove_if(recentLines_.begin(), recentLines_.end(), [](const Line& l) {
        return l.lineNumber < 1 || l.lineNumber > SVISSR_SCAN_LINES;
    }), recentLines_.end());
    sortAndDedupe();
}



void Receiver::completeImage(bool finalPass) {
    if (recentLines_.empty()) return;
    if (finalPass && observationFinalized_) return;
    // Quicklook images are only meaningful after DOC Picture Flag ON begins
    // an observation. Decoded scan lines in the intervening OFF state must not
    // create or publish an image preview.
    if (!finalPass && !pictureCycleActive_) return;

    const int minLine = recentLines_.front().lineNumber;
    const int maxLine = recentLines_.back().lineNumber;
    constexpr int PREVIEW_WIDTH = 480;
    constexpr int QUICKLOOK_STEP = 1;

    if (!finalPass) {
        if (maxLine <= lastBuiltLine_) return;
        if (maxLine < SVISSR_SCAN_LINES && (maxLine - lastBuiltLine_) < QUICKLOOK_STEP && lastBuiltLine_ > 0) return;

        const QImage preview = nadirstation::products::buildQuicklook(recentLines_, PREVIEW_WIDTH);
        if (preview.isNull()) return;
        if (sessionDir_.isEmpty()) ensureSession();
        QDir dir(sessionDir_);
        dir.mkpath(".");
        const QString p = dir.filePath("Preview_CH1_VIS.png");
        if (!savePng(preview, p)) {
            status(QStringLiteral("Cannot save the FY-2G quick-look: %1").arg(p));
            return;
        }
        lastBuiltLine_ = maxLine;
        const QString timestamp = QDateTime::currentDateTimeUtc().toString("yyyy-MM-dd HH:mm:ss");
        publishPreview(timestamp, QList<QString>{p});
        if (nadirstation::products::hasCompleteDiskCoverage(recentLines_)) {
            note(QStringLiteral("valid DOC line coverage detected; finalizing full disk"));
            completeImage(true);
        }
        return;
    }

    if (sessionDir_.isEmpty()) ensureSession();
    nadirstation::products::FinalRequest request;
    request.lines = recentLines_;
    request.directory = sessionDir_;
    request.spacecraft = spacecraft_;
    request.source = sourceLabel_;
    request.sampleRate = sampleRate_;
    request.calibration.block = calibrationBlock_;
    request.calibration.groupsSeen = calibrationGroupsSeen_;
    request.calibration.lutReady = calibrationLutReady_;
    request.calibration.luts = calibrationLuts_;
    request.calibration.source = calibrationSource_;

    const nadirstation::products::FinalResult result = nadirstation::products::PictureCycle(request).runFinal();
    for (const QString& message : result.messages) status(message);
    finalizedIrCounts10_ = result.irCounts10;
    if (!result.completed) return;
    lastBuiltLine_ = result.maxLine;
    observationFinalized_ = result.finalized;
    note(QStringLiteral("final products saved, emitting imageReady maxLine=%1").arg(result.maxLine));
    publishProducts(result.timestamp, result.paths);
}

Receiver::Update Receiver::submit(const std::vector<std::uint8_t>& bits,
                                  const std::vector<std::uint8_t>& reliability,
                                  const std::vector<float>* soft) {
    Update update;
    current_ = &update;
    processBitsWithDeframer(bits, reliability, frameLocker_[0], soft);
    current_ = nullptr;
    update.lock = lock_;
    update.goodFrames = goodFrames_;
    update.badFrames = badFrames_;
    return update;
}

void Receiver::publishPreview(const QString& stamp, const QList<QString>& paths) {
    if (current_ == nullptr) return;
    current_->previewStamp = stamp;
    current_->previewPaths = paths;
}

void Receiver::publishProducts(const QString& stamp, const QList<QString>& paths) {
    if (current_ == nullptr) return;
    current_->productsStamp = stamp;
    current_->productsPaths = paths;
}

void Receiver::configure(const QString& outputRoot, const QString& spacecraft, const QString& source,
                         double sampleRate) {
    outputRoot_ = outputRoot;
    spacecraft_ = spacecraft;
    sourceLabel_ = source;
    sampleRate_ = sampleRate;
}

void Receiver::reset() {
    for (auto& locker : frameLocker_) locker.reset();
    recentLines_.clear();
    // One disk plus the scan rows either side of it: the vector is appended to once per line, and
    // reallocating 2291 times while the receiver is holding a lock is the one thing to avoid here.
    recentLines_.reserve(SVISSR_SCAN_LINES + 32);
    sessionDir_.clear();
    sequenceLineNumber_ = 1;
    lastBuiltLine_ = 0;
    lastReportedLine_ = 0;
    lineNumberOffset_ = 0;
    docCounterSeen_ = false;
    docLineContinuityWindow_.clear();
    lastReliableDocSyncSymbolPosition_ = 0;
    lastReliableDocLineNumber_ = -1;
    lastAcceptedSyncSymbolPosition_ = 0;
    lineSymbolPeriodEstimate_ = 401408.0;
    lineSymbolPeriodHistory_.clear();
    lineSymbolPeriodObservations_ = 0;
    lastGoodFrameMs_ = 0;
    lastGoodSyncSymbol_ = 0;
    polarityHint_ = -1;
    pictureCycleActive_ = false;
    pictureOffFrameCount_ = 0;
    goodFrames_ = badFrames_ = 0;
    lock_ = 0;
    observationFinalized_ = false;
    finalizedIrCounts10_.fill(QImage());
    resetManamAssembly();
    resetCalibrationAssembly();
}

Receiver::Update Receiver::finish(bool finalPass) {
    Update update;
    current_ = &update;
    if (finalPass) {
        writeCalibrationProductsToSession();
        completeImage(true);
    }
    current_ = nullptr;
    update.lock = lock_;
    update.goodFrames = goodFrames_;
    update.badFrames = badFrames_;
    return update;
}

void Receiver::ensureSession() {
    if (!sessionDir_.isEmpty()) return;
    if (sink.beginSession) sessionDir_ = sink.beginSession();
    if (sessionDir_.isEmpty()) return;
    QDir().mkpath(sessionDir_);
}

}  // namespace nadirstation::svissr
