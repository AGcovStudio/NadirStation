#pragma once
// FY-4B HRIT-II (DVB-S2) receiver: QPSK 8/9, normal FECFRAME, no pilots, CCM single transport stream.
//
// Seen on 2026-11-29 with a 1.8 m dish and a linear feed at 1679.000 MHz: 6.000018 MSym/s, MODCOD 10
// (QPSK 8/9), normal frames without pilots, gold code 0, roll-off 0.35. One MPEG transport stream:
// PID 0x0BB9 carries MPE sections (table 0x3E) with IPv4/UDP datagrams to 230.1.1.3:7839, each holding
// whole 1024-byte CADUs (ASM 1ACFFC1D, VCDU version 1, S/C ID 213, VCID 1); the VCDU data zone is an
// M_PDU carrying CCSDS source packets, which carry HRIT files (FY-4B HRIT specification, NSMC 2025).
// HRIT files are DES-encrypted per file except AGRI channel 12 (to let users test their receivers):
// a file with a key header record (type 7) is counted, one without is written out whole.
//
// Same front end as the FY-4C receiver (fy4hrit.h). Differences:
//   - QPSK: the carrier phase along the payload is taken from the 4th power of the symbols, averaged
//     over 420-symbol windows and anchored to the header phase, so there is no 1/Tframe ambiguity;
//   - LDPC rate 8/9 (ETSI EN 302 307-1 table B.10), same batched SIMD min-sum;
//   - nearly every packet carries data (compressed imagery): the rescue is the per-packet null-packet
//     test (null packets are FY-4B's only fill), the TS headers (PID 0x0BB9 or 0x1FFF, continuity),
//     and the BBHEADER (fixed fields learnt from decoded frames, SYNCD predicted from the last one).
// Output (<root>/FY-4B HRIT/<UTC start>/): FY4B_HRIT.ts, FY4B_HRIT_MPE.pcap, FY4B_HRIT.cadu (all
// verified CADUs), clear HRIT files (*.hrit), FY4B_HRIT_Session.json.
#include "fy4hrit.h"

namespace nadirstation::fy4bhrit {

using Snapshot = fy4hrit::Snapshot;
using IEngine = fy4hrit::IEngine;

constexpr int kN = 64800, kK = 57600, kKbch = 57472, kPayload = 32400, kPlh = 90, kFrame = kPlh + kPayload;
constexpr int kDfl = kKbch - 80;   // 57392: the data field when the frame is full (CCM, no padding)

class Ts;

class Engine : public IEngine {
public:
    QString linkName() const override { return QStringLiteral("FY-4B HRIT-II"); }
    Engine();
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    bool configure(double sampleRate, double symbolRate) override;
    void setOutputRoot(const QString& root) override { outputRoot_ = root; }
    void setBlocking(bool on) override { blocking_ = on; }     // true: process() waits for the decoder (file tools)
    void setWorkers(int n) override { workersWanted_ = n; }
    void reset() override;
    Result process(const std::vector<std::complex<float>>& iq) override;   // DSP thread
    void finish() override;                                      // end of reception: drain, write

    Update takeLive() override;
    std::vector<Update> takeCompleted() override;

    bool configured() const override { return configured_; }
    bool locked() const override { return locked_.load(); }
    int modcod() const override { return modcod_.load(); }
    double esn0HeaderDb() const override { return esn0Hdr_.load(); }    // from the 90 known header symbols
    double esn0DecodedDb() const override { return esn0Dec_.load(); }   // payload vs re-encoded decoded frames
    float carrierOffsetHz() const override { return carrierHz_.load(); }
    float lockMeasure() const override { return lockMeasure_.load(); }
    uint64_t framesSeen() const override { return seen_.load(); }
    uint64_t framesDecoded() const override { return decoded_.load(); }
    uint64_t framesDirect() const override { return direct_.load(); }
    uint64_t framesRescued() const override { return decoded_.load() - direct_.load(); }
    uint64_t framesFailed() const override { return failed_.load(); }
    uint64_t framesDropped() const override { return dropped_.load(); }   // decoder too busy (live input)
    uint64_t framesFill() const override { return fill_.load(); }         // recognised as null-packet fill, not decoded
    uint64_t tsPackets() const override;
    uint64_t dataPackets() const override;
    uint64_t ipDatagrams() const override;
    QString summaryLine() const override;
    Snapshot snapshot() const override;

    struct Frame;
private:
    struct Hdr { double tau = 0; std::complex<double> c, c1, c2; double amp = 0, n0 = 1, phase = 0, metric = 0; };
    void startWorkers();
    void stopWorkers();
    void worker();
    void decodeFrames(std::vector<std::shared_ptr<Frame>>& batch);
    void deliver(uint64_t index, std::shared_ptr<Frame> f, bool ok, std::vector<uint8_t>&& cw, bool fill);
    void flushDeliveries(bool all);
    void trackOrAcquire();
    bool acquire();
    bool trackNext();
    bool findHeader(double tauPred, Hdr& out);
    std::shared_ptr<Frame> buildFrame(const Hdr& a, const Hdr& b, int64_t k, double shiftHz, bool withLlr);
    void prepareFrame(Frame& f);
    void resolveAmbiguity(int64_t k);
    void emitPayload(int64_t k);
    void openSession();
    void writeJson(bool final);

    // configuration
    bool configured_ = false, blocking_ = false;
    int workersWanted_ = 0;
    double fs_ = 0, rs_ = 0, sps_ = 0;
    QString outputRoot_;

    // NCO + matched filter
    double ncoHz_ = 0, ncoPhase_ = 0;
    std::vector<float> rrc_;
    int rrcHalf_ = 0;
    std::vector<std::complex<float>> firHist_;
    std::vector<std::complex<float>> mf_;   // matched-filter output
    int64_t mfBase_ = 0;                    // absolute index of mf_[0]
    int64_t inCount_ = 0;                   // input samples consumed
    std::complex<float> at(double t) const; // interpolated MF output at absolute sample time t

    // tracking state
    bool tracking_ = false;
    bool invert_ = false;                    // receiver delivers I/Q swapped
    bool haveCarrier_ = false;               // carrier known from before a loss of lock
    double lastCarrierHz_ = 0, lastFres_ = 0, lastAmbShift_ = 0, lastNcoHz_ = 0;
    int relocks_ = 0;
    std::vector<float> rrcTab_;              // RRC at 513 fractional offsets x 2*atHalf_ taps (at())
    int atHalf_ = 12;
    int64_t framesSinceLock_ = 0;            // frames tracked since the last (re)acquisition
    double lastCoh_ = 0;                     // smoothed coherence of the 4th-power frequency estimate
    double searchBest_ = 0;
    int64_t searchFrom_ = 0;
    std::deque<Hdr> hdr_;                   // last few headers, back() is the newest
    int64_t frameNo_ = 0;
    double tf_ = 0;                          // frame period, samples
    double fres_ = 0;                        // residual carrier, Hz (applied on symbols)
    bool ambiguityResolved_ = false;
    std::complex<double> ambSplit_;
    int ambCount_ = 0, ambTried_ = 0, ambM0_ = 0;
    double ambShift_ = 0;
    int weak_ = 0;
    std::vector<std::complex<float>> plh_;   // expected header (MODCOD 10, normal, no pilots)
    std::vector<std::complex<float>> descr_; // PL descrambling multipliers (gold code 0)
    std::vector<std::complex<float>> constOut_;

    // decoder
    std::vector<std::thread> threads_;
    std::mutex qMutex_;
    std::condition_variable qCv_, qSpace_;
    std::deque<std::shared_ptr<Frame>> queue_;
    bool stop_ = false;
    int busy_ = 0;
    std::mutex priorMutex_;
    std::vector<float> meanLlr_;             // running mean of clipped LLRs (all frames)
    double meanFrames_ = 0;
    std::vector<float> ones_;                // decoded frames: weighted count of ones per bit (EM)
    double emFrames_ = 0;
    std::array<uint8_t, 56> bbhdrBits_{};   // codeword-domain BBHEADER bits of the last good frame
    bool haveBbhdr_ = false;
    int lastSyncd_ = -1;                     // SYNCD (bits) of the last decoded frame
    uint64_t lastSyncdFrame_ = 0;

    // in-order delivery
    mutable std::mutex dMutex_;
    uint64_t nextDeliver_ = 0;
    struct Done { std::shared_ptr<Frame> f; bool ok; std::vector<uint8_t> cw; };
    std::map<uint64_t, Done> done_;
    uint64_t lastDelivered_ = 0;
    bool lastDeliveredOk_ = false;
    std::unique_ptr<Ts> ts_;
    QString sessionDir_, stamp_;
    int64_t lastJsonMs_ = 0;

    // updates
    std::mutex uMutex_;
    Update live_;
    std::vector<Update> completed_;

    std::atomic<bool> locked_{false};
    std::atomic<int> modcod_{-1};
    std::atomic<double> esn0Hdr_{0.0}, esn0Dec_{0.0};
    std::atomic<float> carrierHz_{0.f}, lockMeasure_{0.f};
    std::atomic<uint64_t> seen_{0}, decoded_{0}, direct_{0}, failed_{0}, dropped_{0}, fill_{0}, acq_{0};
    std::array<std::atomic<uint64_t>, 5> how_{};   // 0 direct, 1 mean prior, 2 EM prior, 3 null prior
};

}  // namespace nadirstation::fy4bhrit
