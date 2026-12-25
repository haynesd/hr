#pragma once
// Finds demodulable signals in the live sweep spectrum and tracks them across sweeps, so they can be
// listed and double-clicked to listen. Pure C++ (no Qt, no libhackrf), unit-tested in
// tests/signalfinder_test.cpp.
//
// Each sweep row is a power (dB) vs frequency spectrum across the whole swept span. We smooth it over
// time, estimate the noise floor, find prominent humps, keep only those inside a band this app can
// turn into audio (channels::bandAt), and match them to signals from previous sweeps so that brief
// transmissions persist for a moment and stale ones drop.

#include "channels.h"  // Channel/Band tables, bandAt, nearest, label; pulls in demod.h (dsp::Mode)

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

class SignalFinder {
public:
    struct Signal {
        double centerHz = 0;
        double bandwidthHz = 0;
        float levelDb = 0;
        dsp::Mode mode = dsp::Mode::NFM;
        std::string label;  // channel name ("NOAA weather 3") or band name ("FM broadcast band")
        double firstSeenMs = 0;
        double lastSeenMs = 0;
    };

    // Tuning. dB are relative to the estimated noise floor; widths in Hz; times in ms.
    static constexpr double kMarginDb = 10.0;       // how far a hump must stand above the floor
    static constexpr double kSmoothing = 0.35;      // EMA weight of the newest sweep
    static constexpr double kFloorPct = 0.30;       // noise floor = this percentile of the spectrum
    static constexpr double kMaxBandwidthHz = 400e3;  // wider than this isn't one listenable signal
    static constexpr double kConfirmMs = 300.0;     // must persist this long before it's listed
    static constexpr double kDropMs = 4000.0;       // dropped this long after it was last seen
    static constexpr size_t kEdgeGuardBins = 3;     // ignore peaks at the sweep edges (DC/comb artifacts)

    void clear()
    {
        smooth_.clear();
        tracks_.clear();
        startHz_ = binHz_ = 0;
    }

    // Fold one sweep row into the tracker. nowMs is a monotonic clock in milliseconds.
    void update(double startHz, double binHz, const std::vector<float>& db, double nowMs)
    {
        if (db.empty() || binHz <= 0)
            return;
        if (smooth_.size() != db.size() || startHz != startHz_ || binHz != binHz_) {
            smooth_.assign(db.begin(), db.end());  // new grid (retuned or bin width changed): start over
            startHz_ = startHz;
            binHz_ = binHz;
            tracks_.clear();
        } else {
            for (size_t i = 0; i < db.size(); ++i)
                smooth_[i] = float(kSmoothing * db[i] + (1.0 - kSmoothing) * smooth_[i]);
        }
        matchAndAge(detectPeaks(), nowMs);
    }

    // Confirmed signals (persisted past kConfirmMs, not yet dropped), sorted by frequency.
    // (Not named signals(): Qt #defines that as a macro.)
    std::vector<Signal> found(double nowMs) const
    {
        std::vector<Signal> out;
        for (const Signal& s : tracks_)
            if (s.lastSeenMs - s.firstSeenMs >= kConfirmMs && nowMs - s.lastSeenMs <= kDropMs)
                out.push_back(s);
        std::sort(out.begin(), out.end(), [](const Signal& a, const Signal& b) { return a.centerHz < b.centerHz; });
        return out;
    }

    // True if the signal was seen in the latest sweep (vs fading after it stopped).
    static bool isPresent(const Signal& s, double nowMs) { return nowMs - s.lastSeenMs < 500.0; }

private:
    struct Det {
        double centerHz, bandwidthHz;
        float levelDb;
    };

    double binFreq(size_t i) const { return startHz_ + double(i) * binHz_; }

    std::vector<Det> detectPeaks() const
    {
        std::vector<Det> dets;
        const size_t n = smooth_.size();
        if (n < 4)
            return dets;
        std::vector<float> sorted(smooth_.begin(), smooth_.end());
        const size_t fi = size_t(double(n) * kFloorPct);
        std::nth_element(sorted.begin(), sorted.begin() + std::ptrdiff_t(fi), sorted.end());
        const float floor = sorted[fi];
        const float thr = floor + float(kMarginDb);

        for (size_t i = 0; i < n;) {
            if (smooth_[i] < thr) { ++i; continue; }
            const size_t a = i;
            while (i < n && smooth_[i] >= thr) ++i;
            const size_t b = i;  // run is [a, b)
            size_t peak = a;
            for (size_t k = a; k < b; ++k)
                if (smooth_[k] > smooth_[peak]) peak = k;
            if (peak < kEdgeGuardBins || peak + kEdgeGuardBins >= n)
                continue;  // band-edge DC spike / filter roll-off, not a real signal
            // Width at the midpoint between the peak and the floor (a half-power-ish measure).
            const float half = floor + (smooth_[peak] - floor) * 0.5f;
            size_t l = peak, r = peak;
            while (l > a && smooth_[l - 1] >= half) --l;
            while (r + 1 < b && smooth_[r + 1] >= half) ++r;
            Det d;
            d.centerHz = binFreq(peak);
            d.bandwidthHz = double(r - l + 1) * binHz_;
            d.levelDb = smooth_[peak];
            if (d.bandwidthHz <= kMaxBandwidthHz)
                dets.push_back(d);
        }
        return dets;
    }

    // Band's mode and a channel/band name for a detection. False if not in a demodulable band.
    static bool classify(double centerHz, double binHz, dsp::Mode& mode, std::string& label)
    {
        const double tol = std::max(6.25e3, binHz * 0.5);
        if (const channels::Channel* c = channels::nearest(centerHz, tol)) {
            mode = c->mode;
            label = channels::label(*c);
            return true;
        }
        if (const channels::Band* band = channels::bandAt(centerHz)) {
            mode = band->mode;
            label = band->name;
            return true;
        }
        return false;
    }

    void matchAndAge(const std::vector<Det>& dets, double nowMs)
    {
        std::vector<bool> used(tracks_.size(), false);
        for (const Det& d : dets) {
            dsp::Mode mode;
            std::string label;
            if (!classify(d.centerHz, binHz_, mode, label))
                continue;
            const double tol = std::max({d.bandwidthHz, 3.0 * binHz_, 15e3});
            size_t best = tracks_.size();
            double bestDist = tol;
            for (size_t t = 0; t < tracks_.size(); ++t) {
                if (used[t])
                    continue;
                const double dist = std::abs(tracks_[t].centerHz - d.centerHz);
                if (dist <= bestDist) {
                    bestDist = dist;
                    best = t;
                }
            }
            if (best < tracks_.size()) {
                Signal& s = tracks_[best];
                used[best] = true;
                s.centerHz = 0.5 * s.centerHz + 0.5 * d.centerHz;  // ease toward the new centre
                s.bandwidthHz = d.bandwidthHz;
                s.levelDb = d.levelDb;
                s.mode = mode;
                s.label = label;
                s.lastSeenMs = nowMs;
            } else {
                Signal s;
                s.centerHz = d.centerHz;
                s.bandwidthHz = d.bandwidthHz;
                s.levelDb = d.levelDb;
                s.mode = mode;
                s.label = label;
                s.firstSeenMs = s.lastSeenMs = nowMs;
                tracks_.push_back(s);
                used.push_back(true);
            }
        }
        tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
                                     [&](const Signal& s) { return nowMs - s.lastSeenMs > kDropMs; }),
                      tracks_.end());
    }

    std::vector<float> smooth_;      // time-smoothed spectrum on the current grid
    double startHz_ = 0, binHz_ = 0;
    std::vector<Signal> tracks_;
};
