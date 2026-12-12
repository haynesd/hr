#pragma once
#include "sweepsource.h"

#include <QElapsedTimer>
#include <QTimer>
#include <random>
#include <vector>

// Synthetic sweeps for developing and demoing the UI without hardware (--demo).
// Produces a noise floor, steady and intermittent carriers, a frequency hopper and a slow chirp.
class SimulatedSource : public SweepSource {
    Q_OBJECT
public:
    explicit SimulatedSource(QObject* parent = nullptr);

    bool start(const SweepConfig& cfg) override;
    void stop() override;
    bool isRunning() const override { return m_timer.isActive(); }
    void setGains(int lnaGain, int vgaGain, bool ampEnabled) override;

private:
    struct Carrier {
        double hz;
        float levelDb;
        double widthHz;
        double periodS;  // 0 = always on, otherwise on for the first 40% of each period
        double phase;
    };

    void tick();
    void addSignal(QVector<float>& row, double centerHz, double widthHz, float levelDb) const;

    QTimer m_timer;
    QElapsedTimer m_clock;
    SweepConfig m_cfg;
    std::mt19937 m_rng{12345};
    std::vector<Carrier> m_carriers;
    double m_startHz = 0, m_binHz = 1;
    int m_bins = 0;
    float m_gainOffset = 0;
};
