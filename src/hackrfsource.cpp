#include "hackrfsource.h"

#include <algorithm>

namespace {
std::atomic<int> g_libRefs{0};

QString errName(int rc)
{
    return QString::fromLatin1(hackrf_error_name(static_cast<hackrf_error>(rc)));
}
} // namespace

bool hackrfAcquireLibrary()
{
    if (g_libRefs.fetch_add(1) == 0 && hackrf_init() != HACKRF_SUCCESS) {
        g_libRefs.fetch_sub(1);
        return false;
    }
    return true;
}

void hackrfReleaseLibrary()
{
    if (g_libRefs.fetch_sub(1) == 1)
        hackrf_exit();
}

HackRFSource::HackRFSource(QObject* parent) : SweepSource(parent)
{
    m_libOk = hackrfAcquireLibrary();

    // On older firmware the sweep start is timing-sensitive: straight after a session of normal
    // streaming (listening, Bluetooth) the radio sometimes keeps streaming plain samples and never
    // sends sweep blocks. If no sweep block arrives soon after starting, start again.
    m_watchdog.setSingleShot(true);
    m_watchdog.setInterval(700);
    connect(&m_watchdog, &QTimer::timeout, this, [this] {
        if (!m_device || m_gotSweepData.load())
            return;
        if (m_retries < 3) {
            ++m_retries;
            startDevice(m_cfg);
        } else {
            emit errorOccurred(tr("The HackRF isn't sending sweep data. Try Stop/Start, or unplug and reconnect it."));
        }
    });
}

HackRFSource::~HackRFSource()
{
    stop();
    if (m_libOk)
        hackrfReleaseLibrary();
}

bool HackRFSource::check(int rc, const char* what)
{
    if (rc == HACKRF_SUCCESS)
        return true;
    emit errorOccurred(tr("%1 failed: %2").arg(QString::fromLatin1(what), errName(rc)));
    return false;
}

bool HackRFSource::start(const SweepConfig& cfg)
{
    m_cfg = cfg;
    m_retries = 0;
    return startDevice(cfg);
}

bool HackRFSource::startDevice(const SweepConfig& cfg)
{
    stop();
    if (!m_libOk) {
        emit errorOccurred(tr("libhackrf could not be initialised (libusb problem?)"));
        return false;
    }

    try {
        m_assembler.configure(uint32_t(std::max(0, cfg.startMHz)), uint32_t(std::max(1, cfg.stopMHz)),
                              cfg.fftSize);
    } catch (const std::exception& e) {
        emit errorOccurred(QString::fromLatin1(e.what()));
        return false;
    }
    m_pending.clear();
    m_pendingCount = 0;
    m_minEmitMs = std::max(1, 1000 / std::max(1, cfg.maxRowsPerSec));
    m_emitTimer.start();

    hackrf_device* dev = nullptr;
    int rc = cfg.serial.isEmpty()
                 ? hackrf_open(&dev)
                 : hackrf_open_by_serial(cfg.serial.toLatin1().constData(), &dev);
    if (rc != HACKRF_SUCCESS) {
        emit errorOccurred(tr("Could not open HackRF: %1").arg(errName(rc)));
        return false;
    }
    // If an earlier session ended without stopping the radio (crash, force-quit), the firmware can
    // be left streaming and ignore a new sweep. Switching it off first gives a known starting state.
    hackrf_stop_rx(dev);

    // Report the board and firmware so version problems are easy to spot.
    uint8_t boardId = 0;
    char version[255] = {0};
    if (hackrf_board_id_read(dev, &boardId) == HACKRF_SUCCESS &&
        hackrf_version_string_read(dev, version, sizeof(version) - 1) == HACKRF_SUCCESS) {
        emit deviceInfo(tr("%1 · firmware %2")
                            .arg(QString::fromLatin1(hackrf_board_id_name(static_cast<hackrf_board_id>(boardId))),
                                 QString::fromLatin1(version)));
    }

    const uint32_t lna = uint32_t(std::clamp(cfg.lnaGain, 0, 40)) & ~7u;
    const uint32_t vga = uint32_t(std::clamp(cfg.vgaGain, 0, 62)) & ~1u;
    // non-const: older libhackrf headers take uint16_t*
    uint16_t freqs[2] = {m_assembler.sweepLowMHz(), m_assembler.sweepHighMHz()};

    bool ok = check(hackrf_set_sample_rate_manual(dev, dsp::SweepAssembler::kSampleRateHz, 1), "set_sample_rate")
           && check(hackrf_set_baseband_filter_bandwidth(dev, 15000000), "set_baseband_filter_bandwidth")
           && check(hackrf_set_vga_gain(dev, vga), "set_vga_gain")
           && check(hackrf_set_lna_gain(dev, lna), "set_lna_gain");
    if (!ok) {
        hackrf_close(dev);
        return false;
    }

    auto initSweep = [&] {
        return hackrf_init_sweep(dev, freqs, 1, dsp::SweepAssembler::kBlockBytes, dsp::SweepAssembler::kStepHz,
                                 dsp::SweepAssembler::kOffsetHz, INTERLEAVED);
    };

    // Two start sequences, depending on firmware:
    //  - USB API 1.04+ (firmware 2021 onwards): init_sweep, then the dedicated start_rx_sweep.
    //  - Older firmware: start_rx first, then init_sweep. Its sweep loop only runs while the radio
    //    is already receiving, so the opposite order produces no data (this is the order
    //    hackrf_sweep used at the time). Newer libhackrf also refuses start_rx_sweep on it.
    bool modernSweep = false;
#ifdef HAVE_HACKRF_START_RX_SWEEP
    uint16_t usbApi = 0;
    modernSweep = hackrf_usb_api_version_read(dev, &usbApi) == HACKRF_SUCCESS && usbApi >= 0x0104;
#endif

    m_stopping = false;
    m_gotSweepData = false;
    m_device = dev;
    const char* failedCall = nullptr;
    if (modernSweep) {
#ifdef HAVE_HACKRF_START_RX_SWEEP
        rc = initSweep();
        if (rc != HACKRF_SUCCESS) {
            failedCall = "init_sweep";
        } else {
            rc = hackrf_start_rx_sweep(dev, &HackRFSource::rxCallback, this);
            if (rc != HACKRF_SUCCESS) failedCall = "start_rx_sweep";
        }
#endif
    } else {
        rc = hackrf_start_rx(dev, &HackRFSource::rxCallback, this);
        if (rc != HACKRF_SUCCESS) {
            failedCall = "start_rx";
        } else {
            rc = initSweep();
            if (rc != HACKRF_SUCCESS) failedCall = "init_sweep (firmware too old for sweep mode?)";
        }
    }
    if (!failedCall) {
        rc = hackrf_set_amp_enable(dev, cfg.ampEnabled ? 1 : 0);
        if (rc != HACKRF_SUCCESS) failedCall = "set_amp_enable";
    }
    if (failedCall) {
        // Stop first so the UI sees "not running" and shows the error dialog, not just the status bar.
        stop();
        check(rc, failedCall);
        return false;
    }
    m_watchdog.start();
    return true;
}

void HackRFSource::stop()
{
    m_watchdog.stop();
    if (!m_device)
        return;
    m_stopping = true;
    hackrf_stop_rx(m_device);
    hackrf_close(m_device);  // joins the USB thread, so no callback runs after this
    m_device = nullptr;
}

void HackRFSource::setGains(int lnaGain, int vgaGain, bool ampEnabled)
{
    if (!m_device)
        return;
    check(hackrf_set_lna_gain(m_device, uint32_t(std::clamp(lnaGain, 0, 40)) & ~7u), "set_lna_gain");
    check(hackrf_set_vga_gain(m_device, uint32_t(std::clamp(vgaGain, 0, 62)) & ~1u), "set_vga_gain");
    check(hackrf_set_amp_enable(m_device, ampEnabled ? 1 : 0), "set_amp_enable");
}

int HackRFSource::rxCallback(hackrf_transfer* transfer)
{
    return static_cast<HackRFSource*>(transfer->rx_ctx)->handleTransfer(transfer);
}

int HackRFSource::handleTransfer(hackrf_transfer* transfer)
{
    if (m_stopping.load(std::memory_order_relaxed))
        return -1;
    if (transfer->valid_length >= 2 && transfer->buffer[0] == 0x7F && transfer->buffer[1] == 0x7F)
        m_gotSweepData.store(true, std::memory_order_relaxed);  // a sweep block header
    m_assembler.processTransfer(transfer->buffer, size_t(std::max(0, transfer->valid_length)),
                                [this](const std::vector<float>& row) { onSweep(row); });
    return 0;
}

// USB thread. Sweeps can arrive far faster than the screen refreshes (thousands per second on
// narrow spans), so we max-hold them and emit at most maxRowsPerSec rows.
void HackRFSource::onSweep(const std::vector<float>& row)
{
    if (m_pending.size() != row.size()) {
        m_pending = row;
        m_pendingCount = 1;
    } else {
        for (size_t i = 0; i < row.size(); ++i)
            m_pending[i] = std::max(m_pending[i], row[i]);
        ++m_pendingCount;
    }

    if (m_emitTimer.elapsed() < m_minEmitMs)
        return;

    QVector<float> out(int(m_pending.size()));
    std::copy(m_pending.begin(), m_pending.end(), out.begin());
    emit sweepReady(m_assembler.startHz(), m_assembler.binHz(), out, m_pendingCount);
    m_pending.clear();
    m_pendingCount = 0;
    m_emitTimer.restart();
}
