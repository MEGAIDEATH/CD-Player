// UHD Player - 48 kHz 7.1 (or stereo) AudioOut sink for the movie and UI sounds.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "audio/mixer.hpp"
#include "media/engine.hpp"
#include <atomic>
#include <pthread.h>

namespace uhd
{
class AudioSink
{
  public:
    AudioSink(hui::audio::Mixer &cues, const float &volume) : cues_(cues), volume_(volume) {}
    ~AudioSink();
    // Opens the eight-channel port (FL FR FC LFE BL BR SL SR) or falls back
    // to stereo. Call before the engine starts so it decodes for this layout.
    bool open();
    bool start(media::Engine &);
    void stop();
    unsigned channels() const { return channels_; }

  private:
    static void *entry(void *);
    void loop();
    media::Engine *engine_ = nullptr;
    hui::audio::Mixer &cues_;
    const float &volume_;
    int handle_ = -1;
    unsigned channels_ = 8;
    pthread_t thread_{};
    bool started_ = false;
    std::atomic<bool> stop_{false};
};
} // namespace uhd
