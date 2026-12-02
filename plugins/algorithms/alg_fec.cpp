// Forward error correction, as algorithms.
//
// Two decoders with different jobs:
//   fec.viterbi.r12  streaming Viterbi for the CCSDS rate-1/2 K=7 code (soft in, hard bits out);
//   fec.bcjr.k7      the iterative BCJR the rescue path uses to turn a frame that failed
//                    Reed-Solomon into soft values that can be decoded again.
//
// Both keep state between blocks, because a downlink is a stream and a decoder that starts from
// scratch every block throws away the traceback that makes low SNR work.

#include <nadir/sdk/IDspAlgorithm.h>

#include "bcjr.h"
#include "gk2adecoder.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace {

using nadir::sdk::Buffer;

class ViterbiAlgorithm final : public nadir::sdk::IDspAlgorithm {
public:
    QString id() const override { return QStringLiteral("fec.viterbi.r12"); }

    bool configure(const QJsonObject& p) override {
        depth_ = p.value(QStringLiteral("tracebackDepth")).toInt(nadirstation::gk2a::kDecisionDelay);
        streaming_ = p.value(QStringLiteral("streaming")).toBool(true);
        decoder_ = std::make_unique<nadirstation::gk2a::ViterbiDecoder>(depth_);
        return true;
    }

    void reset() override {
        if (decoder_) decoder_->resetStream();
    }

    bool process(const Buffer& in, Buffer& out) override {
        if (!decoder_ || in.kind != Buffer::Kind::Soft) return false;
        out.kind = Buffer::Kind::Bits;
        if (streaming_) out.bytes = decoder_->decodeStreaming(in.soft, false);
        else out.bytes = decoder_->decode(in.soft);
        return true;
    }

    // The host calls this once at the end of a stream to release the bits still held back.
    std::vector<std::uint8_t> flush() {
        return decoder_ ? decoder_->flush() : std::vector<std::uint8_t>{};
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("tracebackDepth"), depth_);
        return m;
    }

private:
    std::unique_ptr<nadirstation::gk2a::ViterbiDecoder> decoder_;
    int depth_ = nadirstation::gk2a::kDecisionDelay;
    bool streaming_ = true;
};

class BcjrAlgorithm final : public nadir::sdk::IDspAlgorithm {
public:
    QString id() const override { return QStringLiteral("fec.bcjr.k7"); }

    bool configure(const QJsonObject& p) override {
        gain_ = static_cast<float>(p.value(QStringLiteral("gain")).toDouble(1.0));
        g1_ = p.value(QStringLiteral("g1")).toInt(0);
        g2_ = p.value(QStringLiteral("g2")).toInt(0);
        differential_ = p.value(QStringLiteral("differential")).toBool(false);
        prior_.clear();
        const auto prior = p.value(QStringLiteral("prior")).toArray();
        prior_.reserve(static_cast<std::size_t>(prior.size()));
        for (const auto& value : prior) prior_.push_back(static_cast<std::int8_t>(value.toInt(-1)));
        return true;
    }

    void reset() override {}

    bool process(const Buffer& in, Buffer& out) override {
        if (in.kind != Buffer::Kind::Soft || in.soft.size() < 2) return false;
        const std::size_t pairs = in.soft.size() / 2;
        // The decoder works on the +-127 scale with 127 = symbol 0.
        std::vector<std::int8_t> quantised(in.soft.size());
        for (std::size_t i = 0; i < in.soft.size(); ++i) {
            const float v = std::clamp(in.soft[i] * 127.0f, -127.0f, 127.0f);
            quantised[i] = static_cast<std::int8_t>(std::lround(v));
        }
        const std::int8_t* prior = prior_.size() >= in.soft.size() ? prior_.data() : nullptr;
        out.kind = Buffer::Kind::Soft;
        nadirstation::gk2a::BcjrK7::run(quantised.data(), pairs, prior, gain_, g1_, g2_, out.soft, differential_);
        return true;
    }

    QJsonObject metrics() const override {
        QJsonObject m;
        m.insert(QStringLiteral("gain"), gain_);
        m.insert(QStringLiteral("differential"), differential_);
        return m;
    }

private:
    float gain_ = 1.0f;
    int g1_ = 0, g2_ = 0;
    bool differential_ = false;
    std::vector<std::int8_t> prior_;
};

class FecPlugin final : public QObject, public nadir::sdk::IAlgorithmPlugin {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.agcovstudio.nadirstation.algorithm/1.0")
    Q_INTERFACES(nadir::sdk::IAlgorithmPlugin)
public:
    int abiVersion() const override { return nadir::sdk::kAbiVersion; }

    QList<nadir::sdk::AlgorithmInfo> algorithms() const override {
        return {
            {QStringLiteral("fec.viterbi.r12"), QStringLiteral("Viterbi r=1/2 K=7"),
             QStringLiteral("streaming, 64-state, decision delay 160")},
            {QStringLiteral("fec.bcjr.k7"), QStringLiteral("BCJR K=7"),
             QStringLiteral("iterative soft-output decoder for the rescue path")},
        };
    }

    nadir::sdk::IDspAlgorithm* createAlgorithm(const QString& id) override {
        if (id == QStringLiteral("fec.viterbi.r12")) return new ViterbiAlgorithm;
        if (id == QStringLiteral("fec.bcjr.k7")) return new BcjrAlgorithm;
        return nullptr;
    }

    void destroyAlgorithm(nadir::sdk::IDspAlgorithm* algorithm) override { delete algorithm; }
};

}  // namespace

#include "alg_fec.moc"
