// UHD Player - Playback engine: demux, decode, audio/video clock, disc subtitles.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "media/source.hpp"
#include "media/spu.hpp"
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct AVFrame;

namespace media
{
enum class State : uint8_t
{
    idle,
    opening,
    playing,
    paused,
    still,
    ended,
    error,
};

// A decoded picture, kept as FFmpeg's frame so planes are uploaded as they are.
struct VideoFrame
{
    AVFrame *frame = nullptr;
    int64_t pts = 0; // title time, 90 kHz
    uint32_t epoch = 0;
    uint64_t serial = 0;
    float aspect = 16.f / 9; // display aspect
    ~VideoFrame();
};

// A subtitle or menu graphic in picture coordinates, already in ARGB.
struct Picture
{
    int canvas_w = 1920, canvas_h = 1080;
    int x = 0, y = 0, w = 0, h = 0;
    std::vector<uint32_t> argb;
    uint64_t revision = 0;
};

struct Snapshot
{
    State state = State::idle;
    std::string message;
    bool menu_mode = false, in_menu = false;
    int title = 0, chapter = 0, chapters = 0;
    int64_t position = 0, duration = 0;
    std::vector<Stream> audio, subtitles;
    int audio_id = -1, subtitle_id = -1; // -1: none
    bool subtitles_on = false;
    std::string video;
    int width = 0, height = 0;
    double fps = 0;
    bool hdr = false, interlaced = false;
    uint64_t dropped = 0, read_errors = 0;
    float buffered = 0; // seconds of video waiting
};

struct EngineOptions
{
    unsigned output_channels = 8;
    bool deinterlace = true;
    int audio_delay_ms = 0;
    Languages languages;
    std::function<void(const std::string &)> log;
};

class Engine
{
  public:
    explicit Engine(EngineOptions);
    ~Engine();
    Engine(const Engine &) = delete;
    Engine &operator=(const Engine &) = delete;

    // Takes the source and starts the demux and decoder threads.
    void start(std::unique_ptr<Source>);
    void stop();
    bool running() const { return running_.load(); }

    // Commands; executed in order on the demux thread.
    void play_title(int number, int64_t at = 0);
    void start_menu();
    void seek(int64_t title_time);
    void seek_relative(int64_t ticks);
    void chapter(int number);
    void chapter_step(int direction);
    void key(Key);
    void pointer(int x, int y, bool activate);
    void set_paused(bool);
    void toggle_pause();
    void select_audio(int stream_id);
    void select_subtitle(int stream_id); // -1 hides disc subtitles
    void set_audio_delay(int ms) { options_audio_delay_.store(ms); }
    void set_deinterlace(bool on) { deinterlace_.store(on); }

    Snapshot snapshot() const;
    const Source *source() const { return source_.get(); }

    // Render thread: the picture to show now (null before the first frame).
    std::shared_ptr<VideoFrame> frame();
    // Disc subtitles and menu graphics on screen now; false if unchanged
    // since `have` (a revision number).
    bool graphics(Picture &out, uint64_t have);
    int64_t clock() const; // playback position, title time

    // Audio thread: fills `frames` interleaved 16-bit frames at 48 kHz.
    void render(int16_t *out, unsigned frames, unsigned channels);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::mutex impl_mutex_; // the audio thread's render() against start()/stop()
    std::unique_ptr<Source> source_;
    std::atomic<bool> running_{false};
    std::atomic<int> options_audio_delay_{0};
    std::atomic<bool> deinterlace_{true};
    EngineOptions options_;
};
} // namespace media
