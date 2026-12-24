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

    // Watches the signal for up to kDetectSeconds and reports its modulation through
    // detectionFinished(). Cancelled by cancelDetection() or a new startDetection().
    static constexpr double kDetectSeconds = 10.0;
    void startDetection();
    void cancelDetection();
    bool isDetecting() const { return m_detect.load(); }

signals:
    // decided = false if no clear verdict within kDetectSeconds (e.g. nobody transmitted).
    void detectionFinished(bool decided, dsp::Mode mode, float snrDb, float bandwidthHz);

protected:
    void processSamples(const int8_t* iq, size_t n) override;

private:
    void runDetection(const int8_t* iq, size_t n, double offset);

    // GUI thread
    double m_freqHz = 100.1e6;

    // Shared with the USB thread
    std::atomic<double> m_offsetHz{-kLoOffsetHz};  // signal relative to the radio's tuning
    std::atomic<int> m_mode{int(dsp::Mode::WFM)};
    std::atomic<float> m_squelchDb{dsp::Receiver::kSquelchOff};
    std::atomic<double> m_deemphTau{75e-6};
    std::atomic<float> m_signalDb{-120.0f};
    std::atomic<bool> m_detect{false};
    std::atomic<int> m_detectGeneration{0};  // bumped by startDetection(), so the USB thread restarts
    AudioOutput m_audio;

    // USB thread only while streaming
    dsp::Receiver m_rx;
    int m_rxMode = -1;
    double m_rxOffset = 0;
    std::vector<float> m_audioBuf;
    dsp::ModulationDetector m_detector;
    int m_detectSeen = -1;     // generation the detector was last reset for
    double m_detectOffset = 0;
    size_t m_detectSamples = 0;
};
