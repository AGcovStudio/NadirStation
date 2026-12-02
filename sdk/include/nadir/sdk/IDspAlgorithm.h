#pragma once
// One signal-processing or coding step, addressed by name.
//
// The point of the interface is that the DSP chain becomes data: a JSON descriptor names a stage,
// its parameters and where its output goes, and the host instantiates whatever plugin provides that
// id. The big nadir_dsp library registers the primitives it ships with (Costas/Gardner PSK and QPSK
// demodulators, AGC, matched filters, DC blocker, frequency shifter); separate algorithm plugins can
// register the same id to override one stage, which is how a new Viterbi or LDPC implementation can
// be dropped in without rebuilding the application.

#include "Types.h"

#include <QJsonObject>
#include <QString>
#include <cstdint>
#include <vector>

namespace nadir::sdk {

// The unit of data between stages. `Bits` keeps one bit per byte on purpose: the decoders here work
// on soft values and hard bits separately, and packing/unpacking between stages would only add
// places for the two to disagree.
struct Buffer {
    enum class Kind : int { Iq = 0, Soft = 1, Bits = 2, Bytes = 3 };

    Kind kind = Kind::Iq;
    std::vector<std::complex<float>> iq;
    std::vector<float> soft;
    std::vector<std::uint8_t> bytes;   // Bits: 0 or 1 per element; Bytes: packed octets

    void clear() {
        iq.clear();
        soft.clear();
        bytes.clear();
    }
};

class IDspAlgorithm {
public:
    virtual ~IDspAlgorithm() = default;

    virtual QString id() const = 0;
    // Parameters are the stage's own business; see the plugin's note for the keys it reads.
    virtual bool configure(const QJsonObject& params) = 0;
    virtual void reset() = 0;

    virtual bool process(const Buffer& in, Buffer& out) = 0;

    // Optional: lock measure, carrier offset, iterations used. Merged into the diagnostics snapshot.
    virtual QJsonObject metrics() const { return {}; }
};

class IAlgorithmPlugin {
public:
    virtual ~IAlgorithmPlugin() = default;
    virtual int abiVersion() const = 0;
    virtual QList<AlgorithmInfo> algorithms() const = 0;
    virtual IDspAlgorithm* createAlgorithm(const QString& id) = 0;
    virtual void destroyAlgorithm(IDspAlgorithm* algorithm) = 0;
};

}  // namespace nadir::sdk

Q_DECLARE_INTERFACE(nadir::sdk::IAlgorithmPlugin, "org.agcovstudio.nadirstation.algorithm/1.0")
