#pragma once
// Pure C++ DSP for HackRF sweep mode — no Qt or libhackrf dependency, so it can be unit-tested.
//
// HackRF sweep mode (firmware-driven retuning) delivers USB transfers made of 16384-byte blocks.
// Each block starts with a 10-byte header: 0x7F 0x7F followed by a little-endian uint64 frequency.
// The rest of the block is interleaved int8 I/Q samples captured at that tuning.
//
// With the INTERLEAVED sweep style the radio is tuned to (f + 7.5 MHz), so the 20 MHz capture
// spans f-2.5 .. f+17.5 MHz. Like hackrf_sweep, we keep only the two cleanest quarters of the FFT:
//   [f,        f + 5 MHz)  -> FFT bins 5N/8 .. 7N/8   (negative frequencies, away from DC)
//   [f + 10,   f + 15 MHz) -> FFT bins  N/8 .. 3N/8   (positive frequencies, away from DC)
// The firmware alternates sub-steps at f and f + 5 MHz, so every 20 MHz step is fully covered.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace dsp {

constexpr double kPi = 3.14159265358979323846;

inline bool isPowerOfTwo(int n) { return n > 0 && (n & (n - 1)) == 0; }

// In-place iterative radix-2 FFT with a precomputed Hann window.
class FFT {
public:
    void setSize(int n)
    {
        if (!isPowerOfTwo(n) || n < 8)
            throw std::invalid_argument("FFT size must be a power of two >= 8");
        n_ = n;
        int bits = 0;
        while ((1 << bits) < n) ++bits;
        bitrev_.resize(n);
        for (int i = 0; i < n; ++i) {
            int r = 0;
            for (int b = 0; b < bits; ++b)
                if (i & (1 << b)) r |= 1 << (bits - 1 - b);
            bitrev_[i] = r;
        }
        twiddle_.resize(n / 2);
        for (int k = 0; k < n / 2; ++k) {
            const double a = -2.0 * kPi * k / n;
            twiddle_[k] = {float(std::cos(a)), float(std::sin(a))};
        }
        window_.resize(n);
        for (int i = 0; i < n; ++i)
            window_[i] = float(0.5 * (1.0 - std::cos(2.0 * kPi * i / (n - 1))));
    }

    int size() const { return n_; }
    const std::vector<float>& window() const { return window_; }

    void transform(std::complex<float>* a) const
    {
        for (int i = 0; i < n_; ++i) {
            const int j = bitrev_[i];
            if (i < j) std::swap(a[i], a[j]);
        }
        for (int len = 2; len <= n_; len <<= 1) {
            const int half = len / 2;
            const int stride = n_ / len;
            for (int i = 0; i < n_; i += len) {
                for (int k = 0; k < half; ++k) {
                    const std::complex<float> u = a[i + k];
                    const std::complex<float> v = a[i + k + half] * twiddle_[k * stride];
                    a[i + k] = u + v;
                    a[i + k + half] = u - v;
                }
            }
        }
    }

private:
    int n_ = 0;
    std::vector<int> bitrev_;
    std::vector<std::complex<float>> twiddle_;
    std::vector<float> window_;
};

// Turns raw sweep-mode transfers into complete power spectra (one per sweep).
// Output element j is the power (dBFS, same scaling as hackrf_sweep) of the bin centred at
// startHz() + j * binHz().
class SweepAssembler {
public:
    static constexpr uint32_t kSampleRateHz = 20000000;
    static constexpr uint32_t kStepHz = 20000000;   // tuning step == sample rate
    static constexpr uint32_t kOffsetHz = 7500000;  // LO offset used with INTERLEAVED style
    static constexpr uint32_t kBlockBytes = 16384;
    static constexpr int kHeaderBytes = 10;
    static constexpr int kMinFftSize = 8;
    static constexpr int kMaxFftSize = 4096;        // 2*N bytes must fit after the header
    static constexpr float kFloorDb = -140.0f;

    void configure(uint32_t startMHz, uint32_t stopMHz, int fftSize)
    {
        if (fftSize < kMinFftSize || fftSize > kMaxFftSize || !isPowerOfTwo(fftSize))
            throw std::invalid_argument("fftSize must be a power of two in [8, 4096]");
        if (stopMHz <= startMHz) stopMHz = startMHz + 1;
        const uint32_t steps = 1 + (stopMHz - startMHz - 1) / (kStepHz / 1000000);
        lowMHz_ = startMHz;
        highMHz_ = startMHz + steps * (kStepHz / 1000000);
        lowHz_ = uint64_t(lowMHz_) * 1000000ULL;
        highHz_ = uint64_t(highMHz_) * 1000000ULL;
        fftSize_ = fftSize;
        fft_.setSize(fftSize);
        work_.assign(size_t(fftSize), {0.0f, 0.0f});
        totalBins_ = size_t(steps) * size_t(fftSize);
        outBins_ = size_t(uint64_t(stopMHz - startMHz) * 1000000ULL * uint64_t(fftSize) / kSampleRateHz);
        outBins_ = std::max<size_t>(1, std::min(outBins_, totalBins_));
        reset();
    }

    void reset()
    {
        row_.assign(totalBins_, kFloorDb);
        started_ = false;
    }

    uint16_t sweepLowMHz() const { return uint16_t(lowMHz_); }
    uint16_t sweepHighMHz() const { return uint16_t(highMHz_); }
    double startHz() const { return double(lowHz_); }
    double binHz() const { return double(kSampleRateHz) / fftSize_; }
    int fftSize() const { return fftSize_; }
    size_t outputBins() const { return outBins_; }

    // Feed one USB transfer. onSweep(const std::vector<float>&) fires whenever a sweep completes.
    template <typename OnSweep>
    void processTransfer(const uint8_t* buf, size_t len, OnSweep&& onSweep)
    {
        const size_t blocks = len / kBlockBytes;
        for (size_t b = 0; b < blocks; ++b) {
            const uint8_t* ub = buf + b * kBlockBytes;
            if (ub[0] != 0x7F || ub[1] != 0x7F) continue;
            uint64_t f = 0;
            for (int i = 7; i >= 0; --i) f = (f << 8) | ub[2 + i];

            if (f == lowHz_) {  // first block of a new sweep: the previous one is complete
                if (started_) {
                    out_.assign(row_.begin(), row_.begin() + std::ptrdiff_t(outBins_));
                    onSweep(static_cast<const std::vector<float>&>(out_));
                }
                started_ = true;
            }
            if (!started_ || f < lowHz_ || f >= highHz_) continue;

            // Use the last N samples of the block (furthest from the retune transient).
            const auto* s = reinterpret_cast<const int8_t*>(ub + kBlockBytes - size_t(fftSize_) * 2);
            processBlock(s, f);
        }
    }

private:
    void processBlock(const int8_t* s, uint64_t f)
    {
        const int n = fftSize_;
        const auto& w = fft_.window();
        for (int i = 0; i < n; ++i)
            work_[i] = {s[2 * i] * w[i] * (1.0f / 128.0f), s[2 * i + 1] * w[i] * (1.0f / 128.0f)};
        fft_.transform(work_.data());

        const float scale = 1.0f / float(n);
        auto powerDb = [&](int k) {
            const float re = work_[k].real() * scale, im = work_[k].imag() * scale;
            return 10.0f * std::log10(re * re + im * im + 1e-20f);
        };

        const size_t base = size_t((f - lowHz_) * uint64_t(n) / kSampleRateHz);
        const int q = n / 4;
        for (int i = 0; i < q; ++i) {
            const size_t a = base + size_t(i);
            const size_t c = base + size_t(n / 2 + i);
            if (a < totalBins_) row_[a] = powerDb(5 * n / 8 + i);
            if (c < totalBins_) row_[c] = powerDb(n / 8 + i);
        }
    }

    FFT fft_;
    int fftSize_ = 0;
    uint32_t lowMHz_ = 0, highMHz_ = 0;
    uint64_t lowHz_ = 0, highHz_ = 0;
    size_t totalBins_ = 0, outBins_ = 0;
    bool started_ = false;
    std::vector<std::complex<float>> work_;
    std::vector<float> row_, out_;
};

} // namespace dsp
