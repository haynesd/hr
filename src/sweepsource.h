#pragma once
#include <QObject>
#include <QString>
#include <QVector>

struct SweepConfig {
    int startMHz = 88;
    int stopMHz = 108;
    int fftSize = 512;       // bin width = 20 MHz / fftSize
    int lnaGain = 16;        // 0..40 dB, steps of 8
    int vgaGain = 20;        // 0..62 dB, steps of 2
    bool ampEnabled = false; // +~14 dB front-end amplifier
    int maxRowsPerSec = 30;  // sweeps between UI updates are max-held, so bursts aren't lost
    QString serial;          // empty = first HackRF found
};

// A source of complete spectrum sweeps. Element j of powerDb is the bin centred at
// startHz + j * binHz. `sweeps` is how many hardware sweeps were max-held into this row.
class SweepSource : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;
    ~SweepSource() override = default;

    virtual bool start(const SweepConfig& cfg) = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;
    virtual void setGains(int lnaGain, int vgaGain, bool ampEnabled) = 0;

signals:
    void sweepReady(double startHz, double binHz, QVector<float> powerDb, int sweeps);
    void errorOccurred(const QString& message);
    void deviceInfo(const QString& text);
};
