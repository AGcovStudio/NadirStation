// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The FY-2 S-VISSR receiver above the demodulator: recovered bits in, scan lines and products out.
//
// This is everything between "the deframer has a candidate frame" and "the disk was written":
// the twelve-sector bit-level parse with its CRC correction, the BCD line counter and the DOC
// continuity rules, the Calibration-2 tables, the Picture Flag bookkeeping, the strip/disc
// assembly and the final product cycle. It is one class for the same reason the GK-2A link is:
// those pieces share one notion of where the observation is, and two owners would disagree.
//
// The class does not own a QObject and does not touch a window. Everything a page used to learn
// through a signal leaves through Sink, so the application's chain and a pipeline plugin can drive
// the same code and produce the same products.

#include "SvissrLink.h"

#include <QByteArray>
#include <QDateTime>
#include <QImage>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

namespace nadirstation::svissr {

class Receiver {
public:
    // What a page used to receive as a signal, now a callback. Each one is optional: a caller that
    // does not show a DOC page simply leaves the corresponding callback empty.
    struct Sink {
        std::function<void(const QString&)> log;      // the run log
        std::function<void(const QString&)> status;   // the status bar
        std::function<void(const QString&, const std::uint8_t*, qsizetype)> archiveFrame;

        std::function<void(const QByteArray&)> telemetry;
        std::function<void(const QByteArray&, bool)> docPayload;
        std::function<void(int id, double longitude, int confirmations, bool confirmed)> identity;
        std::function<void(const QByteArray&)> orbitAttitude;
        std::function<void(int revision, int groups)> manamProgress;
        std::function<void(int revision, const QByteArray& schedule)> manamComplete;
        std::function<void()> manamReset;
        std::function<void(const QByteArray&)> calibration;
        std::function<void()> calibrationReset;

        // Creates <root>/<spacecraft>/<UTC stamp>/ and returns it. The application makes it at the
        // moment the observation starts, so a session that never produces a frame leaves no folder.
        std::function<QString()> beginSession;
    };

    struct Update {
        bool accepted = false;
        QString detail;
        int lock = 0;
        // A refreshed quicklook while the observation is still arriving.
        QString previewStamp;
        QStringList previewPaths;
        // A finished observation: its products, ready to be shown.
        QString productsStamp;
        QStringList productsPaths;
        int goodFrames = 0;
        int badFrames = 0;
    };

    Sink sink;

    void configure(const QString& outputRoot, const QString& spacecraft, const QString& source,
                   double sampleRate);
    void reset();

    // One block of recovered bits from the deframer's input. `soft` may be null: it only selects
    // the iterative re-decode of sectors whose filler is too dirty for the hard path.
    Update submit(const std::vector<std::uint8_t>& bits, const std::vector<std::uint8_t>& reliability,
                  const std::vector<float>* soft, qint64 nowMs);

    // The reception ended. `finalPass` also closes the observation in progress.
    Update finish(bool finalPass);

    bool observationFinalized() const { return observationFinalized_; }
    bool pictureActive() const { return pictureCycleActive_; }
    bool frameLocked() const { return frameLocker_[0].locked(); }
    int goodFrames() const { return goodFrames_; }
    int badFrames() const { return badFrames_; }
    int lock() const { return lock_; }
    const std::array<QImage, 4>& irCounts10() const { return finalizedIrCounts10_; }
    const std::array<QVector<float>, 5>& calibrationLuts() const { return calibrationLuts_; }
    bool calibrationReady() const { return calibrationLutReady_; }
    QString calibrationSource() const { return calibrationSource_; }
    int calibrationGroups() const { return calibrationGroupsSeen_; }
    int manamGroups() const { return manamGroupCount_; }
    int orbitGroups() const { return orbitAttitudeGroupsSeen_; }
    int lastLineNumber() const { return lastReportedLine_; }

private:
    // --- frame parse (app/payload/svissr holds the frame format and the locker) ---
    static std::uint8_t getBit(const QByteArray& data, std::size_t bitPos);
    static std::uint32_t readBits(const QByteArray& data, std::size_t bitPos, int bitCount);
    static std::uint16_t crc16_1021(const std::vector<std::uint8_t>& bits);
    static QVector<quint16> unpackSamples(const std::vector<std::uint8_t>& bits, int count, int bitsPerSample);
    static void appendBitsToByteArray(const std::vector<std::uint8_t>& bits, QByteArray& out);
    static QDateTime parseDocTime(const std::vector<std::uint8_t>& doc);
    static int parseReportedLineNumber(const std::vector<std::uint8_t>& doc);

    QByteArray derandomize(const QByteArray& frame) const;
    bool parseFrame(const QByteArray& raw, const std::vector<std::uint8_t>& reliability,
                    std::uint64_t syncSymbolPosition, Line& line, QString* detail,
                    const std::vector<float>* soft);
    bool decodeFrame(const DeframedFrame& frame, Line& line, QString* detail);

    // --- picture cycle ---
    Update feedDeframed(const std::vector<std::uint8_t>& bits, const std::vector<std::uint8_t>& reliability,
                        const std::vector<float>* soft, qint64 nowMs, Update& update);
    void startPictureCycle(Line& firstLine);
    void finishPictureCycle();
    void feedLine(Line&& line);
    void renumberLinesBySync();
    void completeImage(bool finalPass);
    void processBitsWithDeframer(const std::vector<std::uint8_t>& bits,
                                 const std::vector<std::uint8_t>& reliability,
                                 FrameLocker& locker, const std::vector<float>* soft);
    void ensureSession();

    // --- DOC state, calibration, line numbering ---
    void resetManamAssembly();
    void resetCalibrationAssembly();
    QString calibrationBackupPath() const;
    void rememberValidatedCalibrationBlock(const QByteArray& block);
    bool loadFallbackCalibration();
    void writeCalibrationProductsToSession();

    void note(const QString& line) const { if (sink.log) sink.log(line); }
    void status(const QString& line) const { if (sink.status) sink.status(line); }
    void archive(const QString& name, const QByteArray& data) const {
        if (sink.archiveFrame)
            sink.archiveFrame(name, reinterpret_cast<const std::uint8_t*>(data.constData()), data.size());
    }
    void publishPreview(const QString& stamp, const QList<QString>& paths);
    void publishProducts(const QString& stamp, const QList<QString>& paths);

    Update* current_ = nullptr;   // the update being filled by publishPreview/publishProducts

    QString outputRoot_;
    QString sessionDir_;
    QString spacecraft_;
    QString sourceLabel_;
    double sampleRate_ = 660000.0;

    FrameLocker frameLocker_[2];

    std::array<QByteArray, 25> manamChunks_{};
    std::array<QByteArray, 25> orbitAttitudeChunks_{};
    std::array<bool, 25> orbitAttitudeChunkSeen_{};
    int orbitAttitudeGroupsSeen_ = 0;
    std::array<int, 25> manamChunkScores_{};
    std::array<bool, 25> manamChunkSeen_{};
    std::array<std::array<QByteArray, 8>, 25> calibrationCopies_{};
    std::array<std::array<bool, 8>, 25> calibrationCopySeen_{};
    std::array<int, 25> calibrationCopyCounts_{};
    std::array<QVector<float>, 5> calibrationLuts_{};   // VIS, IR1, IR2, IR3, IR4
    std::array<QImage, 4> finalizedIrCounts10_{};       // kept for a table that arrives late
    QByteArray calibrationBlock_;
    int calibrationGroupsSeen_ = 0;
    bool calibrationLutReady_ = false;
    // Where the active table came from: "live" (all 25 DOC groups this run), "backup" (a previously
    // validated block) or "factory" (the bundled copy). Low SNR loses Calibration-2 groups, and
    // without a table no brightness temperature can be produced at all.
    QString calibrationSource_;
    QByteArray validatedCalibrationBlock_;
    int manamRevision_ = -1;
    int satelliteIdentityCandidateId_ = -1;
    double satelliteIdentityCandidateLongitude_ = 0.0;
    int satelliteIdentityConfirmations_ = 0;
    int manamGroupCount_ = 0;
    quint32 manamGroupMask_ = 0;
    QByteArray lastCompleteManam_;

    std::vector<Line> recentLines_;
    int sequenceLineNumber_ = 1;
    int lastBuiltLine_ = 0;
    int lastReportedLine_ = 0;
    int lineNumberOffset_ = 0;
    bool docCounterSeen_ = false;
    std::deque<int> docLineContinuityWindow_;
    std::uint64_t lastReliableDocSyncSymbolPosition_ = 0;
    int lastReliableDocLineNumber_ = -1;
    std::uint64_t lastAcceptedSyncSymbolPosition_ = 0;
    double lineSymbolPeriodEstimate_ = 401408.0;
    std::deque<double> lineSymbolPeriodHistory_;
    int lineSymbolPeriodObservations_ = 0;
    qint64 lastGoodFrameMs_ = 0;
    std::uint64_t lastGoodSyncSymbol_ = 0;
    int polarityHint_ = -1;
    bool observationFinalized_ = false;
    bool pictureCycleActive_ = false;
    int pictureOffFrameCount_ = 0;
    int goodFrames_ = 0;
    int badFrames_ = 0;
    int lock_ = 0;
};

}  // namespace nadirstation::svissr
