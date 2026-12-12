// Feeds synthetic sweep-mode transfers (same block format the HackRF firmware produces)
// through SweepAssembler and checks that tones land in the right output bins.
#include "../src/dsp.h"

#include <cstdio>
#include <cstring>
#include <random>

using dsp::SweepAssembler;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); ++failures; } } while (0)

// Build one 16384-byte block tuned for header frequency f containing the given tones.
static void makeBlock(uint8_t* blk, uint64_t f, const std::vector<double>& tonesHz, std::mt19937& rng)
{
    std::normal_distribution<double> noise(0.0, 1.5);
    blk[0] = 0x7F; blk[1] = 0x7F;
    for (int i = 0; i < 8; ++i) blk[2 + i] = uint8_t((f >> (8 * i)) & 0xFF);
    const double center = double(f) + SweepAssembler::kOffsetHz;
    const int nSamples = (SweepAssembler::kBlockBytes - SweepAssembler::kHeaderBytes) / 2;
    auto* s = reinterpret_cast<int8_t*>(blk + SweepAssembler::kBlockBytes - size_t(nSamples) * 2);
    for (int n = 0; n < nSamples; ++n) {
        double re = noise(rng), im = noise(rng);
        for (double t : tonesHz) {
            const double rel = t - center;
            if (std::abs(rel) >= 10e6) continue;  // outside the 20 MHz capture
            const double ph = 2.0 * dsp::kPi * rel * n / SweepAssembler::kSampleRateHz;
            re += 40.0 * std::cos(ph);
            im += 40.0 * std::sin(ph);
        }
        s[2 * n] = int8_t(std::lround(std::clamp(re, -127.0, 127.0)));
        s[2 * n + 1] = int8_t(std::lround(std::clamp(im, -127.0, 127.0)));
    }
}

static void runCase(uint32_t startMHz, uint32_t stopMHz, int fft, std::vector<int> toneBins)
{
    SweepAssembler as;
    as.configure(startMHz, stopMHz, fft);
    const double bin = as.binHz();
    std::vector<double> tones;
    for (int j : toneBins) tones.push_back(as.startHz() + j * bin);

    // Firmware order for INTERLEAVED: for each 20 MHz step, sub-steps at f and f + 5 MHz.
    std::vector<uint64_t> order;
    for (uint64_t f = uint64_t(as.sweepLowMHz()) * 1000000ULL; f < uint64_t(as.sweepHighMHz()) * 1000000ULL; f += 20000000ULL) {
        order.push_back(f);
        order.push_back(f + 5000000ULL);
    }

    std::mt19937 rng(42);
    std::vector<std::vector<float>> sweeps;
    const int blocksPerTransfer = 16;
    std::vector<uint8_t> xfer(SweepAssembler::kBlockBytes * blocksPerTransfer);
    size_t pos = 0;
    const size_t totalBlocks = order.size() * 3 + 1;  // three full sweeps + first block of the 4th
    for (size_t done = 0; done < totalBlocks;) {
        const size_t count = std::min<size_t>(blocksPerTransfer, totalBlocks - done);
        for (size_t b = 0; b < count; ++b, ++done)
            makeBlock(&xfer[b * SweepAssembler::kBlockBytes], order[pos++ % order.size()], tones, rng);
        as.processTransfer(xfer.data(), count * SweepAssembler::kBlockBytes,
                           [&](const std::vector<float>& row) { sweeps.push_back(row); });
    }

    std::printf("case %u-%u MHz, N=%d: bin %.1f kHz, %zu output bins, %zu sweeps\n",
                startMHz, stopMHz, fft, bin / 1e3, as.outputBins(), sweeps.size());
    CHECK(sweeps.size() == 3, "expected 3 completed sweeps, got %zu", sweeps.size());
    if (sweeps.empty()) return;
    const auto& row = sweeps.back();
    CHECK(row.size() == as.outputBins(), "row size mismatch");

    // Every tone must be the local maximum within +-2 bins and stand far above the median.
    std::vector<float> sorted(row);
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
    const float median = sorted[sorted.size() / 2];
    for (size_t t = 0; t < toneBins.size(); ++t) {
        const int j = toneBins[t];
        int best = j;
        for (int k = std::max(0, j - 3); k <= std::min<int>(int(row.size()) - 1, j + 3); ++k)
            if (row[k] > row[best]) best = k;
        std::printf("  tone at bin %d (%.4f MHz): peak bin %d, %.1f dB, median %.1f dB\n",
                    j, tones[t] / 1e6, best, row[best], median);
        CHECK(best == j, "tone expected in bin %d but peak at %d", j, best);
        CHECK(row[j] - median > 30.0f, "tone not prominent enough (%.1f dB over median)", row[j] - median);
    }
    // No bin should still hold the initial floor value (i.e. the whole span was covered).
    int unfilled = 0;
    for (float v : row) unfilled += (v <= SweepAssembler::kFloorDb);
    CHECK(unfilled == 0, "%d bins never filled", unfilled);
}

int main()
{
    dsp::FFT fft;
    fft.setSize(64);
    std::vector<std::complex<float>> x(64);
    for (int i = 0; i < 64; ++i) x[i] = std::polar(1.0f, float(2 * dsp::kPi * 5 * i / 64));
    fft.transform(x.data());
    CHECK(std::abs(x[5]) > 63.0f && std::abs(x[6]) < 1e-3f, "FFT pure tone check");

    runCase(2400, 2500, 256, {161, 900, 1279});
    runCase(88, 108, 512, {3, 256, 300, 511});   // FM band, single step
    runCase(1, 6000, 64, {16, 9999, 19000});     // full-range sweep, coarse bins
    runCase(433, 435, 4096, {200, 400});         // narrow span, finest bins

    std::printf(failures ? "\n%d check(s) FAILED\n" : "\nall checks passed\n", failures);
    return failures ? 1 : 0;
}
