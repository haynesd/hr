// Synthesises HackRF-style int8 IQ at 4.8 MS/s containing a modulated signal (plus noise and a
// strong neighbour), runs it through dsp::Receiver and checks a clean 1 kHz tone comes out.
#include "../src/demod.h"

#include <cstdio>
#include <random>

using dsp::Mode;
using dsp::Receiver;

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); ++failures; } } while (0)

// Fraction of the signal's power at `hz` (Goertzel on a Hann-windowed block).
static double toneFraction(const std::vector<float>& x, double hz, double fs)
{
    const size_t n = x.size();
    const double w = 2.0 * dsp::kPi * hz / fs;
    double s1 = 0, s2 = 0, total = 0;
    for (size_t i = 0; i < n; ++i) {
        const double win = 0.5 - 0.5 * std::cos(2.0 * dsp::kPi * double(i) / double(n - 1));
        const double v = x[i] * win;
        const double s = v + 2.0 * std::cos(w) * s1 - s2;
        s2 = s1;
        s1 = s;
        total += v * v;
    }
    const double power = s1 * s1 + s2 * s2 - 2.0 * std::cos(w) * s1 * s2;  // |X|^2
    // For a pure Hann-windowed tone, |X|^2 = total energy * n / 3.
    return power / (total * double(n) / 3.0);
}

struct Signal {
    Mode mode;
    double offsetHz;     // signal relative to the tuned centre
    double toneHz;
    double param;        // FM deviation (Hz) or AM depth (0..1)
    double neighbourHz;  // unmodulated carrier relative to the signal (0 = none)
    double amplitude;    // int8 units
};

static std::vector<float> run(const Signal& sig, float squelchDb, float* channelDb)
{
    const double fs = Receiver::kInputRate;
    const size_t total = size_t(fs * 0.3);
    const size_t block = 131072;  // one libhackrf transfer
    std::mt19937 rng(7);
    std::normal_distribution<double> noise(0.0, 1.5);

    Receiver rx;
    rx.configure(sig.mode);
    rx.setOffset(sig.offsetHz);
    rx.setSquelch(squelchDb);

    std::vector<int8_t> iq(block * 2);
    std::vector<float> audio;
    double phase = 0, nPhase = 0;
    for (size_t done = 0; done < total; done += block) {
        for (size_t k = 0; k < block; ++k) {
            const double t = double(done + k) / fs;
            const double m = std::sin(2.0 * dsp::kPi * sig.toneHz * t);
            double re = noise(rng), im = noise(rng);
            if (sig.amplitude > 0) {
                double amp = sig.amplitude, inst = sig.offsetHz;
                if (sig.mode == Mode::AM) amp *= 1.0 + sig.param * m;
                else inst += sig.param * m;
                phase += 2.0 * dsp::kPi * inst / fs;
                re += amp * std::cos(phase);
                im += amp * std::sin(phase);
            }
            if (sig.neighbourHz != 0) {
                nPhase += 2.0 * dsp::kPi * (sig.offsetHz + sig.neighbourHz) / fs;
                re += 50.0 * std::cos(nPhase);
                im += 50.0 * std::sin(nPhase);
            }
            iq[2 * k] = int8_t(std::lround(std::clamp(re, -127.0, 127.0)));
            iq[2 * k + 1] = int8_t(std::lround(std::clamp(im, -127.0, 127.0)));
        }
        rx.process(iq.data(), block, audio);
    }
    if (channelDb) *channelDb = rx.channelDb();
    return audio;
}

static void checkTone(const char* name, const Signal& sig, double minRms)
{
    float db = 0;
    const std::vector<float> audio = run(sig, Receiver::kSquelchOff, &db);
    const size_t expect = size_t(0.3 * Receiver::kAudioRate);
    CHECK(audio.size() + 200 > expect && audio.size() < expect + 200, "%s: %zu audio samples, expected ~%zu", name,
          audio.size(), expect);
    // Skip the filter start-up transient.
    const std::vector<float> tail(audio.begin() + std::min<size_t>(audio.size(), 4800), audio.end());
    double rms = 0;
    for (float v : tail) rms += v * v;
    rms = std::sqrt(rms / double(std::max<size_t>(1, tail.size())));
    const double frac = toneFraction(tail, sig.toneHz, Receiver::kAudioRate);
    std::printf("%-28s audio rms %.3f, 1 kHz share %.3f, channel %.1f dBFS\n", name, rms, frac, db);
    CHECK(rms > minRms, "%s: audio too quiet (rms %.4f)", name, rms);
    CHECK(frac > 0.9, "%s: 1 kHz tone is only %.2f of the audio", name, frac);
}

// Feeds a synthetic signal to the modulation detector for up to `seconds` and returns its first
// verdict (or the last window's result if it never decides).
static dsp::ModulationDetector::Result detect(const Signal& sig, double seconds, double noiseSigma = 1.5)
{
    const double fs = Receiver::kInputRate;
    const size_t block = 131072;
    std::mt19937 rng(11);
    std::normal_distribution<double> noise(0.0, noiseSigma);
    dsp::ModulationDetector det;
    det.setOffset(sig.offsetHz);
    std::vector<int8_t> iq(block * 2);
    double phase = 0;
    for (size_t done = 0; done < size_t(fs * seconds); done += block) {
        for (size_t k = 0; k < block; ++k) {
            const double t = double(done + k) / fs;
            // Two tones, like a vowel, rather than a single test tone.
            const double m = 0.6 * std::sin(2.0 * dsp::kPi * sig.toneHz * t) + 0.4 * std::sin(2.0 * dsp::kPi * 2.7 * sig.toneHz * t);
            double re = noise(rng), im = noise(rng);
            if (sig.amplitude > 0) {
                double amp = sig.amplitude, inst = sig.offsetHz;
                if (sig.mode == Mode::AM) amp *= 1.0 + sig.param * m;
                else inst += sig.param * m;
                phase += 2.0 * dsp::kPi * inst / fs;
                re += amp * std::cos(phase);
                im += amp * std::sin(phase);
            }
            iq[2 * k] = int8_t(std::lround(std::clamp(re, -127.0, 127.0)));
            iq[2 * k + 1] = int8_t(std::lround(std::clamp(im, -127.0, 127.0)));
        }
        if (det.process(iq.data(), block) && det.result().decided)
            return det.result();
    }
    return det.result();
}

static const char* modeName(Mode m) { return m == Mode::WFM ? "WFM" : m == Mode::NFM ? "NFM" : "AM"; }

static void checkDetect(const char* name, const Signal& sig, bool expectDecided, Mode expect = Mode::NFM)
{
    const auto r = detect(sig, 1.5);
    std::printf("%-30s -> %-9s snr %5.1f dB, bw %6.1f kHz, am %.2f, fm %.2f\n", name,
                r.decided ? modeName(r.mode) : "undecided", r.snrDb, r.bandwidthHz / 1e3, r.amScore, r.fmScore);
    if (expectDecided)
        CHECK(r.decided && r.mode == expect, "%s: expected %s", name, modeName(expect));
    else
        CHECK(!r.decided, "%s: expected no verdict, got %s", name, modeName(r.mode));
}

int main()
{
    // Modulation detection.
    checkDetect("detect: WFM 75 kHz dev", {Mode::WFM, -500e3, 1000, 75e3, 0, 30}, true, Mode::WFM);
    checkDetect("detect: NFM 2.5 kHz dev", {Mode::NFM, -500e3, 800, 2.5e3, 0, 20}, true, Mode::NFM);
    checkDetect("detect: NFM 5 kHz dev", {Mode::NFM, 600e3, 800, 5e3, 0, 20}, true, Mode::NFM);
    checkDetect("detect: AM 50% depth", {Mode::AM, -500e3, 800, 0.5, 0, 20}, true, Mode::AM);
    checkDetect("detect: AM 30% depth", {Mode::AM, -500e3, 800, 0.3, 0, 20}, true, Mode::AM);
    checkDetect("detect: weak NFM", {Mode::NFM, -500e3, 800, 2.5e3, 0, 0.6}, true, Mode::NFM);
    checkDetect("detect: weak AM", {Mode::AM, -500e3, 800, 0.5, 0, 0.6}, true, Mode::AM);
    // Like a distant NOAA station: about 12 dB above the noise in its channel.
    checkDetect("detect: faint NFM", {Mode::NFM, -500e3, 800, 3e3, 0, 0.25}, true, Mode::NFM);
    checkDetect("detect: faint AM", {Mode::AM, -500e3, 800, 0.5, 0, 0.25}, true, Mode::AM);
    checkDetect("detect: idle carrier", {Mode::AM, -500e3, 800, 0.0, 0, 20}, false);
    checkDetect("detect: faint idle carrier", {Mode::AM, -500e3, 800, 0.0, 0, 0.25}, false);
    checkDetect("detect: noise only", {Mode::NFM, -500e3, 800, 2.5e3, 0, 0}, false);

    checkTone("WFM, 75 kHz dev", {Mode::WFM, -500e3, 1000, 75e3, 0, 60}, 0.2);
    checkTone("WFM, signal above LO", {Mode::WFM, 1.2e6, 1000, 50e3, 0, 60}, 0.1);
    checkTone("WFM, neighbour 400 kHz", {Mode::WFM, -500e3, 1000, 75e3, 400e3, 40}, 0.2);
    checkTone("NFM, 3 kHz dev", {Mode::NFM, -500e3, 1000, 3e3, 0, 40}, 0.1);
    checkTone("NFM, neighbour 25 kHz", {Mode::NFM, -500e3, 1000, 3e3, 25e3, 30}, 0.1);
    checkTone("AM, 50% depth", {Mode::AM, -500e3, 1000, 0.5, 0, 40}, 0.1);
    checkTone("AM, neighbour 25 kHz", {Mode::AM, 700e3, 1000, 0.5, 25e3, 30}, 0.1);

    // Squelch: noise only with squelch set well above the noise must give silence.
    float db = 0;
    const auto quiet = run({Mode::NFM, -500e3, 1000, 3e3, 0, 0}, -30.0f, &db);
    float peak = 0;
    for (float v : quiet) peak = std::max(peak, std::abs(v));
    std::printf("%-28s peak %.3f, channel %.1f dBFS\n", "NFM squelched noise", peak, db);
    CHECK(peak == 0.0f, "squelch should mute noise (peak %.3f, channel %.1f dB)", peak, db);

    if (failures == 0)
        std::printf("demod_test: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
