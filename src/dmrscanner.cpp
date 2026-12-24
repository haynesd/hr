#include "dmrscanner.h"

DmrScanner::DmrScanner(QObject* parent) : HackRFStream(kSampleRate, parent)
{
    setTunedFrequency(m_freqHz + kLoOffsetHz);
}

DmrScanner::~DmrScanner()
{
    stop();  // the USB thread uses m_decoder, so it must end before it's destroyed
}

bool DmrScanner::start(const SweepConfig& cfg)
{
    stop();
    setTunedFrequency(m_freqHz + kLoOffsetHz);
    m_decoderReset = false;  // the decoder is reset on the first transfer
    {
        std::lock_guard<std::mutex> g(m_lock);
        m_pending.clear();
    }
    m_batchInFlight = false;
    m_batchTimer.start();
    return HackRFStream::start(cfg);
}

void DmrScanner::setFrequency(double hz)
{
    m_freqHz = hz;
    setTunedFrequency(hz + kLoOffsetHz);
    m_decoderReset = false;
}

// USB thread.
void DmrScanner::processSamples(const int8_t* iq, size_t n)
{
    if (!m_decoderReset) {
        m_decoder.reset();
        m_decoder.setOffset(-kLoOffsetHz);
        m_decoderReset = true;
    }
    m_found.clear();
    m_decoder.process(iq, n, m_found);

    bool any = false;
    {
        std::lock_guard<std::mutex> g(m_lock);
        for (dmr::Burst& b : m_found)
            if (m_pending.size() < kMaxPending)
                m_pending.push_back(b);
        any = !m_pending.empty();
    }
    if (!any || m_batchTimer.elapsed() < 100 || m_batchInFlight.load(std::memory_order_acquire))
        return;
    m_batchTimer.restart();
    m_batchInFlight.store(true, std::memory_order_release);
    QMetaObject::invokeMethod(this, [this] {
        std::vector<dmr::Burst> batch;
        {
            std::lock_guard<std::mutex> g(m_lock);
            batch.swap(m_pending);
        }
        emit burstsReceived(batch);
        m_batchInFlight.store(false, std::memory_order_release);
    }, Qt::QueuedConnection);
}
