// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The running quick-look, moved out of the decoder unchanged.
//
// FY-2 scans north to south, so a partial observation is the top of the disk: the rows that arrived
// belong at their own scan positions, and the rows still to come stay black. Stretching what arrived
// over the whole canvas would show a squeezed image that jumps every time a row lands.

#include "PictureCycle.h"

#include "imageproducts.h"

#include <QDir>
#include <QFile>
#include <QImageWriter>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "runtime_logger.h"

#include <algorithm>
#include <future>
#include <cmath>
#include <cstddef>

namespace nadirstation::products {

using nadirstation::svissr::SVISSR_IR_SAMPLES;
using nadirstation::svissr::SVISSR_SCAN_LINES;
using nadirstation::svissr::SVISSR_VIS_SAMPLES;
using nadirstation::svissr::MAX_SECTOR_FILLER_ERRORS;
using nadirstation::svissr::MAX_SECTOR_ID_BIT_ERRORS;
using nadirstation::svissr::MIN_TRUSTED_SECTORS;

namespace {

// PNG for the product set: quality 80, which is what these files have always been written at. They
// are pictures of data, not archive copies -- a lossless write produced 2.2 s files for no visible
// gain.
bool savePng(const QImage& image, const QString& path) {
    QImageWriter writer(path, "png");
    writer.setQuality(80);
    return writer.write(image);
}

}  // namespace


QImage buildQuicklook(const std::vector<Line>& lines, int width) {
    if (lines.empty() || width < 16) return {};
    const int size = width;

    QImage preview(size, size, QImage::Format_Grayscale8);
    preview.fill(0);
    const double diskCenter = (size - 1) * 0.5;
    const double diskRadius = size * 0.5;
    for (int py = 0; py < size; ++py) {
        const double normalizedY = (py - diskCenter) / diskRadius;
        if (std::abs(normalizedY) > 1.0) continue;
        const int halfWidth = static_cast<int>(std::floor(diskRadius *
            std::sqrt(std::max(0.0, 1.0 - normalizedY * normalizedY))));
        const int left = std::max(0, static_cast<int>(std::ceil(diskCenter - halfWidth)));
        const int right = std::min(size - 1, static_cast<int>(std::floor(diskCenter + halfWidth)));

        // Map the square preview to the complete 4x VIS scan-line grid. Unreceived future rows stay
        // black instead of being stretched over the current image.
        const int visLine = static_cast<int>(std::lround(
            static_cast<double>(py) * (nadirstation::svissr::SVISSR_VIS_SAMPLES - 1) / (size - 1)));
        const int wantedLine = visLine / 4 + 1;
        const int sensor = visLine % 4;
        auto it = std::lower_bound(lines.begin(), lines.end(), wantedLine,
            [](const Line& line, int number) { return line.lineNumber < number; });
        if (it == lines.end()) {
            if (lines.empty()) continue;
            --it;
        } else if (it != lines.begin()) {
            const auto previous = std::prev(it);
            if (std::abs(previous->lineNumber - wantedLine) <= std::abs(it->lineNumber - wantedLine))
                it = previous;
        }
        // A row that is not within a few lines of the wanted one is a hole, not a substitute: leave
        // it black rather than smear a neighbour across it.
        if (std::abs(it->lineNumber - wantedLine) > 8) continue;
        const auto& vis = it->vis[static_cast<std::size_t>(sensor)];
        const int visSize = static_cast<int>(vis.size());
        if (visSize <= 0) continue;
        uchar* row = preview.scanLine(py);
        for (int x = left; x <= right; ++x) {
            const int srcX = std::clamp(static_cast<int>((static_cast<double>(x) / size) * visSize), 0, visSize - 1);
            row[x] = static_cast<uchar>((vis[static_cast<std::size_t>(srcX)] * 255u) / 63u);
        }
    }

    preview = repairMissingLines(preview, 8);
    return medianBlurPreservingFormat(preview, 3);
}

PictureCycle::PictureCycle(const FinalRequest& request)
    : recentLines_(request.lines),
      sessionDir_(request.directory),
      spacecraft_(request.spacecraft),
      sourceLabel_(request.source),
      sampleRate_(request.sampleRate),
      calibrationBlock_(request.calibration.block),
      calibrationGroupsSeen_(request.calibration.groupsSeen),
      calibrationLutReady_(request.calibration.lutReady),
      calibrationLuts_(request.calibration.luts),
      calibrationSource_(request.calibration.source) {}

FinalResult PictureCycle::runFinal() {
    FinalResult result;
    if (recentLines_.empty()) return result;
    const int minLine = recentLines_.front().lineNumber;
    const int maxLine = recentLines_.back().lineNumber;
    try {
        // For a partial observation, crop vertically to the received line span.
        // For a complete scan the output remains the full 2291-line product.
        const int irWidth = SVISSR_IR_SAMPLES;
        const int irHeight = (maxLine >= SVISSR_SCAN_LINES && minLine == 1)
            ? SVISSR_SCAN_LINES : std::max(1, maxLine - minLine + 1);
        constexpr int calibrationImageHeight = SVISSR_SCAN_LINES;
        const int visWidth = SVISSR_VIS_SAMPLES;
        const int visHeight = irHeight * 4;
        int restoredScanLines = 0;

        QImage vis(visWidth, visHeight, QImage::Format_Grayscale8);
        QImage ir1(irWidth, irHeight, QImage::Format_Grayscale8);
        QImage ir2(irWidth, irHeight, QImage::Format_Grayscale8);
        QImage ir3(irWidth, irHeight, QImage::Format_Grayscale8);
        QImage ir4(irWidth, irHeight, QImage::Format_Grayscale8);
        std::array<QImage, 4> irCounts10;
        for (auto& counts : irCounts10) {
            // Radiometric count rasters always retain the native scan-line
            // coordinate system, including for partial captures. This keeps
            // later geostationary/equirectangular projection from treating a
            // cropped line N as if it were full-disk line 1.
            counts = QImage(irWidth, calibrationImageHeight, QImage::Format_Grayscale16);
            counts.fill(65535);
        }
        vis.fill(0); ir1.fill(0); ir2.fill(0); ir3.fill(0); ir4.fill(0);

        for (const auto& line : recentLines_) {
            const int y = (irHeight == SVISSR_SCAN_LINES) ? line.lineNumber - 1 : line.lineNumber - minLine;
            if (y < 0 || y >= irHeight) continue;
            // Writing grayscale pixels through QImage::setPixel performs format
            // checks and conversion for every sample. A full-disk finalize does
            // that millions of times and can make End Decode look hung. These
            // images are Format_Grayscale8, so fill their row buffers directly.
            uchar* irRows[4] = {ir1.scanLine(y), ir2.scanLine(y), ir3.scanLine(y), ir4.scanLine(y)};
            const int countY = line.lineNumber - 1;
            if (countY < 0 || countY >= calibrationImageHeight) continue;
            for (int channel = 0; channel < 4; ++channel) {
                const auto& samples = line.ir[channel];
                const int count = std::min(irWidth, static_cast<int>(samples.size()));
                auto* rawCounts = reinterpret_cast<quint16*>(irCounts10[static_cast<std::size_t>(channel)].scanLine(countY));
                for (int x = 0; x < count; ++x) {
                    if (line.irValid[static_cast<std::size_t>(channel)]) {
                        rawCounts[x] = samples[x];
                        irRows[channel][x] = static_cast<uchar>((samples[x] * 255u) / 1023u);
                    } else {
                        rawCounts[x] = 65535;
                        irRows[channel][x] = 0;
                    }
                }
            }
            const int visY = y * 4;
            for (int sensor = 0; sensor < 4; ++sensor) {
                if (visY + sensor >= visHeight) continue;
                uchar* row = vis.scanLine(visY + sensor);
                const auto& samples = line.vis[sensor];
                const int count = std::min(visWidth, static_cast<int>(samples.size()));
                for (int x = 0; x < count; ++x)
                    row[x] = static_cast<uchar>((samples[x] * 255u) / 63u);
            }
        }
        finalizedIrCounts10_ = irCounts10;

        // Row repair runs first, on the lines as received: a scan line that arrived blank or full of
        // impulse noise is rebuilt from good neighbours, and the lines that never arrived (still
        // blank here) are rebuilt in the same pass when the gap is short. Only then does the longer
        // gap fill below look for the nearest rows that are actually good.
        std::atomic<int> repairedBlankRows{0};
        std::atomic<int> repairedImpulsePixels{0};
        // The 10-bit count rasters feed every temperature product, so the rows the repair rebuilt in
        // the 8-bit picture are rebuilt in the counts too (linear blend of the nearest good rows).
        const int countRowOffset = (irHeight == SVISSR_SCAN_LINES) ? 0 : minLine - 1;
        auto repairSavedChannel = [&](QImage& channel, int maxGapRows, QImage* counts = nullptr) {
            int blankRows = 0;
            int impulsePixels = 0;
            int noisyRows = 0;
            const QImage before = counts ? channel : QImage();
            channel = nadirstation::products::repairMissingLines(channel, maxGapRows, &blankRows, true, &noisyRows);
            if (counts && !before.isNull() && before.size() == channel.size() && counts->width() == channel.width()) {
                const int h = channel.height(), w = channel.width();
                std::vector<uint8_t> bad(static_cast<std::size_t>(h), 0);
                for (int y = 0; y < h; ++y) {
                    const uchar* a = before.constScanLine(y);
                    const uchar* b = channel.constScanLine(y);
                    int changed = 0;
                    for (int x = 0; x < w; x += 4) changed += std::abs(int(a[x]) - int(b[x])) > 12;
                    bad[static_cast<std::size_t>(y)] = changed * 4 * 100 >= w * 25;
                }
                const int reach = 3 * maxGapRows;
                int rebuiltCounts = 0;
                for (int y = 0; y < h;) {
                    if (!bad[static_cast<std::size_t>(y)]) { ++y; continue; }
                    int y2 = y;
                    while (y2 + 1 < h && bad[static_cast<std::size_t>(y2 + 1)]) ++y2;
                    const int cy0 = y - 1 + countRowOffset, cy1 = y2 + 1 + countRowOffset;
                    if (y2 - y + 1 <= reach && y >= 1 && y2 + 1 < h && cy0 >= 0 && cy1 < counts->height()) {
                        const auto* top = reinterpret_cast<const quint16*>(counts->constScanLine(cy0));
                        const auto* bot = reinterpret_cast<const quint16*>(counts->constScanLine(cy1));
                        const uchar* chTop = channel.constScanLine(y - 1);
                        const uchar* chBot = channel.constScanLine(y2 + 1);
                        for (int yy = y; yy <= y2; ++yy) {
                            const float t = float(yy - (y - 1)) / float(cy1 - cy0);
                            auto* dst = reinterpret_cast<quint16*>(counts->scanLine(yy + countRowOffset));
                            const uchar* chRow = channel.constScanLine(yy);
                            for (int x = 0; x < w; ++x) {
                                if (top[x] > 1023 || bot[x] > 1023) { dst[x] = 65535; continue; }
                                // Linear blend of the good rows, plus what the 8-bit rebuild added to its own
                                // linear blend (edge shifts, mirrored texture, grain), in counts: the 8-bit
                                // value is counts * 255 / 1023.
                                const float linear8 = (1.0f - t) * chTop[x] + t * chBot[x];
                                const float v = (1.0f - t) * top[x] + t * bot[x] + (chRow[x] - linear8) * (1023.0f / 255.0f);
                                dst[x] = static_cast<quint16>(std::clamp(static_cast<int>(std::lround(v)), 0, 1023));
                            }
                            ++rebuiltCounts;
                        }
                    }
                    y = y2 + 1;
                }
                if (rebuiltCounts > 0)
                    nadirstation::log::write(QStringLiteral("line repair: %1 rows of 10-bit counts rebuilt").arg(rebuiltCounts));
            }
            if (noisyRows > 0)
                nadirstation::log::write(QStringLiteral("line repair: %1 noisy rows removed and rebuilt (%2 rows rebuilt in all)")
                                             .arg(noisyRows).arg(blankRows));
            channel = nadirstation::products::medianBlur(channel, 3, &impulsePixels);
            repairedBlankRows += blankRows;
            repairedImpulsePixels += impulsePixels;
        };
        // VIS has four rows a scan line: 16 rows is the same four-line limit as the IR channels.
        // NADIR_RAW_ROWS=1 leaves every row as received, for looking at what the repair is working on.
        const bool rawRows = qEnvironmentVariableIsSet("NADIR_RAW_ROWS");
        if (!rawRows) {
            // The five channels are independent (each its own picture and count raster; the
            // totals are atomic, the log is locked), so they are repaired at the same time: this
            // step alone took about 12 s at the end of an FY-2H image, most of it VIS.
            auto visJob = std::async(std::launch::async, [&] { repairSavedChannel(vis, 16); });
            auto ir1Job = std::async(std::launch::async, [&] { repairSavedChannel(ir1, 4, &irCounts10[0]); });
            auto ir2Job = std::async(std::launch::async, [&] { repairSavedChannel(ir2, 4, &irCounts10[1]); });
            repairSavedChannel(ir3, 4, &irCounts10[2]);
            repairSavedChannel(ir4, 4, &irCounts10[3]);
            visJob.get(); ir1Job.get(); ir2Job.get();
            finalizedIrCounts10_ = irCounts10;
        }

        // Missing scan lines are filled at image assembly time
        // rather than discarding the whole observation. For a
        // complete 1..2291 span, reconstruct every absent line by averaging the
        // nearest valid line above and below (or copying the single available
        // neighbour at an edge). This affects only the final image, not raw data.
        // A partial observation gets the same treatment for short gaps (up to four lines) inside
        // its received span; longer gaps stay black rather than being smeared over.
        const bool fullSpan = irHeight == SVISSR_SCAN_LINES;
        constexpr int kPartialFillMaxLines = 4;
        {
            std::vector<const Line*> byLine(static_cast<std::size_t>(SVISSR_SCAN_LINES + 1), nullptr);
            for (const auto& line : recentLines_) {
                if (line.lineNumber >= 1 && line.lineNumber <= SVISSR_SCAN_LINES)
                    byLine[static_cast<std::size_t>(line.lineNumber)] = &line;
            }
            // A lost scan line is rebuilt from the nearest good lines above and below, weighted by
            // distance, with matching structure along the row and the grain of the lines beside it
            // (see rebuildRowEdgeAware): a plain average of the two is what made the filled lines
            // read as smooth bands.
            auto blendGray = [](QImage& img, int y, const QImage& a, int ya, const QImage& b, int yb, int h, float t) {
                Q_UNUSED(a); Q_UNUSED(b);
                if (y < 0 || y >= h || ya < 0 || yb < 0 || ya >= h || yb >= h) return;
                nadirstation::products::rebuildRowEdgeAware(img, y, ya, yb, t);
            };

            const int firstLine = fullSpan ? 1 : minLine;
            const int lastLine = fullSpan ? SVISSR_SCAN_LINES : maxLine;
            const int rowOf0 = fullSpan ? 1 : minLine;   // image row = line - rowOf0
            for (int lineNo = firstLine; lineNo <= lastLine; ++lineNo) {
                if (rawRows || byLine[static_cast<std::size_t>(lineNo)] != nullptr) continue;
                int up = lineNo - 1;
                while (up >= firstLine && byLine[static_cast<std::size_t>(up)] == nullptr) --up;
                int dn = lineNo + 1;
                while (dn <= lastLine && byLine[static_cast<std::size_t>(dn)] == nullptr) ++dn;
                if (up < firstLine && dn > lastLine) continue;
                if (!fullSpan && (up < firstLine || dn > lastLine || dn - up - 1 > kPartialFillMaxLines)) continue;

                const int y = lineNo - rowOf0;
                if (up >= firstLine && dn <= lastLine) {
                    const int ya = up - rowOf0, yb = dn - rowOf0;
                    const float t = static_cast<float>(lineNo - up) / static_cast<float>(dn - up);
                    blendGray(ir1, y, ir1, ya, ir1, yb, irHeight, t);
                    blendGray(ir2, y, ir2, ya, ir2, yb, irHeight, t);
                    blendGray(ir3, y, ir3, ya, ir3, yb, irHeight, t);
                    blendGray(ir4, y, ir4, ya, ir4, yb, irHeight, t);
                    for (int sidx = 0; sidx < 4; ++sidx) {
                        const int vy = y * 4 + sidx;
                        const int va = ya * 4 + sidx, vb = yb * 4 + sidx;
                        blendGray(vis, vy, vis, va, vis, vb, visHeight, t);
                    }
                } else {
                    const int srcY = (up >= firstLine ? up : dn) - rowOf0;
                    auto copyRow = [](QImage& img, int dstY, int srcY) {
                        if (dstY == srcY || dstY < 0 || srcY < 0 || dstY >= img.height() || srcY >= img.height()) return;
                        const int bytes = static_cast<int>(std::min(img.bytesPerLine(), static_cast<qsizetype>(img.width())));
                        std::copy(img.constScanLine(srcY), img.constScanLine(srcY) + bytes, img.scanLine(dstY));
                    };
                    copyRow(ir1, y, srcY);
                    copyRow(ir2, y, srcY);
                    copyRow(ir3, y, srcY);
                    copyRow(ir4, y, srcY);
                    const int dstV = y * 4;
                    const int srcV = srcY * 4;
                    for (int sidx = 0; sidx < 4; ++sidx) copyRow(vis, dstV + sidx, srcV + sidx);
                }
                ++restoredScanLines;
            }
        }

        QDir dir(sessionDir_);
        dir.mkpath(".");
        const QString p1 = dir.filePath("CH1_VIS.png");
        const QString p2 = dir.filePath("CH2_IR4.png");
        const QString p3 = dir.filePath("CH3_IR3.png");
        const QString p4 = dir.filePath("CH4_IR1.png");
        const QString p5 = dir.filePath("CH5_IR2.png");
        if (!savePng(vis, p1) || !savePng(ir4, p2) || !savePng(ir3, p3) ||
            !savePng(ir1, p4) || !savePng(ir2, p5)) {
            result.messages.append(QStringLiteral("Cannot save the FY-2G products: %1").arg(dir.absolutePath()));
            return result;
        }

        QImage ie = nadirstation::products::irEnhancement(ir1, ir3);
        ie = nadirstation::products::repairMissingLines(ie, 8);
        ie = nadirstation::products::medianBlurPreservingFormat(ie, 3);
        const QString p7 = dir.filePath("IR_Enhanced.png");
        savePng(ie, p7);

        // A full FY-2G disk is complete only when the actual reported line
        // numbering spans the documented 1..2291 scan range.  The normal
        // products above are still written for partial observations, while
        // a second set with GLOBAL_ prefixes is emitted only for a complete
        // disk so it is unambiguous in downstream processing.
        const bool fullDisk = hasCompleteDiskCoverage();

        QList<QString> paths{p1, p2, p3, p4, p5, p7};
        const std::array<QString, 4> thermalNames{
            QStringLiteral("CH4_IR1_TBB_0p01K.png"), QStringLiteral("CH5_IR2_TBB_0p01K.png"),
            QStringLiteral("CH3_IR3_TBB_0p01K.png"), QStringLiteral("CH2_IR4_TBB_0p01K.png")};
        const std::array<QString, 4> thermalDisplayNames{
            QStringLiteral("CH4_IR1_TBB_Enhanced.png"), QStringLiteral("CH5_IR2_TBB_Enhanced.png"),
            QStringLiteral("CH3_IR3_TBB_Enhanced.png"), QStringLiteral("CH2_IR4_TBB_Enhanced.png")};
        if (calibrationLutReady_) {
            for (int channel = 0; channel < 4; ++channel) {
                QImage tbb(irWidth, calibrationImageHeight, QImage::Format_Grayscale16);
                QImage display(irWidth, calibrationImageHeight, QImage::Format_Grayscale8);
                tbb.fill(0);
                display.fill(0);
                const auto& lut = calibrationLuts_[static_cast<std::size_t>(channel + 1)];
                for (int y = 0; y < calibrationImageHeight; ++y) {
                    const auto* counts = reinterpret_cast<const quint16*>(irCounts10[static_cast<std::size_t>(channel)].constScanLine(y));
                    auto* kelvinHundredths = reinterpret_cast<quint16*>(tbb.scanLine(y));
                    uchar* shown = display.scanLine(y);
                    for (int x = 0; x < irWidth; ++x) {
                        const int dn = counts[x];
                        if (dn >= lut.size()) continue;
                        const float temperatureK = lut[dn];
                        if (!std::isfinite(temperatureK) || temperatureK < 100.0f || temperatureK > 500.0f) continue;
                        kelvinHundredths[x] = static_cast<quint16>(qRound(temperatureK * 100.0f));
                        // Cold cloud tops render bright; warm surfaces render dark.
                        shown[x] = static_cast<uchar>(qBound(0,
                            qRound((330.0f - temperatureK) * 255.0f / 150.0f), 255));
                    }
                }
                tbb = nadirstation::products::repairMissingLinesMedian(tbb, 2);
                // These in-memory calibration rasters use 0 as the
                // unfilled-pixel sentinel; keep that convention explicit.
                tbb = nadirstation::products::medianBlurPreservingFormat(tbb, 3, nullptr, false, 0);
                display = nadirstation::products::repairMissingLines(display, 8);
                display = nadirstation::products::medianBlurPreservingFormat(display, 3);
                const QString numericPath = dir.filePath(thermalNames[static_cast<std::size_t>(channel)]);
                const QString displayPath = dir.filePath(thermalDisplayNames[static_cast<std::size_t>(channel)]);
                if (savePng(tbb, numericPath)) paths.append(numericPath);
                if (savePng(display, displayPath)) paths.append(displayPath);
                if (channel == 0) {
                    const QString colorPath = dir.filePath(QStringLiteral("CH4_IR1_Longwave_ColorEnhanced.png"));
                    const QImage color = nadirstation::products::longwaveIrColorEnhancement(tbb);
                    if (savePng(color, colorPath)) paths.append(colorPath);
                }
            }

            // Preserve the majority-assembled calibration payload and the LUT
            // values used to generate the temperature rasters.
            QFile rawCalibration(dir.filePath(QStringLiteral("FY2_Calibration2.bin")));
            if (rawCalibration.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                rawCalibration.write(calibrationBlock_);
                rawCalibration.close();
            }
            QJsonObject calibrationJson;
            calibrationJson[QStringLiteral("format")] = QStringLiteral("FY-2 S-VISSR Calibration-2 layout");
            calibrationJson[QStringLiteral("groups_received")] = calibrationGroupsSeen_;
            calibrationJson[QStringLiteral("table_source")] = calibrationSource_;
            calibrationJson[QStringLiteral("groups_expected")] = 25;
            calibrationJson[QStringLiteral("repeat_policy")] = QStringLiteral("DOC ID/filler-accepted groups; bitwise majority across observed repeat IDs");
            calibrationJson[QStringLiteral("infrared_unit")] = QStringLiteral("K");
            calibrationJson[QStringLiteral("infrared_lut_order")] = QJsonArray{
                QStringLiteral("IR1 / CH4"), QStringLiteral("IR2 / CH5"),
                QStringLiteral("IR3 / CH3"), QStringLiteral("IR4 / CH2")};
            calibrationJson[QStringLiteral("raw_block_file")] = QStringLiteral("FY2_Calibration2.bin");
            QJsonArray lutJson;
            for (const auto& lut : calibrationLuts_) {
                QJsonArray channelLut;
                for (const float value : lut) channelLut.append(value);
                lutJson.append(channelLut);
            }
            calibrationJson[QStringLiteral("luts_vis_ir1_ir2_ir3_ir4")] = lutJson;
            QFile calibrationSidecar(dir.filePath(QStringLiteral("FY2_RadiometricCalibration.json")));
            if (calibrationSidecar.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
                calibrationSidecar.write(QJsonDocument(calibrationJson).toJson(QJsonDocument::Indented));
                calibrationSidecar.close();
            }
        }
        QImage falseColour;
        QString falseColourPath;
        // FalseColor: SatDump's legacy S-VISSR false colour. The visible channel and IR4 (3.75 um) go
        // through the S-VISSR colour table, lut(ch2, 1-ch1), and the table colour is written as it is.
        // Like SatDump it is made for every scene, night ones included.
        {
            QString geographyReport;
            falseColour = nadirstation::products::falseColor(vis, ir4, ir1, nullptr, &geographyReport);
            if (!falseColour.isNull()) {
                nadirstation::log::write(QStringLiteral("FalseColor: %1").arg(geographyReport));
                const QString pf = dir.filePath("FalseColor.png");
                if (savePng(falseColour, pf)) falseColourPath = pf;
            } else {
                nadirstation::log::write(QStringLiteral("FalseColor skipped: colour table resources/fy2/svissr/lut.png not found"));
            }
        }

        if (!falseColourPath.isEmpty()) paths.append(falseColourPath);
        if (fullDisk) {
            const QString g2 = dir.filePath("GLOBAL_CH2_IR4.png");
            const QString g3 = dir.filePath("GLOBAL_CH3_IR3.png");
            const QString g4 = dir.filePath("GLOBAL_CH4_IR1.png");
            const QString g5 = dir.filePath("GLOBAL_CH5_IR2.png");
            const QString g7 = dir.filePath("GLOBAL_IR_Enhanced.png");
            savePng(ir4, g2);
            savePng(ir3, g3);
            savePng(ir1, g4);
            savePng(ir2, g5);
            savePng(ie, g7);
            paths.append(g2); paths.append(g3); paths.append(g4);
            paths.append(g5); paths.append(g7);
            if (!falseColour.isNull()) {
                const QString gf = dir.filePath("GLOBAL_FalseColor.png");
                if (savePng(falseColour, gf)) paths.append(gf);
            }
            QFile marker(dir.filePath("FULL_DISK_READY.txt"));
            if (marker.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
                marker.write("FY-2G S-VISSR full-disk assembly complete\n");
                marker.write("Reported scan lines: 1..2291\n");
                marker.write("GLOBAL_* non-VIS products contain the complete assembled disk; CH1_VIS.png is already full size.\n");
                marker.close();
            }
            nadirstation::log::write(QStringLiteral("FULL DISK COMPLETE: 1..%1, GLOBAL products saved").arg(SVISSR_SCAN_LINES));
        }

        result.maxLine = maxLine;
        const QString timestamp = QDateTime::currentDateTimeUtc().toString("yyyy-MM-dd HH:mm:ss");
        const QString manifest = writeSessionManifest(fullDisk, paths, minLine, maxLine,
            restoredScanLines, repairedBlankRows, repairedImpulsePixels);
        if (!manifest.isEmpty()) nadirstation::log::write(QStringLiteral("session manifest saved=%1").arg(manifest));
        result.finalized = true;
        nadirstation::log::write(QStringLiteral("final products saved, emitting imageReady fullDisk=%1").arg(fullDisk));
        result.paths = paths;
        result.timestamp = timestamp;
        result.completed = true;
        result.messages.append(fullDisk
            ? QStringLiteral("FY-2G full disk complete: %1 → GLOBAL_* products, loaded into the viewer").arg(dir.absolutePath())
            : QStringLiteral("FY-2G image saved and loaded into the viewer: %1 (lines %2-%3)")
                .arg(dir.absolutePath()).arg(minLine).arg(maxLine));
    } catch (const std::exception& e) {
        nadirstation::log::write(QStringLiteral("decoder exception: %1").arg(QString::fromUtf8(e.what())));
        result.messages.append(QStringLiteral("FY-2G final image failed: %1").arg(QString::fromUtf8(e.what())));
    } catch (...) {
        result.messages.append(QStringLiteral("FY-2G final image: unknown exception."));
    }
    result.irCounts10 = finalizedIrCounts10_;
    return result;
}

bool hasCompleteDiskCoverage(const std::vector<Line>& lines) {
    if (lines.empty()) return false;
    std::vector<bool> docLines(static_cast<std::size_t>(SVISSR_SCAN_LINES + 1), false);
    for (const auto& line : lines) {
        if (line.documentCounterValid && line.reportedDocLineNumber >= 1 &&
            line.reportedDocLineNumber <= SVISSR_SCAN_LINES)
            docLines[static_cast<std::size_t>(line.reportedDocLineNumber)] = true;
    }
    int docLineCount = 0;
    for (int line = 1; line <= SVISSR_SCAN_LINES; ++line)
        if (docLines[static_cast<std::size_t>(line)]) ++docLineCount;
    return docLines[1] && docLines[static_cast<std::size_t>(SVISSR_SCAN_LINES)] &&
        docLineCount >= (SVISSR_SCAN_LINES * 9) / 10;
}

bool PictureCycle::hasCompleteDiskCoverage() const { return products::hasCompleteDiskCoverage(recentLines_); }

QString PictureCycle::writeSessionManifest(bool fullDisk, const QList<QString>& paths, int minLine, int maxLine,
                                         int restoredScanLines, int repairedBlankRows,
                                         int repairedImpulsePixels) const {
    if (sessionDir_.isEmpty()) return {};
    int crcGoodCount = 0;
    int crcTotalCount = 0;
    int correctedBitCount = 0;
    int estimatedLineCount = 0;
    for (const auto& line : recentLines_) {
        crcGoodCount += line.crcGood;
        crcTotalCount += line.crcTotal;
        correctedBitCount += line.crcCorrected;
        estimatedLineCount += line.lineNumberEstimated ? 1 : 0;
    }
    QJsonObject root;
    root["format"] = QStringLiteral("NadirStation-Session-1");
    const QString spacecraft = spacecraftFolder();
    root["satellite"] = spacecraft;
    root["instrument"] = spacecraft == QStringLiteral("FY-2H")
        ? QStringLiteral("FY-2H S-VISSR")
        : (spacecraft == QStringLiteral("GK-2A")
            ? QStringLiteral("GK-2A AMI") : QStringLiteral("FY-2G S-VISSR"));
    root["created_utc"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    if (spacecraft != QStringLiteral("GK-2A")) {
        QJsonArray scanLineTimes;
        QDateTime firstLineTime, lastLineTime;
        for (const auto& line : recentLines_) {
            if (!line.time.isValid()) continue;
            if (!firstLineTime.isValid() || line.time < firstLineTime) firstLineTime = line.time;
            if (!lastLineTime.isValid() || line.time > lastLineTime) lastLineTime = line.time;
            QJsonObject row;
            row["scan_line_number"] = line.lineNumber;
            row["source_row_zero_based"] = line.lineNumber - 1;
            row["line_time_utc"] = line.time.toUTC().toString(Qt::ISODateWithMs);
            row["line_number_estimated"] = line.lineNumberEstimated;
            if (line.documentCounterValid)
                row["reported_doc_line_number"] = line.reportedDocLineNumber;
            else
                row["reported_doc_line_number"] = QJsonValue(QJsonValue::Null);
            scanLineTimes.append(row);
        }
        root["observation_start_utc"] = firstLineTime.isValid()
            ? QJsonValue(firstLineTime.toUTC().toString(Qt::ISODateWithMs))
            : QJsonValue(QJsonValue::Null);
        root["observation_end_utc"] = lastLineTime.isValid()
            ? QJsonValue(lastLineTime.toUTC().toString(Qt::ISODateWithMs))
            : QJsonValue(QJsonValue::Null);
        root["scan_line_time_basis"] = QStringLiteral(
            "Per-scan-line UTC from the DOC S/C status block; each record is keyed by the finalized source scan-line number.");
        root["scan_line_times"] = scanLineTimes;
    }
    root["source"] = sourceLabel_;
    root["sample_rate_hz"] = sampleRate_;
    root["complete_disk"] = fullDisk;
    root["scan_lines_expected"] = SVISSR_SCAN_LINES;
    root["scan_line_min"] = minLine;
    root["scan_line_max"] = maxLine;
    root["scan_lines_received"] = static_cast<qint64>(recentLines_.size());
    root["doc_lines_estimated"] = estimatedLineCount;
    root["sector_crc_good"] = crcGoodCount;
    root["sector_crc_total"] = crcTotalCount;
    root["sector_crc_corrected_bits"] = correctedBitCount;
    root["sector_crc_policy"] = QStringLiteral("CRC-16/0x1021 over sector ID and byte-packed payload; non-byte-aligned payloads are zero-padded before CRC. CRC is an integrity metric. Payload acceptance allows sector-ID Hamming distance <= %1 and <= %2 errors in the 2048-bit zero filler; at least %3/12 sectors, including DOC, must meet these checks.")
        .arg(MAX_SECTOR_ID_BIT_ERRORS).arg(MAX_SECTOR_FILLER_ERRORS).arg(MIN_TRUSTED_SECTORS);
    QJsonObject radiometricCalibration;
    radiometricCalibration["ready"] = calibrationLutReady_;
    radiometricCalibration["groups_received"] = calibrationGroupsSeen_;
    radiometricCalibration["groups_expected"] = 25;
    radiometricCalibration["table_source"] = calibrationSource_.isEmpty()
        ? QStringLiteral("none") : calibrationSource_;
    radiometricCalibration["table_source_meaning"] = QStringLiteral(
        "live = all 25 DOC Calibration-2 groups received this observation; "
        "backup = a block validated in an earlier run and stored beside the session output; "
        "factory = the copy bundled with the station. The tables are instrument constants, so a "
        "fallback gives identical radiometry; it exists so a low-SNR pass that loses part of the "
        "telemetry stream can still produce brightness temperatures.");
    radiometricCalibration["source"] = QStringLiteral("DOC Calibration-2 groups with accepted ID/filler checks; repeated copies bit-majority combined and LUTs physically validated");
    radiometricCalibration["infrared_unit"] = QStringLiteral("K");
    radiometricCalibration["raw_counts_storage"] = QStringLiteral("decoded 10-bit counts are retained in memory only for TBB calibration; no Counts10 PNG products are written");
    radiometricCalibration["temperature_encoding"] = QStringLiteral("16-bit grayscale PNG, unsigned value = brightness temperature in 0.01 K; 0 means no data");
    if (calibrationLutReady_) {
        radiometricCalibration["raw_block_file"] = QStringLiteral("FY2_Calibration2.bin");
        radiometricCalibration["lut_file"] = QStringLiteral("FY2_RadiometricCalibration.json");
        radiometricCalibration["temperature_products"] = QStringLiteral("CH2/CH3/CH4/CH5 TBB, numeric and display-enhanced");
    } else {
        radiometricCalibration["note"] = QStringLiteral("No TBB is written unless all 25 Calibration-2 groups are collected and the decoded thermal LUTs pass physical-range checks.");
    }
    root["radiometric_calibration"] = radiometricCalibration;
    QJsonObject qualityRepair;
    qualityRepair["missing_scan_lines_interpolated"] = restoredScanLines;
    qualityRepair["additional_scanline_anomalies_interpolated"] = repairedBlankRows;
    qualityRepair["impulse_pixels_repaired"] = repairedImpulsePixels;
    qualityRepair["line_method"] = QStringLiteral("Interpolate near-blank rows (>=98% sampled zeros), clear row-wide anomalies (adjacent rows agree within 8 DN for >=90% of samples, median residual >=18 DN, >=75% same-sign residuals), and isolated stripes checked against rows two scans away (>=85% agreement, >=10 DN median residual); maximum gap 8 rows.");
    qualityRepair["impulse_method"] = QStringLiteral("3x3 Median Blur: replace every sample with the median of the center-inclusive 3x3 neighborhood (replicated borders).");
    qualityRepair["saved_channels"] = QStringLiteral("CH1_VIS and CH2-CH5 are saved after line and impulse repair; source telemetry bits remain unchanged in decoder memory.");
    qualityRepair["native_ir_counts"] = QStringLiteral("decoded 10-bit, inversion-corrected CH2-CH5 counts are retained in memory for calibration and are not emitted as PNG products.");
    root["quality_repair"] = qualityRepair;

    QJsonArray products;
    const QString base = QDir(sessionDir_).absolutePath();
    for (const QString& p : paths) {
        QJsonObject item;
        item["path"] = QDir(base).relativeFilePath(QFileInfo(p).absoluteFilePath());
        item["absolute_path"] = QFileInfo(p).absoluteFilePath();
        products.append(item);
    }
    root["products"] = products;

    QJsonObject dims;
    dims["ir_width"] = SVISSR_IR_SAMPLES;
    dims["vis_width"] = SVISSR_VIS_SAMPLES;
    dims["ir_height"] = (fullDisk ? SVISSR_SCAN_LINES : std::max(1, maxLine - minLine + 1));
    dims["vis_height"] = dims["ir_height"].toInt() * 4;
    root["dimensions"] = dims;

    const QString manifest = QDir(sessionDir_).filePath(QStringLiteral("FY2_Observation.json"));
    QFile out(manifest);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return {};
    out.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    out.close();
    return manifest;
}

}  // namespace nadirstation::products

