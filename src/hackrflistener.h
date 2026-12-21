#pragma once
#include "audiooutput.h"
#include "demod.h"
#include "hackrfstream.h"

#include <atomic>
#include <vector>

// Listens to one signal: streams continuous I/Q, demodulates the chosen signal to audio, and keeps
// the spectrum and waterfall running with a live view of the captured band (see HackRFStream).
//
// The HackRF is tuned kLoOffsetHz above the signal so its DC spike stays out of the audio.
// Retuning within the captured band only moves the software mixer; the radio is retuned only
// when the new frequency falls outside it.
class HackRFListener : public HackRFStream {
    Q_OBJECT
public:
    static constexpr double kSampleRate = dsp::Receiver::kInputRate;  // 4.8 MS/s
    static constexpr double kLoOffsetHz = 500e3;
    static constexpr double kUsableHalfSpanHz = 1.6e6;  // inside the 3.5 MHz baseband filter

    explicit HackRFListener(QObject* parent = nullptr);
    ~HackRFListener() override;

    bool start(const SweepConfig& cfg) override;
    void stop() override;

    void setFrequency(double hz);
    double frequency() const { return m_freqHz; }
    void setMode(dsp::Mode mode);
    dsp::Mode mode() const { return dsp::Mode(m_mode.load()); }
    void setVolume(float v);                  // 0..1
    void setSquelch(float db);                // dBFS, dsp::Receiver::kSquelchOff to disable
    void setDeemphasis(double tauSeconds);    // wide FM: 50e-6 or 75e-6
    float signalDb() const { return m_signalDb.load(); }

protected:
    void processSamples(const int8_t* iq, size_t n) override;

private:
    // GUI thread
    double m_freqHz = 100.1e6;

    // Shared with the USB thread
    std::atomic<double> m_offsetHz{-kLoOffsetHz};  // signal relative to the radio's tuning
    std::atomic<int> m_mode{int(dsp::Mode::WFM)};
    std::atomic<float> m_squelchDb{dsp::Receiver::kSquelchOff};
    std::atomic<double> m_deemphTau{75e-6};
    std::atomic<float> m_signalDb{-120.0f};
    AudioOutput m_audio;

    // USB thread only while streaming
    dsp::Receiver m_rx;
    int m_rxMode = -1;
    double m_rxOffset = 0;
    std::vector<float> m_audioBuf;
};
