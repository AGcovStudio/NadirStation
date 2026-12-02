#pragma once

#include "dsp.h"
#include "gk2adecoder.h"
#include "polarhrpt.h"
#include <QByteArray>
#include <QFile>
#include <QImage>
#include <QStringList>
#include <array>
#include <functional>
#include <map>
#include <optional>

namespace nadirstation::meteor {

constexpr int kSymbolRate = 72000;

class LrptReceiver {
public:
    using FrameHandler = std::function<void(const std::vector<std::uint8_t>&)>;

    void configure(double sampleRate);
    dsp::DPSKResult process(const std::vector<std::complex<float>>& iq, const FrameHandler& handler);
    void feedSymbols(const std::vector<std::complex<float>>& symbols, const FrameHandler& handler);
    void finish(const FrameHandler& handler);
    std::uint64_t goodFrames() const { return goodFrames_; }
    std::uint64_t rejectedFrames() const { return rejectedFrames_; }
    std::uint64_t rescuedFrames() const { return rescuedFrames_; }
    void setRescueEnabled(bool enabled) { rescueEnabled_ = enabled; }
    bool locked() const { return active_ >= 0; }
    float carrierLockMeasure() const { return demod_.lockMeasure(); }
    float carrierErrorRms() const { return demod_.carrierErrorRms(); }
    float timingErrorRms() const { return demod_.timingErrorRms(); }
    int acquisitions() const { return demod_.acquisitions(); }
    float carrierOffsetHz() const { return static_cast<float>(centerHz_) + demod_.carrierOffsetHz(); }

private:
    struct Hypothesis {
        gk2a::ViterbiDecoder viterbi{};
        std::vector<std::uint8_t> bits;
        std::vector<std::int8_t> softPairs;
        std::size_t cursor = 0;
        std::uint8_t previousBit = 0;
        float previousQ = 0.f;
        bool synchronized = false;
        int consecutiveMisses = 0;
    };

    std::optional<double> estimateCenter() const;
    void decode(int mapping, const std::vector<std::complex<float>>& symbols, bool final,
                const FrameHandler& handler);
    void extractFrames(int mapping, Hypothesis& hypothesis, const FrameHandler& handler);
    bool decodeFrame(const std::uint8_t* bits, bool inverted, std::vector<std::uint8_t>& frame) const;
    bool rescueFrame(const std::int8_t* soft, bool inverted, std::vector<std::uint8_t>& frame) const;

    double sampleRate_ = 0.0;
    double centerHz_ = 0.0;
    dsp::QpskDemod demod_;
    dsp::FrequencyShifter shifter_;
    std::vector<std::complex<float>> acquisition_;
    std::array<Hypothesis, 8> hypotheses_;
    std::uint64_t goodFrames_ = 0;
    std::uint64_t rejectedFrames_ = 0;
    std::uint64_t rescuedFrames_ = 0;
    std::uint64_t samplesWithoutFrame_ = 0;
    std::size_t samplesBeforeAcquisition_ = 0;
    int active_ = -1;
    bool ready_ = false;
    bool rescueEnabled_ = true;
};

class LrptImages {
public:
    void feed(const std::vector<std::uint8_t>& frame);
    QImage preview() const;
    QStringList save(const QString& dir);
    QStringList saveDerived(const QString& dir) const;
    std::size_t segments() const { return segments_; }
    std::size_t calibrationPackets() const { return calibrationPackets_; }

private:
    struct Segment {
        QImage image;
        std::uint64_t scanMillis = 0;
    };
    struct Channel {
        int firstSequence = -1;
        int lastSequence = -1;
        int wrapped = 0;
        std::map<int, Segment> segments;
    };

    QImage decodeSegment(const std::uint8_t* bytes, std::size_t count, int quality);
    QImage channelImage(const Channel& channel, int maxRows) const;

    polar::VcidDemux demux_;
    std::array<Channel, 6> channels_;
    std::map<int, QByteArray> jpegHeaders_;
    std::size_t segments_ = 0;
    std::size_t calibrationPackets_ = 0;
};

}  // namespace nadirstation::meteor
