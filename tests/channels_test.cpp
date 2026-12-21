// Spot-checks the push-to-talk channel plans against published frequencies and the snapping rules.
#include "../src/channels.h"

#include <cstdio>
#include <set>

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { std::printf("FAIL: " __VA_ARGS__); std::printf("\n"); ++failures; } } while (0)

static void expect(double mhz, const char* name)
{
    const channels::Channel* c = channels::nearest(mhz * 1e6, 100.0);
    const std::string got = c ? channels::label(*c) : "(none)";
    CHECK(got == name, "%.5f MHz: expected %s, got %s", mhz, name, got.c_str());
}

int main()
{
    expect(462.5625, "FRS/GMRS 1");
    expect(462.7125, "FRS/GMRS 7");
    expect(467.5625, "FRS 8");
    expect(467.7125, "FRS 14");
    expect(462.5500, "FRS/GMRS 15");
    expect(462.7250, "FRS/GMRS 22");
    expect(467.5500, "GMRS repeater input 15");
    expect(151.8200, "MURS 1");
    expect(154.6000, "MURS 5");
    expect(446.00625, "PMR446 1");
    expect(446.19375, "PMR446 16");
    expect(26.9650, "CB 1");
    expect(27.1850, "CB 19");
    expect(27.2550, "CB 23");
    expect(27.2350, "CB 24");
    expect(27.4050, "CB 40");
    expect(156.8000, "Marine 16");
    expect(156.4500, "Marine 9");
    expect(156.5250, "Marine 70");
    expect(157.4250, "Marine 88");
    expect(162.5500, "NOAA weather 1");
    expect(162.4000, "NOAA weather 2");

    // Modes: CB is AM, everything else narrow FM.
    CHECK(channels::nearest(27.185e6, 100)->mode == dsp::Mode::AM, "CB mode");
    CHECK(channels::nearest(462.5625e6, 100)->mode == dsp::Mode::NFM, "FRS mode");

    // Snapping: a peak 3 kHz off lands on the channel; halfway between PMR446 channels (6.25 kHz
    // from each) is outside the tolerance the app uses for fine bins.
    CHECK(channels::nearest(462.5655e6, 4.5e3) && channels::nearest(462.5655e6, 4.5e3)->hz == 462.5625e6, "snap 3 kHz");
    CHECK(!channels::nearest(446.0125e6, 4.5e3), "midway between PMR446 channels should not snap");
    CHECK(!channels::nearest(100.1e6, 6e3), "FM broadcast is not a PTT channel");

    // No two entries share a frequency (would make labels ambiguous).
    std::set<long long> seen;
    for (const auto& c : channels::all())
        CHECK(seen.insert(std::llround(c.hz)).second, "duplicate frequency %.5f MHz (%s)", c.hz / 1e6, channels::label(c).c_str());

    std::printf(failures ? "%d FAILURE(S)\n" : "all channel checks passed (%zu channels)\n", failures ? failures : channels::all().size());
    return failures ? 1 : 0;
}
