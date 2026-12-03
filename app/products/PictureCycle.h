// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The S-VISSR picture: from decoded scan lines to the image the operator looks at.
//
// This is the piece that was never about the decoder -- it needs the lines, the satellite's scan
// geometry and the product helpers, not a receive queue. Pulling it out is what lets the FY-2 chain
// become a pipeline: a pipeline can hold the lines and ask for the picture, and the window only ever
// sees a file name.
//
// Both parts are pure in the direction that matters: they take lines in and hand images back. Where
// the file goes and what the page is told stay with the caller.

#include "SvissrLink.h"

#include <QByteArray>
#include <QImage>
#include <QList>
#include <QString>

#include <array>
#include <vector>

namespace nadirstation::products {

using Line = nadirstation::svissr::Line;

// True when the reported DOC line numbers span the documented 1..2291 range and cover at least nine
// tenths of it -- the definition of a complete disk that both the quick-look and the final pass use.
bool hasCompleteDiskCoverage(const std::vector<Line>& lines);

// The running quick-look: a square canvas in the scan's own geometry, every received row placed at
// its real scan position, so the disk fills downward over an observation instead of being stretched
// over the rows that have arrived. Repaired and smoothed like the products it previews.
//
// `width` is the canvas edge in pixels; the full 9164-sample visible grid is downsampled into it.
QImage buildQuicklook(const std::vector<Line>& lines, int width = 480);

// What the final pass needs to know that is not the picture itself: where to write, which spacecraft
// the folder belongs to, and the calibration tables assembled from the downlink's own telemetry.
struct Calibration {
    QByteArray block;
    int groupsSeen = 0;
    bool lutReady = false;
    QString source;
    std::array<QVector<float>, 5> luts{};   // VIS, IR1, IR2, IR3, IR4
};

struct FinalRequest {
    std::vector<Line> lines;
    QString directory;
    QString spacecraft;                 // "FY-2G" / "FY-2H", used for the folder and the manifest
    QString source;                     // what the samples came from
    double sampleRate = 0.0;
    Calibration calibration;
};

struct FinalResult {
    QList<QString> paths;               // every product written, in display order
    QString timestamp;
    QList<QString> messages;            // the status lines the page should show
    bool completed = false;             // products written and the observation finalized
    bool finalized = false;
    int maxLine = 0;
    // The count rasters are kept for a projection that may run later; they are not written as PNG.
    std::array<QImage, 4> irCounts10;
};

// The full-disk/partial-observation product set: line repair, five calibrated channels, the thermal
// products, the regional set, the manifest.
//
// Constructed from a request and run once. It keeps the decoder's member names inside, so the code
// that was moved here reads exactly as it did in place -- the point of the move is the boundary, not
// a rewrite of the products.
class PictureCycle {
public:
    explicit PictureCycle(const FinalRequest& request);
    FinalResult runFinal();

    // True when the reported DOC line numbers span the documented 1..2291 range and cover at least
    // nine tenths of it.
    bool hasCompleteDiskCoverage() const;

private:
    QString writeSessionManifest(bool fullDisk, const QList<QString>& paths, int minLine, int maxLine,
                                 int restoredScanLines, int repairedBlankRows,
                                 int repairedImpulsePixels) const;
    QString spacecraftFolder() const { return spacecraft_; }

    std::vector<Line> recentLines_;
    QString sessionDir_;
    QString spacecraft_;
    QString sourceLabel_;
    double sampleRate_ = 0.0;
    QByteArray calibrationBlock_;
    int calibrationGroupsSeen_ = 0;
    bool calibrationLutReady_ = false;
    std::array<QVector<float>, 5> calibrationLuts_{};
    QString calibrationSource_;
    std::array<QImage, 4> finalizedIrCounts10_{};
};

}  // namespace nadirstation::products
