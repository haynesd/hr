#pragma once
#include <cstddef>
#include <memory>
#include <string>

// Plays mono float audio on the default output device (miniaudio: WASAPI / CoreAudio / ALSA /
// PulseAudio). push() is called from the radio thread, playback runs on miniaudio's thread; a
// lock-free ring buffer sits between them and absorbs the small clock difference between the
// HackRF and the sound card by skipping ahead or re-buffering.
class AudioOutput {
public:
    AudioOutput();
    ~AudioOutput();
    AudioOutput(const AudioOutput&) = delete;
    AudioOutput& operator=(const AudioOutput&) = delete;

    bool start(int sampleRate, std::string* error);
    void stop();
    bool isRunning() const;

    void push(const float* samples, size_t n);  // producer thread only
    void setVolume(float v);                     // 0..1, any thread

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
