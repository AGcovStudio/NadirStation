// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#include <nadir/core/IqFile.h>

#include <nadir/dsp/Dsp.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

namespace nadir::iqfile {

bool isRawIq(const QString& path) { return formatForPath(path) != Format::Wav; }

Format formatForPath(const QString& path) {
    const QString ext = QFileInfo(path).suffix().toLower();
    if (ext == QLatin1String("cs16") || ext == QLatin1String("s16") || ext == QLatin1String("c16")) return Format::CS16;
    if (ext == QLatin1String("cs8") || ext == QLatin1String("s8") || ext == QLatin1String("c8")) return Format::CS8;
    if (ext == QLatin1String("cu8") || ext == QLatin1String("u8")) return Format::CU8;
    return Format::Wav;
}

const char* formatName(Format f) {
    switch (f) {
    case Format::CS16: return "cs16 (I/Q int16)";
    case Format::CS8: return "cs8 (I/Q int8)";
    case Format::CU8: return "cu8 (I/Q uint8)";
    case Format::Wav: break;
    }
    return "WAV 2ch 16-bit";
}

double rateFromSidecar(const QString& path) {
    const QFileInfo fi(path);
    const QStringList candidates{
        fi.dir().filePath(fi.completeBaseName() + QStringLiteral(".txt")),
        path + QStringLiteral(".txt")};
    static const QRegularExpression rx(QStringLiteral("\\brate\\s*[=:]?\\s*([0-9]+(?:\\.[0-9]+)?)"),
                                       QRegularExpression::CaseInsensitiveOption);
    for (const QString& c : candidates) {
        QFile f(c);
        if (!f.open(QIODevice::ReadOnly)) continue;
        // Only the start of the file: the capture tool writes its settings on the first line.
        const QString head = QString::fromLatin1(f.read(4096));
        const auto m = rx.match(head);
        if (m.hasMatch()) {
            const double hz = m.captured(1).toDouble();
            if (hz >= 1000.0 && hz <= 100e6) return hz;
        }
    }
    return 0.0;
}

double rateFromName(const QString& path) {
    // Only a number followed by a rate unit counts; a bare number in a name can as well be a
    // frequency or a date.
    static const QRegularExpression rx(QStringLiteral("([0-9]+(?:\\.[0-9]+)?)\\s*([km]?)(?:sps|s/s|sa/s)"),
                                       QRegularExpression::CaseInsensitiveOption);
    const QString name = QFileInfo(path).fileName();
    auto it = rx.globalMatch(name);
    while (it.hasNext()) {
        const auto m = it.next();
        double hz = m.captured(1).toDouble();
        const QString unit = m.captured(2).toLower();
        if (unit == QLatin1String("k")) hz *= 1e3;
        else if (unit == QLatin1String("m")) hz *= 1e6;
        if (hz >= 1000.0 && hz <= 100e6) return hz;
    }
    return 0.0;
}

double occupiedBandwidthHz(const QString& path, double sampleRate) {
    const Format format = formatForPath(path);
    if (format == Format::Wav || sampleRate <= 0.0) return 0.0;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return 0.0;
    const int bytesPer = format == Format::CS16 ? 4 : 2;
    constexpr std::size_t kFft = 4096;
    constexpr int kBlocks = 48;
    const qint64 frames = f.size() / bytesPer;
    if (frames < qint64(kFft) * 4) return 0.0;
    // Skip the first quarter second (tuner settling), then spread the blocks over two seconds.
    const qint64 start = std::min<qint64>(qint64(sampleRate * 0.25), frames / 4);
    const qint64 span = std::max<qint64>(qint64(kFft), std::min<qint64>(qint64(sampleRate * 2.0), frames - start - qint64(kFft)));
    std::vector<double> power(kFft, 0.0);
    int used = 0;
    std::vector<std::complex<float>> iq(kFft);
    for (int b = 0; b < kBlocks; ++b) {
        const qint64 at = start + span * b / kBlocks;
        if (!f.seek(at * bytesPer)) break;
        const QByteArray raw = f.read(qint64(kFft) * bytesPer);
        if (raw.size() < qint64(kFft) * bytesPer) break;
        const char* d = raw.constData();
        for (std::size_t i = 0; i < kFft; ++i) {
            if (format == Format::CS16) {
                const auto* v = reinterpret_cast<const qint16*>(d) + 2 * i;
                iq[i] = {float(v[0]), float(v[1])};
            } else if (format == Format::CS8) {
                iq[i] = {float(qint8(d[2 * i])), float(qint8(d[2 * i + 1]))};
            } else {
                iq[i] = {float(quint8(d[2 * i])) - 127.5f, float(quint8(d[2 * i + 1])) - 127.5f};
            }
        }
        const auto r = nadir::dsp::spectrum(iq, float(sampleRate), kFft);
        if (r.db.size() != kFft) break;
        for (std::size_t i = 0; i < kFft; ++i) power[i] += std::pow(10.0, r.db[i] / 10.0);
        ++used;
    }
    if (used < 8) return 0.0;
    // The width is that of the power standing above the noise floor: from the 10 % to the 90 % point
    // of its cumulative sum. Power, not the peak, decides, so a narrow spur cannot pass for the signal:
    // HRIT spreads 1.15 Msym/s over 1.5 MHz and its spectral density is lower than that of a strong
    // spur, which made a peak-based width read 23 kHz on an HRIT recording.
    const int half = std::max(1, int(50e3 / (sampleRate / kFft)) / 2);
    std::vector<double> smooth(kFft);
    for (int i = 0; i < int(kFft); ++i) {
        double acc = 0.0;
        for (int k = -half; k <= half; ++k) acc += power[std::size_t((i + k + int(kFft)) % int(kFft))];
        smooth[std::size_t(i)] = acc / (2 * half + 1);
    }
    const int from = int(kFft) / 20, to = int(kFft) * 19 / 20;   // leave out the anti-alias roll-off
    std::vector<double> inner(smooth.begin() + from, smooth.begin() + to);
    // Noise floor: the 40th percentile. The SDR's own filter makes the noise sag towards the band
    // edges (about 2 dB on a Pluto at 5 MS/s), and a lower percentile reads that sag as the floor and
    // counts the flat noise in the middle as signal. Widths with it: LRIT 259 kHz; HRIT 1110-1170 kHz
    // (at 3 and 5 MS/s).
    std::nth_element(inner.begin(), inner.begin() + std::ptrdiff_t(inner.size() * 2 / 5), inner.end());
    const double floor = inner[inner.size() * 2 / 5];
    std::vector<double> excess(kFft, 0.0);
    double total = 0.0;
    for (int i = from; i < to; ++i) { excess[std::size_t(i)] = std::max(0.0, smooth[std::size_t(i)] - floor); total += excess[std::size_t(i)]; }
    if (!(floor > 0.0) || total < 0.05 * floor * double(kFft)) return 0.0;   // nothing stands out of the noise
    // A signal worth measuring stands at least 2 dB over the floor somewhere. The SDR's own filter
    // ripple reaches 1.3 dB on a recording with no signal in it (a mis-pointed HRIT capture), and the
    // power test above alone took that ripple for a 1.1 MHz signal.
    const double peak = *std::max_element(smooth.begin() + from, smooth.begin() + to);
    if (peak < floor * std::pow(10.0, 0.2)) return 0.0;
    double acc = 0.0;
    int lo = -1, hi = -1;
    for (int i = from; i < to; ++i) {
        acc += excess[std::size_t(i)];
        if (lo < 0 && acc >= 0.1 * total) lo = i;
        if (hi < 0 && acc >= 0.9 * total) { hi = i; break; }
    }
    if (lo < 0 || hi < lo) return 0.0;
    return double(hi - lo + 1) * sampleRate / double(kFft);
}



}  // namespace nadir::iqfile
