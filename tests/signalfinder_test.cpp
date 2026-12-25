// Checks the sweep signal finder: it detects humps in a synthetic spectrum, keeps only demodulable
// bands, assigns the right mode, tracks signals over sweeps and drops stale ones.
#include "../src/signalfinder.h"

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); ++failures; } } while (0)

// A flat noise floor at -90 dB with optional Gaussian humps added in power.
struct Hump { double centerHz, widthHz, peakDb; };

static std::vector<float> spectrum(double startHz, double binHz, int n, const std::vector<Hump>& humps,
                                   float floorDb = -90.f, float noiseDb = 0.f, unsigned seed = 1)
{
    std::mt19937 rng(seed);
    std::normal_distribution<float> noise(0.f, noiseDb > 0.f ? noiseDb : 1.f);  // sigma must be > 0
    std::vector<float> db(size_t(n), floorDb);
    for (int i = 0; i < n; ++i) {
        const double f = startHz + i * binHz;
        double powLin = std::pow(10.0, floorDb / 10.0);
        for (const Hump& h : humps) {
            const double x = (f - h.centerHz) / (h.widthHz * 0.5);
            const double gain = (h.peakDb - floorDb);
            powLin += std::pow(10.0, (floorDb + gain * std::exp(-x * x)) / 10.0);
        }
        db[size_t(i)] = float(10.0 * std::log10(powLin)) + (noiseDb > 0 ? noise(rng) : 0.f);
    }
    return db;
}

// Feed the same spectrum for a while so tracks pass the confirmation time.
static std::vector<SignalFinder::Signal> settle(SignalFinder& f, double startHz, double binHz,
                                                const std::vector<float>& db, double& t)
{
    for (int k = 0; k < 20; ++k) { f.update(startHz, binHz, db, t); t += 50.0; }
    return f.found(t);
}

static const SignalFinder::Signal* find(const std::vector<SignalFinder::Signal>& s, double mhz, double tolHz = 60e3)
{
    const SignalFinder::Signal* best = nullptr;
    for (const auto& x : s)
        if (std::abs(x.centerHz - mhz * 1e6) <= tolHz) best = &x;
    return best;
}

int main()
{
    // 1) Two FM broadcast stations and one gap: both found, WFM, labelled FM broadcast band.
    {
        SignalFinder f;
        double t = 0;
        const double start = 88e6, bin = 40e3;
        const int n = int((108e6 - 88e6) / bin);
        auto db = spectrum(start, bin, n, {{95.5e6, 180e3, -55.f}, {101.1e6, 180e3, -50.f}});
        auto s = settle(f, start, bin, db, t);
        const auto* a = find(s, 95.5), *b = find(s, 101.1);
        CHECK(a && b, "both FM stations found (got %zu signals)", s.size());
        if (a) CHECK(a->mode == dsp::Mode::WFM, "95.5 is WFM");
        if (b) CHECK(b->label == "FM broadcast band", "101.1 labelled FM band, got %s", b->label.c_str());
    }

    // 2) A NOAA weather channel: found, narrow FM, labelled as the channel.
    {
        SignalFinder f;
        double t = 0;
        const double start = 160e6, bin = 5e3;
        const int n = int((164e6 - 160e6) / bin);
        auto db = spectrum(start, bin, n, {{162.475e6, 12.5e3, -50.f}});
        auto s = settle(f, start, bin, db, t);
        const auto* w = find(s, 162.475, 10e3);
        CHECK(w, "NOAA weather signal found (got %zu)", s.size());
        if (w) {
            CHECK(w->mode == dsp::Mode::NFM, "NOAA is NFM");
            CHECK(w->label == "NOAA weather 3", "labelled NOAA weather 3, got %s", w->label.c_str());
        }
    }

    // 3) A strong hump outside any demodulable band (900 MHz) is ignored.
    {
        SignalFinder f;
        double t = 0;
        const double start = 900e6, bin = 50e3;
        const int n = 400;
        auto db = spectrum(start, bin, n, {{910e6, 100e3, -40.f}});
        auto s = settle(f, start, bin, db, t);
        CHECK(s.empty(), "signal outside demodulable bands ignored (got %zu)", s.size());
    }

    // 4) Pure noise (fresh each sweep, as on real hardware) produces nothing: transient bin
    //    crossings don't recur at one frequency long enough to be confirmed.
    {
        SignalFinder f;
        double t = 0;
        const double start = 144e6, bin = 5e3;
        const int n = 800;
        for (int k = 0; k < 40; ++k) {
            auto db = spectrum(start, bin, n, {}, -90.f, 3.f, unsigned(100 + k));
            f.update(start, bin, db, t);
            t += 50.0;
        }
        auto s = f.found(t);
        CHECK(s.empty(), "pure noise yields no signals (got %zu)", s.size());
    }

    // 5) Confirmation + drop: a brief signal isn't listed instantly, then drops after it stops.
    {
        SignalFinder f;
        double t = 0;
        const double start = 144e6, bin = 5e3;
        const int n = 800;
        auto on = spectrum(start, bin, n, {{146.52e6, 12.5e3, -50.f}});
        auto off = spectrum(start, bin, n, {});
        f.update(start, bin, on, t);
        CHECK(f.found(t).empty(), "not listed on the very first sweep");
        for (int k = 0; k < 15; ++k) { t += 50.0; f.update(start, bin, on, t); }
        auto s = f.found(t);
        CHECK(find(s, 146.52, 10e3), "listed after persisting (got %zu)", s.size());
        if (!s.empty()) CHECK(SignalFinder::isPresent(s[0], t), "present while transmitting");
        // Stops: the smoothing makes it linger a few sweeps, then it's marked not-present, then
        // dropped once the drop timeout passes. Feed silence and watch both happen.
        bool becameAbsent = false, dropped = false;
        for (int k = 0; k < 200 && !dropped; ++k) {
            t += 50.0;
            f.update(start, bin, off, t);
            auto cur = f.found(t);
            if (cur.empty())
                dropped = true;
            else if (!SignalFinder::isPresent(cur[0], t))
                becameAbsent = true;
        }
        CHECK(becameAbsent, "marked not-present after it stops");
        CHECK(dropped, "dropped after the drop timeout");
    }

    // 6) Changing the grid (retune) clears old signals.
    {
        SignalFinder f;
        double t = 0;
        auto fm = spectrum(88e6, 40e3, 500, {{101.1e6, 180e3, -50.f}});
        settle(f, 88e6, 40e3, fm, t);
        CHECK(!f.found(t).empty(), "FM station present before retune");
        auto air = spectrum(118e6, 8e3, 500, {});  // retune to an empty airband span
        f.update(118e6, 8e3, air, t);
        CHECK(f.found(t).empty(), "old signals cleared after retune");
    }

    std::printf(failures ? "%d FAILURE(S)\n" : "all signal-finder checks passed\n", failures);
    return failures ? 1 : 0;
}
