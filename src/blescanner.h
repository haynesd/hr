#pragma once
#include "ble.h"
#include "hackrfstream.h"

#include <QElapsedTimer>
#include <atomic>
#include <mutex>
#include <vector>

// Receives Bluetooth LE advertisements on one advertising channel (37, 38 or 39) and reports the
// decoded packets. The spectrum and waterfall show the 8 MHz around the channel meanwhile.
//
// The radio is tuned kLoOffsetHz above the channel so its DC spike stays outside the 2 MHz signal.
// A busy place produces over a thousand packets a second, so they're handed to the GUI in batches
// at most 10 times a second, and only once the GUI has taken the previous batch.
class BleScanner : public HackRFStream {
    Q_OBJECT
public:
    static constexpr double kSampleRate = ble::Decoder::kInputRate;  // 8 MS/s
    static constexpr double kLoOffsetHz = 1.5e6;
    static constexpr size_t kMaxPending = 5000;  // beyond this, packets are dropped until the GUI catches up

    explicit BleScanner(QObject* parent = nullptr);
    ~BleScanner() override;

    bool start(const SweepConfig& cfg) override;

    void setChannel(int channel);  // 37, 38 or 39
    int channel() const { return m_channel.load(); }
    double channelHz() const { return ble::channelHz(channel()); }
    quint64 droppedPackets() const { return m_dropped.load(); }

signals:
    void packetsReceived(const std::vector<ble::Packet>& packets);

protected:
    void processSamples(const int8_t* iq, size_t n) override;

private:
    std::atomic<int> m_channel{37};

    // Shared with the USB thread
    std::mutex m_lock;
    std::vector<ble::Packet> m_pending;  // decoded, not yet taken by the GUI (guarded by m_lock)
    std::atomic<bool> m_batchInFlight{false};
    std::atomic<quint64> m_dropped{0};

    // USB thread only while streaming
    ble::Decoder m_decoder;
    int m_rxChannel = -1;
    std::vector<ble::Packet> m_found;
    QElapsedTimer m_batchTimer;
};
