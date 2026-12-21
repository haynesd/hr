#include "blescanner.h"

BleScanner::BleScanner(QObject* parent) : HackRFStream(kSampleRate, parent)
{
    setTunedFrequency(channelHz() + kLoOffsetHz);
}

BleScanner::~BleScanner()
{
    stop();  // the USB thread uses m_decoder, so it must end before it's destroyed
}

bool BleScanner::start(const SweepConfig& cfg)
{
    stop();
    setTunedFrequency(channelHz() + kLoOffsetHz);
    m_rxChannel = -1;  // the decoder is reset on the first transfer
    {
        std::lock_guard<std::mutex> g(m_lock);
        m_pending.clear();
    }
    m_batchInFlight = false;
    m_dropped = 0;
    m_batchTimer.start();
    return HackRFStream::start(cfg);
}

void BleScanner::setChannel(int channel)
{
    if (channel < 37 || channel > 39)
        return;
    m_channel = channel;
    setTunedFrequency(channelHz() + kLoOffsetHz);
}

// USB thread.
void BleScanner::processSamples(const int8_t* iq, size_t n)
{
    const int ch = m_channel.load();
    if (ch != m_rxChannel) {
        m_decoder.reset();
        m_decoder.setChannel(ch);
        m_decoder.setOffset(-kLoOffsetHz);
        m_rxChannel = ch;
    }
    m_found.clear();
    m_decoder.process(iq, n, m_found);

    bool any = false;
    {
        std::lock_guard<std::mutex> g(m_lock);
        for (ble::Packet& p : m_found) {
            if (m_pending.size() < kMaxPending)
                m_pending.push_back(std::move(p));
            else
                ++m_dropped;
        }
        any = !m_pending.empty();
    }
    if (!any || m_batchTimer.elapsed() < 100 || m_batchInFlight.load(std::memory_order_acquire))
        return;
    m_batchTimer.restart();
    m_batchInFlight.store(true, std::memory_order_release);
    // Runs on the GUI thread (this object's thread) and takes everything decoded so far.
    QMetaObject::invokeMethod(this, [this] {
        std::vector<ble::Packet> batch;
        {
            std::lock_guard<std::mutex> g(m_lock);
            batch.swap(m_pending);
        }
        emit packetsReceived(batch);
        m_batchInFlight.store(false, std::memory_order_release);
    }, Qt::QueuedConnection);
}
