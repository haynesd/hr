#pragma once
// Channel plans for common push-to-talk radio services, so a double-click can land exactly on a
// channel, pick the right demodulator and show the channel's name. Pure C++, no Qt.
//
// Mostly US plans (FRS/GMRS, MURS, CB, marine VHF, NOAA weather) plus Europe's PMR446.

#include "demod.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace channels {

struct Channel {
    double hz;
    const char* service;
    int number;               // 0 = no channel number
    dsp::Mode mode;
    const char* note = nullptr;  // e.g. "Blue Dot"
};

inline std::string label(const Channel& c)
{
    std::string s = c.service;
    if (c.number > 0) s += " " + std::to_string(c.number);
    if (c.note) s += std::string(" (") + c.note + ")";
    return s;
}

// A band where channels sit on a regular grid but there's no fixed list (repeaters, business).
struct Band {
    double lowHz, highHz;
    const char* name;
    double stepHz;  // channel grid, counted from lowHz
    dsp::Mode mode;

    bool contains(double hz) const { return hz >= lowHz && hz <= highHz; }
    double snap(double hz) const { return lowHz + std::round((hz - lowHz) / stepHz) * stepHz; }
};

// US-oriented. Bands may overlap; bandAt() picks the narrowest one holding a frequency.
inline const std::vector<Band>& bands()
{
    static const std::vector<Band> list = {
        {26.965e6, 27.405e6, "CB band", 10e3, dsp::Mode::AM},
        {144.0e6, 148.0e6, "2 m amateur band", 5e3, dsp::Mode::NFM},
        {222.0e6, 225.0e6, "1.25 m amateur band", 5e3, dsp::Mode::NFM},
        {87.5e6, 108.0e6, "FM broadcast band", 100e3, dsp::Mode::WFM},
        {118.0e6, 137.0e6, "Airband", 25e3 / 3, dsp::Mode::AM},  // 8.33 kHz grid also covers 25 kHz
        {450.0e6, 470.0e6, "UHF business / public safety", 6.25e3, dsp::Mode::NFM},
        {420.0e6, 450.0e6, "70 cm amateur band", 6.25e3, dsp::Mode::NFM},
        {150.8e6, 174.0e6, "VHF business / public safety", 2.5e3, dsp::Mode::NFM},
    };
    return list;
}

inline const Band* bandAt(double hz)
{
    const Band* best = nullptr;
    for (const Band& b : bands())
        if (b.contains(hz) && (!best || b.highHz - b.lowHz < best->highHz - best->lowHz))
            best = &b;
    return best;
}

inline const std::vector<Channel>& all()
{
    static const std::vector<Channel> list = [] {
        std::vector<Channel> v;
        auto add = [&](double mhz, const char* service, int n, dsp::Mode m) { v.push_back({mhz * 1e6, service, n, m}); };
        const dsp::Mode nfm = dsp::Mode::NFM;

        // FRS / GMRS (US walkie-talkies): 1-7 and 15-22 interleaved at 462 MHz, 8-14 at 467 MHz.
        for (int i = 0; i < 7; ++i) add(462.5625 + 0.025 * i, "FRS/GMRS", 1 + i, nfm);
        for (int i = 0; i < 7; ++i) add(467.5625 + 0.025 * i, "FRS", 8 + i, nfm);
        for (int i = 0; i < 8; ++i) add(462.5500 + 0.025 * i, "FRS/GMRS", 15 + i, nfm);
        // GMRS repeater inputs (paired with channels 15-22).
        for (int i = 0; i < 8; ++i) add(467.5500 + 0.025 * i, "GMRS repeater input", 15 + i, nfm);

        // MURS (US licence-free VHF). Channels 4 and 5 are also the business "Blue/Green Dot".
        const double murs[] = {151.820, 151.880, 151.940, 154.570, 154.600};
        for (int i = 0; i < 5; ++i) add(murs[i], "MURS", 1 + i, nfm);
        v[v.size() - 2].note = "Blue Dot";
        v[v.size() - 1].note = "Green Dot";

        // US business itinerant channels (the "colour dot / star" frequencies on business radios).
        struct Named { double mhz; const char* note; };
        const Named business[] = {
            {151.625, "Red Dot"},     {151.955, "Purple Dot"},  {464.500, "Brown Dot"},
            {464.550, "Yellow Dot"},  {467.7625, "J Dot"},      {467.8125, "K Dot"},
            {467.850, "Silver Star"}, {467.875, "Gold Star"},   {467.900, "Red Star"},
            {467.925, "Blue Star"},
        };
        for (const Named& b : business) v.push_back({b.mhz * 1e6, "Business", 0, nfm, b.note});

        // Amateur FM simplex calling frequencies (US).
        v.push_back({146.520e6, "2 m simplex calling", 0, nfm});
        v.push_back({446.000e6, "70 cm simplex calling", 0, nfm});

        // PMR446 (Europe and elsewhere licence-free UHF), 12.5 kHz spacing.
        for (int i = 0; i < 16; ++i) add(446.00625 + 0.0125 * i, "PMR446", 1 + i, nfm);

        // CB (27 MHz, AM). Channels 23-25 are out of order in the official plan.
        const double cb[] = {26.965, 26.975, 26.985, 27.005, 27.015, 27.025, 27.035, 27.055, 27.065, 27.075,
                             27.085, 27.105, 27.115, 27.125, 27.135, 27.155, 27.165, 27.175, 27.185, 27.205,
                             27.215, 27.225, 27.255, 27.235, 27.245, 27.265, 27.275, 27.285, 27.295, 27.305,
                             27.315, 27.325, 27.335, 27.345, 27.355, 27.365, 27.375, 27.385, 27.395, 27.405};
        for (int i = 0; i < 40; ++i) add(cb[i], "CB", 1 + i, dsp::Mode::AM);

        // Marine VHF, ship-side frequencies: channels 1-28 at 156.050 + 0.05 * (n - 1) and 60-88 in
        // between at 156.025 + 0.05 * (n - 60). (Coast-station duplex frequencies, 4.6 MHz higher,
        // are left out: which channels are duplex differs between the US and international plans.)
        for (int n = 1; n <= 28; ++n) add(156.050 + 0.05 * (n - 1), "Marine", n, nfm);
        for (int n = 60; n <= 88; ++n) add(156.025 + 0.05 * (n - 60), "Marine", n, nfm);

        // NOAA weather radio (continuous broadcasts, handy for testing).
        const double wx[] = {162.550, 162.400, 162.475, 162.425, 162.450, 162.500, 162.525};
        for (int i = 0; i < 7; ++i) add(wx[i], "NOAA weather", 1 + i, nfm);
        return v;
    }();
    return list;
}

// The channel nearest to hz, if one is within maxDistanceHz; otherwise nullptr.
inline const Channel* nearest(double hz, double maxDistanceHz)
{
    const Channel* best = nullptr;
    double bestDist = maxDistanceHz;
    for (const Channel& c : all()) {
        const double d = std::abs(c.hz - hz);
        if (d <= bestDist) {
            bestDist = d;
            best = &c;
        }
    }
    return best;
}

} // namespace channels
