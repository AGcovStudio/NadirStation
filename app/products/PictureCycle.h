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

#include <QImage>
#include <QString>

#include <vector>

namespace nadirstation::products {

using Line = nadirstation::svissr::Line;

// The running quick-look: a square canvas in the scan's own geometry, every received row placed at
// its real scan position, so the disk fills downward over an observation instead of being stretched
// over the rows that have arrived. Repaired and smoothed like the products it previews.
//
// `width` is the canvas edge in pixels; the full 9164-sample visible grid is downsampled into it.
QImage buildQuicklook(const std::vector<Line>& lines, int width = 480);

}  // namespace nadirstation::products
