// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// One DSP stage: the unit a receive chain is built from.
//
// A chain is FIR -> Costas -> BCJR -> deinterleaver -> convolutional decoder -> ..., and each of
// those is a stage here. A stage says what it eats and what it produces, so a chain described in
// JSON can be checked before a single sample flows: a stage that produces bits cannot be followed by
// one that expects IQ.
//
// The default implementations ship in nadir_dsp (the big DSP module). A separate plugin can register
// the same id to replace one stage without rebuilding anything else; the registry takes the last
// one, and its note says which module it came from.

#include "Types.h"

#include <QJsonObject>
#include <QString>
#include <cstdint>
#include <vector>

namespace nadir::sdk {

class IHost;

// The data between stages. `Bits` keeps one bit per byte on purpose: the decoders here work on soft
// values and hard bits separately, and packing between stages would only add places for the two to
// disagree.
struct Buffer {
    enum class Kind : int { None = -1, Iq = 0, Soft = 1, Bits = 2, Bytes = 3 };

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

const char* kindName(Buffer::Kind kind);

// Where a stage belongs in a chain. A processing stage hands data on; an output stage is where the
// chain ends -- it writes a file, a picture or a log line and produces nothing. The distinction
// exists so a future editor can offer outputs as the sink of a wire without having to guess from
// the payload types, and so the settings page can list the two kinds apart.
enum class StageRole : int { Processing = 0, Output = 1 };

// What a stage offers the chain builder. `accepts`/`produces` are the contract the JSON validator
// checks; `sink` marks the last stage of a chain (it consumes and produces nothing).
struct StageInfo {
    QString id;                     // "fir.rrc", "costas.bpsk", "output.image.png"
    QString name;
    QString note;                   // one sentence: what it does and where it comes from
    Buffer::Kind accepts = Buffer::Kind::Iq;
    Buffer::Kind produces = Buffer::Kind::Iq;
    bool sink = false;
    StageRole role = StageRole::Processing;
};

class IDspStage {
public:
    virtual ~IDspStage() = default;

    virtual QString id() const = 0;
    // Parameters are the stage's own business; see the note in StageInfo for the keys it reads.
    virtual bool configure(const QJsonObject& params) = 0;
    virtual void reset() = 0;

    // Returns false when the input is not what the stage declared it accepts, so a mis-wired chain
    // stops at the stage that noticed rather than somewhere downstream.
    virtual bool process(const Buffer& in, Buffer& out) = 0;

    // Called once when the stream ends: close a file, patch a header, write the trailer. An output
    // stage that holds an open file needs it; a processing stage has nothing to do.
    virtual void finish() {}

    // Optional: lock measure, carrier offset, iterations used. Merged into the diagnostics snapshot.
    virtual QJsonObject metrics() const { return {}; }
    // Optional: a stage that writes products needs the host's folders and log. The chain runner
    // calls this before configure().
    virtual void attach(IHost* host) { (void)host; }
};

class IStagePlugin {
public:
    virtual ~IStagePlugin() = default;
    virtual int abiVersion() const = 0;
    virtual QList<StageInfo> stages() const = 0;
    virtual IDspStage* createStage(const QString& id) = 0;
    virtual void destroyStage(IDspStage* stage) = 0;
};

}  // namespace nadir::sdk

Q_DECLARE_INTERFACE(nadir::sdk::IStagePlugin, "org.agcovstudio.nadirstation.stage/1.0")
