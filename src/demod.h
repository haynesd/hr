#pragma once
// Pure C++ demodulation for listening to one signal in a continuous HackRF IQ stream.
// No Qt or libhackrf dependency, so it can be unit-tested (tests/demod_test.cpp).
//
// Signal chain (input is int8 I/Q at 4.8 MS/s, output is 48 kHz mono audio):
//
//   mix signal to 0 Hz -> FIR /5 (960 kHz) -> FIR /4 (240 kHz) -> FM discriminator ->
//   75 us de-emphasis -> 15 kHz audio FIR /5 -> 48 kHz                       [wide FM]
//
//   mix signal to 0 Hz -> FIR /5 (960 kHz) -> FIR /20 (48 kHz) -> channel FIR ->
//   FM discriminator or AM envelope -> DC block -> 48 kHz                    [narrow FM, AM]
//
// Hot loops use raw pointers so they stay fast in MSVC debug builds (checked iterators).

#include "dsp.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace dsp {

enum class Mode { WFM = 0, NFM = 1, AM = 2 };

// Occupied bandwidth of each mode, used for the channel filter and the on-screen marker.
inline double modeBandwidthHz(Mode m)
{
    switch (m) {
    case Mode::WFM: return 180e3;
    case Mode::NFM: return 12.5e3;
    case Mode::AM:  return 10e3;
    }
    return 10e3;
}

// Linear-phase low-pass FIR (Blackman-windowed sinc, about 74 dB stopband) with unity DC gain.
// The tap count is chosen from the transition band, so tighter filters cost more taps.
inline std::vector<float> lowpassTaps(double fs, double passHz, double stopHz)
{
    const double trans = std::max(stopHz - passHz, fs * 1e-4);
    const int n = int(std::ceil(5.5 * fs / trans)) | 1;
    const int m = (n - 1) / 2;
    const double fc = 0.5 * (passHz + stopHz) / fs;  // cycles per sample
    std::vector<float> h(static_cast<size_t>(n));
    double sum = 0;
    for (int i = 0; i < n; ++i) {
        const int x = i - m;
        const double sinc = x == 0 ? 2.0 * fc : std::sin(2.0 * kPi * fc * x) / (kPi * x);
        const double w = 0.42 - 0.5 * std::cos(2.0 * kPi * i / (n - 1)) + 0.08 * std::cos(4.0 * kPi * i / (n - 1));
        h[size_t(i)] = float(sinc * w);
        sum += sinc * w;
    }
    for (float& v : h) v = float(v / sum);
    return h;
}

// FIR filter + decimator for one real channel (use two for I and Q). Keeps history across
// calls, so a stream can be fed in blocks of any size. Only the kept outputs are computed.
class FirDecimator {
public:
    void setup(std::vector<float> taps, int factor)
    {
        taps_ = std::move(taps);
        factor_ = std::max(1, factor);
        hist_.assign(taps_.size() - 1, 0.0f);
        skip_ = 0;
    }

    int factor() const { return factor_; }
    size_t maxOutput(size_t n) const { return n / size_t(factor_) + 1; }

    // Writes up to maxOutput(n) samples to out and returns how many were written.
    size_t process(const float* in, size_t n, float* out)
    {
        const size_t L = taps_.size();
        buf_.resize(L - 1 + n);
        float* b = buf_.data();
        std::copy(hist_.begin(), hist_.end(), b);
        std::copy(in, in + n, b + (L - 1));

        const float* h = taps_.data();
        size_t count = 0;
        size_t i = skip_;
        for (; i < n; i += size_t(factor_)) {
            const float* x = b + i;  // window ends at input sample i
            float acc = 0.0f;
            for (size_t k = 0; k < L; ++k) acc += h[k] * x[k];
            out[count++] = acc;
        }
        skip_ = i - n;
        std::copy(b + n, b + n + (L - 1), hist_.begin());
        return count;
    }

private:
    std::vector<float> taps_, hist_, buf_;
    int factor_ = 1;
    size_t skip_ = 0;
};

// Demodulates one signal from a continuous IQ stream.
class Receiver {
public:
    static constexpr double kInputRate = 4800000.0;
    static constexpr double kAudioRate = 48000.0;
    static constexpr float kSquelchOff = -200.0f;

    Receiver() { configure(Mode::WFM); }

    void configure(Mode mode)
    {
        mode_ = mode;
        // Stage A, 4.8 MHz -> 960 kHz: protects everything that could fold into +-150 kHz.
        const auto a = lowpassTaps(kInputRate, 150e3, 810e3);
        decAi_.setup(a, 5);
        decAq_.setup(a, 5);

        if (mode == Mode::WFM) {
            // Stage B, 960 kHz -> 240 kHz: keeps the +-90 kHz FM broadcast channel.
            const auto b = lowpassTaps(960e3, 90e3, 150e3);
            decBi_.setup(b, 4);
            decBq_.setup(b, 4);
            chanRate_ = 240e3;
            fmScale_ = float(chanRate_ / (2.0 * kPi * 75e3));         // 75 kHz deviation -> 1.0
            setDeemphasis(deemphTau_);
            audio_.setup(lowpassTaps(chanRate_, 15e3, 18.5e3), 5);    // drops the 19 kHz pilot
        } else {
            // Stage B, 960 kHz -> 48 kHz, then a sharp channel filter at 48 kHz.
            const auto b = lowpassTaps(960e3, 10e3, 38e3);
            decBi_.setup(b, 20);
            decBq_.setup(b, 20);
            chanRate_ = 48e3;
            const double half = modeBandwidthHz(mode) / 2;
            const auto c = lowpassTaps(chanRate_, half - 1e3, half + 2e3);
            chanI_.setup(c, 1);
            chanQ_.setup(c, 1);
            fmScale_ = float(chanRate_ / (2.0 * kPi * 5e3));          // 5 kHz deviation -> 1.0
        }
        prevI_ = prevQ_ = 0;
        deemphY_ = 0;
        dcX_ = dcY_ = 0;
        carrier_ = 0;
        powerDb_ = -120.0f;
    }

    Mode mode() const { return mode_; }

    // Frequency of the wanted signal relative to the tuned centre (Hz).
    void setOffset(double hz)
    {
        const double w = -2.0 * kPi * hz / kInputRate;
        stepRe_ = std::cos(w);
        stepIm_ = std::sin(w);
    }

    // Wide FM de-emphasis time constant: 50 us (Europe, Middle East, Africa, most of Asia)
    // or 75 us (Americas, South Korea). Keeps filter state, so it can change while playing.
    void setDeemphasis(double tauSeconds)
    {
        deemphTau_ = tauSeconds;
        deemph_ = float(std::exp(-1.0 / (240e3 * tauSeconds)));  // applied at the 240 kHz WFM rate
    }
    double deemphasis() const { return deemphTau_; }

    void setSquelch(float db) { squelchDb_ = db; }
    float channelDb() const { return powerDb_; }  // smoothed channel power, dBFS

    // iq: interleaved int8 I/Q, n complex samples. Appends 48 kHz mono audio to `audio`.
    void process(const int8_t* iq, size_t n, std::vector<float>& audio)
    {
        if (n == 0) return;

        // Mix the wanted signal down to 0 Hz.
        mixI_.resize(n);
        mixQ_.resize(n);
        float* mi = mixI_.data();
        float* mq = mixQ_.data();
        double pr = phRe_, pi = phIm_;
        const double sr = stepRe_, si = stepIm_;
        for (size_t k = 0; k < n; ++k) {
            const float x = iq[2 * k] * (1.0f / 128.0f), y = iq[2 * k + 1] * (1.0f / 128.0f);
            mi[k] = float(x * pr - y * pi);
            mq[k] = float(x * pi + y * pr);
            const double t = pr * sr - pi * si;
            pi = pr * si + pi * sr;
            pr = t;
        }
        const double mag = std::sqrt(pr * pr + pi * pi);
        phRe_ = pr / mag;
        phIm_ = pi / mag;

        // Decimate to the channel rate.
        aI_.resize(decAi_.maxOutput(n));
        aQ_.resize(decAq_.maxOutput(n));
        const size_t na = decAi_.process(mi, n, aI_.data());
        decAq_.process(mq, n, aQ_.data());
        bI_.resize(decBi_.maxOutput(na));
        bQ_.resize(decBq_.maxOutput(na));
        size_t nc = decBi_.process(aI_.data(), na, bI_.data());
        decBq_.process(aQ_.data(), na, bQ_.data());
        const float* ci = bI_.data();
        const float* cq = bQ_.data();
        if (mode_ != Mode::WFM) {
            cI_.resize(nc);
            cQ_.resize(nc);
            chanI_.process(bI_.data(), nc, cI_.data());
            chanQ_.process(bQ_.data(), nc, cQ_.data());
            ci = cI_.data();
            cq = cQ_.data();
        }
        if (nc == 0) return;

        // Channel power for the meter and squelch.
        double p = 0;
        for (size_t k = 0; k < nc; ++k) p += double(ci[k]) * ci[k] + double(cq[k]) * cq[k];
        const float db = float(10.0 * std::log10(p / double(nc) + 1e-20));
        powerDb_ += 0.3f * (db - powerDb_);

        // Demodulate.
        dem_.resize(nc);
        float* d = dem_.data();
        if (mode_ == Mode::AM) {
            for (size_t k = 0; k < nc; ++k) {
                const float env = std::sqrt(ci[k] * ci[k] + cq[k] * cq[k]);
                carrier_ += 0.002f * (env - carrier_);  // ~10 ms carrier tracker doubles as AGC
                d[k] = (env - carrier_) / std::max(carrier_, 1e-6f) * 0.8f;
            }
        } else {
            float ppi = prevI_, ppq = prevQ_;
            for (size_t k = 0; k < nc; ++k) {
                // Phase change between samples: angle of x[k] * conj(x[k-1]).
                const float re = ci[k] * ppi + cq[k] * ppq;
                const float im = cq[k] * ppi - ci[k] * ppq;
                d[k] = std::atan2(im, re) * fmScale_;
                ppi = ci[k];
                ppq = cq[k];
            }
            prevI_ = ppi;
            prevQ_ = ppq;
        }

        const size_t start = audio.size();
        if (mode_ == Mode::WFM) {
            float y = deemphY_;
            const float a = deemph_;
            for (size_t k = 0; k < nc; ++k) {
                y = d[k] + a * (y - d[k]);
                d[k] = y;
            }
            deemphY_ = y;
            audio.resize(start + audio_.maxOutput(nc));
            const size_t no = audio_.process(d, nc, audio.data() + start);
            audio.resize(start + no);
        } else {
            // DC block: removes carrier offset (FM) and the carrier itself (AM).
            audio.resize(start + nc);
            float* o = audio.data() + start;
            float x1 = dcX_, y1 = dcY_;
            for (size_t k = 0; k < nc; ++k) {
                const float y = d[k] - x1 + 0.995f * y1;
                x1 = d[k];
                y1 = y;
                o[k] = y;
            }
            dcX_ = x1;
            dcY_ = y1;
        }

        float* o = audio.data() + start;
        const size_t no = audio.size() - start;
        if (squelchDb_ > kSquelchOff && powerDb_ < squelchDb_) {
            std::fill(o, o + no, 0.0f);
        } else {
            for (size_t k = 0; k < no; ++k) o[k] = std::clamp(o[k], -1.0f, 1.0f);
        }
    }

private:
    Mode mode_ = Mode::WFM;
    double chanRate_ = 240e3;
    double phRe_ = 1, phIm_ = 0, stepRe_ = 1, stepIm_ = 0;
    FirDecimator decAi_, decAq_, decBi_, decBq_, chanI_, chanQ_, audio_;
    std::vector<float> mixI_, mixQ_, aI_, aQ_, bI_, bQ_, cI_, cQ_, dem_;
    double deemphTau_ = 75e-6;
    float fmScale_ = 1, deemph_ = 0, deemphY_ = 0;
    float prevI_ = 0, prevQ_ = 0, dcX_ = 0, dcY_ = 0, carrier_ = 0;
    float powerDb_ = -120.0f, squelchDb_ = kSquelchOff;
};

} // namespace dsp
