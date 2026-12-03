// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
// DVB-S2 primitives. See dvbs2.h for what belongs here and why it is shared.
//
// The LDPC decoder is the one the FY-4B HRIT receiver has used since it was measured at 6 MSym/s:
// layered normalised min-sum, 13/16 normalisation, 16 frames per call in 16-bit fixed point with
// one frame per SIMD lane. It was moved here unchanged. Nothing in it knows about a spacecraft, a
// symbol rate or a transport stream.

#include "dvbs2.h"

#include <QString>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <numeric>

// ETSI EN 302 307-1 Annex B, table B.10: 160 rows of accumulator addresses, 360 information bits
// per row. Included here, in this namespace, so the table has exactly one owner.
#include "dvbs2_ldpc89.inc"

namespace nadirstation::dvbs2 {

namespace {

constexpr double kPi = 3.14159265358979323846;

const std::uint32_t kRmG[6] = {0x55555555u, 0x33333333u, 0x0f0f0f0fu, 0x00ff00ffu, 0x0000ffffu,
                              0xffffffffu};

}  // namespace

int parity(std::uint32_t a, std::uint32_t b) { return __builtin_popcount(a & b) & 1; }

std::array<std::uint8_t, 64> plscBits(int plsc) {
    const int d6 = plsc >> 1, b7 = plsc & 1;
    std::uint32_t c32 = 0;
    for (int r = 0; r < 6; ++r)
        if (d6 & (0x20 >> r)) c32 ^= kRmG[r];
    std::array<std::uint8_t, 64> out{};
    for (int i = 0; i < 32; ++i) {
        const int y = (c32 >> (31 - i)) & 1;
        out[2 * i] = std::uint8_t(y);
        out[2 * i + 1] = std::uint8_t(y ^ b7);
    }
    for (int i = 0; i < 64; ++i) out[i] ^= std::uint8_t((kPlscScrambler >> (63 - i)) & 1);
    return out;
}

std::vector<std::complex<float>> plheader(int plsc) {
    std::vector<int> bits;
    bits.reserve(kPlh);
    for (int i = 0; i < 26; ++i) bits.push_back((kSof >> (25 - i)) & 1);
    for (auto b : plscBits(plsc)) bits.push_back(b);
    std::vector<std::complex<float>> h(kPlh);
    const float r = float(1.0 / std::sqrt(2.0));
    for (int n = 0; n < kPlh; ++n) {
        const float a = (1 - 2 * bits[n]) * r;
        h[n] = (n % 2 == 0) ? std::complex<float>(a, a) : std::complex<float>(-a, a);
    }
    return h;
}

std::vector<std::complex<float>> goldDescrambler(int gold) {
    std::uint32_t x = 0x00001, y = 0x3FFFF;
    for (int n = 0; n < gold; ++n) {
        const int xb = parity(x, 0x0081);
        x >>= 1;
        if (xb) x |= 0x20000;
    }
    std::vector<std::complex<float>> d(kPayload);
    const std::complex<float> lut[4] = {{1, 0}, {0, -1}, {-1, 0}, {0, 1}};
    for (int i = 0; i < kPayload; ++i) {
        const int xa = parity(x, 0x8050), xb = parity(x, 0x0081), xc = x & 1;
        x >>= 1;
        if (xb) x |= 0x20000;
        const int ya = parity(y, 0x04A1), yb = parity(y, 0xFF60), yc = y & 1;
        y >>= 1;
        if (ya) y |= 0x20000;
        d[i] = lut[((xa ^ yb) << 1) | (xc ^ yc)];
    }
    return d;
}

const std::vector<std::uint8_t>& bbPrbs() {
    static const std::vector<std::uint8_t> p = [] {
        std::vector<std::uint8_t> o(kKbch);
        int reg[15] = {1, 0, 0, 1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0};
        for (int i = 0; i < kKbch; ++i) {
            const int fb = reg[13] ^ reg[14];
            o[std::size_t(i)] = std::uint8_t(fb);
            for (int j = 14; j > 0; --j) reg[j] = reg[j - 1];
            reg[0] = fb;
        }
        return o;
    }();
    return p;
}

std::uint8_t crc8Bits(const std::uint8_t* bits, int n) {
    std::uint8_t c = 0;
    for (int i = 0; i < n; ++i) {
        const int fb = ((c >> 7) & 1) ^ bits[i];
        c = std::uint8_t(c << 1);
        if (fb) c ^= 0xD5;
    }
    return c;
}

std::uint8_t crc8Bytes(const std::uint8_t* p, int n) {
    std::uint8_t c = 0;
    for (int i = 0; i < n; ++i) {
        c ^= p[i];
        for (int b = 0; b < 8; ++b) c = (c & 0x80) ? std::uint8_t((c << 1) ^ 0xD5) : std::uint8_t(c << 1);
    }
    return c;
}

std::uint32_t crc32Mpeg(const std::uint8_t* p, int n) {
    std::uint32_t c = 0xFFFFFFFFu;
    for (int i = 0; i < n; ++i) {
        c ^= std::uint32_t(p[i]) << 24;
        for (int b = 0; b < 8; ++b) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : (c << 1);
    }
    return c;
}

BbHeader parseBb(const std::uint8_t* bits) {
    auto field = [&](int a, int n) {
        int v = 0;
        for (int i = 0; i < n; ++i) v = (v << 1) | bits[a + i];
        return v;
    };
    BbHeader h;
    h.matype1 = field(0, 8);
    h.matype2 = field(8, 8);
    h.upl = field(16, 16);
    h.dfl = field(32, 16);
    h.sync = field(48, 8);
    h.syncd = field(56, 16);
    h.crcOk = crc8Bits(bits, 72) == std::uint8_t(field(72, 8));
    return h;
}

void writeBb(std::uint8_t* bits, int upl, int dfl, int sync) {
    auto put = [&](int a, int n, int v) {
        for (int i = 0; i < n; ++i) bits[a + i] = std::uint8_t((v >> (n - 1 - i)) & 1);
    };
    // MATYPE 1 and 2 zero: single transport stream, CCM, no additional mode fields.
    put(0, 8, 0);
    put(8, 8, 0);
    put(16, 16, upl);
    put(32, 16, dfl);
    put(48, 8, sync);
    put(56, 16, 0);   // SYNCD: not used by the receivers here, so it is written as zero
    put(72, 8, crc8Bits(bits, 72));
}

// ---------------------------------------------------------------- LDPC
Ldpc::Ldpc() {
    const int M = kN - kK, q = M / 360;
    std::vector<std::vector<std::int32_t>> chk{std::size_t(M)};
    for (int r = 0; r < kK / 360; ++r) {
        const int deg = kLdpc89N[r][0];
        for (int m = 0; m < 360; ++m)
            for (int d = 0; d < deg; ++d)
                chk[std::size_t((kLdpc89N[r][1 + d] + m * q) % M)].push_back(r * 360 + m);
    }
    // The parity part: the dual diagonal of the standard's figure 19.
    for (int j = 0; j < M; ++j) {
        chk[std::size_t(j)].push_back(kK + j);
        if (j > 0) chk[std::size_t(j)].push_back(kK + j - 1);
    }
    ptr.assign(std::size_t(M) + 1, 0);
    for (int j = 0; j < M; ++j) ptr[std::size_t(j) + 1] = ptr[std::size_t(j)] + std::int32_t(chk[std::size_t(j)].size());
    idx.reserve(std::size_t(ptr[std::size_t(M)]));
    for (auto& c : chk) idx.insert(idx.end(), c.begin(), c.end());
}

int Ldpc::decode(const float* llr, std::vector<float>& L, std::vector<float>& R, int iters) const {
    const auto t0 = std::chrono::steady_clock::now();
    struct Acc {
        const Ldpc* s;
        std::chrono::steady_clock::time_point t0;
        int it = 0;
        ~Acc() {
            s->calls++;
            s->itersRun += std::uint64_t(it);
            s->nanos += std::uint64_t(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count());
        }
    } acc{this, t0};

    L.assign(llr, llr + kN);
    R.assign(idx.size(), 0.f);
    const int M = kN - kK;
    constexpr float alpha = 0.75f;
    for (int it = 0; it < iters; ++it) {
        acc.it = it + 1;
        for (int c = 0; c < M; ++c) {
            const int a = ptr[std::size_t(c)], b = ptr[std::size_t(c) + 1];
            float m1 = 1e30f, m2 = 1e30f;
            int pos = -1;
            bool neg = false;
            float t[40];
            for (int e = a; e < b; ++e) {
                const float v = L[std::size_t(idx[std::size_t(e)])] - R[std::size_t(e)];
                t[e - a] = v;
                const float av = std::fabs(v);
                neg ^= (v < 0);
                if (av < m1) {
                    m2 = m1;
                    m1 = av;
                    pos = e;
                } else if (av < m2) {
                    m2 = av;
                }
            }
            for (int e = a; e < b; ++e) {
                const float v = t[e - a];
                const bool s = neg ^ (v < 0);
                const float mag = alpha * (e == pos ? m2 : m1);
                R[std::size_t(e)] = s ? -mag : mag;
                L[std::size_t(idx[std::size_t(e)])] = v + R[std::size_t(e)];
            }
        }
        bool ok = true;
        for (int c = 0; c < M && ok; ++c) {
            int p = 0;
            for (int e = ptr[std::size_t(c)]; e < ptr[std::size_t(c) + 1]; ++e)
                p ^= (L[std::size_t(idx[std::size_t(e)])] < 0);
            ok = p == 0;
        }
        if (ok) return it + 1;
    }
    return -1;
}

const Ldpc& ldpc() {
    static const Ldpc l;
    return l;
}

QString ldpcSummary() {
    const auto& l = ldpc();
    const std::uint64_t iters = l.itersRun.load(), calls = l.calls.load();
    return QStringLiteral("LDPC calls %1, iterations %2 (%3 per call), %4 ms per iteration")
        .arg(calls)
        .arg(iters)
        .arg(double(iters) / std::max<std::uint64_t>(1, calls), 0, 'f', 1)
        .arg(l.nanos.load() / 1e6 / std::max<std::uint64_t>(1, iters), 0, 'f', 2);
}

// ---------------------------------------------------------------- batched LDPC (16 frames per call)
// The same layered normalised min-sum in 16-bit fixed point with one frame per lane: every loop
// below runs over the 16 lanes and vectorises (SSE2 baseline, AVX2 when the CPU has it, chosen at
// run time). Each lane stops counting at its own convergence; its decisions are kept from that
// iteration.
constexpr float kQ = 32.f;   // LLR scale: 1/32 resolution
constexpr int kLmax = 16383;

namespace {

struct BatchIo {
    const std::int32_t* ptr;
    const std::int32_t* idx;
    int M;
    std::int16_t* L;
    std::int16_t* R;             // kN*kLanes, edges*kLanes
    int iters;
    int* itOut;                  // per lane: iterations to converge, -1 = no
    std::uint8_t* hard;          // kN*kLanes snapshot of the decisions at convergence
    int lanes;                   // lanes in use (the rest are padding)
};

// 16 lanes of int16 per variable node, held as NV GCC vectors of 16/NV lanes: NV = 1 (one AVX2
// register) in batchAvx2, NV = 2 (two SSE2 registers) otherwise, so every operation is native.
typedef std::int16_t V16 __attribute__((vector_size(32)));
typedef std::int16_t V8 __attribute__((vector_size(16)));

template <typename VT, int NV>
static inline __attribute__((always_inline)) void batchKernel(const BatchIo& io) {
    constexpr int W = kLanes, LV = W / NV;
    static_assert(sizeof(VT) * NV == W * sizeof(std::int16_t), "lanes");
    auto ld = [](const std::int16_t* p) {
        VT v;
        std::memcpy(&v, p, sizeof v);
        return v;
    };
    auto st = [](std::int16_t* p, VT v) { std::memcpy(p, &v, sizeof v); };
    auto vmin = [](VT x, VT y) { return x < y ? x : y; };
    auto vmax = [](VT x, VT y) { return x > y ? x : y; };
    const VT zero = VT{}, lim = zero + std::int16_t(kLmax), nlim = zero - std::int16_t(kLmax),
             big = zero + std::int16_t(32767);
    VT T[40][NV];   // check degree up to 30 (rate 8/9)
    for (int w = 0; w < W; ++w) io.itOut[w] = w < io.lanes ? -1 : 0;
    int pending = io.lanes;
    for (int it = 0; it < io.iters && pending > 0; ++it) {
        for (int c = 0; c < io.M; ++c) {
            const int a = io.ptr[c], d = io.ptr[c + 1] - a;
            VT m1[NV], m2[NV], pos[NV], sg[NV];
            for (int j = 0; j < NV; ++j) {
                m1[j] = big;
                m2[j] = big;
                pos[j] = zero;
                sg[j] = zero;
            }
            for (int k = 0; k < d; ++k) {
                const std::int16_t* Lp = io.L + std::size_t(io.idx[a + k]) * W;
                const std::int16_t* Rp = io.R + std::size_t(a + k) * W;
                const VT kv = zero + std::int16_t(k);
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
            for (int j = 0; j < NV; ++j) {
                h1[j] = (m1[j] >> 1) + (m1[j] >> 2) + (m1[j] >> 4);
                h2[j] = (m2[j] >> 1) + (m2[j] >> 2) + (m2[j] >> 4);
            }
            for (int k = 0; k < d; ++k) {
                std::int16_t* Lp = io.L + std::size_t(io.idx[a + k]) * W;
                std::int16_t* Rp = io.R + std::size_t(a + k) * W;
                const VT kv = zero + std::int16_t(k);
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
        for (int j = 0; j < NV; ++j) {
            bad[j] = zero;
            cnt[j] = zero;
        }
        for (int c = 0; c < io.M; ++c) {
            VT p[NV];
            for (int j = 0; j < NV; ++j) p[j] = zero;
            for (int e = io.ptr[c]; e < io.ptr[c + 1]; ++e) {
                const std::int16_t* Lp = io.L + std::size_t(io.idx[e]) * W;
                for (int j = 0; j < NV; ++j) p[j] ^= ld(Lp + j * LV) < zero;
            }
            for (int j = 0; j < NV; ++j) {
                bad[j] |= p[j];
                cnt[j] -= p[j];
            }
        }
        // give up on lanes that are not getting anywhere (measured on FY-4B frames with the
        // structure prior: at iteration 10 the frames that later converge have < 4% unsatisfied
        // checks, those that never do > 6%). The CPU goes to the frames that can still make it.
        const int giveUp = it + 1 >= 50 ? io.M * 21 / 1000
                           : it + 1 >= 25 ? io.M * 35 / 1000
                           : it + 1 >= 10 ? io.M * 58 / 1000
                                          : io.M;
        for (int w = 0; w < io.lanes; ++w) {
            if (io.itOut[w] != -1) continue;
            if (cnt[w / LV][w % LV] > giveUp) {
                io.itOut[w] = -2;
                --pending;
                continue;
            }
        }
        for (int w = 0; w < io.lanes; ++w) {
            if (io.itOut[w] != -1 || bad[w / LV][w % LV]) continue;
            io.itOut[w] = it + 1;
            --pending;
            for (int i = 0; i < kN; ++i)
                io.hard[std::size_t(i) * W + std::size_t(w)] = io.L[std::size_t(i) * W + std::size_t(w)] < 0;
        }
    }
}

#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
__attribute__((target("avx2"))) void batchAvx2(const BatchIo& io) { batchKernel<V16, 1>(io); }
void batchBase(const BatchIo& io) { batchKernel<V8, 2>(io); }
bool cpuHasAvx2() {
    static const bool v = [] {
        __builtin_cpu_init();
        return bool(__builtin_cpu_supports("avx2")) && !qEnvironmentVariableIsSet("DVBS2_NO_AVX2");
    }();
    return v;
}
void runBatch(const BatchIo& io) {
    if (cpuHasAvx2()) batchAvx2(io);
    else batchBase(io);
}
#else
void runBatch(const BatchIo& io) { batchKernel<V8, 2>(io); }
bool cpuHasAvx2() { return false; }
#endif

}  // namespace

void decodeBatch(const std::vector<const float*>& in, int iters, std::vector<int>& itOut,
                 std::vector<std::vector<std::uint8_t>>& bits, std::vector<std::vector<float>>* post) {
    const Ldpc& code = ldpc();
    thread_local std::vector<std::int16_t> L, R;
    thread_local std::vector<std::uint8_t> H;
    const int lanes = int(in.size());
    L.assign(std::size_t(kN) * kLanes, 0);
    R.assign(code.idx.size() * kLanes, 0);
    H.assign(std::size_t(kN) * kLanes, 0);
    for (int w = 0; w < lanes; ++w)
        for (int i = 0; i < kN; ++i) {
            const float v = std::clamp(in[std::size_t(w)][i] * kQ, -float(kLmax), float(kLmax));
            L[std::size_t(i) * kLanes + std::size_t(w)] = std::int16_t(std::lrint(v));
        }
    int it[kLanes];
    BatchIo io{code.ptr.data(), code.idx.data(), kN - kK, L.data(), R.data(), iters, it, H.data(), lanes};
    runBatch(io);
    itOut.assign(it, it + lanes);
    bits.resize(std::size_t(lanes));
    if (post) post->resize(std::size_t(lanes));
    for (int w = 0; w < lanes; ++w) {
        auto& b = bits[std::size_t(w)];
        b.resize(kN);
        if (it[w] > 0)
            for (int i = 0; i < kN; ++i) b[std::size_t(i)] = H[std::size_t(i) * kLanes + std::size_t(w)];
        else
            for (int i = 0; i < kN; ++i) b[std::size_t(i)] = L[std::size_t(i) * kLanes + std::size_t(w)] < 0;
        if (post) {
            auto& pf = (*post)[std::size_t(w)];
            pf.resize(kN);
            for (int i = 0; i < kN; ++i)
                pf[std::size_t(i)] = float(L[std::size_t(i) * kLanes + std::size_t(w)]) / kQ;
        }
    }
}

// ---------------------------------------------------------------- encoder
// The parity check matrix of Annex B is built so that the first kK columns are the information bits
// and the last M columns are the dual diagonal, which is what makes the accumulator table an
// encoder: each information bit is added into the parity addresses of its row, and the accumulated
// values are then walked once along the diagonal. No BCH parity is computed here (the 128 bits
// before the LDPC parity are left zero); the receivers in this project take the BBHEADER CRC and the
// transport stream as the integrity test, so a loopback that does not implement BCH still exercises
// every bit of the decoder that matters.
std::vector<std::uint8_t> ldpcEncode(const std::uint8_t* infoBits) {
    constexpr int M = kN - kK, q = M / 360;
    std::vector<std::uint8_t> out(kN, 0);
    std::copy(infoBits, infoBits + kK, out.begin());
    std::uint8_t* parityBits = out.data() + kK;
    for (int r = 0; r < kK / 360; ++r) {
        const int deg = kLdpc89N[r][0];
        for (int m = 0; m < 360; ++m) {
            if (!infoBits[r * 360 + m]) continue;
            for (int d = 0; d < deg; ++d)
                parityBits[(kLdpc89N[r][1 + d] + m * q) % M] ^= 1;
        }
    }
    for (int j = 1; j < M; ++j) parityBits[j] ^= parityBits[j - 1];
    return out;
}

}  // namespace nadirstation::dvbs2
