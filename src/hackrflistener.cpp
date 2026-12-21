#include "hackrflistener.h"

#include <cmath>

HackRFListener::HackRFListener(QObject* parent) : HackRFStream(kSampleRate, parent)
{
    setTunedFrequency(m_freqHz + kLoOffsetHz);
}

HackRFListener::~HackRFListener()
{
    stop();  // the USB thread uses m_rx and m_audio, so it must end before they're destroyed
}

bool HackRFListener::start(const SweepConfig& cfg)
{
    stop();
    setTunedFrequency(m_freqHz + kLoOffsetHz);  // not streaming, so this only records it
    m_offsetHz = m_freqHz - tunedHz();
    m_rxMode = -1;  // the receiver is reconfigured on the first transfer

    std::string audioError;
    if (!m_audio.start(int(dsp::Receiver::kAudioRate), &audioError)) {
        emit errorOccurred(QString::fromStdString(audioError));
        return false;
    }
    if (!HackRFStream::start(cfg)) {
        m_audio.stop();
        return false;
    }
    return true;
}

void HackRFListener::stop()
{
    HackRFStream::stop();
    m_audio.stop();
    m_signalDb = -120.0f;
}

void HackRFListener::setFrequency(double hz)
{
    m_freqHz = hz;
    const double rel = hz - tunedHz();
    const double halfBw = dsp::modeBandwidthHz(mode()) / 2;
    // Stay clear of the DC spike at the radio's tuning and of the baseband filter's edges.
    const bool fits = std::abs(rel) >= halfBw + 50e3 && std::abs(rel) <= kUsableHalfSpanHz - halfBw;
    if (!fits || !isRunning())
        setTunedFrequency(hz + kLoOffsetHz);
    m_offsetHz = hz - tunedHz();
}

void HackRFListener::setMode(dsp::Mode mode)
{
    m_mode = int(mode);
    setFrequency(m_freqHz);  // a wider channel may need the radio re-centred
}

void HackRFListener::setVolume(float v) { m_audio.setVolume(v); }

void HackRFListener::setSquelch(float db) { m_squelchDb = db; }

void HackRFListener::setDeemphasis(double tauSeconds) { m_deemphTau = tauSeconds; }

// USB thread.
void HackRFListener::processSamples(const int8_t* iq, size_t n)
{
    const int mode = m_mode.load();
    if (mode != m_rxMode) {
        m_rx.configure(dsp::Mode(mode));
        m_rxMode = mode;
        m_rxOffset = std::nan("");
    }
    const double offset = m_offsetHz.load();
    if (offset != m_rxOffset) {
        m_rx.setOffset(offset);
        m_rxOffset = offset;
    }
    m_rx.setSquelch(m_squelchDb.load());
    const double tau = m_deemphTau.load();
    if (tau != m_rx.deemphasis())
        m_rx.setDeemphasis(tau);

    m_audioBuf.clear();
    m_rx.process(iq, n, m_audioBuf);
    m_audio.push(m_audioBuf.data(), m_audioBuf.size());
    m_signalDb = m_rx.channelDb();
}
