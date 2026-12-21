#pragma once
#include "dsp.h"
#include "sweepsource.h"

#include <QElapsedTimer>
#include <QTimer>
#include <atomic>
#include <vector>

#include <hackrf.h>

// Reference-counted hackrf_init / hackrf_exit, shared by every class that talks to the device.
bool hackrfAcquireLibrary();
void hackrfReleaseLibrary();

// Drives a HackRF in firmware sweep mode (same technique as hackrf_sweep: the radio retunes
// itself, so it can cover 0–6 GHz many times per second). The libhackrf callback runs on the
// USB thread; completed rows are delivered to the GUI through a queued signal.
class HackRFSource : public SweepSource {
    Q_OBJECT
public:
    explicit HackRFSource(QObject* parent = nullptr);
    ~HackRFSource() override;

    bool start(const SweepConfig& cfg) override;
    void stop() override;
    bool isRunning() const override { return m_device != nullptr; }
    void setGains(int lnaGain, int vgaGain, bool ampEnabled) override;

private:
    bool startDevice(const SweepConfig& cfg);
    static int rxCallback(hackrf_transfer* transfer);
    int handleTransfer(hackrf_transfer* transfer);
    void onSweep(const std::vector<float>& row);
    bool check(int rc, const char* what);

    hackrf_device* m_device = nullptr;
    std::atomic<bool> m_stopping{false};
    bool m_libOk = false;
    SweepConfig m_cfg;
    QTimer m_watchdog;  // restarts the sweep if no sweep blocks arrive (see constructor)
    int m_retries = 0;
    std::atomic<bool> m_gotSweepData{false};

    // Touched only by the USB thread while streaming.
    dsp::SweepAssembler m_assembler;
    std::vector<float> m_pending;
    int m_pendingCount = 0;
    qint64 m_minEmitMs = 33;
    QElapsedTimer m_emitTimer;
};
