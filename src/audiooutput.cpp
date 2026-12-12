#include "audiooutput.h"

#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MINIAUDIO_IMPLEMENTATION
#include <miniaudio.h>

#include <algorithm>
#include <atomic>
#include <vector>

struct AudioOutput::Impl {
    static constexpr size_t kCapacity = size_t(1) << 17;  // ~2.7 s at 48 kHz (power of two)

    ma_device device{};
    bool running = false;
    int rate = 48000;

    std::vector<float> ring = std::vector<float>(kCapacity, 0.0f);
    std::atomic<size_t> writePos{0};  // total samples written (producer)
    std::atomic<size_t> readPos{0};   // total samples read (consumer)
    std::atomic<float> volume{0.5f};
    bool playing = false;             // consumer only: false while (re)buffering

    static void callback(ma_device* dev, void* output, const void*, ma_uint32 frames)
    {
        static_cast<Impl*>(dev->pUserData)->pull(static_cast<float*>(output), frames);
    }

    void pull(float* out, size_t frames)
    {
        const size_t prefill = size_t(rate) * 15 / 100;  // 150 ms cushion
        const size_t maxFill = size_t(rate) / 2;         // drop latency above 500 ms
        size_t r = readPos.load(std::memory_order_relaxed);
        size_t avail = writePos.load(std::memory_order_acquire) - r;

        if (!playing && avail >= prefill)
            playing = true;
        if (!playing) {
            std::fill(out, out + frames, 0.0f);
            return;
        }
        if (avail > maxFill) {  // sound card slower than the radio: skip ahead
            r += avail - prefill;
            avail = prefill;
        }
        const size_t take = std::min(avail, frames);
        const float v = volume.load(std::memory_order_relaxed);
        for (size_t i = 0; i < take; ++i)
            out[i] = ring[(r + i) & (kCapacity - 1)] * v;
        std::fill(out + take, out + frames, 0.0f);
        if (take < frames)
            playing = false;  // ran dry: rebuffer instead of crackling
        readPos.store(r + take, std::memory_order_release);
    }
};

AudioOutput::AudioOutput() : d(std::make_unique<Impl>()) {}

AudioOutput::~AudioOutput() { stop(); }

bool AudioOutput::start(int sampleRate, std::string* error)
{
    stop();
    d->rate = sampleRate;
    d->writePos = 0;
    d->readPos = 0;
    d->playing = false;

    ma_device_config cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 1;
    cfg.sampleRate = ma_uint32(sampleRate);
    cfg.dataCallback = &Impl::callback;
    cfg.pUserData = d.get();
    ma_result rc = ma_device_init(nullptr, &cfg, &d->device);
    if (rc != MA_SUCCESS) {
        if (error) *error = std::string("could not open the audio output: ") + ma_result_description(rc);
        return false;
    }
    rc = ma_device_start(&d->device);
    if (rc != MA_SUCCESS) {
        ma_device_uninit(&d->device);
        if (error) *error = std::string("could not start the audio output: ") + ma_result_description(rc);
        return false;
    }
    d->running = true;
    return true;
}

void AudioOutput::stop()
{
    if (!d->running)
        return;
    ma_device_uninit(&d->device);  // stops playback and joins miniaudio's thread
    d->running = false;
}

bool AudioOutput::isRunning() const { return d->running; }

void AudioOutput::push(const float* samples, size_t n)
{
    const size_t w = d->writePos.load(std::memory_order_relaxed);
    const size_t space = Impl::kCapacity - (w - d->readPos.load(std::memory_order_acquire));
    n = std::min(n, space);  // full (audio device stalled): drop the newest samples
    for (size_t i = 0; i < n; ++i)
        d->ring[(w + i) & (Impl::kCapacity - 1)] = samples[i];
    d->writePos.store(w + n, std::memory_order_release);
}

void AudioOutput::setVolume(float v) { d->volume.store(std::clamp(v, 0.0f, 1.0f), std::memory_order_relaxed); }
