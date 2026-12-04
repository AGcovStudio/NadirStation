// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// GK-2A LRIT: from assembled files to the disk and the products.
//
// The last part of the GK-2A chain that knew about GK-2A. The link (Viterbi, CADU, Reed-Solomon) and
// the file layer (LritFileAssembler) were already libraries; what stayed in the decoder was the part
// that decides where a file goes, which key decrypts it, how a strip lands on the disk, and when the
// observation is done. That is a product service, not a receive chain: it takes files and writes
// pictures, and it needs no window, no queue and no radio.
//
// The service holds the disk in memory while an observation is arriving, because eight strips of ten
// is the normal case and a half-written PNG is worse than none. `submit()` returns what the host
// should show -- a preview line or a finished product list -- so the caller keeps the emitting and
// this stays testable without a QObject.
//
// Not here, and deliberately: the demodulator (nadir_dsp), the frame and file layers
// (app/payload/gk2adecoder, gk2adatalink), the key file itself (the operator's, never shipped) and
// the carrier search, which is the application's because it moves the radio.

#include "gk2adatalink.h"
#include "gk2aproducts.h"

#include <QImage>
#include <QString>
#include <QStringList>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <vector>

namespace nadirstation::products {

class Gk2aLritCycle {
public:
    // What the host should show after a file was accepted. `completed` is set when the disk is
    // handed over; `previewPath` when the live picture grew.
    struct Update {
        QString stamp;
        QStringList products;
        QString previewPath;
        bool completed = false;
    };

    // outputRoot: where <root>/GK-2A/<stamp>/ goes. keyPath: the operator's key file, or empty.
    void configure(const QString& outputRoot, const QString& keyPath);
    Update submit(const nadirstation::gk2a::LritFile& file);
    // End of an observation: render and hand over whatever is complete. Called when the disk fills,
    // when the stamp changes, and when the reception stops.
    Update finish(bool final);
    void reset();

    // One line per decision, the same lines the decoder used to write.
    std::function<void(const QString&)> log;

    quint64 filesWritten() const { return files_; }
    int stripsAssembled() const { return int(strips_.size()); }
    int stripsExpected() const { return pendingExpected_; }

private:
    void writeAdditional(const nadirstation::gk2a::LritFile& file, const std::vector<std::uint8_t>& payload,
                         const QString& rawPath, const QString& keyName);
    void note(const QString& line) const {
        if (log) log(line);
    }

    QString outputRoot_;
    QString keyPath_;
    std::map<int, std::array<std::uint8_t, 8>> keys_;
    bool keysLoaded_ = false;

    QImage disk_;
    nadirstation::gk2a::Calibration calibration_;
    nadirstation::gk2a::LritNavigation navigation_;
    QString observationDir_;
    QString activeStamp_;
    std::set<int> strips_;
    QString pendingReady_;
    int pendingExpected_ = 0;
    quint64 files_ = 0;
};

}  // namespace nadirstation::products
