#pragma once
#include "dmr.h"
#include "hackrfstream.h"

#include <atomic>
#include <mutex>
#include <vector>

// Receives DMR on one channel frequency and reports the decoded bursts. The spectrum and waterfall
// show the 4.8 MHz around the channel meanwhile.
//
// The radio is tuned kLoOffsetHz above the channel so its DC spike stays outside the 12.5 kHz signal.
// Bursts are handed to the GUI in batches at most 10 times a second (a busy repeater is ~33/s/slot).
class DmrScanner : public HackRFStream {
    Q_OBJECT
public:
    static constexpr double kSampleRate = dmr::Decoder::kInputRate;  // 4.8 MS/s
    static constexpr double kLoOffsetHz = 100e3;
    static constexpr size_t kMaxPending = 2000;

    explicit DmrScanner(QObject* parent = nullptr);
    ~DmrScanner() override;

    bool start(const SweepConfig& cfg) override;

    void setFrequency(double hz);
    double frequency() const { return m_freqHz; }

signals:
    void burstsReceived(const std::vector<dmr::Burst>& bursts);

protected:
    void processSamples(const int8_t* iq, size_t n) override;

private:
    double m_freqHz = 441.0e6;  // GUI thread

    // Shared with the USB thread
    std::mutex m_lock;
    std::vector<dmr::Burst> m_pending;  // guarded by m_lock
    std::atomic<bool> m_batchInFlight{false};

    // USB thread only while streaming
    dmr::Decoder m_decoder;
    bool m_decoderReset = false;
    std::vector<dmr::Burst> m_found;
    QElapsedTimer m_batchTimer;
};
