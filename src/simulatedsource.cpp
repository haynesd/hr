#include "simulatedsource.h"

#include <algorithm>
#include <cmath>

SimulatedSource::SimulatedSource(QObject* parent) : SweepSource(parent)
{
    connect(&m_timer, &QTimer::timeout, this, &SimulatedSource::tick);
}

bool SimulatedSource::start(const SweepConfig& cfg)
{
    m_cfg = cfg;
    m_binHz = 20e6 / std::max(8, cfg.fftSize);
    m_startHz = cfg.startMHz * 1e6;
    const double spanHz = std::max(1, cfg.stopMHz - cfg.startMHz) * 1e6;
    m_bins = std::max(1, int(spanHz / m_binHz));
    setGains(cfg.lnaGain, cfg.vgaGain, cfg.ampEnabled);

    // Deterministic "band plan" per span so restarting looks consistent.
    std::mt19937 rng(uint32_t(cfg.startMHz * 7919 + cfg.stopMHz));
    std::uniform_real_distribution<double> pos(m_startHz, m_startHz + spanHz);
    std::uniform_real_distribution<float> level(-75.f, -25.f);
    std::uniform_real_distribution<double> unit(0.0, 1.0);
    const double widths[] = {12.5e3, 25e3, 200e3, 1e6, 5e6};
    const int count = std::clamp(int(spanHz / 1.5e6), 6, 120);
    m_carriers.clear();
    for (int i = 0; i < count; ++i) {
        const double w = widths[std::min<int>(4, int(unit(rng) * unit(rng) * 5))];
        const double period = unit(rng) < 0.3 ? 1.0 + unit(rng) * 6.0 : 0.0;
        m_carriers.push_back({pos(rng), level(rng), w, period, unit(rng)});
    }

    m_clock.start();
    m_timer.start(1000 / std::max(1, std::min(cfg.maxRowsPerSec, 60)));
    emit deviceInfo(tr("Simulated source (no hardware)"));
    return true;
}

void SimulatedSource::stop() { m_timer.stop(); }

void SimulatedSource::setGains(int lnaGain, int vgaGain, bool ampEnabled)
{
    // Rough stand-in for front-end gain: signals scale with total gain, the floor a bit less.
    m_gainOffset = 0.5f * float(lnaGain + vgaGain + (ampEnabled ? 14 : 0) - 36);
}

void SimulatedSource::addSignal(QVector<float>& row, double centerHz, double widthHz, float levelDb) const
{
    const double halfBins = std::max(1.0, widthHz / m_binHz / 2.0);
    const int c = int(std::lround((centerHz - m_startHz) / m_binHz));
    const int lo = std::max(0, int(c - halfBins * 1.6)), hi = std::min(m_bins - 1, int(c + halfBins * 1.6));
    for (int j = lo; j <= hi; ++j) {
        const double d = (j - c) / halfBins;
        const float sig = levelDb - float(d * d * 8.0);  // soft-edged mask
        row[j] = 10.f * std::log10(std::pow(10.f, row[j] / 10.f) + std::pow(10.f, sig / 10.f));
    }
}

void SimulatedSource::tick()
{
    const double t = m_clock.elapsed() / 1000.0;
    QVector<float> row(m_bins);
    std::uniform_real_distribution<float> u(1e-6f, 1.f);
    const float floorDb = -98.f + 0.3f * m_gainOffset;
    for (float& v : row)
        v = floorDb + 10.f * std::log10(-std::log(u(m_rng)));  // Rayleigh-envelope noise

    for (const Carrier& c : m_carriers) {
        if (c.periodS > 0 && std::fmod(t / c.periodS + c.phase, 1.0) > 0.4)
            continue;
        addSignal(row, c.hz, c.widthHz, c.levelDb + m_gainOffset);
    }

    const double spanHz = m_bins * m_binHz;
    // Slow chirp crossing the span every 15 s.
    addSignal(row, m_startHz + std::fmod(t / 15.0, 1.0) * spanHz, 3 * m_binHz, -55.f + m_gainOffset);
    // Frequency hopper: a short burst at a random frequency on ~25% of rows.
    if (u(m_rng) < 0.25f) {
        std::uniform_real_distribution<double> f(m_startHz, m_startHz + spanHz);
        addSignal(row, f(m_rng), std::max(150e3, 2 * m_binHz), -48.f + m_gainOffset);
    }

    emit sweepReady(m_startHz, m_binHz, row, 1);
}
