// The file recovery profile uses its own carrier acquisition and blocking FEC queue.
// FY-4B HRIT-II (DVB-S2 QPSK 8/9) receiver. See fy4bhrit.h for the signal and the method.
#include "fy4brecovery.h"
#include "fy4bbch.h"
#include "fy4fft.h"
#include "fy4fill.h"
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QByteArray>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>
#include <chrono>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

namespace nadirstation::fy4brecovery {
namespace {

constexpr double kPi = 3.14159265358979323846;
#include "fy4bhrit_ldpc89.inc"

// ---------------------------------------------------------------- PL header and scrambling
constexpr uint32_t kSof = 0x18D2E82;
constexpr uint64_t kPlscScrambler = 0x719d83c953422dfaULL;
const uint32_t kRmG[6] = {0x55555555u, 0x33333333u, 0x0f0f0f0fu, 0x00ff00ffu, 0x0000ffffu, 0xffffffffu};

std::array<uint8_t, 64> plscBits(int plsc) {
    const int d6 = plsc >> 1, b7 = plsc & 1;
    uint32_t c32 = 0;
    for (int r = 0; r < 6; ++r) if (d6 & (0x20 >> r)) c32 ^= kRmG[r];
    std::array<uint8_t, 64> out{};
    for (int i = 0; i < 32; ++i) {
        const int y = (c32 >> (31 - i)) & 1;
        out[2 * i] = uint8_t(y); out[2 * i + 1] = uint8_t(y ^ b7);
    }
    for (int i = 0; i < 64; ++i) out[i] ^= uint8_t((kPlscScrambler >> (63 - i)) & 1);
    return out;
}

std::vector<std::complex<float>> plheader(int plsc) {
    std::vector<int> bits;
    for (int i = 0; i < 26; ++i) bits.push_back((kSof >> (25 - i)) & 1);
    for (auto b : plscBits(plsc)) bits.push_back(b);
    std::vector<std::complex<float>> h(90);
    const float r = float(1.0 / std::sqrt(2.0));
    for (int n = 0; n < 90; ++n) {
        const float a = (1 - 2 * bits[n]) * r;
        h[n] = (n % 2 == 0) ? std::complex<float>(a, a) : std::complex<float>(-a, a);
    }
    return h;
}

int parity(uint32_t a, uint32_t b) { return __builtin_popcount(a & b) & 1; }

std::vector<std::complex<float>> goldDescrambler(int gold) {
    uint32_t x = 0x00001, y = 0x3FFFF;
    for (int n = 0; n < gold; ++n) { const int xb = parity(x, 0x0081); x >>= 1; if (xb) x |= 0x20000; }
    std::vector<std::complex<float>> d(kPayload);
    const std::complex<float> lut[4] = {{1, 0}, {0, -1}, {-1, 0}, {0, 1}};
    for (int i = 0; i < kPayload; ++i) {
        const int xa = parity(x, 0x8050), xb = parity(x, 0x0081), xc = x & 1;
        x >>= 1; if (xb) x |= 0x20000;
        const int ya = parity(y, 0x04A1), yb = parity(y, 0xFF60), yc = y & 1;
        y >>= 1; if (ya) y |= 0x20000;
        d[i] = lut[((xa ^ yb) << 1) | (xc ^ yc)];
    }
    return d;
}

// QPSK, bits b0b1: b0 the sign of I, b1 of Q (1 = negative), points at +-45 degrees
inline std::complex<float> qpsk(int b0, int b1) { return {b0 ? -0.70710678f : 0.70710678f, b1 ? -0.70710678f : 0.70710678f}; }

// ---------------------------------------------------------------- BB layer
const std::vector<uint8_t>& bbPrbs() {
    static const std::vector<uint8_t> p = [] {
        std::vector<uint8_t> o(kKbch);
        int reg[15] = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0};
        for (int i = 0; i < kKbch; ++i) {
            const int fb = reg[13] ^ reg[14];
            o[i] = uint8_t(fb);
            for (int j = 14; j > 0; --j) reg[j] = reg[j - 1];
            reg[0] = fb;
        }
        return o;
    }();
    return p;
}

uint8_t crc8Bits(const uint8_t* bits, int n) {
    uint8_t c = 0;
    for (int i = 0; i < n; ++i) {
        const int fb = ((c >> 7) & 1) ^ bits[i];
        c = uint8_t(c << 1);
        if (fb) c ^= 0xD5;
    }
    return c;
}
uint8_t crc8Bytes(const uint8_t* p, int n) {
    uint8_t c = 0;
    for (int i = 0; i < n; ++i) {
        c ^= p[i];
        for (int b = 0; b < 8; ++b) c = (c & 0x80) ? uint8_t((c << 1) ^ 0xD5) : uint8_t(c << 1);
    }
    return c;
}
uint32_t crc32Mpeg(const uint8_t* p, int n) {
    uint32_t c = 0xFFFFFFFFu;
    for (int i = 0; i < n; ++i) {
        c ^= uint32_t(p[i]) << 24;
        for (int b = 0; b < 8; ++b) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : (c << 1);
    }
    return c;
}

struct BbHeader {
    int matype1 = 0, matype2 = 0, upl = 0, dfl = 0, sync = 0, syncd = 0;
    bool crcOk = false;
};
BbHeader parseBb(const uint8_t* bits) {   // descrambled bits
    auto field = [&](int a, int n) { int v = 0; for (int i = 0; i < n; ++i) v = (v << 1) | bits[a + i]; return v; };
    BbHeader h;
    h.matype1 = field(0, 8); h.matype2 = field(8, 8); h.upl = field(16, 16); h.dfl = field(32, 16);
    h.sync = field(48, 8); h.syncd = field(56, 16);
    h.crcOk = crc8Bits(bits, 72) == uint8_t(field(72, 8));
    return h;
}

// ---------------------------------------------------------------- LDPC
struct Ldpc {
    std::vector<int32_t> ptr, idx;
    Ldpc() {
        const int M = kN - kK, q = M / 360;
        std::vector<std::vector<int32_t>> chk(M);
        for (int r = 0; r < kK / 360; ++r) {
            const int deg = kLdpc89N[r][0];
            for (int m = 0; m < 360; ++m)
                for (int d = 0; d < deg; ++d) chk[(kLdpc89N[r][1 + d] + m * q) % M].push_back(r * 360 + m);
        }
        for (int j = 0; j < M; ++j) { chk[j].push_back(kK + j); if (j > 0) chk[j].push_back(kK + j - 1); }
        ptr.assign(M + 1, 0);
        for (int j = 0; j < M; ++j) ptr[j + 1] = ptr[j] + int32_t(chk[j].size());
        idx.reserve(ptr[M]);
        for (auto& c : chk) idx.insert(idx.end(), c.begin(), c.end());
    }
    // Layered normalised min-sum. llr: positive = bit 0. Returns iterations used, or -1.
    mutable std::atomic<uint64_t> calls{0}, itersRun{0}, nanos{0};
    int decode(const float* llr, std::vector<float>& L, std::vector<float>& R, int iters) const {
        const auto t0 = std::chrono::steady_clock::now();
        struct Acc { const Ldpc* s; std::chrono::steady_clock::time_point t0; int it = 0; ~Acc(){ s->calls++; s->itersRun += it; s->nanos += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-t0).count()); } } acc{this, t0};
        L.assign(llr, llr + kN);
        R.assign(idx.size(), 0.f);
        const int M = kN - kK;
        constexpr float alpha = 0.75f;
        for (int it = 0; it < iters; ++it) {
            acc.it = it + 1;
            for (int c = 0; c < M; ++c) {
                const int a = ptr[c], b = ptr[c + 1];
                float m1 = 1e30f, m2 = 1e30f; int pos = -1; bool neg = false;
                float t[40];
                for (int e = a; e < b; ++e) {
                    const float v = L[idx[e]] - R[e];
                    t[e - a] = v;
                    const float av = std::fabs(v);
                    neg ^= (v < 0);
                    if (av < m1) { m2 = m1; m1 = av; pos = e; } else if (av < m2) m2 = av;
                }
                for (int e = a; e < b; ++e) {
                    const float v = t[e - a];
                    const bool s = neg ^ (v < 0);
                    const float mag = alpha * (e == pos ? m2 : m1);
                    R[e] = s ? -mag : mag;
                    L[idx[e]] = v + R[e];
                }
            }
            bool ok = true;
            for (int c = 0; c < M && ok; ++c) {
                int p = 0;
                for (int e = ptr[c]; e < ptr[c + 1]; ++e) p ^= (L[idx[e]] < 0);
                ok = p == 0;
            }
            if (ok) return it + 1;
        }
        return -1;
    }
};
const Ldpc& ldpc() { static const Ldpc l; return l; }

// ---------------------------------------------------------------- batched LDPC (16 frames per call)
// The same layered normalised min-sum as Ldpc::decode, in 16-bit fixed point with one frame per
// lane: every loop below runs over the 16 lanes and vectorises (SSE2 baseline, AVX2 when the CPU has
// it, chosen at run time). Each lane stops counting at its own convergence; its decisions are kept
// from that iteration.
constexpr int kLanes = 16;
constexpr float kQ = 32.f;                 // LLR scale: 1/32 resolution
constexpr int kLmax = 16383;

struct BatchIo {
    const int32_t* ptr; const int32_t* idx; int M;
    int16_t* L; int16_t* R;                // kN*kLanes, edges*kLanes
    int iters;
    int* itOut;                            // per lane: iterations to converge, -1 = no
    uint8_t* hard;                         // kN*kLanes snapshot of the decisions at convergence
    int lanes;                             // lanes in use (the rest are padding)
};

// 16 lanes of int16 per variable node, held as NV GCC vectors of 16/NV lanes: NV = 1 (one AVX2
// register) in batchAvx2, NV = 2 (two SSE2 registers) otherwise, so every operation is native.
typedef int16_t V16 __attribute__((vector_size(32)));
typedef int16_t V8 __attribute__((vector_size(16)));

template <typename VT, int NV>
static inline __attribute__((always_inline)) void batchKernel(const BatchIo& io) {
    constexpr int W = kLanes, LV = W / NV;
    static_assert(sizeof(VT) * NV == W * sizeof(int16_t), "lanes");
    auto ld = [](const int16_t* p) { VT v; std::memcpy(&v, p, sizeof v); return v; };
    auto st = [](int16_t* p, VT v) { std::memcpy(p, &v, sizeof v); };
    auto vmin = [](VT x, VT y) { return x < y ? x : y; };
    auto vmax = [](VT x, VT y) { return x > y ? x : y; };
    const VT zero = VT{}, lim = zero + int16_t(kLmax), nlim = zero - int16_t(kLmax), big = zero + int16_t(32767);
    VT T[40][NV];   // check degree up to 30 (rate 8/9)
    for (int w = 0; w < W; ++w) io.itOut[w] = w < io.lanes ? -1 : 0;
    int pending = io.lanes;
    for (int it = 0; it < io.iters && pending > 0; ++it) {
        for (int c = 0; c < io.M; ++c) {
            const int a = io.ptr[c], d = io.ptr[c + 1] - a;
            VT m1[NV], m2[NV], pos[NV], sg[NV];
            for (int j = 0; j < NV; ++j) { m1[j] = big; m2[j] = big; pos[j] = zero; sg[j] = zero; }
            for (int k = 0; k < d; ++k) {
                const int16_t* Lp = io.L + size_t(io.idx[a + k]) * W;
                const int16_t* Rp = io.R + size_t(a + k) * W;
                const VT kv = zero + int16_t(k);
                for (int j = 0; j < NV; ++j) {
                    const VT t = vmax(vmin(ld(Lp + j * LV) - ld(Rp + j * LV), lim), nlim);
                    T[k][j] = t;
                    const VT neg = t < zero;
                    const VT av = (t ^ neg) - neg;
                    const VT lt = av < m1[j];
                    m2[j] = vmin(m2[j], lt ? m1[j] : av);
                    pos[j] = lt ? kv : pos[j];
                    m1[j] = lt ? av : m1[j];
                    sg[j] ^= neg;
                }
            }
            VT h1[NV], h2[NV];
            // normalisation 13/16 (0.8125): measured better than 0.75 for this rate-8/9 code
            for (int j = 0; j < NV; ++j) { h1[j] = (m1[j] >> 1) + (m1[j] >> 2) + (m1[j] >> 4); h2[j] = (m2[j] >> 1) + (m2[j] >> 2) + (m2[j] >> 4); }
            for (int k = 0; k < d; ++k) {
                int16_t* Lp = io.L + size_t(io.idx[a + k]) * W;
                int16_t* Rp = io.R + size_t(a + k) * W;
                const VT kv = zero + int16_t(k);
                for (int j = 0; j < NV; ++j) {
                    const VT mag = (pos[j] == kv) ? h2[j] : h1[j];
                    const VT neg = sg[j] ^ (T[k][j] < zero);
                    const VT r = (mag ^ neg) - neg;
                    st(Rp + j * LV, r);
                    st(Lp + j * LV, vmax(vmin(T[k][j] + r, lim), nlim));
                }
            }
        }
        // syndrome per lane: unsatisfied checks counted (M = 7200 fits int16)
        VT bad[NV], cnt[NV];
        for (int j = 0; j < NV; ++j) { bad[j] = zero; cnt[j] = zero; }
        for (int c = 0; c < io.M; ++c) {
            VT p[NV];
            for (int j = 0; j < NV; ++j) p[j] = zero;
            for (int e = io.ptr[c]; e < io.ptr[c + 1]; ++e) {
                const int16_t* Lp = io.L + size_t(io.idx[e]) * W;
                for (int j = 0; j < NV; ++j) p[j] ^= ld(Lp + j * LV) < zero;
            }
            for (int j = 0; j < NV; ++j) { bad[j] |= p[j]; cnt[j] -= p[j]; }
        }
        // give up on lanes that are not getting anywhere (measured on FY-4B frames with the
        // structure prior: at iteration 10 the frames that later converge have < 4% unsatisfied
        // checks, those that never do > 6%). The CPU goes to the frames that can still make it.
        const int giveUp = it + 1 >= 50 ? io.M * 21 / 1000 : it + 1 >= 25 ? io.M * 35 / 1000 : it + 1 >= 10 ? io.M * 58 / 1000 : io.M;
        for (int w = 0; w < io.lanes; ++w) {
            if (io.itOut[w] != -1) continue;
            if (cnt[w / LV][w % LV] > giveUp) { io.itOut[w] = -2; --pending; continue; }
        }
        for (int w = 0; w < io.lanes; ++w) {
            if (io.itOut[w] != -1 || bad[w / LV][w % LV]) continue;
            io.itOut[w] = it + 1;
            --pending;
            for (int i = 0; i < kN; ++i) io.hard[size_t(i) * W + size_t(w)] = io.L[size_t(i) * W + size_t(w)] < 0;
        }
    }
}

#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
__attribute__((target("avx2"))) void batchAvx2(const BatchIo& io) { batchKernel<V16, 1>(io); }
void batchBase(const BatchIo& io) { batchKernel<V8, 2>(io); }
bool cpuHasAvx2() {
    static const bool v = [] { __builtin_cpu_init(); return bool(__builtin_cpu_supports("avx2")) && !qEnvironmentVariableIsSet("FY4_NO_AVX2"); }();
    return v;
}
void runBatch(const BatchIo& io) { if (cpuHasAvx2()) batchAvx2(io); else batchBase(io); }
#else
void runBatch(const BatchIo& io) { batchKernel<V8, 2>(io); }
bool cpuHasAvx2() { return false; }
#endif

// Decode up to kLanes LLR vectors (positive = 0). ok[i] true when the lane converged; bits[i]
// receives its decisions; post[i] (optional) the posterior LLRs.
void decodeBatch(const std::vector<const float*>& in, int iters, std::vector<int>& itOut,
                 std::vector<std::vector<uint8_t>>& bits, std::vector<std::vector<float>>* post) {
    const Ldpc& code = ldpc();
    thread_local std::vector<int16_t> L, R;
    thread_local std::vector<uint8_t> H;
    const int lanes = int(in.size());
    L.assign(size_t(kN) * kLanes, 0);
    R.assign(code.idx.size() * kLanes, 0);
    H.assign(size_t(kN) * kLanes, 0);
    for (int w = 0; w < lanes; ++w)
        for (int i = 0; i < kN; ++i) {
            const float v = std::clamp(in[size_t(w)][i] * kQ, -float(kLmax), float(kLmax));
            L[size_t(i) * kLanes + size_t(w)] = int16_t(std::lrint(v));
        }
    int it[kLanes];
    BatchIo io{code.ptr.data(), code.idx.data(), kN - kK, L.data(), R.data(), iters, it, H.data(), lanes};
    runBatch(io);
    itOut.assign(it, it + lanes);
    bits.resize(size_t(lanes));
    if (post) post->resize(size_t(lanes));
    for (int w = 0; w < lanes; ++w) {
        auto& b = bits[size_t(w)];
        b.resize(kN);
        if (it[w] > 0) for (int i = 0; i < kN; ++i) b[size_t(i)] = H[size_t(i) * kLanes + size_t(w)];
        else for (int i = 0; i < kN; ++i) b[size_t(i)] = L[size_t(i) * kLanes + size_t(w)] < 0;
        if (post) {
            auto& pf = (*post)[size_t(w)];
            pf.resize(kN);
            for (int i = 0; i < kN; ++i) pf[size_t(i)] = float(L[size_t(i) * kLanes + size_t(w)]) / kQ;
        }
    }
}

// windowed-sinc interpolation table
constexpr int kInterpHalf = 12, kInterpSteps = 512;
const std::vector<float>& interpTable() {
    static const std::vector<float> t = [] {
        std::vector<float> w((kInterpSteps + 1) * 2 * kInterpHalf);
        for (int s = 0; s <= kInterpSteps; ++s) {
            const double fr = double(s) / kInterpSteps;
            for (int m = -kInterpHalf + 1; m <= kInterpHalf; ++m) {
                const double d = m - fr;
                const double win = 0.5 + 0.5 * std::cos(kPi * d / kInterpHalf);
                const double si = std::fabs(d) < 1e-12 ? 1.0 : std::sin(kPi * d) / (kPi * d);
                w[s * 2 * kInterpHalf + (m + kInterpHalf - 1)] = float(si * win);
            }
        }
        return w;
    }();
    return t;
}


double wrapPi(double a) { a = std::fmod(a + kPi, 2 * kPi); if (a < 0) a += 2 * kPi; return a - kPi; }

}  // namespace

// ================================================================ transport stream side
class Ts {
public:
    explicit Ts(const QString& dir) : dir_(dir) { dataPids[0x0BB9] = 0x0D; }   // FY-4B: MPE on 0x0BB9 even before a PMT is decoded
    ~Ts() { close(); }
    void bbframe(uint64_t frameIndex, const uint8_t* bits /* descrambled, kKbch */, bool continuous);
    void fillFrame() { ++fillFrames; nulls += kDfl / 1504; }
    uint64_t fillFrames = 0;
    void close() { if (ts_.isOpen()) ts_.close(); if (pcap_.isOpen()) pcap_.close(); if (cadu_.isOpen()) cadu_.close(); }
    // CCSDS layer (FY-4B HRIT specification sections 6, 8)
    uint64_t cadus = 0, sourcePackets = 0, spCrcErrors = 0, hritFiles = 0, keyFiles = 0, clearFiles = 0, partialFiles = 0;
    uint64_t caduGaps = 0, missingCadus = 0, caduCounterDiscontinuities = 0;
    std::map<int, uint64_t> vcids, apids;
    std::deque<QString> hritLog;
    void log(const QString& s) { hritLog.push_back(QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss ")) + s); if (hritLog.size() > 60) hritLog.pop_front(); }
    QJsonObject json() const;
    uint64_t packets = 0, nulls = 0, dataPkts = 0, crcErrors = 0, datagrams = 0, sections = 0, sectionCrcErrors = 0;
    std::map<int, uint64_t> pidCount;
    std::map<int, std::array<uint64_t, 4>> tscCount;      // TS transport_scrambling_control per PID
    std::array<uint64_t, 4> mpePayloadScr{}, mpeAddrScr{};
    std::map<int, uint64_t> tableIds;                      // on data PIDs
    QString patText, pmtText, sdtText;
    int pmtPid = -1;
    std::map<int, int> dataPids;                           // PID -> stream_type
    struct Flow { uint64_t packets = 0, bytes = 0; std::array<uint64_t, 256> hist{}; };
    std::map<QString, Flow> flows;
    std::map<QString, uint64_t> macs;
    std::deque<Snapshot::Packet> recent;
    uint64_t curFrame = 0;
private:
    void packet(const uint8_t* p);
    void sectionData(int pid, const uint8_t* p, int n, bool pusi);
    void section(int pid, const std::vector<uint8_t>& s);
    void ipDatagram(const uint8_t* p, int n);
    void openFiles();
    void cadu(const uint8_t* u);
    void spacePackets(int vcid, std::vector<uint8_t>& buf, bool one);
    void filePiece(int vcid, const uint8_t* p, int n);
    void completeFile(int apid, const std::vector<uint8_t>& data);
    QString dir_;
    QFile ts_, pcap_, cadu_;
    struct CaduPosition { uint32_t counter; uint64_t frame; };
    std::map<int, CaduPosition> lastVc_;
    std::map<int, std::vector<uint8_t>> partial_;
    struct FilePart { int seq = 0; int counter = 0; uint64_t length = 0; std::vector<uint8_t> data; bool headerSeen = false; };
    std::map<std::pair<int, int>, FilePart> files_;
    bool opened_ = false;
    std::vector<uint8_t> carry_;      // bytes of a user packet cut by the end of the previous BBFRAME
    std::vector<uint8_t> prevUp_;     // the previous user packet (187 bytes, sync removed) for its CRC-8
    bool havePrev_ = false;
    std::map<int, std::vector<uint8_t>> secBuf_;
    std::map<int, int> cc_;
};

void Ts::openFiles() {
    if (opened_) return;
    opened_ = true;
    QDir().mkpath(dir_);
    ts_.setFileName(QDir(dir_).filePath(QStringLiteral("FY4B_HRIT.ts")));
    ts_.open(QIODevice::WriteOnly);
    pcap_.setFileName(QDir(dir_).filePath(QStringLiteral("FY4B_HRIT_MPE.pcap")));
    if (pcap_.open(QIODevice::WriteOnly)) {
        const uint32_t hdr[6] = {0xa1b2c3d4u, 0x00040002u, 0, 0, 65535, 101};   // v2.4, LINKTYPE_RAW
        pcap_.write(reinterpret_cast<const char*>(hdr), sizeof hdr);
    }
}

void Ts::bbframe(uint64_t frameIndex, const uint8_t* bits, bool continuous) {
    curFrame = frameIndex;
    const BbHeader h = parseBb(bits);
    if (!h.crcOk || h.upl != 1504 || h.dfl <= 0 || h.dfl > kKbch - 80) return;
    const int nbytes = h.dfl / 8;
    std::vector<uint8_t> data(nbytes);
    for (int i = 0; i < nbytes; ++i) {
        int v = 0;
        for (int b = 0; b < 8; ++b) v = (v << 1) | bits[80 + i * 8 + b];
        data[i] = uint8_t(v);
    }
    const int first = h.syncd / 8;   // first byte of the first user packet (its CRC-8 byte)
    if (!continuous) { carry_.clear(); havePrev_ = false; }
    // complete the packet started in the previous frame
    if (!carry_.empty() && first <= nbytes) {
        carry_.insert(carry_.end(), data.begin(), data.begin() + first);
        if (carry_.size() == 188) {
            // carry_[0] is the CRC-8 of the packet before it
            if (havePrev_ && crc8Bytes(prevUp_.data(), 187) != carry_[0]) ++crcErrors;
            uint8_t pkt[188]; pkt[0] = 0x47; std::memcpy(pkt + 1, carry_.data() + 1, 187);
            prevUp_.assign(pkt + 1, pkt + 188); havePrev_ = true;
            packet(pkt);
        }
    }
    carry_.clear();
    int i = first;
    for (; i + 188 <= nbytes; i += 188) {
        if (havePrev_ && crc8Bytes(prevUp_.data(), 187) != data[i]) ++crcErrors;
        uint8_t pkt[188]; pkt[0] = 0x47; std::memcpy(pkt + 1, &data[i + 1], 187);
        prevUp_.assign(pkt + 1, pkt + 188); havePrev_ = true;
        packet(pkt);
    }
    if (i < nbytes) carry_.assign(data.begin() + i, data.end());
}

void Ts::packet(const uint8_t* p) {
    ++packets;
    const int pid = ((p[1] & 0x1F) << 8) | p[2];
    const bool pusi = p[1] & 0x40;
    const int tsc = (p[3] >> 6) & 3, afc = (p[3] >> 4) & 3;
    ++pidCount[pid];
    if (pid == 0x1FFF) { ++nulls; return; }
    {
        Snapshot::Packet r;
        r.time = QDateTime::currentDateTimeUtc().toString(QStringLiteral("HH:mm:ss.zzz"));
        r.frame = curFrame; r.pid = pid; r.cc = p[3] & 15; r.tsc = tsc; r.pusi = pusi;
        r.hex = QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(p), 188).toHex(' '));
        recent.push_back(std::move(r));
        if (recent.size() > 200) recent.pop_front();
    }
    openFiles();
    if (ts_.isOpen()) ts_.write(reinterpret_cast<const char*>(p), 188);
    ++tscCount[pid][tsc];
    int off = 4;
    if (afc == 2) return;
    if (afc == 3) off = 5 + p[4];
    if (off >= 188) return;
    const bool psi = pid == 0 || pid == 0x11 || pid == pmtPid;
    const bool data = dataPids.count(pid) > 0;
    if (data) ++dataPkts;
    if ((psi || data) && tsc == 0) sectionData(pid, p + off, 188 - off, pusi);
}

void Ts::sectionData(int pid, const uint8_t* p, int n, bool pusi) {
    auto& buf = secBuf_[pid];
    auto drain = [&] {
        while (buf.size() >= 3) {
            if (buf[0] == 0xFF) { buf.clear(); return; }
            const int len = 3 + (((buf[1] & 0x0F) << 8) | buf[2]);
            if (int(buf.size()) < len) return;
            section(pid, std::vector<uint8_t>(buf.begin(), buf.begin() + len));
            buf.erase(buf.begin(), buf.begin() + len);
        }
    };
    if (pusi) {
        const int ptr = p[0];
        if (1 + ptr > n) { buf.clear(); return; }
        if (!buf.empty()) { buf.insert(buf.end(), p + 1, p + 1 + ptr); drain(); }
        buf.assign(p + 1 + ptr, p + n);
        drain();
    } else if (!buf.empty()) {
        buf.insert(buf.end(), p, p + n);
        drain();
    }
    if (buf.size() > 8192) buf.clear();
}

void Ts::section(int pid, const std::vector<uint8_t>& s) {
    ++sections;
    const int tid = s[0];
    const bool syntax = s[1] & 0x80;
    if (syntax && s.size() >= 8 && crc32Mpeg(s.data(), int(s.size())) != 0) { ++sectionCrcErrors; return; }
    if (pid == 0 && tid == 0x00) {
        QStringList parts;
        for (size_t i = 8; i + 4 <= s.size() - 4; i += 4) {
            const int prog = (s[i] << 8) | s[i + 1], ppid = ((s[i + 2] & 0x1F) << 8) | s[i + 3];
            parts << QStringLiteral("program %1 -> PMT PID 0x%2").arg(prog).arg(ppid, 4, 16, QLatin1Char('0'));
            if (prog != 0) pmtPid = ppid;
        }
        patText = parts.join(QStringLiteral("; "));
        return;
    }
    if (pid == pmtPid && tid == 0x02 && s.size() > 16) {
        const int pcr = ((s[8] & 0x1F) << 8) | s[9];
        const int pil = ((s[10] & 0x0F) << 8) | s[11];
        QStringList parts;
        parts << QStringLiteral("program %1, PCR PID 0x%2").arg((s[3] << 8) | s[4]).arg(pcr, 4, 16, QLatin1Char('0'));
        size_t i = 12 + pil;
        while (i + 5 <= s.size() - 4) {
            const int st = s[i], epid = ((s[i + 1] & 0x1F) << 8) | s[i + 2], eil = ((s[i + 3] & 0x0F) << 8) | s[i + 4];
            QStringList d;
            for (size_t j = i + 5; j + 2 <= i + 5 + eil && j + 2 <= s.size();) { d << QStringLiteral("tag 0x%1").arg(s[j], 2, 16, QLatin1Char('0')); j += 2 + s[j + 1]; }
            parts << QStringLiteral("stream_type 0x%1 on PID 0x%2 (%3)").arg(st, 2, 16, QLatin1Char('0')).arg(epid, 4, 16, QLatin1Char('0')).arg(d.join(QStringLiteral(", ")));
            dataPids[epid] = st;
            i += 5 + eil;
        }
        pmtText = parts.join(QStringLiteral("; "));
        return;
    }
    if (pid == 0x11 && tid == 0x42) {
        QStringList parts;
        size_t i = 11;
        while (i + 5 <= s.size() - 4) {
            const int sid = (s[i] << 8) | s[i + 1];
            const int rs = s[i + 3] >> 5, freeCa = (s[i + 3] >> 4) & 1, dl = ((s[i + 3] & 0x0F) << 8) | s[i + 4];
            QStringList d;
            for (size_t j = i + 5; j + 2 <= i + 5 + dl && j + 2 <= s.size();) {
                const int tag = s[j], len = s[j + 1];
                if (tag == 0x48 && j + 2 + len <= s.size()) {
                    const int pl = s[j + 3];
                    const QString prov = QString::fromLatin1(reinterpret_cast<const char*>(&s[j + 4]), pl);
                    const int nl = s[j + 4 + pl];
                    const QString name = QString::fromLatin1(reinterpret_cast<const char*>(&s[j + 5 + pl]), nl);
                    d << QStringLiteral("service type 0x%1 \"%2\" / \"%3\"").arg(s[j + 2], 2, 16, QLatin1Char('0')).arg(prov, name);
                } else if (tag == 0x64 && len >= 2) {
                    d << QStringLiteral("data_broadcast id 0x%1").arg((s[j + 2] << 8) | s[j + 3], 4, 16, QLatin1Char('0'));
                } else d << QStringLiteral("tag 0x%1").arg(tag, 2, 16, QLatin1Char('0'));
                j += 2 + len;
            }
            parts << QStringLiteral("service %1 running %2 free_CA_mode %3 [%4]").arg(sid).arg(rs).arg(freeCa).arg(d.join(QStringLiteral("; ")));
            i += 5 + dl;
        }
        sdtText = parts.join(QStringLiteral(" | "));
        return;
    }
    if (dataPids.count(pid)) {
        ++tableIds[tid];
        if (tid == 0x3E && s.size() >= 16) {      // MPE datagram_section (EN 301 192)
            const int pscr = (s[5] >> 4) & 3, ascr = (s[5] >> 2) & 3, llc = (s[5] >> 1) & 1;
            ++mpePayloadScr[pscr]; ++mpeAddrScr[ascr];
            const QString mac = QStringLiteral("%1:%2:%3:%4:%5:%6").arg(s[11], 2, 16, QLatin1Char('0')).arg(s[10], 2, 16, QLatin1Char('0'))
                .arg(s[9], 2, 16, QLatin1Char('0')).arg(s[8], 2, 16, QLatin1Char('0')).arg(s[4], 2, 16, QLatin1Char('0')).arg(s[3], 2, 16, QLatin1Char('0'));
            ++macs[mac];
            int a = 12, b = int(s.size()) - 4;
            if (llc) a += 8;
            if (pscr == 0 && b > a) ipDatagram(&s[a], b - a);
        }
    }
}

void Ts::ipDatagram(const uint8_t* p, int n) {
    ++datagrams;
    openFiles();
    if (pcap_.isOpen()) {
        const qint64 ms = QDateTime::currentMSecsSinceEpoch();
        const uint32_t rec[4] = {uint32_t(ms / 1000), uint32_t((ms % 1000) * 1000), uint32_t(n), uint32_t(n)};
        pcap_.write(reinterpret_cast<const char*>(rec), sizeof rec);
        pcap_.write(reinterpret_cast<const char*>(p), n);
    }
    if (n < 20 || (p[0] >> 4) != 4) return;
    const int ihl = (p[0] & 15) * 4, proto = p[9];
    QString key = QStringLiteral("%1.%2.%3.%4 -> %5.%6.%7.%8 proto %9").arg(p[12]).arg(p[13]).arg(p[14]).arg(p[15])
        .arg(p[16]).arg(p[17]).arg(p[18]).arg(p[19]).arg(proto);
    int pay = ihl;
    if (proto == 17 && n >= ihl + 8) {
        key += QStringLiteral(" udp %1->%2").arg((p[ihl] << 8) | p[ihl + 1]).arg((p[ihl + 2] << 8) | p[ihl + 3]);
        pay = ihl + 8;
    }
    auto& f = flows[key];
    ++f.packets;
    for (int i = pay; i < n; ++i) { ++f.hist[p[i]]; ++f.bytes; }
    // UDP payload: whole 1024-byte CADUs (ASM 1ACFFC1D, VCDU version 1)
    if (proto == 17 && pay == ihl + 8) {
        const int len = std::min(n, (p[2] << 8) | p[3]) - pay;
        if (len > 0 && len % 1024 == 0)
            for (int i = 0; i < len; i += 1024) {
                const uint8_t* u = p + pay + i;
                if (u[0] == 0x1A && u[1] == 0xCF && u[2] == 0xFC && u[3] == 0x1D && (u[4] >> 6) == 1) cadu(u);
            }
    }
}

namespace {
uint16_t crc16Ccitt(const uint8_t* p, size_t n) {   // x^16+x^12+x^5+1, initial FFFF (CCSDS source packet trailer)
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; ++i) { c ^= uint16_t(p[i]) << 8; for (int b = 0; b < 8; ++b) c = (c & 0x8000) ? uint16_t((c << 1) ^ 0x1021) : uint16_t(c << 1); }
    return c;
}
uint64_t be(const uint8_t* p, int n) { uint64_t v = 0; for (int i = 0; i < n; ++i) v = (v << 8) | p[i]; return v; }
struct HritHeader { bool ok = false; int type = 0; uint32_t headerBytes = 0; uint64_t fileBytes = 0; QString name; bool keyHeader = false; int keyNumber = -1; };
// HRIT primary header (type 0, length 16) and the header records after it
HritHeader hritHeader(const std::vector<uint8_t>& d) {
    HritHeader h;
    if (d.size() < 16 || d[0] != 0 || d[1] != 0 || d[2] != 16) return h;
    h.type = d[3];
    h.headerBytes = uint32_t(be(&d[4], 4));
    const uint64_t dataBits = be(&d[8], 8);
    h.fileBytes = h.headerBytes + (dataBits + 7) / 8;
    if (h.headerBytes < 16 || h.fileBytes > (64ull << 20) || d.size() < h.headerBytes) return h;
    size_t o = 16;
    while (o < h.headerBytes) {
        if (o + 3 > h.headerBytes) return h;
        const int tag = d[o];
        const int span = int(be(&d[o + 1], 2));
        if (span < 3 || o + size_t(span) > h.headerBytes) return h;
        if (tag == 4) h.name = QString::fromLatin1(reinterpret_cast<const char*>(&d[o + 3]), span - 3).trimmed().remove(QChar(0));
        if (tag == 7 || tag == 9) { h.keyHeader = true; if (span >= 7) h.keyNumber = int(be(&d[o + 5], 2)); }
        o += size_t(span);
    }
    h.ok = true;
    return h;
}
}  // namespace

void Ts::cadu(const uint8_t* u) {
    openFiles();
    if (!cadu_.isOpen()) { cadu_.setFileName(QDir(dir_).filePath(QStringLiteral("FY4B_HRIT.cadu"))); cadu_.open(QIODevice::WriteOnly); }
    if (cadu_.isOpen()) cadu_.write(reinterpret_cast<const char*>(u), 1024);
    ++cadus;
    const int vcid = u[5] & 63;
    ++vcids[vcid];
    if (vcid == 63) return;
    const uint32_t counter = uint32_t(be(u + 6, 3));
    const auto last = lastVc_.find(vcid);
    if (last != lastVc_.end() && ((last->second.counter + 1) & 0xFFFFFF) != counter) {
        const uint32_t distance = (counter - last->second.counter) & 0xFFFFFF;
        // Count forward gaps that can fit in the intervening BBFRAMEs, including a partial
        // datagram at either end. Resets and out-of-order counters can jump much farther.
        constexpr uint64_t cadusPerFrame = (kKbch - 80) / (8 * 1024) + 1;
        const uint64_t capacity = (curFrame - last->second.frame + 2) * cadusPerFrame;
        if (distance > 1 && distance < 0x800000 && distance <= capacity) {
            ++caduGaps;
            missingCadus += distance - 1;
        } else {
            ++caduCounterDiscontinuities;
        }
        // The in-progress packet and files cannot be assembled across a discontinuity.
        partial_.erase(vcid);
        for (auto it = files_.begin(); it != files_.end();) { if (it->first.first == vcid) { ++partialFiles; it = files_.erase(it); } else ++it; }
    }
    lastVc_[vcid] = {counter, curFrame};
    const int ptr = int(be(u + 10, 2)) & 0x7FF;
    const uint8_t* body = u + 12;
    constexpr int BL = 1012;
    auto& pend = partial_[vcid];
    if (ptr == 2047) {   // no packet starts here
        if (!pend.empty()) { pend.insert(pend.end(), body, body + BL); spacePackets(vcid, pend, true); }
        return;
    }
    if (ptr >= BL) { pend.clear(); return; }
    if (!pend.empty()) { pend.insert(pend.end(), body, body + ptr); spacePackets(vcid, pend, true); }
    pend.assign(body + ptr, body + BL);
    spacePackets(vcid, pend, false);
}

// buf starts at a packet header; complete packets are taken out, an incomplete tail stays in buf
void Ts::spacePackets(int vcid, std::vector<uint8_t>& buf, bool one) {
    size_t o = 0;
    while (buf.size() - o >= 6) {
        const uint8_t* p = &buf[o];
        if (p[0] >> 5) { buf.clear(); return; }                    // version must be 0
        const size_t total = 7 + size_t(be(p + 4, 2));
        if (total < 8 || total > 8198) { buf.clear(); return; }
        if (buf.size() - o < total) break;
        const int apid = int(be(p, 2)) & 0x7FF;
        if (apid != 0x7FF) {
            if (crc16Ccitt(p + 6, total - 6) == 0) filePiece(vcid, p, int(total));
            else ++spCrcErrors;
        }
        o += total;
        if (one) { buf.clear(); return; }
    }
    buf.erase(buf.begin(), buf.begin() + std::ptrdiff_t(o));
}

void Ts::filePiece(int vcid, const uint8_t* p, int n) {
    const int apid = int(be(p, 2)) & 0x7FF;
    const int flag = p[2] >> 6, seq = int(be(p + 2, 2)) & 0x3FFF;
    const uint8_t* pay = p + 6;
    const int pl = n - 8;   // data field without the CRC-16
    ++sourcePackets; ++apids[apid];
    const auto key = std::make_pair(vcid, apid);
    if (flag == 1 || flag == 3) {   // first segment (or unsegmented): transport header, then the file
        if (files_.erase(key)) ++partialFiles;
        if (pl < 10) return;
        FilePart f;
        f.seq = seq; f.counter = int(be(pay, 2)); f.length = (be(pay + 2, 8) + 7) / 8;
        if (f.length < 16 || f.length > (64ull << 20)) return;
        f.data.assign(pay + 10, pay + pl);
        files_[key] = std::move(f);
    } else {
        auto it = files_.find(key);
        if (it == files_.end()) return;
        if (seq != ((it->second.seq + 1) & 0x3FFF)) { files_.erase(it); ++partialFiles; return; }
        it->second.seq = seq;
        it->second.data.insert(it->second.data.end(), pay, pay + pl);
    }
    auto& f = files_[key];
    if (f.data.size() > f.length) { files_.erase(key); ++partialFiles; return; }
    if (!f.headerSeen) {
        const HritHeader h = hritHeader(f.data);
        if (h.ok) {
            f.headerSeen = true;
            log(QStringLiteral("APID %1: %2%3").arg(apid).arg(h.name.isEmpty() ? QStringLiteral("file type %1").arg(h.type) : h.name)
                .arg(h.keyHeader ? QStringLiteral(" (encrypted, key %1)").arg(h.keyNumber) : QStringLiteral(" (no key header)")));
        }
    }
    if (flag == 2 || flag == 3 || f.data.size() == f.length) {
        std::vector<uint8_t> d = std::move(f.data);
        const uint64_t want = f.length;
        files_.erase(key);
        if (d.size() == want) completeFile(apid, d); else ++partialFiles;
    }
}

void Ts::completeFile(int apid, const std::vector<uint8_t>& data) {
    const HritHeader h = hritHeader(data);
    if (!h.ok || h.fileBytes != data.size()) { ++partialFiles; return; }
    ++hritFiles;
    if (h.keyHeader || h.type == 3) { ++keyFiles; log(QStringLiteral("complete, encrypted: %1").arg(h.name)); return; }
    QString name = h.name;
    name.replace(QRegularExpression(QStringLiteral("[<>:\"/\\\\|?*\\x00-\\x1f]")), QStringLiteral("_"));
    if (name.isEmpty()) name = QStringLiteral("APID%1_file%2").arg(apid).arg(hritFiles);
    QDir().mkpath(dir_);
    QFile out(QDir(dir_).filePath(name.left(120) + QStringLiteral(".hrit")));
    if (out.open(QIODevice::WriteOnly)) { out.write(reinterpret_cast<const char*>(data.data()), qint64(data.size())); ++clearFiles; }
    log(QStringLiteral("written: %1.hrit (%2 bytes)").arg(name.left(120)).arg(data.size()));
}

QJsonObject Ts::json() const {
    QJsonObject o;
    o[QStringLiteral("ts_packets")] = double(packets);
    o[QStringLiteral("null_packets")] = double(nulls);
    o[QStringLiteral("ts_crc8_errors")] = double(crcErrors);
    o[QStringLiteral("sections")] = double(sections);
    o[QStringLiteral("section_crc_errors")] = double(sectionCrcErrors);
    o[QStringLiteral("PAT")] = patText;
    o[QStringLiteral("PMT")] = pmtText;
    o[QStringLiteral("SDT")] = sdtText;
    QJsonObject pids;
    for (auto& [pid, n] : pidCount) {
        QJsonObject e; e[QStringLiteral("packets")] = double(n);
        auto it = tscCount.find(pid);
        if (it != tscCount.end()) {
            QJsonArray a; for (auto v : it->second) a.append(double(v));
            e[QStringLiteral("transport_scrambling_control_00_01_10_11")] = a;
        }
        pids[QStringLiteral("0x%1").arg(pid, 4, 16, QLatin1Char('0'))] = e;
    }
    o[QStringLiteral("pids")] = pids;
    QJsonObject mpe;
    mpe[QStringLiteral("datagrams")] = double(datagrams);
    QJsonArray ps, as;
    for (auto v : mpePayloadScr) ps.append(double(v));
    for (auto v : mpeAddrScr) as.append(double(v));
    mpe[QStringLiteral("payload_scrambling_control_00_01_10_11")] = ps;
    mpe[QStringLiteral("address_scrambling_control_00_01_10_11")] = as;
    QJsonObject tids; for (auto& [t, n] : tableIds) tids[QStringLiteral("0x%1").arg(t, 2, 16, QLatin1Char('0'))] = double(n);
    mpe[QStringLiteral("table_ids_on_data_pids")] = tids;
    QJsonObject m; for (auto& [k, n] : macs) m[k] = double(n);
    mpe[QStringLiteral("mac_addresses")] = m;
    QJsonArray fl;
    for (auto& [k, f] : flows) {
        double H = 0;
        for (auto c : f.hist) if (c) { const double q = double(c) / double(f.bytes); H -= q * std::log2(q); }
        QJsonObject e;
        e[QStringLiteral("flow")] = k; e[QStringLiteral("packets")] = double(f.packets); e[QStringLiteral("payload_bytes")] = double(f.bytes);
        e[QStringLiteral("payload_entropy_bits_per_byte")] = H;
        e[QStringLiteral("encryption_hint")] = f.bytes < 4096 ? QStringLiteral("too little data")
            : H > 7.95 ? QStringLiteral("random-looking (encrypted or compressed)") : QStringLiteral("structured (not encrypted as a whole)");
        fl.append(e);
    }
    mpe[QStringLiteral("flows")] = fl;
    o[QStringLiteral("mpe")] = mpe;
    QJsonObject cc;
    cc[QStringLiteral("cadus")] = double(cadus);
    cc[QStringLiteral("cadu_forward_gaps")] = double(caduGaps);
    cc[QStringLiteral("cadus_missing_estimate")] = double(missingCadus);
    cc[QStringLiteral("other_counter_discontinuities")] = double(caduCounterDiscontinuities);
    cc[QStringLiteral("source_packets")] = double(sourcePackets);
    cc[QStringLiteral("source_packet_crc_errors")] = double(spCrcErrors);
    cc[QStringLiteral("hrit_files_complete")] = double(hritFiles);
    cc[QStringLiteral("hrit_files_encrypted")] = double(keyFiles);
    cc[QStringLiteral("hrit_files_written_clear")] = double(clearFiles);
    cc[QStringLiteral("hrit_files_incomplete")] = double(partialFiles);
    QJsonObject vc; for (auto& [k, v] : vcids) vc[QString::number(k)] = double(v);
    QJsonObject ap; for (auto& [k, v] : apids) ap[QString::number(k)] = double(v);
    cc[QStringLiteral("vcids")] = vc; cc[QStringLiteral("apids")] = ap;
    QJsonArray lg; for (auto& s : hritLog) lg.append(s);
    cc[QStringLiteral("log")] = lg;
    o[QStringLiteral("ccsds")] = cc;
    return o;
}

namespace {
void nullChunkPrior(const float* l, std::vector<float>& pr);
double fillScore(const float* l);
bool checkBb(const std::vector<float>& L, std::vector<uint8_t>& cw);
}
void nullChunkPriorPublic(const float* l, std::vector<float>& pr) { nullChunkPrior(l, pr); }
bool checkBbPublic(const std::vector<float>& L, std::vector<uint8_t>& cw) { return checkBb(L, cw); }
void decodeBatchPublic(const std::vector<const float*>& in, int iters, std::vector<int>& its, std::vector<std::vector<uint8_t>>& bits) { decodeBatch(in, iters, its, bits, nullptr); }
bool bbCrcPublic(const std::vector<uint8_t>& cw) {
    uint8_t h[80];
    const auto& p = bbPrbs();
    for (int i = 0; i < 80; ++i) h[i] = cw[size_t(i)] ^ p[size_t(i)];
    return parseBb(h).crcOk;
}

// ================================================================ engine
struct Engine::Frame {
    uint64_t index = 0;
    std::vector<float> llr;                       // kN, codeword order, positive = 0
    std::vector<std::complex<float>> sym;         // kPayload, descrambled, unit amplitude
    float n0 = 1.f;                               // normalised noise variance
    float esn0Db = 0.f;
    float fillScore = 0.f;
};

Engine::Engine() : plh_(plheader((10 << 2) | 0)), descr_(goldDescrambler(0)) {}
Engine::~Engine() { stopWorkers(); if (ts_) ts_->close(); }

bool Engine::configure(double sampleRate, double symbolRate) {
    fs_ = sampleRate; rs_ = symbolRate;
    // Below 1.45 samples per symbol the measured FY-4B passband loses too much energy.
    configured_ = fs_ > 0 && rs_ > 0 && fs_ >= rs_ * 1.45;
    if (!configured_) return false;
    sps_ = fs_ / rs_;
    constexpr double beta = 0.35;
    // The matched filter is evaluated only where a symbol is wanted: at(t) sums the raw (mixed)
    // samples around t with the RRC taken at the fractional offset (polyphase table, 512 steps),
    // +-6 symbols (as good as +-8 here). No full-rate FIR and no second interpolator: ~1.6x less front-end CPU.
    auto rrcAt = [&](double t) {   // t in symbols
        if (std::fabs(t) < 1e-9) return 1 + beta * (4 / kPi - 1);
        if (std::fabs(std::fabs(4 * beta * t) - 1) < 1e-9)
            return beta / std::sqrt(2.0) * ((1 + 2 / kPi) * std::sin(kPi / (4 * beta)) + (1 - 2 / kPi) * std::cos(kPi / (4 * beta)));
        return (std::sin(kPi * t * (1 - beta)) + 4 * beta * t * std::cos(kPi * t * (1 + beta))) / (kPi * t * (1 - (4 * beta * t) * (4 * beta * t)));
    };
    rrcHalf_ = int(std::ceil(6 * sps_));
    double e = 0;
    for (int n = -rrcHalf_; n <= rrcHalf_; ++n) e += rrcAt(n / sps_) * rrcAt(n / sps_);
    const double norm = 1.0 / std::sqrt(e);
    atHalf_ = rrcHalf_ + 1;
    rrcTab_.assign(size_t(kInterpSteps + 1) * size_t(2 * atHalf_), 0.f);
    for (int s = 0; s <= kInterpSteps; ++s) {
        const double fr = double(s) / kInterpSteps;
        for (int j = -atHalf_ + 1; j <= atHalf_; ++j) {
            const double u = fr - j;   // offset of sample n0+j from t, in samples
            rrcTab_[size_t(s) * size_t(2 * atHalf_) + size_t(j + atHalf_ - 1)] = std::fabs(u) <= rrcHalf_ + 1e-9 ? float(rrcAt(u / sps_) * norm) : 0.f;
        }
    }
    rrc_.assign(1, 1.f);
    (void)ldpc(); (void)interpTable(); (void)bbPrbs();
    reset();
    return true;
}

void Engine::reset() {
    stopWorkers();
    ncoHz_ = 0; ncoPhase_ = 0;
    firHist_.clear();
    mf_.clear(); mfBase_ = 0; inCount_ = 0;   // mf_ holds the mixed input; index = input sample
    tracking_ = false; searchFrom_ = 0; hdr_.clear(); invert_ = false; searchBest_ = 0; haveCarrier_ = false; relocks_ = 0; framesSinceLock_ = 0; lastCoh_ = 0; frameNo_ = 0; tf_ = kFrame * sps_; fres_ = 0;
    ambiguityResolved_ = false; weak_ = 0;
    {
        std::lock_guard<std::mutex> g(dMutex_);
        nextDeliver_ = 0;
        mpeCadusSaved_ = 0;
        done_.clear();
        ts_.reset();
    }
    sessionDir_.clear(); stamp_.clear(); lastJsonMs_ = 0;
    locked_ = false; modcod_ = -1; esn0Hdr_ = 0; esn0Dec_ = 0; carrierHz_ = 0; lockMeasure_ = 0;
    seen_ = 0; decoded_ = 0; direct_ = 0; failed_ = 0; dropped_ = 0; fill_ = 0; acq_ = 0;
    for (auto& h : how_) h = 0;
    ambSplit_ = {}; ambCount_ = 0; ambTried_ = 0; ambM0_ = 0; ambShift_ = 0; lastDelivered_ = 0; lastDeliveredOk_ = false;
    { std::lock_guard<std::mutex> g(uMutex_); live_ = {}; completed_.clear(); }
}

void Engine::openSession() {
    if (!sessionDir_.isEmpty()) return;
    stamp_ = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd_HHmmss"));
    sessionDir_ = QDir(outputRoot_.isEmpty() ? QDir::currentPath() : outputRoot_).filePath(QStringLiteral("FY-4B HRIT/") + stamp_);
    std::lock_guard<std::mutex> g(dMutex_);
    ts_ = std::make_unique<Ts>(sessionDir_);
}

std::complex<float> Engine::at(double t) const {
    if (t < 0.0) return {};
    const int64_t n0 = int64_t(t);
    const double phase = (t - double(n0)) * kInterpSteps;
    const int bin = int(phase);
    const int step = bin + (phase - bin >= 0.5);
    const int L2 = 2 * atHalf_;
    const float* w = &rrcTab_[size_t(step) * size_t(L2)];
    int64_t i = n0 - atHalf_ + 1 - mfBase_;
    if (i < 0 || i + L2 > int64_t(mf_.size())) return {};
    const float* p = reinterpret_cast<const float*>(&mf_[size_t(i)]);
    float re = 0, im = 0;
    int m = 0;
#if defined(__SSE2__)
    // Vectorize the products while preserving the scalar tap summation order.
    __m128 sum = _mm_setzero_ps();
    for (; m + 4 <= L2; m += 4) {
        const __m128 taps = _mm_loadu_ps(w + m);
        const __m128 first = _mm_mul_ps(_mm_loadu_ps(p + 2 * m), _mm_unpacklo_ps(taps, taps));
        const __m128 second = _mm_mul_ps(_mm_loadu_ps(p + 2 * m + 4), _mm_unpackhi_ps(taps, taps));
        sum = _mm_add_ps(sum, first);
        sum = _mm_add_ps(sum, _mm_movehl_ps(first, first));
        sum = _mm_add_ps(sum, second);
        sum = _mm_add_ps(sum, _mm_movehl_ps(second, second));
    }
    re = _mm_cvtss_f32(sum);
    im = _mm_cvtss_f32(_mm_shuffle_ps(sum, sum, _MM_SHUFFLE(1, 1, 1, 1)));
#endif
    for (; m < L2; ++m) { re += p[2 * m] * w[m]; im += p[2 * m + 1] * w[m]; }
    return {re, im};
}

Engine::Result Engine::process(const std::vector<std::complex<float>>& iq) {
    Result res;
    if (!configured_ || iq.empty()) return res;
    if (threads_.empty()) startWorkers();
    openSession();
    // NCO only (the matched filter is applied per symbol in at())
    const size_t outStart = mf_.size();
    mf_.resize(outStart + iq.size());
    if (ncoHz_ == 0.0 && !invert_) std::copy(iq.begin(), iq.end(), mf_.begin() + std::ptrdiff_t(outStart));
    else {
        const double dph = -2 * kPi * ncoHz_ / fs_;
        std::complex<float> rot(float(std::cos(ncoPhase_)), float(std::sin(ncoPhase_)));
        const std::complex<float> step(float(std::cos(dph)), float(std::sin(dph)));
        std::complex<float>* out = mf_.data() + outStart;
        for (size_t i = 0; i < iq.size(); ++i) {
            out[i] = (invert_ ? std::conj(iq[i]) : iq[i]) * rot;
            rot *= step;
            if ((i & 255) == 255) rot /= std::abs(rot);
        }
        ncoPhase_ = std::fmod(ncoPhase_ + dph * double(iq.size()), 2 * kPi);
    }
    inCount_ += int64_t(iq.size());

    trackOrAcquire();

    // trim history
    int64_t keep = tracking_ && !hdr_.empty() ? int64_t(hdr_.back().tau) - 64 : searchFrom_ - 64;
    keep = std::min<int64_t>(keep, mfBase_ + int64_t(mf_.size()) - 4 * int64_t(kFrame * sps_));
    if (keep > mfBase_) {
        const size_t drop = size_t(keep - mfBase_);
        mf_.erase(mf_.begin(), mf_.begin() + std::ptrdiff_t(drop));
        mfBase_ = keep;
    }
    carrierHz_ = float(ncoHz_ + fres_);
    res.carrierOffsetHz = carrierHz_;
    res.symbols.swap(constOut_);
    constOut_.clear();

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - lastJsonMs_ > 30000) { lastJsonMs_ = now; writeJson(false); }
    return res;
}

void Engine::trackOrAcquire() {
    for (int guard = 0; guard < 64; ++guard) {
        const bool progressed = tracking_ ? trackNext() : acquire();
        if (!progressed) return;
    }
}

// Differential correlation of the 89 header symbol pairs: insensitive to the carrier offset.
bool Engine::acquire() {
    // Differential correlation with the 89 header symbol pairs (frequency tolerant), by FFT over a
    // window of 2^17 symbols; a start position counts only when the headers one and two frames
    // later agree too. Two timing phases (half a symbol apart).
    constexpr int NFFT = 1 << 18;   // 197k symbol positions (33 ms) per search: cheaper per second of signal
    const int64_t avail = mfBase_ + int64_t(mf_.size()) - atHalf_ - 2;
    if (searchFrom_ < mfBase_ + atHalf_) searchFrom_ = mfBase_ + atHalf_;
    if (double(searchFrom_) + (NFFT + 2) * sps_ >= double(avail)) return false;
    static const std::vector<std::complex<float>> HD = [this] {
        std::vector<std::complex<float>> h(NFFT);
        for (int m = 0; m < 89; ++m) h[size_t(m)] = plh_[size_t(m + 1)] * std::conj(plh_[size_t(m)]);
        nadirstation::fy4::headerFft<NFFT, false>(h);
        return h;
    }();
    const int positions = NFFT - 2 * kFrame - 100;
    double bestM = 0; int bestN = -1; double bestPh = 0; std::complex<double> bestC;
    std::vector<std::complex<float>> s(NFFT + 1), D(NFFT);
    std::vector<float> mag(NFFT + 1);
    std::vector<std::complex<float>> view;
    for (int phi = 0; phi < 2; ++phi) {
        const double ph = phi * 0.5;
        for (int n = 0; n <= NFFT; ++n) s[size_t(n)] = at(double(searchFrom_) + (n + ph) * sps_);
        if (phi == 0) {
            double e = 0; for (int n = 0; n < 2000; ++n) e += std::norm(s[size_t(n)]);
            const float g = float(1.0 / std::sqrt(std::max(e / 2000, 1e-12)));
            for (int n = 0; n < 2000; n += 5) view.push_back(s[size_t(n)] * g);
        }
        mag[0] = 0;
        for (int n = 0; n < NFFT; ++n) {
            D[size_t(n)] = s[size_t(n + 1)] * std::conj(s[size_t(n)]);
            mag[size_t(n + 1)] = mag[size_t(n)] + std::abs(D[size_t(n)]);
        }
        nadirstation::fy4::headerFft<NFFT, false>(D);
        for (int k = 0; k < NFFT; ++k) D[size_t(k)] *= std::conj(HD[size_t(k)]);
        nadirstation::fy4::headerFft<NFFT, true>(D);   // D[n] * NFFT = sum_m d[n+m] conj(hd[m])
        const float sc = 1.f / float(NFFT);
        for (int n = 0; n < positions; ++n) {
            double mn = 1e9;
            for (int j = 0; j < 3 && mn > bestM; ++j) {
                const int o = n + j * kFrame;
                const double e = std::max(double(mag[size_t(o + 89)] - mag[size_t(o)]), 1e-9);
                mn = std::min(mn, std::abs(D[size_t(o)]) * sc / e);
            }
            if (mn > bestM) {
                bestM = mn; bestN = n; bestPh = ph;
                bestC = std::complex<double>(D[size_t(n)] + D[size_t(n + kFrame)] + D[size_t(n + 2 * kFrame)]);
            }
        }
    }
    lockMeasure_ = float(bestM);
    searchBest_ = std::max(searchBest_ * 0.8, bestM);
    constOut_ = std::move(view);
    if (bestN < 0 || bestM < 0.35) {
        // live: one window in three (a search costs ~3x the signal it covers on a PC core; the frames
        // repeat every 5.4 ms, so the next window searched finds them just as well)
        searchFrom_ += int64_t(double(positions) * sps_) * (blocksForDecoder() ? 1 : 3);
        // a search costs more than the signal it covers: while nothing is locked there is no point
        // in working through a backlog, so when more than one window behind, jump to the newest
        // samples (the receiver is never held up by the search)
        const int64_t newest = avail - int64_t((NFFT + 2) * sps_) - 1;
        if (!blocksForDecoder() && searchFrom_ < newest - int64_t(double(positions) * sps_)) searchFrom_ = newest;
        return true;
    }
    double f = std::arg(bestC) / (2 * kPi) * rs_;
    // after a loss of lock (receiver overflow, a gap in the samples) the carrier is still the one we
    // had: the differential estimate is only good to a few kHz, so take the old frequency outright
    const bool relock = haveCarrier_ && std::fabs((ncoHz_ + f) - lastCarrierHz_) < 20000.0;
    if (relock) f = lastCarrierHz_ - ncoHz_;
    if (!relock && std::fabs(f) > rs_ / 4) {
        // A pi/2-BPSK header seen with I and Q swapped looks like the header shifted by half the
        // symbol rate: the receiver delivers the spectrum mirrored. Conjugate the input from now on.
        invert_ = !invert_;
        ncoHz_ = -ncoHz_;
        searchFrom_ = inCount_ - rrcHalf_;
        std::lock_guard<std::mutex> g(uMutex_);
        live_.message = QStringLiteral("FY-4B HRIT-II: spectrum %1 (I/Q swapped by the receiver); conjugating the input")
            .arg(invert_ ? QStringLiteral("inverted") : QStringLiteral("back to normal"));
        return true;
    }
    if (!relock) {
        // A one-symbol differential correlator locates the header but its phase
        // is a noisy frequency estimate. A longer lag across three detected
        // PLHEADERs gives substantially better frequency resolution. Use the
        // original estimate only to select the lag's unambiguous interval.
        constexpr int lag = 32;
        const double start = double(searchFrom_) + (bestN + bestPh) * sps_;
        std::complex<double> evidence{};
        double support = 0.0;
        std::array<std::array<std::complex<double>, kPlh>, 3> headers;
        for (int j = 0; j < int(headers.size()); ++j) {
            auto& header = headers[size_t(j)];
            for (int i = 0; i < kPlh; ++i) {
                const auto z = at(start + (j * kFrame + i) * sps_);
                header[size_t(i)] = std::complex<double>(z * std::conj(plh_[size_t(i)]));
            }
            for (int i = 0; i + lag < kPlh; ++i) {
                const auto pair = header[size_t(i + lag)] * std::conj(header[size_t(i)]);
                evidence += pair;
                support += std::abs(pair);
            }
        }
        if (support > 0 && std::abs(evidence) >= 0.25 * support) {
            const double span = rs_ / lag;
            const double estimate = std::arg(evidence) * span / (2 * kPi);
            const double unwrapped = estimate + std::round((f - estimate) / span) * span;
            if (std::fabs(unwrapped - f) <= 0.25 * span) {
                const auto step = std::polar(1.0, -2 * kPi * unwrapped / rs_);
                double coherentPower = 0.0, power = 0.0;
                for (const auto& header : headers) {
                    std::complex<double> sum{}, rotation(1, 0);
                    for (const auto sample : header) {
                        sum += sample * rotation;
                        power += std::norm(sample);
                        rotation *= step;
                    }
                    coherentPower += std::norm(sum) / kPlh;
                }
                const double ratio = coherentPower / std::max(power - coherentPower, 1e-12);
                const double headerSnrDb = 10 * std::log10(std::max(ratio, 1e-12));
                // Leave steady, strong acquisitions alone, and avoid replacing
                // the estimate when the coherent fit is too noisy to trust.
                if (headerSnrDb >= 1.5 && headerSnrDb < 5.0) f = unwrapped;
            }
        }
    }
    // FY-4B at 4-6 dB: the differential estimate is only good to a few kHz, so retuning at 3 kHz (as
    // for FY-4C) chased its own noise and never let go. The payload 4th power (buildFrame) pulls in
    // anything within +-11 kHz, so only a large offset retunes the NCO.
    if (!relock && std::fabs(f) > 15000) {
        // retune the NCO and look again on samples filtered with the new frequency
        ncoHz_ += f;
        if (std::fabs(ncoHz_) > 250000) ncoHz_ = 0;   // beyond any oscillator error: a false detection
        searchFrom_ = inCount_ - rrcHalf_;
        return true;
    }
    // start tracking at the header found; the residual stays in the symbol domain
    tracking_ = true;
    fres_ = f;
    hdr_.clear();
    weak_ = 0;
    tf_ = kFrame * sps_;
    // QPSK: the payload phase comes from the 4th power of the symbols (buildFrame), so the
    // 1/Tframe ambiguity of the header-to-header phase never has to be resolved
    ambiguityResolved_ = true;
    ambSplit_ = {}; ambCount_ = 0; ambTried_ = 0; ambM0_ = 0; ambShift_ = 0;
    if (relock) {
        // same carrier as before the loss: keep its fine frequency and 1/Tframe alias
        fres_ = lastFres_ + (lastNcoHz_ - ncoHz_);
        ambShift_ = lastAmbShift_;
        ambiguityResolved_ = true;
        ++relocks_;
    }
    Hdr h;
    const double tau = double(searchFrom_) + (bestN + bestPh) * sps_;
    if (!findHeader(tau, h)) { tracking_ = false; searchFrom_ += int64_t(kFrame * sps_); return true; }
    hdr_.push_back(h);
    // MODCOD from the PLS code
    {
        const double ph = h.phase;
        double best = -1e9; int bp = -1;
        std::vector<std::complex<float>> r(64);
        for (int m = 0; m < 64; ++m)
            r[m] = at(h.tau + (26 + m) * sps_) * std::complex<float>(std::polar(1.0, -ph - 2 * kPi * fres_ * (26 + m - 45) / rs_));
        for (int p = 0; p < 128; ++p) {
            const auto ref = plheader(p);
            double c = 0;
            for (int m = 0; m < 64; ++m) c += (r[m] * std::conj(ref[26 + m])).real();
            if (c > best) { best = c; bp = p; }
        }
        modcod_ = bp;
    }
    locked_ = true;
    framesSinceLock_ = 0;
    return true;
}

bool Engine::findHeader(double tauPred, Hdr& out) {
    const double need = tauPred + (kPlh + 1) * sps_ + 0.6 * sps_;
    if (need + atHalf_ + 2 >= double(mfBase_ + int64_t(mf_.size()))) return false;
    if (tauPred - 0.6 * sps_ - atHalf_ < double(mfBase_)) return false;
    std::vector<std::complex<float>> rot(kPlh);
    for (int m = 0; m < kPlh; ++m) rot[m] = std::conj(plh_[m]) * std::complex<float>(std::polar(1.0, -2 * kPi * fres_ * (m - 45) / rs_));
    auto corr = [&](double tau, double* energy) {
        std::complex<double> c; double e = 0;
        for (int m = 0; m < kPlh; ++m) {
            const auto v = at(tau + m * sps_);
            c += std::complex<double>(v * rot[m]); e += std::norm(v);
        }
        if (energy) *energy = e;
        return c / double(kPlh);
    };
    constexpr int K = 9;
    double best = -1, bestD = 0;
    double mags[2 * K + 1];
    for (int i = -K; i <= K; ++i) {
        const double d = i * (0.5 / K) * sps_;
        mags[i + K] = std::abs(corr(tauPred + d, nullptr));
        if (mags[i + K] > best) { best = mags[i + K]; bestD = i; }
    }
    double frac = 0;
    const int bi = int(bestD) + K;
    if (bi > 0 && bi < 2 * K) {
        const double y0 = mags[bi - 1], y1 = mags[bi], y2 = mags[bi + 1], den = y0 - 2 * y1 + y2;
        if (den < 0) frac = std::clamp(0.5 * (y0 - y2) / den, -0.5, 0.5);
    }
    const double tau = tauPred + (bestD + frac) * (0.5 / K) * sps_;
    double e = 0;
    const auto c = corr(tau, &e);
    out.tau = tau; out.c = c; out.phase = std::arg(c);
    out.c1 = {}; out.c2 = {};
    for (int m = 0; m < kPlh; ++m) {
        const auto v = std::complex<double>(at(tau + m * sps_) * rot[m]);
        (m < kPlh / 2 ? out.c1 : out.c2) += v;
    }
    // amplitude and noise from the de-rotated header symbols
    double a = 0, n0 = 0;
    const std::complex<float> derot = std::polar(1.f, float(-out.phase));
    std::vector<std::complex<float>> hs(kPlh);
    for (int m = 0; m < kPlh; ++m) { hs[m] = at(tau + m * sps_) * rot[m] * derot; a += hs[m].real(); }
    a /= kPlh;
    for (int m = 0; m < kPlh; ++m) n0 += std::norm(hs[m] - std::complex<float>(float(a), 0.f));
    n0 /= kPlh;
    out.amp = a; out.n0 = std::max(n0, 1e-12);
    out.metric = std::abs(c) / std::sqrt(std::max(e / kPlh, 1e-12));
    return true;
}

bool Engine::trackNext() {
    if (hdr_.empty()) { tracking_ = false; return true; }
    const Hdr prev = hdr_.back();
    Hdr h;
    if (!findHeader(prev.tau + tf_, h)) return false;
    lockMeasure_ = float(h.metric);
    if (h.metric < 0.30) {
        if (++weak_ >= 3) {
            // remember the carrier: a gap in the samples (receiver overflow) moves the timing, not the frequency
            // only a carrier held for a while, with a trustworthy 4th-power estimate, is reused
            if (ambiguityResolved_ && framesSinceLock_ >= 50 && lastCoh_ > 0.6) { haveCarrier_ = true; lastCarrierHz_ = ncoHz_ + fres_; lastFres_ = fres_; lastAmbShift_ = ambShift_; lastNcoHz_ = ncoHz_; }
            else haveCarrier_ = false;
            tracking_ = false; locked_ = false;
            searchFrom_ = int64_t(prev.tau + tf_);
            {
                std::lock_guard<std::mutex> g(uMutex_);
                live_.message = QStringLiteral("FY-4B HRIT-II: PLHEADER lost, searching again");
            }
            return true;
        }
        h.tau = prev.tau + tf_;     // flywheel
    } else {
        weak_ = 0;
        tf_ += 0.05 * ((h.tau - prev.tau) - tf_);
    }
    const double tfSec = tf_ / fs_;
    const double dphi = wrapPi(h.phase - prev.phase - 2 * kPi * fres_ * tfSec);
    if (h.metric >= 0.30) fres_ += 0.15 * dphi / (2 * kPi * tfSec);
    const double snr = (h.amp * h.amp) / h.n0;
    if (h.metric >= 0.30) esn0Hdr_ = esn0Hdr_.load() == 0.0 ? 10 * std::log10(std::max(snr, 1e-3)) : 0.9 * esn0Hdr_.load() + 0.1 * (10 * std::log10(std::max(snr, 1e-3)));
    hdr_.push_back(h);
    if (hdr_.size() > 4) hdr_.pop_front();
    ++frameNo_;
    ++seen_;
    ++framesSinceLock_;
    emitPayload(frameNo_ - 1);
    return true;
}

// Payload of frame k between headers a and b: a carrier ramp between the two header phases, then
// the QPSK 4th-power phase (420-symbol windows, unwrapped from the first header's phase) on top.
std::shared_ptr<Engine::Frame> Engine::buildFrame(const Hdr& a, const Hdr& b, int64_t k, double shiftHz, bool withLlr) {
    const double T = b.tau - a.tau;
    const double tfSec = T / fs_;
    const double fUse = fres_ + shiftHz;
    const double adv = 2 * kPi * fUse * tfSec + wrapPi(b.phase - a.phase - 2 * kPi * fUse * tfSec);
    auto f = std::make_shared<Frame>();
    f->index = uint64_t(k);
    f->sym.resize(kPayload);
    const double amp = std::max(0.5 * (a.amp + b.amp), 1e-9);
    const double n0 = 0.5 * (a.n0 + b.n0) / (amp * amp);
    f->n0 = float(n0);
    f->esn0Db = float(10 * std::log10(1.0 / std::max(n0, 1e-9)));
    const double ph0 = a.phase + adv * (double(kPlh) / kFrame - 45.0 / kFrame);
    const double dph = adv / kFrame;
    std::complex<double> rot = std::polar(1.0 / amp, -ph0);
    const std::complex<double> step = std::polar(1.0, -dph);
    const double dt = T / kFrame;
    for (int i = 0; i < kPayload; ++i) {
        f->sym[size_t(i)] = at(a.tau + (kPlh + i) * dt) * std::complex<float>(rot) * descr_[size_t(i)];
        rot *= step;
        if ((i & 2047) == 2047) rot *= (1.0 / amp) / std::abs(rot);
    }
    // The 64-symbol fourth-power estimate is precise but wraps at Rs/512. Check a 32-symbol
    // lag from the same samples to disambiguate larger offsets left by header acquisition.
    {
        constexpr int W4 = 64;
        std::complex<double> d4, prevAcc, dShort, prevShort;
        double dmag = 0, shortMag = 0;
        for (int w = 0; w + W4 <= kPayload; w += W4) {
            const auto accumulate = [&](int start) {
                std::complex<double> sum;
                for (int i = start; i < start + W4 / 2; ++i) {
                    const std::complex<double> s(f->sym[size_t(i)]);
                    const double m2 = std::norm(s);
                    if (m2 > 1e-12) { const auto s2 = s * s; sum -= s2 * s2 / m2; }
                }
                return sum;
            };
            const auto first = accumulate(w);
            const auto second = accumulate(w + W4 / 2);
            const auto acc = first + second;
            if (w > 0) {
                const auto a = acc * std::conj(prevAcc);
                const auto b = first * std::conj(prevShort);
                d4 += a; dmag += std::abs(a);
                dShort += b; shortMag += std::abs(b);
            }
            const auto within = second * std::conj(first);
            dShort += within; shortMag += std::abs(within);
            prevAcc = acc;
            prevShort = second;
        }
        const double period = rs_ / (4 * W4);
        double f4 = std::arg(d4) * period / (2 * kPi);
        if (shortMag > 0 && std::abs(dShort) >= 0.35 * shortMag) {
            const double shortHz = std::arg(dShort) * period / kPi;
            const double alias = f4 + std::round((shortHz - f4) / period) * period;
            if (std::fabs(shortHz - alias) < 0.12 * period) f4 = alias;
        }
        // coherence of the estimate: ~0.9 at Es/N0 5.7 dB, ~0.4-0.7 near 4 dB (tens to hundreds of Hz
        // off), 0.05 on noise. Below 0.5 the frame is left alone; the loop is fed only above 0.6, and
        // by at most 300 Hz per frame, so a run of bad frames cannot walk the carrier away.
        const double coh = dmag > 0 ? std::abs(d4) / dmag : 0.0;
        lastCoh_ = 0.9 * lastCoh_ + 0.1 * coh;
        if (coh >= 0.5 && std::fabs(f4) > 5.0) {
            const std::complex<double> st = std::polar(1.0, -2 * kPi * f4 / rs_);
            std::complex<double> r(1, 0);
            for (int i = 0; i < kPayload; ++i) {
                f->sym[size_t(i)] *= std::complex<float>(r);
                r *= st;
                if ((i & 4095) == 4095) r /= std::abs(r);
            }
        }
        // DSP thread (emitPayload). Large steps only on a clean estimate (pull-in after acquisition)
        if (coh >= 0.8) fres_ += std::clamp(0.5 * f4, -1500.0, 1500.0);
        else if (coh >= 0.6) fres_ += std::clamp(0.3 * f4, -300.0, 300.0);
    }
    // residual phase: -(s^4)/|s|^2 per window (QPSK at +-45 degrees has s^4 = -1)
    constexpr int W = 420;
    constexpr int nw = kPayload / W;
    std::array<double, nw> th{};
    double prev = 0.0;   // the ramp starts at the header phase: residual 0 there
    for (int w = 0; w < nw; ++w) {
        std::complex<double> acc;
        for (int i = w * W; i < (w + 1) * W; ++i) {
            const std::complex<double> s(f->sym[size_t(i)]);
            const double m2 = std::norm(s);
            if (m2 > 1e-12) { const auto s2 = s * s; acc -= s2 * s2 / m2; }
        }
        double t = std::arg(acc) / 4;
        t += std::round((prev - t) / (kPi / 2)) * (kPi / 2);   // nearest to the previous window
        th[size_t(w)] = t; prev = t;
    }
    // light smoothing, then linear interpolation between window centres
    auto sm = th;
    for (int w = 1; w + 1 < nw; ++w) sm[size_t(w)] = 0.25 * th[size_t(w - 1)] + 0.5 * th[size_t(w)] + 0.25 * th[size_t(w + 1)];
    // Each interpolation segment has constant phase slope. Start a fresh oscillator at
    // every window boundary and step it in double precision through that window.
    const auto rotate = [&](int start, int end, double phase, double slope) {
        auto correction = std::polar(1.0, -phase);
        const auto increment = std::polar(1.0, -slope);
        for (int i = start; i < end; ++i) {
            f->sym[size_t(i)] *= std::complex<float>(correction);
            correction *= increment;
        }
    };
    constexpr double center = (W - 1) / 2.0;
    constexpr int firstBoundary = (W + 1) / 2;
    const double initialSlope = sm.front() / (W / 2.0 + 45.0);
    rotate(0, firstBoundary, sm.front() - center * initialSlope, initialSlope);
    for (int w = 0; w + 1 < nw; ++w) {
        const double slope = (sm[size_t(w + 1)] - sm[size_t(w)]) / W;
        const int start = firstBoundary + w * W;
        rotate(start, start + W, sm[size_t(w)] + (firstBoundary - center) * slope, slope);
    }
    const auto lastCorrection = std::complex<float>(std::polar(1.0, -sm.back()));
    for (int i = firstBoundary + (nw - 1) * W; i < kPayload; ++i)
        f->sym[size_t(i)] *= lastCorrection;
    if (withLlr) prepareFrame(*f);
    return f;
}

// QPSK max-log LLRs (exact for QPSK): bit 2i from I, bit 2i+1 from Q; no interleaver. Worker threads.
void Engine::prepareFrame(Frame& f) {
    f.llr.resize(kN);
    const float g = float(2.0 * std::sqrt(2.0) / std::max(double(f.n0), 1e-6));
    for (int i = 0; i < kPayload; ++i) {
        f.llr[size_t(2 * i)] = std::clamp(g * f.sym[size_t(i)].real(), -30.f, 30.f);
        f.llr[size_t(2 * i + 1)] = std::clamp(g * f.sym[size_t(i)].imag(), -30.f, 30.f);
    }
}

// Without pilots the carrier between two headers is known only modulo 1/Tframe. A first estimate
// comes from the phase step between the two halves of many headers; the alias is then the one with
// which a frame decodes (content-agnostic null-stretch prior, so any fill frame does).
void Engine::resolveAmbiguity(int64_t k) {
    const Hdr& a = hdr_[hdr_.size() - 2];
    const Hdr& b = hdr_[hdr_.size() - 1];
    ambSplit_ += b.c2 * std::conj(b.c1);
    ++ambCount_;
    if (ambCount_ < 48) return;
    const double tfSec = (b.tau - a.tau) / fs_;
    if (ambCount_ == 48) {
        // the split-header phase step measures the residual on top of fres_ to about +-150 Hz:
        // take it whole (the acquisition estimate can be kHz off), the alias is then within +-3
        const double fSplit = std::arg(ambSplit_) / (2 * kPi * (kPlh / 2) / rs_);
        fres_ += fSplit;
        ambM0_ = 0;
        return;   // the next frame's headers are measured with the corrected frequency
    }
    ++ambTried_;
    const int span = ambTried_ > 12 ? 8 : 3;
    std::vector<int> order{0};
    for (int d = 1; d <= span; ++d) { order.push_back(d); order.push_back(-d); }
    // all candidates decoded together, one lane each (content-agnostic null-stretch prior)
    std::vector<std::vector<float>> ins;
    std::vector<int> ms;
    for (int d : order) {
        if (int(ins.size()) == kLanes) break;
        const int m = ambM0_ + d;
        auto f = buildFrame(a, b, k, m / tfSec, true);
        if (f->esn0Db < 3.0f) break;
        std::vector<float> pr;
        nullChunkPriorPublic(f->llr.data(), pr);
        std::vector<float> in(f->llr.begin(), f->llr.end());
        for (int i = 0; i < kK; ++i) in[size_t(i)] = std::clamp(in[size_t(i)] + pr[size_t(i)], -60.f, 60.f);
        ins.push_back(std::move(in));
        ms.push_back(m);
    }
    if (!ins.empty()) {
        std::vector<const float*> ptrs;
        for (auto& v : ins) ptrs.push_back(v.data());
        std::vector<int> its;
        std::vector<std::vector<uint8_t>> bits;
        decodeBatchPublic(ptrs, 40, its, bits);
        for (size_t j = 0; j < ms.size(); ++j) {
            if (its[j] <= 0 || !bbCrcPublic(bits[j])) continue;
            ambShift_ = ms[j] / tfSec;
            ambiguityResolved_ = true;
            std::lock_guard<std::mutex> g(uMutex_);
            live_.message = QStringLiteral("FY-4B HRIT-II: carrier alias resolved (%1 x 1/Tframe), residual %2 Hz")
                .arg(ms[j]).arg(fres_ + ambShift_, 0, 'f', 1);
            return;
        }
    }
    if (ambTried_ > 40) {
        // no alias decodes: the lock is probably false (or the SNR too low); search afresh
        ambTried_ = 0; ambCount_ = 0; ambSplit_ = {};
        tracking_ = false; locked_ = false;
        searchFrom_ = int64_t(b.tau);
        std::lock_guard<std::mutex> g(uMutex_);
        live_.message = QStringLiteral("FY-4B HRIT-II: no frame decodes after 40 tries; searching again (Es/N0 header %1 dB)").arg(esn0Hdr_.load(), 0, 'f', 1);
    }
}

void Engine::emitPayload(int64_t k) {
    if (hdr_.size() < 2) {
        if (blocksForDecoder()) deliver(uint64_t(k), {}, false, {}, false);
        return;
    }
    if (modcod_.load() != (10 << 2)) {   // only QPSK 8/9, normal, no pilots can be decoded here
        if (blocksForDecoder()) deliver(uint64_t(k), {}, false, {}, false);
        ++failed_;
        std::lock_guard<std::mutex> g(uMutex_);
        live_.message = QStringLiteral("FY-4B HRIT-II: MODCOD/type 0x%1 not supported (only QPSK 8/9, normal, no pilots)").arg(modcod_.load(), 2, 16, QLatin1Char('0'));
        return;
    }
    if (!ambiguityResolved_) {
        if (blocksForDecoder()) deliver(uint64_t(k), {}, false, {}, false);
        ++acq_;
        {
            const Hdr& a = hdr_[hdr_.size() - 2];
            const std::complex<float> derot = std::polar(float(1.0 / std::max(a.amp, 1e-9)), float(-a.phase));
            for (int i = 0; i < 2000 && constOut_.size() < 400; i += 5)
                constOut_.push_back(at(a.tau + (kPlh + i) * sps_) * derot * descr_[size_t(i)]);
        }
        resolveAmbiguity(k);
        return;
    }
    auto f = buildFrame(hdr_[hdr_.size() - 2], hdr_[hdr_.size() - 1], k, ambShift_, false);
    for (int i = 0; i < kPayload; i += 97) if (constOut_.size() < 600) constOut_.push_back(f->sym[size_t(i)]);
    std::unique_lock<std::mutex> lk(qMutex_);
    const size_t cap = 256;
    if (queue_.size() >= cap) {
        if (blocksForDecoder()) qSpace_.wait(lk, [&] { return queue_.size() < cap || stop_; });
        else {
            // live input: the oldest waiting frame is dropped (and delivered as lost, in order)
            auto old = queue_.front(); queue_.pop_front();
            ++dropped_;
            lk.unlock();
            deliver(old->index, old, false, {}, false);
            lk.lock();
        }
    }
    queue_.push_back(std::move(f));
    qCv_.notify_one();
}

void Engine::startWorkers() {
    stop_ = false;
    int n = workersWanted_ > 0 ? workersWanted_ : int(std::thread::hardware_concurrency()) - 2;
    n = std::clamp(n, 1, 8);
    for (int i = 0; i < n; ++i) threads_.emplace_back([this] { worker(); });
}

void Engine::stopWorkers() {
    {
        std::lock_guard<std::mutex> g(qMutex_);
        stop_ = true;
        queue_.clear();
    }
    qCv_.notify_all(); qSpace_.notify_all();
    for (auto& t : threads_) if (t.joinable()) t.join();
    threads_.clear();
    stop_ = false;
}

namespace {
// (helpers; forward-declared wrappers above)
// Known-structure prior for one BBFRAME, from the frame's own (or refined) LLRs. The FY-4B stream:
//   BBHEADER  F0 AB 05E0 E030 47 SYNCD CRC-8   (SYNCD from the TS alignment found here)
//   TS        188-byte user packets, sync byte replaced by the CRC-8 of the previous one; either
//             null (1F FF 10, 184 zero bytes) or data (PID 0x0BB9, AFC 01, continuity counter +1)
//   MPE       back-to-back 1068-byte datagram sections on PID 0x0BB9 (pointer field where one starts):
//             3E B4 29 00 00 C1 00 00 00 00 00 00 | IPv4 45 00 04 1C id 40 00 01 11 csum C0A8000D
//             E6010103 | UDP 22B8 1E9F 0408 csum | CADU 1ACFFC1D 7541 counter 00 M_PDU ... | CRC-32
// Steps: the packet alignment (header template over all 188 offsets), each slot null or data (whole
// packet likelihood ratio), the continuity counters (one offset voted over the data packets), and the
// section phase (the section header after every possible pointer value). Every bit so determined gets
// a fixed prior; unknown bits get none.
struct StructInfo { int o = -1, nulls = 0, data = 0, sections = 0; bool secFound = false; };
float tunable(const char* n, float d) { const QByteArray v = qgetenv(n); return v.isEmpty() ? d : v.toFloat(); }
StructInfo structPrior(const float* l, std::vector<float>& pr, float st = tunable("FY4B_ST", 9.f)) {
    const auto& prbs = bbPrbs();
    constexpr int NB = kDfl / 8, SL = 1068;
    StructInfo info;
    pr.assign(kN, 0.f);
    thread_local std::vector<float> D;   // plain-domain (descrambled) clipped LLRs of the data field, + => 0
    D.resize(size_t(kDfl));
    for (int i = 0; i < kDfl; ++i) D[size_t(i)] = std::clamp(prbs[size_t(80 + i)] ? -l[80 + i] : l[80 + i], -8.f, 8.f);
    auto agree = [&](int byte, int val, int mask = 0xFF) {
        if (byte < 0 || byte >= NB) return 0.f;
        float s = 0;
        const float* d = &D[size_t(byte) * 8];
        for (int k = 0; k < 8; ++k) if ((mask >> (7 - k)) & 1) s += ((val >> (7 - k)) & 1) ? -d[k] : d[k];
        return s;
    };
    auto setBits = [&](int bitPos, int nbits, uint32_t val) {   // codeword-domain prior for plain bits
        for (int k = 0; k < nbits; ++k) {
            const int i = bitPos + k;
            const int plain = (val >> (nbits - 1 - k)) & 1;
            pr[size_t(i)] = (plain ^ prbs[size_t(i)]) ? -st : st;
        }
    };
    auto setByte = [&](int byte, int val, int mask = 0xFF) {
        if (byte < 0 || byte >= NB) return;
        for (int k = 0; k < 8; ++k) if ((mask >> (7 - k)) & 1) setBits(80 + byte * 8 + k, 1, uint32_t((val >> (7 - k)) & 1));
    };
    // 1. packet alignment
    float best = -1e30f; int o = 0;
    for (int off = 0; off < 188; ++off) {
        float s = 0;
        for (int r = off; r + 3 < NB; r += 188) {
            const float dn = agree(r + 1, 0x1F) + agree(r + 2, 0xFF) + agree(r + 3, 0x10);
            const float dd = agree(r + 1, 0x0B, 0xBF) + agree(r + 2, 0xB9) + agree(r + 3, 0x10, 0xF0);
            s += std::max(dn, dd);
        }
        if (s > best) { best = s; o = off; }
    }
    info.o = o;
    // 2. BBHEADER
    {
        uint8_t h[10] = {0xF0, 0xAB, 0x05, 0xE0, uint8_t(kDfl >> 8), uint8_t(kDfl & 0xFF), 0x47, uint8_t((o * 8) >> 8), uint8_t((o * 8) & 0xFF), 0};
        h[9] = crc8Bytes(h, 9);
        for (int i = 0; i < 10; ++i) setBits(i * 8, 8, h[i]);
    }
    // 3. slots: k-th slot covers bytes [o - 188 + 188k, +188)
    static const uint8_t nullCrc = [] { uint8_t up[187] = {0x1F, 0xFF, 0x10}; return crc8Bytes(up, 187); }();
    std::vector<int> starts; std::vector<char> kind;
    for (int s = o - 188; s < NB; s += 188) starts.push_back(s);
    for (int s : starts) {
        const int a = std::max(s, 0), b = std::min(s + 188, NB);
        float lr = 0; int nb = 0;
        for (int j = std::max(a, s + 1); j < b; ++j) {
            const int p = j - s;
            const int v = p == 1 ? 0x1F : p == 2 ? 0xFF : p == 3 ? 0x10 : 0;
            const float* d = &D[size_t(j) * 8];
            for (int k = 0; k < 8; ++k) { const float x = ((v >> (7 - k)) & 1) ? -d[k] : d[k]; lr += (x < 0 ? x : 0.f) + 0.6931472f; ++nb; }
        }
        kind.push_back(nb > 0 && lr > 6.f ? 'n' : 'd');
    }
    for (size_t k = 0; k < starts.size(); ++k) {
        if (kind[k] != 'n') continue;
        ++info.nulls;
        const int s = starts[k];
        for (int j = std::max(s + 1, 0); j < std::min(s + 188, NB); ++j) {
            const int p = j - s;
            setByte(j, p == 1 ? 0x1F : p == 2 ? 0xFF : p == 3 ? 0x10 : 0);
        }
        setByte(s + 188, nullCrc);   // the next packet's sync position holds this packet's CRC-8
    }
    // 4. data packets: continuity counter offset
    std::vector<int> dp;   // starts of data packets (including one begun in the previous frame)
    for (size_t k = 0; k < starts.size(); ++k) if (kind[k] == 'd') dp.push_back(starts[k]);
    info.data = int(dp.size());
    if (dp.empty()) return info;
    int c0 = 0;
    {
        float sc[16] = {};
        for (size_t r = 0; r < dp.size(); ++r)
            for (int c = 0; c < 16; ++c) sc[c] += agree(dp[r] + 3, 0x10 | ((c + int(r)) & 15));
        c0 = int(std::max_element(sc, sc + 16) - sc);
    }
    // 5. section phase: the packet and pointer value at which a section header starts
    static const std::vector<std::pair<int, int>> tmpl = [] {
        std::vector<std::pair<int, int>> t;
        const uint8_t sec[12] = {0x3E, 0xB4, 0x29, 0, 0, 0xC1, 0, 0, 0, 0, 0, 0};
        for (int i = 0; i < 12; ++i) t.push_back({i, sec[i]});
        const uint8_t ip1[4] = {0x45, 0x00, 0x04, 0x1C}, ip2[4] = {0x40, 0x00, 0x01, 0x11};
        const uint8_t ip3[8] = {0xC0, 0xA8, 0x00, 0x0D, 0xE6, 0x01, 0x01, 0x03}, udp[6] = {0x22, 0xB8, 0x1E, 0x9F, 0x04, 0x08};
        const uint8_t cadu[6] = {0x1A, 0xCF, 0xFC, 0x1D, 0x75, 0x41};
        for (int i = 0; i < 4; ++i) t.push_back({12 + i, ip1[i]});
        for (int i = 0; i < 4; ++i) t.push_back({18 + i, ip2[i]});
        for (int i = 0; i < 8; ++i) t.push_back({24 + i, ip3[i]});
        for (int i = 0; i < 6; ++i) t.push_back({32 + i, udp[i]});
        for (int i = 0; i < 6; ++i) t.push_back({40 + i, cadu[i]});
        t.push_back({49, 0x00});
        return t;
    }();
    float bestSec = -1e30f; int bestP = -1, bestPtr = 0;
    for (size_t r = 0; r < dp.size(); ++r) {
        const int base = dp[r] + 4;
        if (base < 0 || base >= NB) continue;
        for (int ptr = 0; ptr < 183; ++ptr) {
            float s = agree(base, ptr);
            for (const auto& [off, v] : tmpl) {
                if (off >= 183 - ptr) break;
                s += agree(base + 1 + ptr + off, v);
            }
            if (s > bestSec) { bestSec = s; bestP = int(r); bestPtr = ptr; }
        }
    }
    // accept only a clear match: well above what random data gives (about 0 on average)
    if (bestP < 0 || bestSec < 40.f) {
        for (size_t r = 0; r < dp.size(); ++r) { setByte(dp[r] + 1, 0x0B, 0xBF); setByte(dp[r] + 2, 0xB9); setByte(dp[r] + 3, 0x10 | ((c0 + int(r)) & 15)); }
        return info;
    }
    info.secFound = true;
    // remaining bytes of the current section at the start of data packet 0, consistent with the match
    int rem0 = -1;
    for (int cand = 0; cand < SL && rem0 < 0; ++cand) {
        int rem = cand;
        for (int r = 0; r <= bestP; ++r) {
            if (r == bestP) { if (rem == bestPtr) rem0 = cand; break; }
            if (rem >= 184) rem -= 184; else rem = SL - (183 - rem);
        }
    }
    if (rem0 < 0) return info;
    int rem = rem0;
    for (size_t r = 0; r < dp.size(); ++r) {
        const int s = dp[r], base = s + 4;
        const bool pusi = rem < 184;
        setByte(s + 1, 0x0B | (pusi ? 0x40 : 0)); setByte(s + 2, 0xB9); setByte(s + 3, 0x10 | ((c0 + int(r)) & 15));
        if (!pusi) {
            const int first = SL - rem;   // section offset of payload byte 0
            for (const auto& [off, v] : tmpl) if (off >= first && off < first + 184) setByte(base + off - first, v);
            rem -= 184;
        } else {
            setByte(base, rem);
            const int first = SL - rem;
            for (const auto& [off, v] : tmpl) if (off >= first && off < SL) setByte(base + 1 + off - first, v);
            for (const auto& [off, v] : tmpl) if (off < 183 - rem) setByte(base + 1 + rem + off, v);
            ++info.sections;
            rem = SL - (183 - rem);
        }
    }
    return info;
}
// Is the data field nothing but null packets? The null-packet user-packet stream is fixed:
// [CRC-8 of the previous UP] 1F FF 10 and 184 zero bytes, every 188 bytes. The byte alignment
// (SYNCD) is searched from the four header bytes of the 32 packets, then every 47-byte stretch is
// tested "matches the fill" against "random" with the frame's own LLRs. All stretches must match.
// Returns the smallest per-stretch log-likelihood ratio (large positive: certainly fill).
void nullChunkPrior(const float* l, std::vector<float>& pr) { (void)structPrior(l, pr); }

double fillScore(const float* l) {
    static const std::uint8_t nullCrc = [] {
        std::uint8_t packet[187] = {0x1f, 0xff, 0x10};
        return crc8Bytes(packet, sizeof(packet));
    }();
    return nadirstation::fy4::fillScore<kDfl>(l, bbPrbs(), nullCrc);
}
bool checkBb(const std::vector<float>& L, std::vector<uint8_t>& cw) {
    cw.resize(kN);
    for (int i = 0; i < kN; ++i) cw[size_t(i)] = L[size_t(i)] < 0;
    uint8_t h[80];
    const auto& p = bbPrbs();
    for (int i = 0; i < 80; ++i) h[i] = cw[size_t(i)] ^ p[size_t(i)];
    return parseBb(h).crcOk;
}

// A failed outer frame can still contain a complete MPE datagram. Export only
// independent, CRC-32-checked CADUs. The regular TS and HRIT outputs stay intact.
constexpr qsizetype kRecoveredCaduBytes = 1024;

void recoverMpeCadus(const std::vector<std::uint8_t>& bits, int first, QList<QByteArray>& recovered) {
    constexpr int sectionSize = 1068;
    const auto& prbs = bbPrbs();
    std::vector<std::uint8_t> section;
    section.reserve(sectionSize);
    int nextCc = -1;
    const auto readByte = [&](int offset) {
        unsigned value = 0;
        for (int k = 0; k < 8; ++k) {
            const int index = 80 + 8 * offset + k;
            value = (value << 1) | (bits[size_t(index)] ^ prbs[size_t(index)]);
        }
        return std::uint8_t(value);
    };
    const auto add = [&](const std::uint8_t* begin, int count) {
        if (section.empty() && (count == 0 || begin[0] != 0x3e)) return;
        count = std::min(count, sectionSize - int(section.size()));
        section.insert(section.end(), begin, begin + count);
        if (section.size() != sectionSize) return;
        constexpr std::array<std::uint8_t, 3> header{0x3e, 0xb4, 0x29};
        constexpr std::array<std::uint8_t, 4> asmWord{0x1a, 0xcf, 0xfc, 0x1d};
        if (std::equal(header.begin(), header.end(), section.begin()) && (section[5] & 0x32) == 0 &&
            section[12] == 0x45 && section[14] == 4 && section[15] == 28 && section[21] == 17 &&
            section[36] == 4 && section[37] == 8 &&
            std::equal(asmWord.begin(), asmWord.end(), section.begin() + 40) && (section[44] >> 6) == 1 &&
            crc32Mpeg(section.data(), sectionSize) == 0) {
            const QByteArray cadu(reinterpret_cast<const char*>(section.data() + 40), kRecoveredCaduBytes);
            if (!recovered.contains(cadu)) recovered.append(cadu);
        }
        section.clear();
    };
    for (int i = first; i >= 0 && i + 188 <= kDfl / 8; i += 188) {
        const auto b1 = readByte(i + 1), b2 = readByte(i + 2), b3 = readByte(i + 3);
        if (b1 == 0x1f && b2 == 0xff) continue;  // null TS packet, outside the data PID
        if ((b1 & 0xbf) != 0x0b || b2 != 0xb9 || (b3 & 0xf0) != 0x10) {
            section.clear();
            nextCc = -1;
            continue;
        }
        if ((b3 & 15) != nextCc) section.clear();
        nextCc = ((b3 & 15) + 1) & 15;
        std::array<std::uint8_t, 184> payload;
        for (int j = 0; j < 184; ++j) payload[j] = readByte(i + 4 + j);
        if (b1 & 0x40) {
            const int pointer = payload[0];
            if (pointer <= 183) {
                if (!section.empty()) add(payload.data() + 1, pointer);
                section.clear();
                add(payload.data() + 1 + pointer, 183 - pointer);
            } else {
                section.clear();
            }
        } else if (!section.empty()) {
            add(payload.data(), 184);
        }
    }
}
}  // namespace

void Engine::worker() {
    for (;;) {
        std::vector<std::shared_ptr<Frame>> batch;
        {
            std::unique_lock<std::mutex> lk(qMutex_);
            qCv_.wait(lk, [&] { return stop_ || !queue_.empty(); });
            if (stop_ && queue_.empty()) return;
            while (!queue_.empty() && int(batch.size()) < kLanes) { batch.push_back(queue_.front()); queue_.pop_front(); }
            busy_ += int(batch.size());
        }
        qSpace_.notify_all();
        // Evaluate fill off the DSP thread. Decode one in 64 fill frames to keep the Es/N0 estimate current.
        std::vector<std::shared_ptr<Frame>> work;
        for (auto& f : batch) {
            prepareFrame(*f);
            f->fillScore = float(fillScore(f->llr.data()));
            if (f->fillScore > 12.f && (f->index % 64) != 0) { ++fill_; deliver(f->index, f, false, {}, true); }
            else work.push_back(f);
        }
        if (!work.empty()) decodeFrames(work);
        {
            std::lock_guard<std::mutex> g(qMutex_);
            busy_ -= int(batch.size());
        }
        qSpace_.notify_all();
    }
}

// Decode the remaining frames together at each rung: direct at high Es/N0, structural
// priors, refined priors, then a softer prior for recognizable, still undecoded sections.
void Engine::decodeFrames(std::vector<std::shared_ptr<Frame>>& batch) {
    const int n = int(batch.size());
    std::vector<int> how(size_t(n), -1);
    std::vector<char> near(size_t(n), 0);
    std::vector<char> hasSection(size_t(n), 0);
    std::vector<std::vector<uint8_t>> cw{size_t(n)};
    std::vector<std::vector<float>> nullPr{size_t(n)}, postOut;
    std::vector<std::vector<float>> inputs{size_t(n)};
    static const int iters = int(tunable("FY4B_ITERS", 150));   // lanes going nowhere stop at 10-50 (batchKernel)
    static const bool bchEnabled = qEnvironmentVariableIsSet("FY4B_BCH");
    static const bool mpeEnabled = qEnvironmentVariableIsSet("FY4B_MPE_RECOVERY");
    const bool bchRecovery = fileRecovery_ || (blocking_ && bchEnabled);
    const bool mpeRecovery = fileRecovery_ || (blocking_ && mpeEnabled);
    std::array<QList<QByteArray>, kLanes> recoveredCadus;
    std::array<int, kLanes> packetStarts;
    packetStarts.fill(-1);
    for (int rung : {0, 3, 4, 5}) {
        std::vector<int> who;
        for (int i = 0; i < n; ++i) {
            if (how[size_t(i)] >= 0) continue;
            const Frame& f = *batch[size_t(i)];
            const std::vector<float>* prior = nullptr;
            bool use = false;
            switch (rung) {
            case 0: use = f.esn0Db > 7.5f; break;
            case 3:
                {
                    const auto info = structPrior(f.llr.data(), nullPr[size_t(i)]);
                    hasSection[size_t(i)] = info.secFound;
                    packetStarts[size_t(i)] = info.o;
                }
                use = true;
                prior = &nullPr[size_t(i)];
                break;
            case 4: use = near[size_t(i)] && !nullPr[size_t(i)].empty(); prior = &nullPr[size_t(i)]; break;
            case 5:
                use = hasSection[size_t(i)] && f.esn0Db >= 3.0f;
                if (use) (void)structPrior(f.llr.data(), nullPr[size_t(i)], 7.f);
                prior = &nullPr[size_t(i)];
                break;
            }
            if (!use) continue;
            auto& in = inputs[size_t(i)];
            in.assign(f.llr.begin(), f.llr.end());
            if (prior) for (int k = 0; k < kK; ++k) in[size_t(k)] = std::clamp(in[size_t(k)] + (*prior)[size_t(k)], -60.f, 60.f);
            who.push_back(i);
        }
        if (who.empty()) continue;
        std::vector<const float*> ptrs;
        for (int i : who) ptrs.push_back(inputs[size_t(i)].data());
        std::vector<int> its;
        std::vector<std::vector<uint8_t>> bits;
        decodeBatch(ptrs, iters, its, bits, rung == 3 ? &postOut : nullptr);
        for (size_t j = 0; j < who.size(); ++j) {
            const int i = who[j];
            if (its[j] > 0) {
                uint8_t h[80];
                const auto& pr = bbPrbs();
                for (int k = 0; k < 80; ++k) h[k] = bits[j][size_t(k)] ^ pr[size_t(k)];
                if (parseBb(h).crcOk) { how[size_t(i)] = rung == 0 ? 0 : 3; cw[size_t(i)] = std::move(bits[j]); continue; }
            }
            if (mpeRecovery && hasSection[size_t(i)] && (rung == 3 || near[size_t(i)]))
                recoverMpeCadus(bits[j], packetStarts[size_t(i)], recoveredCadus[size_t(i)]);
            if (rung == 3 || bchRecovery) {
                // close to a codeword? (fraction of unsatisfied checks of the hard decisions)
                const Ldpc& code = ldpc();
                int bad = 0;
                for (int ck = 0; ck < kN - kK; ++ck) {
                    int p = 0;
                    for (int e = code.ptr[ck]; e < code.ptr[ck + 1]; ++e) p ^= bits[j][size_t(code.idx[e])];
                    bad += p;
                }
                if (bchRecovery && its[j] <= 0 && bad <= 144 && fy4bhrit::correctBch89(bits[j].data()) && bbCrcPublic(bits[j])) {
                    how[size_t(i)] = 4;
                    cw[size_t(i)] = std::move(bits[j]);
                    continue;
                }
                if (rung != 3) continue;
                near[size_t(i)] = bad < int((kN - kK) * tunable("FY4B_NEAR", 1.f / 12));
                if (!near[size_t(i)]) continue;
                // refine the structure prior from the decoder's posterior for rung 4
                const Frame& f = *batch[size_t(i)];
                std::vector<float> refined(kN);
                for (int k = 0; k < kN; ++k)
                    refined[size_t(k)] = 0.5f * f.llr[size_t(k)] + 0.5f * std::clamp(postOut[j][size_t(k)] - nullPr[size_t(i)][size_t(k)], -20.f, 20.f);
                nullChunkPrior(refined.data(), nullPr[size_t(i)]);
            }
        }
    }
    QList<QByteArray> cadusFromFailedFrames;
    for (int i = 0; i < n; ++i) {
        Frame& f = *batch[size_t(i)];
        const bool ok = how[size_t(i)] >= 0;
        if (ok) {
            const auto& w = cw[size_t(i)];
            double err = 0;
            for (int k = 0; k < kPayload; ++k) err += std::norm(f.sym[size_t(k)] - qpsk(w[size_t(2 * k)], w[size_t(2 * k + 1)]));
            const double es = 10 * std::log10(kPayload / std::max(err, 1e-9));
            esn0Dec_ = esn0Dec_.load() == 0.0 ? es : 0.95 * esn0Dec_.load() + 0.05 * es;
            ++decoded_; if (how[size_t(i)] == 0) ++direct_;
            ++how_[size_t(std::clamp(how[size_t(i)], 0, 4))];
        } else {
            ++failed_;
            for (const auto& cadu : recoveredCadus[size_t(i)]) {
                if (!cadusFromFailedFrames.contains(cadu)) cadusFromFailedFrames.append(cadu);
            }
        }
        deliver(f.index, batch[size_t(i)], ok, std::move(cw[size_t(i)]), false);
    }
    if (!cadusFromFailedFrames.isEmpty()) {
        std::lock_guard<std::mutex> g(dMutex_);
        QDir().mkpath(sessionDir_);
        QFile out(QDir(sessionDir_).filePath(QStringLiteral("FY4B_HRIT_recovered.cadu")));
        if (out.open(QIODevice::WriteOnly | QIODevice::Append)) {
            for (const auto& cadu : cadusFromFailedFrames) {
                const auto offset = out.pos();
                if (out.write(cadu) != kRecoveredCaduBytes) {
                    out.resize(offset);
                    break;
                }
                ++mpeCadusSaved_;
            }
        }
    }
}

void Engine::deliver(uint64_t index, std::shared_ptr<Frame>, bool ok, std::vector<uint8_t>&& cw, bool fill) {
    std::lock_guard<std::mutex> g(dMutex_);
    if (fill && ts_) ts_->fillFrame();
    done_[index] = Done{nullptr, ok, std::move(cw)};
    flushDeliveries(false);
}

void Engine::flushDeliveries(bool all) {
    // dMutex_ held
    while (!done_.empty()) {
        auto it = done_.begin();
        if (it->first != nextDeliver_) {
            // Offline ingest delivers every index, including skipped frames. A slow
            // worker must not reorder CADUs across a source packet boundary.
            if (!all && (blocksForDecoder() || done_.size() < 256)) return;
            nextDeliver_ = it->first;
        }
        Done d = std::move(it->second);
        const uint64_t idx = it->first;
        done_.erase(it);
        if (d.ok && ts_) {
            std::vector<uint8_t> bits(kKbch);
            const auto& p = bbPrbs();
            for (int i = 0; i < kKbch; ++i) bits[size_t(i)] = d.cw[size_t(i)] ^ p[size_t(i)];
            ts_->bbframe(idx, bits.data(), lastDeliveredOk_ && lastDelivered_ + 1 == idx);
        }
        lastDelivered_ = idx;
        lastDeliveredOk_ = d.ok;
        nextDeliver_ = idx + 1;
    }
}

void Engine::finish() {
    if (!configured_) return;
    // wait for the queue to empty
    for (;;) {
        std::unique_lock<std::mutex> lk(qMutex_);
        if (queue_.empty() && busy_ == 0) break;
        qSpace_.wait_for(lk, std::chrono::milliseconds(50));
    }
    {
        std::lock_guard<std::mutex> g(dMutex_);
        flushDeliveries(true);
    }
    writeJson(true);
    Update u;
    u.stamp = stamp_;
    u.message = summaryLine() + QStringLiteral(" · saved to %1").arg(sessionDir_);
    if (ts_) ts_->close();
    std::lock_guard<std::mutex> g(uMutex_);
    completed_.push_back(u);
}

uint64_t Engine::tsPackets() const {
    std::lock_guard<std::mutex> g(dMutex_);
    return ts_ ? ts_->packets : 0;
}
uint64_t Engine::dataPackets() const {
    std::lock_guard<std::mutex> g(dMutex_);
    return ts_ ? ts_->dataPkts : 0;
}
uint64_t Engine::ipDatagrams() const {
    std::lock_guard<std::mutex> g(dMutex_);
    return ts_ ? ts_->datagrams : 0;
}

QString Engine::summaryLine() const {
    const uint64_t s = seen_.load(), d = decoded_.load();
    const QString state = !locked_.load() ? QStringLiteral("searching (best PLHEADER match %1%2) · ").arg(searchBest_, 0, 'f', 2).arg(invert_ ? QStringLiteral(", spectrum inverted") : QString())
                        : !ambiguityResolved_ ? QStringLiteral("locked, resolving carrier (try %1) · ").arg(ambTried_) : QString();
    std::lock_guard<std::mutex> g(dMutex_);
    return state + QStringLiteral("FY-4B HRIT-II: frames %1 (acquisition %17, relocks %18) · fill (pattern) %16 · decoded %2 (%3% of the rest) [direct %4, structure prior %7%5%6] · failed %8 · dropped %9 · "
                          "Es/N0 hdr %10 dB / payload %11 dB · TS %12 (null %13) · data pkts %14 · IP %15 · CADU %19 · files %20 clear / %21 encrypted")
        .arg(s).arg(d).arg(s > fill_.load() + acq_.load() ? 100.0 * double(d) / double(s - fill_.load() - acq_.load()) : 0.0, 0, 'f', 1)
        .arg(how_[0].load()).arg(QString()).arg(QString()).arg(how_[3].load())
        .arg(failed_.load()).arg(dropped_.load())
        .arg(esn0Hdr_.load(), 0, 'f', 1).arg(esn0Dec_.load(), 0, 'f', 1)
        .arg(ts_ ? ts_->packets : 0).arg(ts_ ? ts_->nulls : 0).arg(ts_ ? ts_->dataPkts : 0)
        .arg(ts_ ? ts_->datagrams : 0).arg(fill_.load()).arg(acq_.load()).arg(relocks_)
        .arg(ts_ ? ts_->cadus : 0).arg(ts_ ? ts_->clearFiles : 0).arg(ts_ ? ts_->keyFiles : 0);
}

void Engine::writeJson(bool final) {
    if (sessionDir_.isEmpty()) return;
    QJsonObject o;
    o[QStringLiteral("service")] = QStringLiteral("FY-4B HRIT-II (DVB-S2 QPSK 8/9)");
    o[QStringLiteral("final")] = final;
    o[QStringLiteral("file_recovery")] = fileRecovery_;
    o[QStringLiteral("written_utc")] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    o[QStringLiteral("sample_rate")] = fs_;
    o[QStringLiteral("symbol_rate")] = rs_;
    o[QStringLiteral("modcod_plsc")] = modcod_.load();
    o[QStringLiteral("carrier_offset_hz")] = double(carrierHz_.load());
    o[QStringLiteral("esn0_header_db")] = esn0Hdr_.load();
    o[QStringLiteral("esn0_payload_decoded_db")] = esn0Dec_.load();
    QJsonObject fr;
    fr[QStringLiteral("seen")] = double(seen_.load());
    fr[QStringLiteral("decoded")] = double(decoded_.load());
    fr[QStringLiteral("direct")] = double(how_[0].load());
    fr[QStringLiteral("rescued_mean_prior")] = double(how_[1].load());
    fr[QStringLiteral("rescued_em_prior")] = double(how_[2].load());
    fr[QStringLiteral("rescued_null_prior")] = double(how_[3].load());
    fr[QStringLiteral("rescued_bch")] = double(how_[4].load());
    fr[QStringLiteral("fill_recognised_not_decoded")] = double(fill_.load());
    fr[QStringLiteral("acquisition")] = double(acq_.load());
    fr[QStringLiteral("failed")] = double(failed_.load());
    fr[QStringLiteral("dropped_cpu")] = double(dropped_.load());
    o[QStringLiteral("frames")] = fr;
    {
        std::lock_guard<std::mutex> g(dMutex_);
        o[QStringLiteral("mpe_cadus_saved")] = double(mpeCadusSaved_);
        if (ts_) o[QStringLiteral("transport_stream")] = ts_->json();
    }
    QDir().mkpath(sessionDir_);
    QSaveFile f(QDir(sessionDir_).filePath(QStringLiteral("FY4B_HRIT_Session.json")));
    const QByteArray json = QJsonDocument(o).toJson();
    if (f.open(QIODevice::WriteOnly) && f.write(json) == json.size()) f.commit();
    const QString message = summaryLine();
    std::lock_guard<std::mutex> g(uMutex_);
    live_.stamp = stamp_;
    live_.message = message;
}

Snapshot Engine::snapshot() const {
    Snapshot s;
    s.link = linkName();
    s.configured = configured_; s.locked = locked_.load();
    s.symbolRate = rs_; s.esn0Header = esn0Hdr_.load(); s.esn0Payload = esn0Dec_.load();
    s.carrierHz = carrierHz_.load(); s.lockMeasure = lockMeasure_.load(); s.modcod = modcod_.load();
    s.seen = seen_.load(); s.acquisition = acq_.load(); s.fill = fill_.load(); s.decoded = decoded_.load();
    s.direct = how_[0].load(); s.meanPrior = how_[1].load(); s.emPrior = how_[2].load(); s.nullPrior = how_[3].load();
    s.failed = failed_.load(); s.dropped = dropped_.load();
    s.sessionDir = sessionDir_;
    s.fileRecovery = fileRecovery_;
    s.bchRecoveredFrames = how_[4].load();
    std::lock_guard<std::mutex> g(dMutex_);
    s.mpeCadusSaved = mpeCadusSaved_;
    if (!ts_) return s;
    const Ts& t = *ts_;
    s.tsPackets = t.packets; s.nullPackets = t.nulls; s.crcErrors = t.crcErrors; s.sections = t.sections;
    s.sectionCrcErrors = t.sectionCrcErrors; s.datagrams = t.datagrams;
    s.pat = t.patText; s.pmt = t.pmtText; s.sdt = t.sdtText;
    for (auto& [pid, n] : t.pidCount) {
        Snapshot::Pid p; p.pid = pid; p.packets = n;
        auto it = t.tscCount.find(pid);
        if (it != t.tscCount.end()) for (int i = 0; i < 4; ++i) p.tsc[i] = it->second[size_t(i)];
        p.role = pid == 0 ? QStringLiteral("PAT") : pid == 0x11 ? QStringLiteral("SDT") : pid == 0x1FFF ? QStringLiteral("null (fill)")
               : pid == t.pmtPid ? QStringLiteral("PMT")
               : t.dataPids.count(pid) ? QStringLiteral("data, stream_type 0x%1").arg(t.dataPids.at(pid), 2, 16, QLatin1Char('0'))
               : QStringLiteral("not in PMT");
        s.pids << p;
    }
    for (int i = 0; i < 4; ++i) { s.mpePayloadScr[i] = t.mpePayloadScr[size_t(i)]; s.mpeAddrScr[i] = t.mpeAddrScr[size_t(i)]; }
    for (auto& [tid, n] : t.tableIds) s.tableIds << QStringLiteral("0x%1 × %2").arg(tid, 2, 16, QLatin1Char('0')).arg(n);
    for (auto& [k, f] : t.flows) {
        Snapshot::Flow e; e.flow = k; e.packets = f.packets; e.bytes = f.bytes;
        double H = 0;
        for (auto c : f.hist) if (c) { const double q = double(c) / double(f.bytes); H -= q * std::log2(q); }
        e.entropy = H;
        e.hint = f.bytes < 4096 ? QStringLiteral("too little data") : H > 7.95 ? QStringLiteral("random-looking: encrypted or compressed")
               : QStringLiteral("structured: not encrypted as a whole");
        s.flows << e;
    }
    for (auto& [m, n] : t.macs) s.macs << QStringLiteral("%1 × %2").arg(m).arg(n);
    for (const auto& r : t.recent) s.recent << r;
    s.cadus = t.cadus; s.sourcePackets = t.sourcePackets; s.hritFiles = t.hritFiles; s.keyFiles = t.keyFiles;
    s.caduGaps = t.caduGaps; s.missingCadus = t.missingCadus;
    s.caduCounterDiscontinuities = t.caduCounterDiscontinuities;
    s.clearFiles = t.clearFiles; s.partialFiles = t.partialFiles;
    for (auto& [k, v] : t.vcids) s.vcids << QStringLiteral("VCID %1 × %2").arg(k).arg(v);
    for (auto& [k, v] : t.apids) s.apids << QStringLiteral("APID %1 × %2").arg(k).arg(v);
    for (auto& l : t.hritLog) s.hritLog << l;
    return s;
}

Engine::Update Engine::takeLive() {
    std::lock_guard<std::mutex> g(uMutex_);
    Update u = live_;
    live_.message.clear();
    return u;
}

std::vector<Engine::Update> Engine::takeCompleted() {
    std::lock_guard<std::mutex> g(uMutex_);
    std::vector<Update> v;
    v.swap(completed_);
    return v;
}

}  // namespace nadirstation::fy4brecovery
namespace nadirstation::fy4brecovery {
QString ldpcStats() { const auto& l = ldpc(); return QStringLiteral("LDPC calls %1, iterations %2 (%3 per call), %4 ms per iteration").arg(l.calls.load()).arg(l.itersRun.load()).arg(double(l.itersRun.load())/std::max<uint64_t>(1,l.calls.load()),0,'f',1).arg(l.nanos.load()/1e6/std::max<uint64_t>(1,l.itersRun.load()),0,'f',2); }
}
