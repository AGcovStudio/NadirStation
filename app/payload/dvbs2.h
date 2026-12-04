// Part of NADIR Station (https://github.com/AGcovStudio/NadirStation), AGPL-3.0. See LICENSE.
// Original work Copyright (C) 2026 AGcov (BI2QYN); plugin architecture changes Copyright (C) 2026 6467.
#pragma once
// DVB-S2: the standard's physical layer, on its own.
//
// What lives here is what ETSI EN 302 307-1 defines and nothing that belongs to a spacecraft: the
// PLHEADER and its PLS code, the payload scrambling sequences, the BB layer header, and the rate-8/9
// LDPC code. The FY-4B HRIT-II receiver (app/payload/fy4bhrit.cpp) is its user; the acquisition, the
// transport stream and the HRIT file layer stay there, because those are the parts that know which
// satellite this is.
//
// The split earns its keep in two ways. The receiver reads as what it does rather than as three
// hundred lines of tables before the first useful line, and a second receiver of the same standard
// -- at another symbol rate, another payload, another spacecraft -- takes this file instead of a
// second copy of the decoder. A new code rate adds its table and its parity check matrix here.

#include <QString>

#include <array>
#include <atomic>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nadirstation::dvbs2 {

// Normal FECFRAME, rate 8/9 (EN 302 307-1 tables 12 and B.10).
constexpr int kN = 64800;        // LDPC codeword, bits
constexpr int kK = 57600;        // LDPC information bits, i.e. the BCH codeword
constexpr int kKbch = 57472;     // BBFRAME, bits: 80 header + data field, before BCH parity
constexpr int kKbchParity = kK - kKbch;
constexpr int kDfl = kKbch - 80; // data field of a full frame (CCM, no padding), bits
constexpr int kPayload = 32400;  // payload symbols of a QPSK frame
constexpr int kPlh = 90;         // symbols of the PLHEADER
constexpr int kFrame = kPlh + kPayload;

// Frames one batched decoder call takes (one per SIMD lane).
constexpr int kLanes = 16;

// PLS code for the carriers this project receives: MODCOD 10 (QPSK 8/9), TYPE 00 (normal frame, no
// pilots), PLSC 0. The 7-bit field is MODCOD in the low five bits and TYPE above it.
constexpr int kModcodQpsk89 = 10;
constexpr int kPlscQpsk89 = kModcodQpsk89;

// ---------------------------------------------------------------- PLHEADER
// Start of frame and the PLS scrambler, both from the standard.
constexpr std::uint32_t kSof = 0x18D2E82;
constexpr std::uint64_t kPlscScrambler = 0x719d83c953422dfaULL;

int parity(std::uint32_t a, std::uint32_t b);
// The 64 PLS bits of a 7-bit PLS code: 32 bits from the (6, 32) Reed-Muller code, each repeated
// once, then scrambled.
std::array<std::uint8_t, 64> plscBits(int plsc);
// The 90 header symbols, pi/2 BPSK at 45 degrees, exactly as transmitted.
std::vector<std::complex<float>> plheader(int plsc);
// Physical layer scrambling sequence for the payload, gold code index `gold`. Received symbols are
// multiplied by this to remove the scrambling.
std::vector<std::complex<float>> goldDescrambler(int gold);
// QPSK: b0 is the sign of I, b1 of Q (1 = negative), points at +-45 degrees. The mapping the
// standard's figure 12 uses, and the one the FY-4B carriers were measured with.
inline std::complex<float> qpsk(int b0, int b1) {
    return {b0 ? -0.70710678f : 0.70710678f, b1 ? -0.70710678f : 0.70710678f};
}

// ---------------------------------------------------------------- BB layer
// Scrambling sequence of the BBFRAME, one bit per entry. The BBHEADER is not scrambled, which is
// why the first 80 entries are zero: the array is indexed by bit position in the BBFRAME.
const std::vector<std::uint8_t>& bbPrbs();

std::uint8_t crc8Bits(const std::uint8_t* bits, int n);
std::uint8_t crc8Bytes(const std::uint8_t* bytes, int n);
std::uint32_t crc32Mpeg(const std::uint8_t* bytes, int n);

struct BbHeader {
    int matype1 = 0, matype2 = 0, upl = 0, dfl = 0, sync = 0, syncd = 0;
    bool crcOk = false;
};
// Reads the 80-bit header out of a descrambled BBFRAME. crcOk says whether the ten bytes are a
// header at all; a frame that fails it was decoded from noise.
BbHeader parseBb(const std::uint8_t* descrambledBits);
// Writes the same 80 bits, for the test transmitter and for signal generators.
void writeBb(std::uint8_t* bits, int upl, int dfl, int sync);

// ---------------------------------------------------------------- LDPC
// Rate-8/9 parity check matrix, built from the accumulator address table of Annex B. One instance
// for the process: construction costs more than a frame decode.
class Ldpc {
public:
    std::vector<std::int32_t> ptr, idx;   // check node -> variable nodes, CSR
    Ldpc();
    // Layered normalised min-sum. llr: positive = bit 0; kN entries. L and R are scratch and are
    // sized here, so a caller can keep them between frames. Returns the iterations used, or -1.
    int decode(const float* llr, std::vector<float>& L, std::vector<float>& R, int iters) const;
    mutable std::atomic<std::uint64_t> calls{0}, itersRun{0}, nanos{0};
};
const Ldpc& ldpc();
QString ldpcSummary();   // one line for the diagnostics page: calls, iterations, cost

// The same decoder over 16 frames at once in 16-bit fixed point, vectorised at run time (AVX2 when
// the CPU has it, SSE2 otherwise). `in` holds kN LLRs per frame. itOut gets the iterations each
// lane needed (-1 did not converge, -2 gave up); bits gets its decisions either way.
void decodeBatch(const std::vector<const float*>& in, int iters, std::vector<int>& itOut,
                 std::vector<std::vector<std::uint8_t>>& bits,
                 std::vector<std::vector<float>>* post);

// Encoder for the same code, from the same table: kK information bits in (the 128 BCH parity bits
// are not computed, see the note in dvbs2.cpp), kN coded bits out. Used by the loopback tests and by
// signal generators; a receiver never calls it.
std::vector<std::uint8_t> ldpcEncode(const std::uint8_t* infoBits);

}  // namespace nadirstation::dvbs2
