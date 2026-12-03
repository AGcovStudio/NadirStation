// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// The running quick-look, moved out of the decoder unchanged.
//
// FY-2 scans north to south, so a partial observation is the top of the disk: the rows that arrived
// belong at their own scan positions, and the rows still to come stay black. Stretching what arrived
// over the whole canvas would show a squeezed image that jumps every time a row lands.

#include "PictureCycle.h"

#include "imageproducts.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace nadirstation::products {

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

}  // namespace nadirstation::products
