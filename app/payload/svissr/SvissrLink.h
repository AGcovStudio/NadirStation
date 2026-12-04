// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The FY-2 S-VISSR link layer: finding a frame in the bit stream and cutting it out.
//
// This is the part of the S-VISSR chain that knows nothing about pictures, calibration or windows.
// It takes demodulated bits (and, when the demodulator has them, soft symbols), keeps a local copy of
// the 15-bit scrambler beside the stream, recognises the sync marker in the scrambler's own register,
// and returns whole frames. Line parsing, sector decoding and the picture become the caller's work,
// which is what makes this testable on its own and what a pipeline plugin needs.
//
// Moved out of NadirStationDecoder unchanged: the acquisition logic is the one measured against the
// FY-2 recordings, and moving it is not an invitation to tune it.

#include <QByteArray>
#include <QDateTime>
#include <QVector>

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nadirstation::svissr {

constexpr std::size_t SVISSR_DATA_BITS = 354848;   // one scan line's data field, bits
constexpr int SVISSR_SCAN_LINES = 2291;            // rows in a full disk
constexpr int SVISSR_IR_SAMPLES = 2291;            // infrared samples on a row
constexpr int SVISSR_VIS_SAMPLES = 9164;           // visible: four sensors of 2291

// What counts as a usable sector. The sync marker has to be exact; inside an acquired frame a little
// local noise in the known zero-fill and the sector ID is tolerated so usable scan lines survive a
// weak fade, while the DOC sector stays mandatory.
constexpr int MAX_SECTOR_FILLER_ERRORS = 1500;
constexpr int MIN_TRUSTED_SECTORS = 4;
constexpr int MAX_SECTOR_ID_BIT_ERRORS = 2;
constexpr int MAX_SYNC_MARKER_BIT_ERRORS = 8;
constexpr uint64_t SYNC_MARKER =
    0b0100101110111011101110011001100110010101010101010111111111111111ULL;

// One decoded scan line: five channels of samples plus the DOC fields that place it.
//
// This is the S-VISSR line as the frame's sectors define it, so it lives beside the frame locker
// rather than in the decoder. The picture assembler, the products and the manifest all take this
// type and nothing else about the application.
struct Line {
    int lineNumber = -1;
    int reportedDocLineNumber = -1;
    uint64_t syncSymbolPosition = 0;   // PN sync position in the symbol stream, for numbering
    QDateTime time;
    std::array<QVector<quint16>, 4> vis;
    std::array<QVector<quint16>, 4> ir;
    std::array<bool, 4> irValid{{false, false, false, false}};
    bool valid = false;
    bool lineNumberEstimated = false;
    bool documentCounterValid = false;
    int crcGood = 0;
    int crcTotal = 0;
    int crcCorrected = 0;
    int scanMode = -1, scanStatus = -1, frameFlag = -1, pictureFlag = -1;
    int setLine = -1, resetLine = -1, scanCount = -1, westHorizon = -1, eastHorizon = -1;
    int syncStatus = -1, bitErrors = -1, satelliteId = -1, calibrationId = -1;
    int sensorMask = -1;
};

// One frame as it came out of the stream.
struct DeframedFrame {
    QByteArray bits;
    std::vector<uint8_t> reliability;
    uint64_t syncSymbolPosition = 0;
    // The demodulated symbols of the frame's data part (positive = 0, scaled so a clean symbol is
    // about 1). Empty when the caller had only hard decisions.
    std::vector<float> soft;
};

// Finds the frame boundaries of the S-VISSR bit stream and cuts the frames out of it.
//
// The stream is scrambled by a free-running 15-bit sequence (x^15 + x^14 + 1), and the sync marker
// is only readable in the scrambler's own register. The locker therefore runs a local generator
// beside the stream and keeps a score of how well that generator predicts the received bits: the
// score rises by one for every bit it predicted, falls by two for every bit it missed, and when it
// reaches zero the generator is reloaded from the last received bits. The marker is looked for in
// the generator's register only, and only believed while the score is high.
class FrameLocker {
public:
    std::vector<DeframedFrame> consume(const std::vector<uint8_t>& bits,
                                       const std::vector<uint8_t>& reliability,
                                       const std::vector<float>* soft = nullptr);
    void reset();
    bool locked() const { return collecting_; }
    uint64_t symbolsSeen() const { return symbolsSeen_; }

private:
    void followGenerator(uint8_t bit);
    void trackSymbol(uint8_t bit);
    bool acquireFromSymbols();
    bool assistedPhaseHolds();
    bool markerInGenerator() const;
    void takeBit(uint8_t bit, uint8_t trust, const float* soft = nullptr);
    bool frameIsWhole() const;
    void beginFrame(uint64_t position);
    DeframedFrame releaseFrame();
    void dropFrame();

    uint64_t received_ = 0;      // the last 64 received bits
    uint64_t generator_ = 0;     // register of the local generator
    int score_ = 1;
    bool collecting_ = false;    // a frame is being cut out
    int bitsTaken_ = 0;          // bits of the current frame so far
    int bitsInByte_ = 0;
    uint8_t partialByte_ = 0;
    QByteArray frameBytes_;
    std::vector<uint8_t> frameTrust_;
    std::vector<float> frameSoft_;
    uint64_t symbolsSeen_ = 0;
    uint64_t frameStart_ = 0;    // stream position of the marker that opened the frame

    // Acquisition from the symbols themselves. The stream the locker is fed has been differentially
    // decoded, which turns every symbol error into two bit errors, so the generator is hard to start
    // at low signal-to-noise ratio even though the preamble is long and exactly known. Integrating
    // the bits again gives back the symbols, and in the preamble those are a fixed periodic
    // sequence: a correlation against it finds the generator's phase with the single error rate
    // instead of the doubled one.
    std::array<uint64_t, 8> symbolRing_{};   // the last 512 symbols, indexed by position mod 512
    uint64_t symbolCount_ = 0;
    uint8_t symbolState_ = 0;                // the running integral of the bits
    int sinceSearch_ = 0;
    bool assisted_ = false;                  // the generator was set from a correlation peak
    int assistedBitsLeft_ = 0;
    int assistedRun_ = 0;                    // symbols the correlation has held for, counted from the first peak
    int assistedWeakChecks_ = 0;
    int assistedSinceCheck_ = 0;
    uint32_t assistedIndex_ = 0;             // position of the newest symbol in the periodic sequence
};

}  // namespace nadirstation::svissr
