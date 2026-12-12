#include "hackrflistener.h"
#include "hackrfsource.h"  // hackrfAcquireLibrary / hackrfReleaseLibrary

#include <algorithm>
#include <cmath>

namespace {
QString errName(int rc)
{
    return QString::fromLatin1(hackrf_error_name(static_cast<hackrf_error>(rc)));
}
} // namespace

HackRFListener::HackRFListener(QObject* parent) : SweepSource(parent)
{
    m_libOk = hackrfAcquireLibrary();
    m_fft.setSize(kFftSize);
    m_fftBuf.resize(kFftSize);
    m_powerAcc.assign(kFftSize, 0.0);
}

HackRFListener::~HackRFListener()
{
    stop();
    if (m_libOk)
        hackrfReleaseLibrary();
}

bool HackRFListener::check(int rc, const char* what)
{
    if (rc == HACKRF_SUCCESS)
        return true;
    emit errorOccurred(tr("%1 failed: %2").arg(QString::fromLatin1(what), errName(rc)));
    return false;
}

bool HackRFListener::start(const SweepConfig& cfg)
{
    stop();
    if (!m_libOk) {
        emit errorOccurred(tr("libhackrf could not be initialised (libusb problem?)"));
        return false;
    }

    hackrf_device* dev = nullptr;
    int rc = cfg.serial.isEmpty() ? hackrf_open(&dev)
                                  : hackrf_open_by_serial(cfg.serial.toLatin1().constData(), &dev);
    if (rc != HACKRF_SUCCESS) {
        emit errorOccurred(tr("Could not open HackRF: %1").arg(errName(rc)));
        return false;
    }
    hackrf_stop_rx(dev);  // start from a known state if an earlier session didn't stop the radio

    m_centerHz = m_freqHz + kLoOffsetHz;
    m_offsetHz = m_freqHz - m_centerHz;
    m_displayCenterHz = m_centerHz;

    const uint32_t lna = uint32_t(std::clamp(cfg.lnaGain, 0, 40)) & ~7u;
    const uint32_t vga = uint32_t(std::clamp(cfg.vgaGain, 0, 62)) & ~1u;
    const bool ok =
        check(hackrf_set_sample_rate_manual(dev, uint32_t(kSampleRate), 1), "set_sample_rate")
        && check(hackrf_set_baseband_filter_bandwidth(dev, hackrf_compute_baseband_filter_bw(uint32_t(kSampleRate * 0.75))),
                 "set_baseband_filter_bandwidth")
        && check(hackrf_set_freq(dev, uint64_t(std::llround(m_centerHz))), "set_freq")
        && check(hackrf_set_vga_gain(dev, vga), "set_vga_gain")
        && check(hackrf_set_lna_gain(dev, lna), "set_lna_gain");
    if (!ok) {
        hackrf_close(dev);
        return false;
    }

    std::string audioError;
    if (!m_audio.start(int(dsp::Receiver::kAudioRate), &audioError)) {
        hackrf_close(dev);
        emit errorOccurred(QString::fromStdString(audioError));
        return false;
    }

    // Reset the USB-thread state before the first callback can run.
    m_rxMode = -1;
    std::fill(m_powerAcc.begin(), m_powerAcc.end(), 0.0);
    m_accCount = 0;
    m_emitTimer.start();
    m_rowInFlight = false;

    m_stopping = false;
    m_device = dev;
    rc = hackrf_start_rx(dev, &HackRFListener::rxCallback, this);
    if (rc == HACKRF_SUCCESS)
        rc = hackrf_set_amp_enable(dev, cfg.ampEnabled ? 1 : 0);
    if (rc != HACKRF_SUCCESS) {
        stop();
        check(rc, "start_rx");
        return false;
    }
    return true;
}

void HackRFListener::stop()
{
    if (m_device) {
        m_stopping = true;
        hackrf_stop_rx(m_device);
        hackrf_close(m_device);  // joins the USB thread, so no callback runs after this
        m_device = nullptr;
    }
    m_audio.stop();
    m_signalDb = -120.0f;
}

void HackRFListener::setGains(int lnaGain, int vgaGain, bool ampEnabled)
{
    if (!m_device)
        return;
    check(hackrf_set_lna_gain(m_device, uint32_t(std::clamp(lnaGain, 0, 40)) & ~7u), "set_lna_gain");
    check(hackrf_set_vga_gain(m_device, uint32_t(std::clamp(vgaGain, 0, 62)) & ~1u), "set_vga_gain");
    check(hackrf_set_amp_enable(m_device, ampEnabled ? 1 : 0), "set_amp_enable");
}

void HackRFListener::setFrequency(double hz)
{
    m_freqHz = hz;
    const double rel = hz - m_centerHz;
    const double halfBw = dsp::modeBandwidthHz(mode()) / 2;
    // Stay clear of the DC spike at the radio's tuning and of the baseband filter's edges.
    const bool fits = std::abs(rel) >= halfBw + 50e3 && std::abs(rel) <= kUsableHalfSpanHz - halfBw;
    if (!fits || !m_device) {
        m_centerHz = hz + kLoOffsetHz;
        if (m_device)
            check(hackrf_set_freq(m_device, uint64_t(std::llround(m_centerHz))), "set_freq");
        m_displayCenterHz = m_centerHz;
    }
    m_offsetHz = hz - m_centerHz;
}

void HackRFListener::setMode(dsp::Mode mode)
{
    m_mode = int(mode);
    setFrequency(m_freqHz);  // a wider channel may need the radio re-centred
}

void HackRFListener::setVolume(float v) { m_audio.setVolume(v); }

void HackRFListener::setSquelch(float db) { m_squelchDb = db; }

int HackRFListener::rxCallback(hackrf_transfer* transfer)
{
    return static_cast<HackRFListener*>(transfer->rx_ctx)->handleTransfer(transfer);
}

// USB thread.
int HackRFListener::handleTransfer(hackrf_transfer* transfer)
{
    if (m_stopping.load(std::memory_order_relaxed))
        return -1;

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

    const auto* iq = reinterpret_cast<const int8_t*>(transfer->buffer);
    const size_t n = size_t(std::max(0, transfer->valid_length)) / 2;
    m_audioBuf.clear();
    m_rx.process(iq, n, m_audioBuf);
    m_audio.push(m_audioBuf.data(), m_audioBuf.size());
    m_signalDb = m_rx.channelDb();

    updateDisplay(iq, n);
    return 0;
}

// USB thread. Averages a few FFTs per transfer into one spectrum row, emitted at up to 30 rows/s.
void HackRFListener::updateDisplay(const int8_t* iq, size_t n)
{
    constexpr int kFftsPerTransfer = 8;
    const int N = kFftSize;
    if (n < size_t(N))
        return;
    const auto& w = m_fft.window();
    const size_t step = (n - size_t(N)) / (kFftsPerTransfer - 1);
    const float scale = 1.0f / float(N);
    for (int f = 0; f < kFftsPerTransfer; ++f) {
        const int8_t* s = iq + 2 * size_t(f) * step;
        for (int i = 0; i < N; ++i)
            m_fftBuf[size_t(i)] = {s[2 * i] * w[size_t(i)] * (1.0f / 128.0f), s[2 * i + 1] * w[size_t(i)] * (1.0f / 128.0f)};
        m_fft.transform(m_fftBuf.data());
        for (int i = 0; i < N; ++i) {
            const std::complex<float> v = m_fftBuf[size_t((i + N / 2) % N)] * scale;  // FFT shift
            m_powerAcc[size_t(i)] += double(std::norm(v));
        }
    }
    m_accCount += kFftsPerTransfer;

    // Emit at most 30 rows/s, and only once the GUI has drawn the previous row. If painting is
    // slow (debug builds), FFTs keep averaging here instead of queueing up rows without bound.
    if (m_emitTimer.elapsed() < 33 || m_rowInFlight.load(std::memory_order_acquire))
        return;
    m_emitTimer.restart();

    // Hide the DC spike at the centre by bridging it with its neighbours.
    const int c = N / 2;
    const double bridge = 0.5 * (m_powerAcc[size_t(c - 4)] + m_powerAcc[size_t(c + 4)]);
    for (int i = c - 3; i <= c + 3; ++i)
        m_powerAcc[size_t(i)] = bridge;

    QVector<float> row(N);
    for (int i = 0; i < N; ++i)
        row[i] = float(10.0 * std::log10(m_powerAcc[size_t(i)] / m_accCount + 1e-20));
    std::fill(m_powerAcc.begin(), m_powerAcc.end(), 0.0);
    m_accCount = 0;

    const double binHz = kSampleRate / N;
    const double startHz = m_displayCenterHz.load() - kSampleRate / 2;
    m_rowInFlight.store(true, std::memory_order_release);
    // Runs on the GUI thread (this object's thread); the connected widgets update synchronously.
    QMetaObject::invokeMethod(this, [this, startHz, binHz, row] {
        emit sweepReady(startHz, binHz, row, 1);
        m_rowInFlight.store(false, std::memory_order_release);
    }, Qt::QueuedConnection);
}
