#pragma once
// DMR (Digital Mobile Radio, ETSI TS 102 361) receiver. Pure C++, no Qt or libhackrf, so it can be
// unit-tested (tests/dmr_test.cpp). Covers the Tier II / Tier I air interface used by MOTOTRBO and
// most business/amateur DMR.
//
//   int8 I/Q at 4.8 MS/s -> mix the channel to 0 Hz -> FIR /5 (960 kHz) -> FIR /20 (48 kHz) ->
//   channel FIR (+-6 kHz) -> FM discriminator -> 4FSK symbols at 4800 baud (10 samples/symbol) ->
//   search for a 24-symbol sync pattern -> slice the 264-bit burst -> SLOT Type (Golay 20,8) ->
//   colour code + data type
//
// 4FSK maps dibits to deviations: 01->+1944 Hz, 00->+648, 10->-648, 11->-1944 Hz.
//
// Stage 1 (this file): demodulation, sync, framing and colour code. The link-control decode that
// yields source / talkgroup IDs (BPTC FEC) and AMBE voice-frame extraction are separate stages.
// DMR voice audio additionally needs the patent-encumbered AMBE+2 vocoder, which is not included.

#include "demod.h"  // Mixer, lowpassTaps, FirDecimator, kPi

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace dmr {

using dsp::FirDecimator;
using dsp::kPi;
using dsp::lowpassTaps;
using dsp::Mixer;

// 48-bit sync patterns (ETSI TS 102 361-1 Table 9.2), first transmitted bit in the MSB.
enum SyncId { SYNC_NONE = -1, BS_VOICE, BS_DATA, MS_VOICE, MS_DATA, SYNC_COUNT };
inline uint64_t syncPattern(int id)
{
    static const uint64_t p[SYNC_COUNT] = {0x755FD7DF75F7ull, 0xDFF57D75DF5Dull, 0x7F7D5DD57DFDull, 0xD5D7F77FD757ull};
    return p[id];
}
inline const char* syncName(int id)
{
    static const char* n[] = {"BS voice", "BS data", "MS voice", "MS data"};
    return id >= 0 && id < SYNC_COUNT ? n[id] : "?";
}

inline const char* dataTypeName(int dt)
{
    switch (dt) {
    case 0: return "PI header";
    case 1: return "Voice LC header";
    case 2: return "Terminator with LC";
    case 3: return "CSBK";
    case 4: return "MBC header";
    case 5: return "MBC continuation";
    case 6: return "Data header";
    case 7: return "Rate 1/2 data";
    case 8: return "Rate 3/4 data";
    case 9: return "Idle";
    case 10: return "Rate 1 data";
    default: return "reserved";
    }
}

struct Burst {
    int sync = SYNC_NONE;    // which pattern matched
    bool isData = false;     // data/control burst vs voice burst
    bool fromBase = false;   // BS-sourced (repeater) vs MS-sourced (subscriber)
    int colorCode = -1;      // 0..15, or -1 if not a data burst / Golay failed
    int dataType = -1;       // see dataTypeName(), or -1
    float levelDb = -120.0f; // channel power during the burst, dBFS (uncalibrated)
    float freqErrorHz = 0;   // mean carrier offset: the signal's tuning error
    std::array<uint8_t, 33> bits{};  // the 264 burst bits packed MSB-first (33 bytes), for later stages
};

// --- Golay(24,12) and the shortened (20,8) used by the SLOT Type field ------------------------
// Standard symmetric Golay B matrix (column 0 in the MSB). Used for encode and arithmetic decode.
inline const std::array<uint16_t, 12>& golayB()
{
    static const std::array<uint16_t, 12> B = {0x7FF, 0xEE2, 0xDC5, 0xB8B, 0xF16, 0xE2D,
                                               0xC5B, 0x8B7, 0x96E, 0xADC, 0xDB8, 0xB71};
    return B;
}
inline int popcount12(uint16_t x) { int c = 0; while (x) { x &= x - 1; ++c; } return c; }
inline int parity12(uint16_t x) { return popcount12(x) & 1; }

// Multiply a 12-bit vector by B (q_i = parity(B[i] & v)), result with row 0 in the MSB.
inline uint16_t golayMul(uint16_t v)
{
    uint16_t q = 0;
    for (int i = 0; i < 12; ++i) q |= uint16_t(parity12(uint16_t(golayB()[size_t(i)] & v)) << (11 - i));
    return q;
}
inline uint32_t golay24Encode(uint16_t data12) { return (uint32_t(data12) << 12) | golayMul(data12); }

// Corrects up to 3 errors. Returns the 12-bit data, or -1 if uncorrectable.
inline int golay24Decode(uint32_t code)
{
    const uint16_t data = uint16_t((code >> 12) & 0xFFF);
    const uint16_t par = uint16_t(code & 0xFFF);
    uint16_t s = uint16_t(golayMul(data) ^ par);  // syndrome
    uint16_t eData = 0, ePar = 0;
    if (popcount12(s) <= 3) { ePar = s; }
    else {
        bool found = false;
        for (int j = 0; j < 12 && !found; ++j)
            if (popcount12(uint16_t(s ^ golayB()[size_t(j)])) <= 2) { eData = uint16_t(1 << (11 - j)); ePar = uint16_t(s ^ golayB()[size_t(j)]); found = true; }
        if (!found) {
            const uint16_t q = golayMul(s);
            if (popcount12(q) <= 3) { eData = q; }
            else {
                for (int j = 0; j < 12 && !found; ++j)
                    if (popcount12(uint16_t(q ^ golayB()[size_t(j)])) <= 2) { eData = uint16_t(q ^ golayB()[size_t(j)]); ePar = uint16_t(1 << (11 - j)); found = true; }
                if (!found) return -1;
            }
        }
    }
    (void)ePar;
    return uint16_t(data ^ eData);
}

// SLOT Type: 8 info bits (colour code<<4 | data type) + 12 Golay parity, transmitted info-first.
inline uint32_t slotTypeEncode(int colorCode, int dataType)
{
    const uint16_t data8 = uint16_t(((colorCode & 0xF) << 4) | (dataType & 0xF));
    const uint16_t data12 = uint16_t(data8 << 4);            // shorten: 4 trailing zero data bits
    const uint32_t code24 = golay24Encode(data12);
    return ((uint32_t(data8) << 12) | (code24 & 0xFFF)) & 0xFFFFF;  // [8 data][12 parity] = 20 bits
}
// Returns colour code (<<4) | data type, or -1 if uncorrectable.
inline int slotTypeDecode(uint32_t bits20)
{
    const uint16_t data8 = uint16_t((bits20 >> 12) & 0xFF);
    const uint16_t par = uint16_t(bits20 & 0xFFF);
    const uint32_t code24 = (uint32_t(uint16_t(data8 << 4)) << 12) | par;  // reinsert the zero bits
    const int d = golay24Decode(code24);
    if (d < 0) return -1;
    return (d >> 4) & 0xFF;  // drop the 4 shortened bits
}

// --- Decoder ----------------------------------------------------------------------------------
class Decoder {
public:
    static constexpr double kInputRate = 4800000.0;
    static constexpr double kSymbolRate = 4800.0;
    static constexpr double kChannelRate = 48000.0;
    static constexpr int kSps = 10;              // samples per symbol at 48 kHz
    static constexpr int kBurstSymbols = 132;    // 264 bits
    static constexpr int kSyncSymbols = 24;      // 48-bit sync
    static constexpr int kSyncStart = 54;        // sync occupies symbols 54..77 of the burst

    Decoder()
    {
        decA_.setup(lowpassTaps(kInputRate, 30e3, 120e3), 5);   // 4.8M -> 960k
        decAq_.setup(lowpassTaps(kInputRate, 30e3, 120e3), 5);
        decB_.setup(lowpassTaps(960e3, 7e3, 11e3), 20);          // 960k -> 48k, wide enough for 4FSK
        decBq_.setup(lowpassTaps(960e3, 7e3, 11e3), 20);
        for (int id = 0; id < SYNC_COUNT; ++id) {
            const uint64_t v = syncPattern(id);
            for (int k = 0; k < kSyncSymbols; ++k)  // sign of the frequency = MSB of each dibit
                tmpl_[size_t(id)][size_t(k)] = ((v >> (47 - 2 * k)) & 1) ? -1 : +1;
        }
        reset();
    }

    void reset()
    {
        decA_.setup(lowpassTaps(kInputRate, 30e3, 120e3), 5);
        decAq_.setup(lowpassTaps(kInputRate, 30e3, 120e3), 5);
        decB_.setup(lowpassTaps(960e3, 7e3, 11e3), 20);
        decBq_.setup(lowpassTaps(960e3, 7e3, 11e3), 20);
        f_.assign(kHist, 0.0f);
        pw_.assign(kHist, 0.0f);
        scan_ = kHist;
        prevI_ = prevQ_ = 0;
    }

    void setOffset(double hz) { mixer_.setOffset(hz, kInputRate); }
    uint64_t syncCount() const { return syncs_; }

    // iq: interleaved int8 I/Q at 4.8 MS/s. Appends decoded bursts to out.
    void process(const int8_t* iq, size_t n, std::vector<Burst>& out)
    {
        if (n == 0) return;
        mixI_.resize(n);
        mixQ_.resize(n);
        mixer_.process(iq, n, mixI_.data(), mixQ_.data());
        aI_.resize(decA_.maxOutput(n));
        aQ_.resize(decAq_.maxOutput(n));
        const size_t na = decA_.process(mixI_.data(), n, aI_.data());
        decAq_.process(mixQ_.data(), n, aQ_.data());
        bI_.resize(decB_.maxOutput(na));
        bQ_.resize(decBq_.maxOutput(na));
        const size_t nb = decB_.process(aI_.data(), na, bI_.data());
        decBq_.process(aQ_.data(), na, bQ_.data());

        // FM discriminate to frequency (Hz) and record instantaneous power.
        const size_t base = f_.size();
        f_.resize(base + nb);
        pw_.resize(base + nb);
        float* f = f_.data() + base;
        float* p = pw_.data() + base;
        const float* ci = bI_.data();
        const float* cq = bQ_.data();
        float ppi = prevI_, ppq = prevQ_;
        const float hzPerRad = float(kChannelRate / (2.0 * kPi));
        for (size_t k = 0; k < nb; ++k) {
            const float re = ci[k] * ppi + cq[k] * ppq;
            const float im = cq[k] * ppi - ci[k] * ppq;
            f[k] = std::atan2(im, re) * hzPerRad;
            p[k] = ci[k] * ci[k] + cq[k] * cq[k];
            ppi = ci[k];
            ppq = cq[k];
        }
        prevI_ = ppi;
        prevQ_ = ppq;
        scan(out);
    }

private:
    static constexpr size_t kHist = size_t(kBurstSymbols) * kSps + 2 * kSps;

    void scan(std::vector<Burst>& out)
    {
        const float* f = f_.data();
        const size_t end = f_.size() > kHist ? f_.size() - kHist : 0;
        for (size_t p = scan_; p < end; ++p) {
            int bestId = SYNC_NONE, bestScore = 0;
            for (int id = 0; id < SYNC_COUNT; ++id) {
                int score = 0;
                for (int k = 0; k < kSyncSymbols; ++k) {
                    const float v = f[p + size_t(k * kSps)];
                    score += ((v < 0) ? -1 : +1) == tmpl_[size_t(id)][size_t(k)] ? 1 : 0;
                }
                if (score > bestScore) { bestScore = score; bestId = id; }
            }
            if (bestScore >= 23 && decodeBurst(p, bestId, out)) {  // 23 of 24 sync symbols match
                ++syncs_;
                p += size_t(kBurstSymbols * kSps) - 1;  // skip past this burst
            }
        }
        // Keep the samples a later sync could still need (54 symbols before the scan point).
        const size_t drop = (end > kHist ? end : kHist) - kHist;
        if (drop > 0) {
            f_.erase(f_.begin(), f_.begin() + std::ptrdiff_t(drop));
            pw_.erase(pw_.begin(), pw_.begin() + std::ptrdiff_t(drop));
            scan_ = kHist;
        } else {
            scan_ = end;
        }
    }

    // syncPos: sample index near sync symbol 0. Refines the symbol timing, rejects false syncs,
    // and on success appends the decoded burst. Returns whether a burst was accepted.
    bool decodeBurst(size_t syncPos, int syncId, std::vector<Burst>& out)
    {
        const float* f = f_.data();
        // Refine timing to the symbol centre. The signed correlation with the sync template peaks
        // uniquely at the centre (magnitude alone repeats every half symbol, which can lock the
        // sampling half a symbol off and flip inner/outer decisions).
        long bestOff = 0;
        float bestCorr = -1e30f;
        for (long off = -kSps; off <= kSps; ++off) {
            const long p0 = long(syncPos) + off;
            if (p0 < 0 || size_t(p0) + size_t(kSyncSymbols * kSps) >= f_.size()) continue;
            float corr = 0;
            for (int k = 0; k < kSyncSymbols; ++k) corr += f[size_t(p0 + long(k * kSps))] * tmpl_[size_t(syncId)][size_t(k)];
            if (corr > bestCorr) { bestCorr = corr; bestOff = off; }
        }
        syncPos = size_t(long(syncPos) + bestOff);
        const long start = long(syncPos) - long(kSyncStart) * kSps;  // burst symbol 0
        if (start < 1 || size_t(start) + size_t(kBurstSymbols) * kSps + 1 >= f_.size())
            return false;

        // Each symbol = the mean frequency over its 3 central samples (less noise, less ISI).
        std::array<float, kBurstSymbols> sv{};
        for (int i = 0; i < kBurstSymbols; ++i) {
            const size_t c = size_t(start) + size_t(i * kSps);
            sv[size_t(i)] = (f[c - 1] + f[c] + f[c + 1]) * (1.0f / 3.0f);
        }
        float mean = 0;  // carrier offset = mean symbol frequency (the +-symbols average out)
        for (float v : sv) mean += v;
        mean /= kBurstSymbols;

        // The sync symbols are all outer (+-1944 Hz); their level and consistency gate false syncs.
        float level = 0;
        for (int k = 0; k < kSyncSymbols; ++k) level += std::abs(sv[size_t(kSyncStart + k)] - mean);
        level /= kSyncSymbols;
        float spread = 0;
        for (int k = 0; k < kSyncSymbols; ++k) spread += std::abs(std::abs(sv[size_t(kSyncStart + k)] - mean) - level);
        spread /= kSyncSymbols;
        if (level < 300.0f || spread > 0.3f * level)
            return false;
        const float thr = level * (1296.0f / 1944.0f);  // midpoint between inner (+-648) and outer

        Burst b;
        b.sync = syncId;
        b.isData = (syncId == BS_DATA || syncId == MS_DATA);
        b.fromBase = (syncId == BS_VOICE || syncId == BS_DATA);
        b.freqErrorHz = mean;  // discriminator DC ~= the signal's tuning error from the channel centre

        // Slice 132 symbols to 264 bits (MSB first). bit0 = sign, bit1 = outer/inner.
        std::array<uint8_t, 264> bit{};
        for (int i = 0; i < kBurstSymbols; ++i) {
            const float v = sv[size_t(i)] - mean;
            bit[size_t(2 * i)] = v < 0 ? 1 : 0;
            bit[size_t(2 * i + 1)] = std::abs(v) > thr ? 1 : 0;
        }
        for (int i = 0; i < 264; ++i)
            if (bit[size_t(i)]) b.bits[size_t(i / 8)] |= uint8_t(0x80 >> (i % 8));

        if (b.isData) {
            // SLOT Type: 10 bits before the sync (98..107) + 10 after (156..165).
            uint32_t st = 0;
            for (int i = 98; i < 108; ++i) st = (st << 1) | bit[size_t(i)];
            for (int i = 156; i < 166; ++i) st = (st << 1) | bit[size_t(i)];
            const int d = slotTypeDecode(st);
            if (d >= 0) { b.colorCode = (d >> 4) & 0xF; b.dataType = d & 0xF; }
        }

        double power = 0;
        for (int i = 0; i < kBurstSymbols * kSps; ++i) power += pw_[size_t(start) + size_t(i)];
        b.levelDb = float(10.0 * std::log10(power / (kBurstSymbols * kSps) + 1e-20));
        out.push_back(b);
        return true;
    }

    Mixer mixer_;
    FirDecimator decA_, decAq_, decB_, decBq_;
    std::vector<float> mixI_, mixQ_, aI_, aQ_, bI_, bQ_, f_, pw_;
    std::array<std::array<int8_t, kSyncSymbols>, SYNC_COUNT> tmpl_{};
    size_t scan_ = kHist;
    float prevI_ = 0, prevQ_ = 0;
    uint64_t syncs_ = 0;
};

} // namespace dmr
