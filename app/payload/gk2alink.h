// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// The GK-2A LRIT receiver below the modem: soft symbols in, products out.
//
// What lives here is everything between "the demodulator emitted symbols" and "a file was
// written": the concatenated Viterbi / ASM / Reed-Solomon decoder, the CADU-to-file reassembler,
// the product service that decides where a file goes and how it is rendered, and the
// re-acquisition policy that decides when the link is dead and what carrier offset to seed next.
//
// It is one class and not a stage because the parts hold state that only means anything together:
// the frame clock, the Viterbi trellis and the carrier reference are one solution or none, and a
// chain that split them would have two half-solutions that disagree. A pipeline plugin owns one of
// these and hands it demodulated symbols; the application's built-in chain owns one too, which is
// why the two cannot drift apart in how they recover a lost lock or name a folder.

#include "gk2adecoder.h"
#include "gk2adatalink.h"

#include <QList>
#include <QPair>
#include <QString>

#include <complex>
#include <cstddef>
#include <functional>
#include <vector>

namespace nadirstation::products {
class Gk2aLritCycle;
}

namespace nadirstation::gk2a {

class LritLink {
public:
    // What the caller should do to its demodulator after this block. The link must not own the
    // modulator: on a retune the application resets the same loops that feed its constellation
    // display and its HRIT chain, and a second owner would reset them out of order.
    struct Request {
        bool resetDemod = false;
        // Seed for the carrier loop before that reset, in radians per sample at the demodulator rate.
        float seedOffsetRad = 0.0f;
    };

    struct Observation {
        QString stamp;
        QList<QString> products;
    };

    struct Update {
        std::vector<Observation> observations;
        std::vector<QPair<QString, QString>> previews;   // stamp, path
        Request request;
        // The lock badge: 100 a line is passing its checks, 50 the frame sync marker is held but
        // frames are failing, 0 searching. Derived from stream time, not from the last frame seen,
        // because those differ exactly when frames have stopped.
        int lock = 0;
        bool sawSync = false;
        bool sawGoodFrame = false;
        std::size_t parityRejected = 0;
        std::size_t filesWritten = 0;
    };

    explicit LritLink(products::Gk2aLritCycle& products);

    // Both default to doing nothing: a plugin reports through the host it was given, and a
    // diagnostic build is the only thing that wants to look at every CADU.
    std::function<void(const QString&)> log;
    std::function<void(const Cadu&)> onCadu;

    // Drops recovered symbols and assembled frames but keeps the counters. Called on a retune,
    // where the filters now describe a different symbol rate and anything already buffered would
    // be read with the wrong ones.
    void reset();

    // `symbols` empty is a block that produced nothing, which still says something about the link.
    // `carrierOffsetHz` and `demodRate` are the demodulator's current estimate and rate, used only
    // to seed a re-acquisition.
    Update feed(const std::vector<std::complex<float>>& symbols, qint64 streamMs,
                float carrierOffsetHz, float demodRate);

    // The reception ended: close the observation in progress. `final` = the downlink is over; a
    // re-acquisition passes false and the products are not rendered then, because rendering on the
    // decode thread is what stopped the receiver re-acquiring at all.
    Update finish(bool final);

    const DecodeStats& stats() const { return decoder_.stats(); }
    const LritFileAssembler& assembler() const { return assembler_; }

private:
    // Evaluated whether or not the block produced symbols: a silent block used to update nothing,
    // so the timers did not advance and the lock kept reading its best value.
    void refreshState(qint64 now, float carrierOffsetHz, float demodRate, Update& update);

    products::Gk2aLritCycle& products_;
    LritDecoder decoder_;
    LritFileAssembler assembler_;

    bool everHadFrame_ = false;
    qint64 lastSyncMs_ = 0;
    qint64 lastRsOkMs_ = 0;
    qint64 lastParityLogMs_ = 0;
    qint64 lastFrameMs_ = 0;
    int recoveryAttempt_ = 0;
    float recoveryReferenceCfoHz_ = 0.0f;
    float lastGoodCfoHz_ = 0.0f;
    bool reacquired_ = false;
};

}  // namespace nadirstation::gk2a
