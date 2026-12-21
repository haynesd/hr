#pragma once
#include "dsp.h"
#include "sweepsource.h"

#include <QElapsedTimer>
#include <atomic>
#include <complex>
#include <cstdint>
#include <vector>

#include <hackrf.h>

// Continuous I/Q streaming from one fixed tuning (unlike HackRFSource's firmware sweep mode, which
// only dwells on each frequency for a fraction of a millisecond). Subclasses process the samples on
// the USB thread. This class also turns them into a live spectrum of the captured band, delivered
// through sweepReady() like a sweep, so the spectrum and waterfall keep running.
//
// Subclasses must call stop() in their own destructor, so the USB thread has finished before
// their members are destroyed.
class HackRFStream : public SweepSource {
    Q_OBJECT
public:
    static constexpr int kFftSize = 2048;

    explicit HackRFStream(double sampleRate, QObject* parent = nullptr);
    ~HackRFStream() override;

    bool start(const SweepConfig& cfg) override;
    void stop() override;
    bool isRunning() const override { return m_device != nullptr; }
    void setGains(int lnaGain, int vgaGain, bool ampEnabled) override;

    double sampleRate() const { return m_sampleRate; }
    double tunedHz() const { return m_tunedHz; }  // the radio's centre frequency

protected:
    // GUI thread. Records the centre frequency and retunes the radio if it is streaming.
    void setTunedFrequency(double hz);
    bool check(int rc, const char* what);  // emits errorOccurred on failure
    // USB thread. n = number of complex samples (interleaved int8 I/Q).
    virtual void processSamples(const int8_t* iq, size_t n) = 0;

private:
    static int rxCallback(hackrf_transfer* transfer);
    int handleTransfer(hackrf_transfer* transfer);
    void updateDisplay(const int8_t* iq, size_t n);
    void closeDevice();

    const double m_sampleRate;
    hackrf_device* m_device = nullptr;
    bool m_libOk = false;
    std::atomic<bool> m_stopping{false};
    double m_tunedHz = 100e6;  // GUI thread

    // Shared with the USB thread
    std::atomic<double> m_displayCenterHz{100e6};
    std::atomic<bool> m_rowInFlight{false};  // a display row is queued for the GUI

    // USB thread only while streaming
    dsp::FFT m_fft;
    std::vector<std::complex<float>> m_fftBuf;
    std::vector<double> m_powerAcc;
    int m_accCount = 0;
    QElapsedTimer m_emitTimer;
};
