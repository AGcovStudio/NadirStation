#include "meteorlrpt.h"
#include "bcjr.h"

#include <QBuffer>
#include <QDir>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QtEndian>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

namespace nadirstation::meteor {
namespace {
constexpr std::size_t kFrameBits = 8 * gk2a::kCaduBytes;
constexpr int kSegmentWidth = 112;
constexpr int kSegmentHeight = 8;
constexpr int kSegmentsAcross = 14;
constexpr int kMaxRows = 1600;
// Leave headroom for strong samples at low Es/N0. The generic streaming
// Viterbi quantises its input to ±127 when magnitude reaches 1.
constexpr float kSoftScale = 0.32f;

bool meteorVcid(const std::vector<std::uint8_t>& frame) {
    return (frame[5] & 63) == 5 || (frame[5] & 63) == 63;
}
}

void LrptReceiver::configure(double sampleRate) {
    sampleRate_ = sampleRate;
    centerHz_ = 0.0;
    acquisition_.clear();
    for (auto& hypothesis : hypotheses_) hypothesis = Hypothesis{};
    ready_ = false;
    active_ = -1;
    goodFrames_ = rejectedFrames_ = rescuedFrames_ = 0;
    samplesWithoutFrame_ = 0;
    samplesBeforeAcquisition_ = 0;
    demod_.setOffsetQ(true);
    demod_.setOqpskCyclicAcquisition(true);
    demod_.setAcquisition(4, 17000);
    demod_.setMatchedFilterSymbols(-8.0f);
    if (sampleRate_ >= 1.75 * kSymbolRate)
        // After cyclic acquisition, narrow tracking loops reduce jitter on weak signals.
        demod_.configure(static_cast<float>(sampleRate_), kSymbolRate, 0.6f, 0.00065f, 0.0004f);
}

std::optional<double> LrptReceiver::estimateCenter() const {
    constexpr std::size_t bins = 4096;
    std::array<double, bins> power{};
    const double binHz = sampleRate_ / bins;
    for (std::size_t begin = 0; begin + bins <= acquisition_.size(); begin += bins) {
        const auto block = std::span<const std::complex<float>>(acquisition_).subspan(begin, bins);
        const auto spectrum = dsp::spectrumPower(block);
        for (std::size_t bin = 0; bin < bins; ++bin)
            power[bin] += spectrum[bin];
    }
    power[bins / 2] = power[bins / 2 - 1] = power[bins / 2 + 1] = 0.0;
    auto ordered = power;
    std::nth_element(ordered.begin(), ordered.begin() + bins / 2, ordered.end());
    const double floor = ordered[bins / 2];
    const int width = std::max(3, static_cast<int>(0.9 * kSymbolRate / binHz));
    double band = std::accumulate(power.begin(), power.begin() + width, 0.0);
    double best = 0.0;
    int peak = 0;
    for (int i = width; i < static_cast<int>(bins); ++i) {
        band += power[i] - power[i - width];
        if (band > best) {
            best = band;
            peak = i - width / 2;
        }
    }
    if (best <= 0.0 || best < 1.35 * floor * width) return std::nullopt;
    const int half = static_cast<int>(0.75 * kSymbolRate / binHz);
    double weight = 0.0, moment = 0.0;
    for (int i = std::max(1, peak - half); i <= std::min(static_cast<int>(bins) - 2, peak + half); ++i) {
        const double p = std::max(0.0, power[i] - floor);
        moment += (i - static_cast<int>(bins / 2)) * p;
        weight += p;
    }
    return weight > 0.0 ? binHz * moment / weight : 0.0;
}

dsp::DPSKResult LrptReceiver::process(const std::vector<std::complex<float>>& iq, const FrameHandler& handler) {
    if (sampleRate_ < 1.75 * kSymbolRate) return {};
    std::vector<std::complex<float>> block;
    if (!ready_) {
        const auto skipped = std::min(samplesBeforeAcquisition_, iq.size());
        samplesBeforeAcquisition_ -= skipped;
        if (skipped == iq.size()) return {};
        acquisition_.insert(acquisition_.end(), iq.begin() + static_cast<std::ptrdiff_t>(skipped), iq.end());
        const auto needed = static_cast<std::size_t>(std::clamp(sampleRate_ / 10.0, 16384.0, 131072.0));
        if (acquisition_.size() < needed) return {};
        const auto center = estimateCenter();
        if (!center) {
            acquisition_.clear();
            // Limit repeated spectrum scans until a carrier enters the passband.
            samplesBeforeAcquisition_ = static_cast<std::size_t>(0.25 * sampleRate_);
            return {};
        }
        centerHz_ = *center;
        shifter_.configure(-centerHz_, sampleRate_);
        block.swap(acquisition_);
        ready_ = true;
    } else {
        block = iq;
    }
    shifter_.process(block.data(), block.size());
    auto result = demod_.process(block);
    const auto before = goodFrames_;
    feedSymbols(result.symbols, handler);
    samplesWithoutFrame_ = goodFrames_ > before ? 0 : samplesWithoutFrame_ + block.size();
    if (samplesWithoutFrame_ > static_cast<std::uint64_t>(3.5 * sampleRate_)) {
        for (auto& hypothesis : hypotheses_) hypothesis = Hypothesis{};
        demod_.reset();
        active_ = -1;
        ready_ = false;
        samplesWithoutFrame_ = 0;
    }
    return result;
}

void LrptReceiver::feedSymbols(const std::vector<std::complex<float>>& symbols, const FrameHandler& handler) {
    if (active_ >= 0) {
        decode(active_, symbols, false, handler);
    } else {
        for (int mapping = 0; mapping < static_cast<int>(hypotheses_.size()) && active_ < 0; ++mapping)
            decode(mapping, symbols, false, handler);
    }
}

void LrptReceiver::finish(const FrameHandler& handler) {
    if (active_ >= 0) {
        decode(active_, {}, true, handler);
    } else {
        for (int mapping = 0; mapping < static_cast<int>(hypotheses_.size()) && active_ < 0; ++mapping)
            decode(mapping, {}, true, handler);
    }
}

void LrptReceiver::decode(int mapping, const std::vector<std::complex<float>>& symbols, bool final,
                          const FrameHandler& handler) {
    auto& hypothesis = hypotheses_[static_cast<std::size_t>(mapping)];
    const auto softStart = hypothesis.softPairs.size();
    hypothesis.softPairs.reserve(softStart + symbols.size() * 2);
    const auto appendSoft = [&](float value) {
        const float normalized = std::isfinite(value) ? std::clamp(value * kSoftScale, -1.0f, 1.0f) : 0.0f;
        hypothesis.softPairs.push_back(static_cast<std::int8_t>(std::lround(127.0f * normalized)));
    };
    for (const auto symbol : symbols) {
        float i = symbol.real();
        float q = (mapping & 4) ? hypothesis.previousQ : symbol.imag();
        hypothesis.previousQ = symbol.imag();
        if (mapping & 2) std::swap(i, q);
        appendSoft(i);
        appendSoft((mapping & 1) ? -q : q);
    }
    const auto data = hypothesis.viterbi.decodeQuantized(
        std::span<const std::int8_t>(hypothesis.softPairs).subspan(softStart), final);
    for (const auto bit : data) {
        hypothesis.bits.push_back(bit ^ hypothesis.previousBit);
        hypothesis.previousBit = bit;
    }
    extractFrames(mapping, hypothesis, handler);
}

bool LrptReceiver::decodeFrame(const std::uint8_t* bits, bool inverted,
                               std::vector<std::uint8_t>& frame) const {
    frame.assign(gk2a::kCaduBytes, 0);
    for (std::size_t i = 4; i < frame.size(); ++i) {
        std::uint8_t byte = 0;
        for (int bit = 0; bit < 8; ++bit)
            byte = static_cast<std::uint8_t>((byte << 1) | (bits[i * 8 + bit] ^ inverted));
        frame[i] = byte;
    }
    frame[0] = 0x1a;
    frame[1] = 0xcf;
    frame[2] = 0xfc;
    frame[3] = 0x1d;
    gk2a::derandomise(frame);
    if (gk2a::rsCorrect(frame, 4, false) < 0 && gk2a::rsCorrect(frame, 4) < 0) return false;
    // Meteor CADUs use virtual channel 5 for instrument packets and 63 for idle.
    // Requiring the VCID also protects against an all-zero RS codeword in noise.
    return meteorVcid(frame);
}

bool LrptReceiver::rescueFrame(const std::int8_t* soft, bool inverted, std::vector<std::uint8_t>& frame) const {
    std::vector<std::int8_t> prior(kFrameBits, -1);
    for (int bit = 0; bit < 32; ++bit)
        prior[bit] = static_cast<std::int8_t>(((gk2a::kSyncWord >> (31 - bit)) & 1u) ^ inverted);
    std::vector<float> posterior;
    unsigned solved = 0;
    const auto& pn = gk2a::LritDecoder::randomiserBits();
    for (int pass = 0; pass < 3; ++pass) {
        gk2a::BcjrK7::run(soft, kFrameBits, prior.data(), 0.07f, gk2a::kG1, gk2a::kG2, posterior, true);
        for (std::size_t byte = 4; byte < frame.size(); ++byte) {
            if (solved & (1u << ((byte - 4) % 4))) continue;
            std::uint8_t bits = 0;
            for (int bit = 0; bit < 8; ++bit)
                bits = static_cast<std::uint8_t>((bits << 1) | ((posterior[8 * byte + bit] > 0.0f) ^ inverted));
            frame[byte] = bits ^ pn[(byte - 4) % pn.size()];
        }
        const unsigned next = gk2a::rsRecoverConventional(frame, posterior, solved);
        if (next == 0xf) return meteorVcid(frame);
        if (next == solved) return false;
        for (std::size_t byte = 4; byte < frame.size(); ++byte) {
            if (!(next & (1u << ((byte - 4) % 4)))) continue;
            const auto bits = frame[byte] ^ pn[(byte - 4) % pn.size()];
            for (int bit = 0; bit < 8; ++bit)
                prior[8 * byte + bit] = static_cast<std::int8_t>(((bits >> (7 - bit)) & 1u) ^ inverted);
        }
        solved = next;
    }
    return false;
}

void LrptReceiver::extractFrames(int mapping, Hypothesis& state, const FrameHandler& handler) {
    auto& bits = state.bits;
    std::uint32_t marker = 0;
    for (std::size_t bit = 0; bit < 32 && bit + state.cursor < bits.size(); ++bit)
        marker = (marker << 1) | bits[state.cursor + bit];
    while (state.cursor + kFrameBits <= bits.size()) {
        const int errors = std::popcount(marker ^ gk2a::kSyncWord);
        if (state.synchronized || std::min(errors, 32 - errors) <= 4) {
            std::vector<std::uint8_t> frame;
            const bool inverted = errors > 16;
            const bool direct = decodeFrame(bits.data() + state.cursor, inverted, frame);
            const bool rescued = !direct && rescueEnabled_ && (state.synchronized || std::min(errors, 32 - errors) <= 2)
                && rescueFrame(state.softPairs.data() + 2 * state.cursor, inverted, frame);
            if (direct || rescued) {
                active_ = mapping;
                state.synchronized = true;
                state.consecutiveMisses = 0;
                ++goodFrames_;
                rescuedFrames_ += rescued;
                handler(frame);
                state.cursor += kFrameBits;
            } else if (state.synchronized) {
                ++rejectedFrames_;
                // The known frame period survives isolated fades. Keep it while the
                // attached sync markers are still near their expected bit positions.
                if (std::min(errors, 32 - errors) <= 4) state.consecutiveMisses = 0;
                else ++state.consecutiveMisses;
                if (state.consecutiveMisses >= 6) {
                    for (auto& hypothesis : hypotheses_) hypothesis = Hypothesis{};
                    active_ = -1;
                    return;
                }
                state.cursor += kFrameBits;
            } else {
                ++state.cursor;
            }
            marker = 0;
            for (std::size_t bit = 0; bit < 32 && bit + state.cursor < bits.size(); ++bit)
                marker = (marker << 1) | bits[state.cursor + bit];
        } else {
            marker = (marker << 1) | bits[state.cursor + 32];
            ++state.cursor;
        }
    }
    if (state.cursor != 0) {
        bits.erase(bits.begin(), bits.begin() + static_cast<std::ptrdiff_t>(state.cursor));
        state.softPairs.erase(state.softPairs.begin(), state.softPairs.begin() + static_cast<std::ptrdiff_t>(2 * state.cursor));
        state.cursor = 0;
    }
}

QImage LrptImages::decodeSegment(const std::uint8_t* bytes, std::size_t count, int quality) {
    if (quality < 1 || quality > 100 || count == 0 || count > 4096) return {};
    auto& header = jpegHeaders_[quality];
    if (header.isEmpty()) {
        QImage blank(kSegmentWidth, kSegmentHeight, QImage::Format_Grayscale8);
        blank.fill(128);
        QBuffer buffer(&header);
        buffer.open(QIODevice::WriteOnly);
        QImageWriter writer(&buffer, "jpeg");
        writer.setOptimizedWrite(false);
        writer.setProgressiveScanWrite(false);
        writer.setQuality(quality);
        if (!writer.write(blank)) { header.clear(); return {}; }
        for (qsizetype marker = 2; marker + 4 < header.size();) {
            const auto length = (static_cast<unsigned char>(header[marker + 2]) << 8)
                | static_cast<unsigned char>(header[marker + 3]);
            if (length < 2 || marker + 2 + length > header.size()) break;
            if (static_cast<unsigned char>(header[marker + 1]) == 0xda) {
                header.truncate(marker + 2 + length);
                break;
            }
            marker += 2 + length;
        }
    }
    QByteArray jpeg = header;
    for (std::size_t index = 0; index < count; ++index) {
        jpeg.append(static_cast<char>(bytes[index]));
        if (bytes[index] == 0xff) jpeg.append('\0');
    }
    jpeg.append("\xff\xd9", 2);
    auto image = QImage::fromData(jpeg, "jpeg");
    if (image.width() != kSegmentWidth || image.height() != kSegmentHeight) return {};
    return image.convertToFormat(QImage::Format_Grayscale8);
}

void LrptImages::feed(const std::vector<std::uint8_t>& frame) {
    if (frame.size() != gk2a::kCaduBytes || (frame[5] & 63) != 5) return;
    for (const auto& packet : demux_.feed(frame.data())) {
        if (packet.apid == 70) ++calibrationPackets_;
        if (packet.apid < 64 || packet.apid > 69 || packet.bytes.size() <= 20) continue;
        const auto* payload = packet.bytes.data() + 6;
        if (payload[8] % 14 != 0 || payload[8] / 14 >= kSegmentsAcross ||
            payload[9] != 0 || payload[10] != 0 || payload[11] != 0xff || payload[12] != 0xf0)
            continue;
        auto image = decodeSegment(payload + 14, packet.bytes.size() - 20, payload[13]);
        if (image.isNull()) continue;
        auto& channel = channels_[static_cast<std::size_t>(packet.apid - 64)];
        const int sequence = ((packet.bytes[2] & 63) << 8) | packet.bytes[3];
        const int column = payload[8] / 14;
        if (channel.lastSequence >= 12288 && sequence < 4096) channel.wrapped += 16384;
        const int rowStart = sequence + channel.wrapped - column;
        if (channel.firstSequence < 0) channel.firstSequence = rowStart;
        channel.lastSequence = sequence;
        const int delta = rowStart - channel.firstSequence;
        if (delta < 0 || delta >= kMaxRows * 43) continue;
        const int row = (delta + 21) / 43;
        const int index = row * kSegmentsAcross + column;
        const auto day = qFromBigEndian<quint16>(payload);
        const auto millis = qFromBigEndian<quint32>(payload + 2);
        const auto scanTime = millis < 86'400'000 ? day * std::uint64_t(86'400'000) + millis : 0;
        const auto [unused, inserted] = channel.segments.insert_or_assign(index, Segment{std::move(image), scanTime});
        if (inserted) ++segments_;
    }
}

QImage LrptImages::channelImage(const Channel& channel, int maxRows) const {
    if (channel.segments.empty()) return {};
    const int lastRow = channel.segments.rbegin()->first / kSegmentsAcross;
    const int firstRow = maxRows > 0 ? std::max(0, lastRow + 1 - maxRows) : 0;
    QImage image(kSegmentWidth * kSegmentsAcross, kSegmentHeight * (lastRow + 1 - firstRow),
                 QImage::Format_Grayscale8);
    if (image.isNull()) return {};
    image.fill(0);
    for (auto it = channel.segments.lower_bound(firstRow * kSegmentsAcross); it != channel.segments.end(); ++it) {
        const int row = it->first / kSegmentsAcross - firstRow;
        const int column = it->first % kSegmentsAcross;
        for (int line = 0; line < kSegmentHeight; ++line)
            std::memcpy(image.scanLine(row * kSegmentHeight + line) + column * kSegmentWidth,
                        it->second.image.constScanLine(line), kSegmentWidth);
    }
    return image;
}

QImage LrptImages::preview() const {
    const auto newest = std::max_element(channels_.begin(), channels_.end(),
        [](const Channel& a, const Channel& b) { return a.segments.size() < b.segments.size(); });
    return channelImage(*newest, 100);
}

QStringList LrptImages::save(const QString& dir) {
    QStringList paths;
    if (!QDir().mkpath(dir)) return paths;
    for (std::size_t index = 0; index < channels_.size(); ++index) {
        const auto image = channelImage(channels_[index], 0);
        if (image.isNull()) continue;
        const auto path = QDir(dir).filePath(QStringLiteral("MSU-MR_%1.png").arg(index + 1));
        if (image.save(path)) paths.append(path);
    }
    return paths;
}

QStringList LrptImages::saveDerived(const QString& dir) const {
    using Scan = std::array<std::array<const QImage*, kSegmentsAcross>, 3>;
    std::map<std::uint64_t, Scan> scans;
    for (std::size_t band = 0; band < 3; ++band) {
        for (const auto& [index, segment] : channels_[band].segments) {
            if (segment.scanMillis != 0)
                scans[segment.scanMillis][band][index % kSegmentsAcross] = &segment.image;
        }
    }
    if (scans.empty() || scans.size() > kMaxRows) return {};
    const QDir destination(dir);
    const QSize size(kSegmentWidth * kSegmentsAcross, int(scans.size()) * kSegmentHeight);
    QImage masks(size, QImage::Format_Indexed8);
    QImage composite(size, QImage::Format_ARGB32);
    QImage difference(size, QImage::Format_Grayscale16);
    if (masks.isNull() || composite.isNull() || difference.isNull()) return {};
    masks.setColorTable({qRgb(0, 0, 0), qRgb(219, 79, 83), qRgb(96, 188, 111), qRgb(239, 201, 94),
                         qRgb(85, 134, 224), qRgb(194, 123, 226), qRgb(81, 202, 211), qRgb(234, 237, 241)});
    masks.fill(0);
    composite.fill(Qt::transparent);
    difference.fill(0);
    QJsonArray times;
    bool haveComposite = false, haveDifference = false;
    int row = 0;
    for (const auto& [time, scan] : scans) {
        times.append(qint64(time));
        for (int column = 0; column < kSegmentsAcross; ++column) {
            const auto* red = scan[0][column];
            const auto* nearIr = scan[1][column];
            const auto* shortwaveIr = scan[2][column];
            const unsigned char flags = (red ? 1 : 0) | (nearIr ? 2 : 0) | (shortwaveIr ? 4 : 0);
            if (flags == 0) continue;
            const int startX = column * kSegmentWidth;
            for (int line = 0; line < kSegmentHeight; ++line) {
                const int y = row + line;
                std::memset(masks.scanLine(y) + startX, flags, kSegmentWidth);
                if (!red || !nearIr) continue;
                const auto* r = red->constScanLine(line);
                const auto* n = nearIr->constScanLine(line);
                const auto* s = shortwaveIr ? shortwaveIr->constScanLine(line) : nullptr;
                auto* contrast = reinterpret_cast<quint16*>(difference.scanLine(y)) + startX;
                auto* rgb = reinterpret_cast<QRgb*>(composite.scanLine(y)) + startX;
                for (int x = 0; x < kSegmentWidth; ++x) {
                    const int sum = n[x] + r[x];
                    if (sum > 0) {
                        contrast[x] = quint16(32768 + 32767 * (int(n[x]) - r[x]) / sum);
                        haveDifference = true;
                    }
                    if (s) rgb[x] = qRgb(s[x], n[x], r[x]);
                }
                haveComposite |= s != nullptr;
            }
        }
        row += kSegmentHeight;
    }

    const QString maskName = QStringLiteral("MSU-MR_Valid_Bands.png");
    const QString compositeName = QStringLiteral("MSU-MR_False_Colour_321.png");
    const QString differenceName = QStringLiteral("MSU-MR_DN_Difference_21.png");
    QStringList paths;
    const auto save = [&](const QImage& image, const QString& name) {
        const auto path = destination.filePath(name);
        if (image.save(path)) paths.append(path);
    };
    if (haveComposite) save(composite, compositeName);
    if (haveDifference) save(difference, differenceName);
    save(masks, maskName);
    if (paths.isEmpty()) return paths;

    QJsonObject metadata{
        {QStringLiteral("radiometry"), QStringLiteral("uncalibrated digital numbers")},
        {QStringLiteral("geometry"), QStringLiteral("Instrument scan order. Eight pixel rows per time tag.")},
        {QStringLiteral("scan_millis_since_packet_day_zero"), times},
        {QStringLiteral("band_mask_bits_0_to_2"), QJsonArray{1, 2, 3}},
        {QStringLiteral("false_colour_rgb_bands"), QJsonArray{3, 2, 1}},
        {QStringLiteral("dn_difference"), QStringLiteral("(band 2 - band 1) / (band 2 + band 1)")},
        {QStringLiteral("dn_difference_encoding"), QStringLiteral("(value - 32768) / 32767; 0 means no data")},
    };
    QSaveFile manifest(destination.filePath(QStringLiteral("METEOR_LRPT_Derived.json")));
    if (manifest.open(QIODevice::WriteOnly)) {
        const auto json = QJsonDocument(metadata).toJson();
        if (manifest.write(json) == json.size()) manifest.commit();
    }
    return paths;
}

}  // namespace nadirstation::meteor
