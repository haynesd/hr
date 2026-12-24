// Checks the DMR FEC maths, then synthesises a 4FSK DMR data signal at 4.8 MS/s (with noise, a
// carrier offset and the channel away from DC) and confirms dmr::Decoder recovers the sync type,
// colour code and data type.
#include "../src/dmr.h"

#include <cstdio>
#include <random>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); ++failures; } } while (0)

// Append the low `count` bits of `value` (MSB first) to a bit vector.
static void putBits(std::vector<int>& bits, uint32_t value, int count)
{
    for (int i = count - 1; i >= 0; --i) bits.push_back((value >> i) & 1);
}

int main()
{
    std::mt19937 rng(5);

    // 1. Golay(24,12): correct up to 3 errors anywhere.
    {
        int tested = 0, ok = 0;
        std::uniform_int_distribution<int> d12(0, 4095);
        for (int t = 0; t < 400; ++t) {
            const uint16_t data = uint16_t(d12(rng));
            uint32_t code = dmr::golay24Encode(data);
            int flips = t % 4;  // 0..3 errors
            uint32_t mask = 0;
            std::uniform_int_distribution<int> pos(0, 23);
            for (int e = 0; e < flips; ++e) mask |= 1u << pos(rng);
            ++tested;
            if (dmr::golay24Decode(code ^ mask) == int(data)) ++ok;
        }
        std::printf("Golay(24,12): %d/%d corrected (<=3 errors)\n", ok, tested);
        CHECK(ok == tested, "Golay failed to correct some <=3-error words");
    }

    // 2. SLOT Type round trip for every colour code / data type, with up to 3 bit errors.
    {
        int ok = 0, total = 0;
        for (int cc = 0; cc < 16; ++cc)
            for (int dt = 0; dt < 11; ++dt) {
                uint32_t st = dmr::slotTypeEncode(cc, dt);
                std::uniform_int_distribution<int> pos(0, 19);
                uint32_t mask = (1u << pos(rng)) | (1u << pos(rng)) | (1u << pos(rng));
                const int d = dmr::slotTypeDecode(st ^ mask);
                ++total;
                if (d == ((cc << 4) | dt)) ++ok;
            }
        std::printf("SLOT Type: %d/%d recovered with 3 errors\n", ok, total);
        CHECK(ok == total, "SLOT Type decode failed");
    }

    // 3. End-to-end: synthesise a continuous BS data burst and decode it.
    const double fs = dmr::Decoder::kInputRate;
    const double offset = -300e3;
    const int cc = 7, dt = 3;  // colour code 7, CSBK

    // Build one 264-bit burst: 98 info | 10 slot-type | 48 sync | 10 slot-type | 98 info.
    const uint32_t st = dmr::slotTypeEncode(cc, dt);
    std::vector<int> burst;
    std::uniform_int_distribution<int> b1(0, 1);
    for (int i = 0; i < 98; ++i) burst.push_back(b1(rng));
    putBits(burst, (st >> 10) & 0x3FF, 10);
    putBits(burst, uint32_t(dmr::syncPattern(dmr::BS_DATA) >> 24) & 0xFFFFFF, 24);
    putBits(burst, uint32_t(dmr::syncPattern(dmr::BS_DATA)) & 0xFFFFFF, 24);
    putBits(burst, st & 0x3FF, 10);
    for (int i = 0; i < 98; ++i) burst.push_back(b1(rng));
    // burst now holds 98+10+48+10+98 = 264 bits.

    // 4FSK modulate several copies back to back at 4.8 MS/s.
    const int samplesPerSymbol = int(fs / dmr::Decoder::kSymbolRate);  // 1000
    std::normal_distribution<double> noise(0.0, 3.0);
    std::vector<int8_t> iq;
    double phase = 0;
    const int copies = 8;
    for (int rep = 0; rep < copies; ++rep) {
        for (size_t s = 0; s + 1 < burst.size(); s += 2) {
            const int bit0 = burst[s], bit1 = burst[s + 1];
            const double dev = (bit0 ? -1.0 : 1.0) * (bit1 ? 1944.0 : 648.0);
            for (int k = 0; k < samplesPerSymbol; ++k) {
                phase += 2.0 * dmr::kPi * (offset + dev) / fs;
                const double re = 45.0 * std::cos(phase) + noise(rng);
                const double im = 45.0 * std::sin(phase) + noise(rng);
                iq.push_back(int8_t(std::lround(std::clamp(re, -127.0, 127.0))));
                iq.push_back(int8_t(std::lround(std::clamp(im, -127.0, 127.0))));
            }
        }
    }

    dmr::Decoder dec;
    dec.setOffset(offset);
    std::vector<dmr::Burst> got;
    const size_t block = 131072;
    for (size_t at = 0; at < iq.size() / 2; at += block)
        dec.process(iq.data() + 2 * at, std::min(block, iq.size() / 2 - at), got);

    int good = 0;
    for (const auto& b : got)
        if (b.sync == dmr::BS_DATA && b.isData && b.fromBase && b.colorCode == cc && b.dataType == dt) ++good;
    std::printf("decoded %zu bursts (%d fully correct), syncs %llu\n", got.size(), good,
                (unsigned long long)dec.syncCount());
    if (!got.empty())
        std::printf("first: %s, CC %d, %s, %.1f dBFS, freqErr %.0f Hz\n", dmr::syncName(got[0].sync),
                    got[0].colorCode, dmr::dataTypeName(got[0].dataType), got[0].levelDb, got[0].freqErrorHz);
    CHECK(good >= copies - 2, "expected ~%d correct bursts, got %d", copies, good);

    // 4. Noise only must not produce bursts.
    {
        dmr::Decoder q;
        q.setOffset(offset);
        std::vector<int8_t> n(2 * 2000000);
        for (auto& v : n) v = int8_t(std::lround(std::clamp(noise(rng), -127.0, 127.0)));
        std::vector<dmr::Burst> none;
        for (size_t at = 0; at < n.size() / 2; at += block)
            q.process(n.data() + 2 * at, std::min(block, n.size() / 2 - at), none);
        std::printf("noise: %zu bursts, %llu syncs\n", none.size(), (unsigned long long)q.syncCount());
        CHECK(none.empty(), "noise produced %zu bursts", none.size());
    }

    std::printf(failures ? "%d FAILURE(S)\n" : "all DMR checks passed\n", failures);
    return failures ? 1 : 0;
}
