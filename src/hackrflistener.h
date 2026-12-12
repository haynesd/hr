#pragma once
#include "audiooutput.h"
#include "demod.h"
#include "dsp.h"
#include "sweepsource.h"

#include <QElapsedTimer>
#include <atomic>
#include <complex>
#include <vector>

#include <hackrf.h>

// Listens to one signal. Unlike HackRFSource (firmware sweep mode, which only dwells on each
// frequency for a fraction of a millisecond), this streams continuous IQ from a fixed tuning,
// demodulates the chosen signal to audio, and also emits a live spectrum of the captured band
// through sweepReady() so the existing spectrum and waterfall keep running while you listen.
//
// The HackRF is tuned kLoOffsetHz above the signal so its DC spike stays out of the audio.
// Retuning within the captured band only moves the software mixer; the radio is retuned only
// when the new frequency falls outside it.
class HackRFListener : public SweepSource {
    Q_OBJECT
public:
    static constexpr double kSampleRate = dsp::Receiver::kInputRate;  // 4.8 MS/s
    static constexpr double kLoOffsetHz = 500e3;
    static constexpr double kUsableHalfSpanHz = 1.6e6;  // inside the 3.5 MHz baseband filter
    static constexpr int kFftSize = 2048;               // 2.34 kHz display bins

    explicit HackRFListener(QObject* parent = nullptr);
    ~HackRFListener() override;

    bool start(const SweepConfig& cfg) override;
    void stop() override;
    bool isRunning() const override { return m_device != nullptr; }
    void setGains(int lnaGain, int vgaGain, bool ampEnabled) override;

    void setFrequency(double hz);
    double frequency() const { return m_freqHz; }
    void setMode(dsp::Mode mode);
    dsp::Mode mode() const { return dsp::Mode(m_mode.load()); }
    void setVolume(float v);                  // 0..1
    void setSquelch(float db);                // dBFS, dsp::Receiver::kSquelchOff to disable
    float signalDb() const { return m_signalDb.load(); }

private:
    static int rxCallback(hackrf_transfer* transfer);
    int handleTransfer(hackrf_transfer* transfer);
    void updateDisplay(const int8_t* iq, size_t n);
    bool check(int rc, const char* what);

    hackrf_device* m_device = nullptr;
    bool m_libOk = false;
    std::atomic<bool> m_stopping{false};

    // GUI thread
    double m_freqHz = 100.1e6;
    double m_centerHz = 100.1e6 + kLoOffsetHz;

    // Shared with the USB thread
    std::atomic<double> m_offsetHz{-kLoOffsetHz};  // signal relative to the radio's tuning
    std::atomic<double> m_displayCenterHz{100.1e6 + kLoOffsetHz};
    std::atomic<int> m_mode{int(dsp::Mode::WFM)};
    std::atomic<float> m_squelchDb{dsp::Receiver::kSquelchOff};
    std::atomic<float> m_signalDb{-120.0f};
    std::atomic<bool> m_rowInFlight{false};  // a display row is queued for the GUI
    AudioOutput m_audio;

    // USB thread only while streaming
    dsp::Receiver m_rx;
    int m_rxMode = -1;
    double m_rxOffset = 0;
    std::vector<float> m_audioBuf;
    dsp::FFT m_fft;
    std::vector<std::complex<float>> m_fftBuf;
    std::vector<double> m_powerAcc;
    int m_accCount = 0;
    QElapsedTimer m_emitTimer;
};
