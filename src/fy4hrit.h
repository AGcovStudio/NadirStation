#pragma once
// FY-4C HRIT (DVB-S2) receiver: 8PSK 3/4, normal FECFRAME, no pilots, CCM single transport stream.
//
// Two FY-4C HRIT carriers were seen on 2026-11-28 with a 1.8 m dish: 4.3 MSym/s at 1679.000 MHz and
// 5.7 MSym/s at 1680.000 MHz, both MODCOD 14 (8PSK 3/4), normal frames without pilots, gold code 0,
// roll-off 0.35, carrying one MPEG transport stream: PAT, PMT (one program, a DSM-CC/MPE data stream
// on PID 0x0BB9), SDT, and null packets filling the frames when there is nothing to send.
//
// Front end (DSP thread, process()):
//   NCO -> RRC matched filter at the input rate -> symbols interpolated at any instant (windowed sinc)
//   -> PLHEADER acquisition by differential correlation (frequency tolerant), PLSC decoded (MODCOD)
//   -> per-frame tracking: header found again within +-0.5 symbol, its phase and amplitude measured;
//   the carrier between two headers is interpolated (no pilots), the frequency is tracked frame to
//   frame, the 1/Tframe ambiguity is resolved once from the 8th power of the payload.
//   -> PL descrambling (gold code 0) -> 8PSK max-log LLRs -> block deinterleaver (rate 3/4: 0,1,2).
// Back end (worker threads):
//   layered normalised min-sum LDPC. A 1.8 m dish gives the 4.3 MSym/s carrier ~7 dB Es/N0, under the
//   ~7.9 dB a single frame needs, so failed frames are rescued with side information:
//     1. the running mean of every frame's LLRs (most information bits repeat: fill frames),
//     2. bit statistics of the frames already decoded (EM),
//     3. a content-agnostic prior: each 47-byte stretch of the data field is tested "all zero"
//        (null-packet fill) against "random", from the frame's own LLRs, plus the known BBHEADER.
//   A frame counts as decoded only when the BBHEADER CRC-8 checks; the TS packets' CRC-8 are checked too.
// Output (<root>/FY-4C HRIT/<UTC start>/): FY4C_HRIT.ts (every non-null TS packet), FY4C_HRIT_MPE.pcap
// (IP datagrams from MPE sections, link type RAW), FY4C_HRIT_Session.json (link, rescue and PSI/MPE
// statistics, per-flow byte entropy as an encryption hint), rewritten every 30 s and at the end.
#include <QList>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <array>
#include <atomic>
#include <complex>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace nadirstation::fy4hrit {

constexpr int kN = 64800, kK = 48600, kKbch = 48408, kPayload = 21600, kPlh = 90, kFrame = kPlh + kPayload;

class Ts;   // transport stream / MPE / pcap side (fy4hrit.cpp)

// Everything the packet page shows, copied out under the engine's locks (cheap: tens of rows).
struct Snapshot {
    bool configured = false, locked = false;
    double symbolRate = 0, esn0Header = 0, esn0Payload = 0, carrierHz = 0, lockMeasure = 0;
    int modcod = -1;
    quint64 seen = 0, acquisition = 0, fill = 0, decoded = 0, direct = 0, meanPrior = 0, emPrior = 0, nullPrior = 0, failed = 0, dropped = 0;
    quint64 tsPackets = 0, nullPackets = 0, crcErrors = 0, sections = 0, sectionCrcErrors = 0, datagrams = 0;
    QString pat, pmt, sdt, sessionDir;
    struct Pid { int pid = 0; quint64 packets = 0; quint64 tsc[4] = {0, 0, 0, 0}; QString role; };
    QList<Pid> pids;
    quint64 mpePayloadScr[4] = {0, 0, 0, 0}, mpeAddrScr[4] = {0, 0, 0, 0};
    QStringList tableIds;                          // "0x3E × 12"
    struct Flow { QString flow; quint64 packets = 0, bytes = 0; double entropy = 0; QString hint; };
    QList<Flow> flows;
    QStringList macs;
    struct Packet { QString time; quint64 frame = 0; int pid = 0; int cc = 0; int tsc = 0; bool pusi = false; QString hex; };
    QList<Packet> recent;                          // newest last, non-null packets only
    // CCSDS layer carried in the UDP datagrams (FY-4B HRIT; empty for FY-4C)
    QString link;                                  // "FY-4C HRIT", "FY-4B HRIT-II"
    quint64 cadus = 0, sourcePackets = 0, hritFiles = 0, keyFiles = 0, clearFiles = 0, partialFiles = 0;
    quint64 caduGaps = 0, missingCadus = 0, caduCounterDiscontinuities = 0;
    quint64 bchRecoveredFrames = 0, mpeCadusSaved = 0;
    bool fileRecovery = false;
    QStringList vcids, apids;                      // "VCID 1 × 272"
    QStringList hritLog;                           // newest last: file headers seen, files written
};

// What NadirStation needs from an FY-4 HRIT receiver (FY-4C 8PSK 3/4: fy4hrit::Engine;
// FY-4B HRIT-II QPSK 8/9: fy4bhrit::Engine).
class IEngine {
public:
    struct Update { QString stamp, message; QStringList paths; };
    struct Result { std::vector<std::complex<float>> symbols; float carrierOffsetHz = 0.f; };
    virtual ~IEngine() = default;
    virtual QString linkName() const = 0;
    virtual bool configure(double sampleRate, double symbolRate) = 0;
    virtual void setOutputRoot(const QString& root) = 0;
    virtual void setBlocking(bool on) = 0;
    virtual void setWorkers(int n) = 0;
    virtual void reset() = 0;
    virtual Result process(const std::vector<std::complex<float>>& iq) = 0;
    virtual void finish() = 0;
    virtual Update takeLive() = 0;
    virtual std::vector<Update> takeCompleted() = 0;
    virtual bool configured() const = 0;
    virtual bool locked() const = 0;
    virtual int modcod() const = 0;
    virtual double esn0HeaderDb() const = 0;
    virtual double esn0DecodedDb() const = 0;
    virtual float carrierOffsetHz() const = 0;
    virtual float lockMeasure() const = 0;
    virtual uint64_t framesSeen() const = 0;
    virtual uint64_t framesDecoded() const = 0;
    virtual uint64_t framesDirect() const = 0;
    virtual uint64_t framesRescued() const = 0;
    virtual uint64_t framesFailed() const = 0;
    virtual uint64_t framesDropped() const = 0;
    virtual uint64_t framesFill() const = 0;
    virtual uint64_t tsPackets() const = 0;
    virtual uint64_t dataPackets() const = 0;
    virtual uint64_t ipDatagrams() const = 0;
    virtual QString summaryLine() const = 0;
    virtual Snapshot snapshot() const = 0;
};

class Engine : public IEngine {
public:
    QString linkName() const override { return QStringLiteral("FY-4C HRIT"); }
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
    std::vector<std::complex<float>> plh_;   // expected header (MODCOD 14, normal, no pilots)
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

}  // namespace nadirstation::fy4hrit

Q_DECLARE_METATYPE(nadirstation::fy4hrit::Snapshot)
