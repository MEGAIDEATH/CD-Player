// UHD Player - 48 kHz 7.1 (or stereo) AudioOut sink, as in CD Player's output.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "platform/ps5/audio_sink.hpp"
#include "platform/ps5/system.hpp"
#include <algorithm>
#include <array>
#include <cmath>

extern "C"
{
    int sceAudioOutInit(void);
    int sceAudioOutOpen(int, int, int, unsigned, unsigned, unsigned);
    int sceAudioOutOutput(int, const void *);
    int sceAudioOutClose(int);
    int sceAudioOutSetVolume(int, int, const int *);
}

namespace uhd
{
AudioSink::~AudioSink()
{
    stop();
}

bool AudioSink::open()
{
    const int init = sceAudioOutInit();
    if (init != 0 && init != int(0x8026000e))
        return false;
    // Parameter 2 asks for S16 8-channel, 1 for S16 stereo (CD Player's verified values).
    handle_ = sceAudioOutOpen(0xff, 0, 0, 512, 48000, 2);
    channels_ = 8;
    if (handle_ < 0)
    {
        channels_ = 2;
        handle_ = sceAudioOutOpen(0xff, 0, 0, 512, 48000, 1);
    }
    if (handle_ < 0)
        return false;
    const int volumes[8] = {32768, 32768, 32768, 32768, 32768, 32768, 32768, 32768};
    sceAudioOutSetVolume(handle_, channels_ == 8 ? 255 : 3, volumes);
    hui::sys::log("[UHD] AudioOut: handle %d, %u channels at 48000 Hz", handle_, channels_);
    return true;
}

bool AudioSink::start(media::Engine &engine)
{
    engine_ = &engine;
    if (handle_ < 0)
        return false;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    started_ = pthread_create(&thread_, &attr, entry, this) == 0;
    pthread_attr_destroy(&attr);
    return started_;
}

void AudioSink::stop()
{
    stop_.store(true);
    if (started_)
    {
        pthread_join(thread_, nullptr);
        started_ = false;
    }
    if (handle_ >= 0)
        sceAudioOutClose(handle_);
    handle_ = -1;
}

void *AudioSink::entry(void *self)
{
    static_cast<AudioSink *>(self)->loop();
    return nullptr;
}

void AudioSink::loop()
{
    alignas(64) std::array<int16_t, 512 * 8> movie{};
    alignas(64) std::array<int16_t, 512 * 2> ui{};
    while (!stop_.load())
    {
        engine_->render(movie.data(), 512, channels_);
        cues_.render(ui.data(), 512);
        // Volume follows a curve: 50 % on the slider is about -12 dB.
        const float gain = std::pow(std::clamp(volume_, 0.f, 1.f), 2.f);
        for (size_t frame = 0; frame < 512; ++frame)
        {
            int16_t *out = movie.data() + frame * channels_;
            for (unsigned c = 0; c < channels_; ++c)
            {
                int v = int(float(out[c]) * gain);
                if (c < 2)
                    v += ui[frame * 2 + c];
                out[c] = int16_t(std::clamp(v, -32768, 32767));
            }
        }
        if (sceAudioOutOutput(handle_, movie.data()) < 0)
            hui::sys::sleep_us(10000);
    }
    sceAudioOutOutput(handle_, nullptr);
}
} // namespace uhd
