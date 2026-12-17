// UHD Player - Playback engine: demux, decode, audio/video clock, disc subtitles.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Threads:
//   demux  - owns the Source and the FFmpeg demuxer; runs commands; routes
//            packets; decodes subtitles (cheap) in place.
//   video  - decodes and deinterlaces into a short frame queue.
//   audio  - decodes and resamples to 48 kHz 16-bit into a timed ring.
// The render thread takes frames by the clock; the audio output thread pulls
// samples and moves the clock. Time is "title time" (90 kHz) everywhere:
// packet timestamps are mapped through the source's segment offsets, and an
// epoch number changes wherever that mapping jumps (menus, seamless branches).
#include "media/engine.hpp"
#include "media/regions.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
}

namespace media
{
VideoFrame::~VideoFrame()
{
    av_frame_free(&frame);
}

namespace
{
int64_t now_us()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

constexpr int64_t no_time = INT64_MIN;
constexpr int64_t wrap33 = int64_t(1) << 33;

struct Packet
{
    AVPacket *packet = nullptr; // null: drain marker
    int64_t pts = no_time;
    uint32_t epoch = 0;
    uint64_t serial = 0;
    std::shared_ptr<AVCodecParameters> params; // set when the codec changes
    Packet() = default;
    Packet(Packet &&o) noexcept { *this = std::move(o); }
    Packet &operator=(Packet &&o) noexcept
    {
        std::swap(packet, o.packet);
        pts = o.pts;
        epoch = o.epoch;
        serial = o.serial;
        params = std::move(o.params);
        return *this;
    }
    ~Packet() { av_packet_free(&packet); }
};

class PacketQueue
{
  public:
    void push(Packet p)
    {
        std::lock_guard lock(mutex_);
        if (p.packet)
        {
            bytes_ += size_t(p.packet->size);
            if (p.pts != no_time)
            {
                if (first_ == no_time)
                    first_ = p.pts;
                last_ = p.pts;
            }
        }
        queue_.push_back(std::move(p));
        changed_.notify_all();
    }
    bool pop(Packet &out, const std::atomic<bool> &stop)
    {
        std::unique_lock lock(mutex_);
        changed_.wait_for(lock, std::chrono::milliseconds(20), [&] { return !queue_.empty() || stop.load(); });
        if (queue_.empty())
            return false;
        out = std::move(queue_.front());
        queue_.pop_front();
        if (out.packet)
            bytes_ -= size_t(out.packet->size);
        if (queue_.empty())
            first_ = last_ = no_time;
        else if (out.pts != no_time)
            first_ = out.pts;
        return true;
    }
    void clear()
    {
        std::lock_guard lock(mutex_);
        queue_.clear();
        bytes_ = 0;
        first_ = last_ = no_time;
    }
    size_t bytes() const
    {
        std::lock_guard lock(mutex_);
        return bytes_;
    }
    size_t count() const
    {
        std::lock_guard lock(mutex_);
        return queue_.size();
    }
    double seconds() const
    {
        std::lock_guard lock(mutex_);
        if (first_ == no_time || last_ == no_time || last_ < first_)
            return 0;
        return double(last_ - first_) / ticks_per_second;
    }
    void wake() { changed_.notify_all(); }

  private:
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Packet> queue_;
    size_t bytes_ = 0;
    int64_t first_ = no_time, last_ = no_time;
};

struct AudioChunk
{
    std::vector<int16_t> samples;
    size_t frames = 0, read = 0;
    int64_t pts = no_time;
    uint32_t epoch = 0;
    uint64_t serial = 0;
};

struct Segment
{
    int64_t position = 0;
    int64_t offset = 0;
    uint32_t epoch = 0;
};

struct TimedPicture
{
    int64_t start = 0, end = INT64_MAX;
    uint32_t epoch = 0;
    bool forced = false;
    Picture picture;
};

uint32_t blend(uint32_t under, uint32_t over)
{
    const uint32_t a = over >> 24;
    if (a == 255 || !(under >> 24))
        return over;
    if (a == 0)
        return under;
    auto ch = [&](int shift) {
        const uint32_t u = (under >> shift) & 255, o = (over >> shift) & 255;
        return ((o * a + u * (255 - a)) / 255) << shift;
    };
    const uint32_t ua = under >> 24;
    const uint32_t oa = a + ua * (255 - a) / 255;
    return oa << 24 | ch(16) | ch(8) | ch(0);
}
} // namespace

struct Engine::Impl
{
    Engine &engine;
    explicit Impl(Engine &e) : engine(e) {}

    std::atomic<bool> stop{false};
    std::thread demux_thread, video_thread, audio_thread;

    // ---- commands ----
    std::mutex command_mutex;
    std::deque<std::function<void()>> commands;

    // ---- demuxer state (demux thread) ----
    AVFormatContext *format = nullptr;
    AVIOContext *io = nullptr;
    std::vector<uint8_t> staging;
    size_t staging_at = 0, staging_size = 0;
    int64_t pipe_position = 0;
    std::deque<Segment> segments;
    uint32_t epoch = 1;
    enum class Block : uint8_t { none, still, wait, end, idle, error } block = Block::none;
    int still_seconds = 0;
    int64_t still_since = 0;
    bool menu_mode = false;
    int video_index = -1, audio_index = -1, subtitle_index = -1;
    int audio_id = -1, subtitle_id = -1, menu_spu_id = -1;
    bool user_audio = false, user_subtitle = false, subtitles_on = false;
    int pending_audio = 0, pending_subtitle = 0; // disc stream numbers for the source
    std::vector<std::shared_ptr<AVCodecParameters>> stream_params;
    AVCodecContext *subtitle_codec = nullptr;
    SpuDecoder spu;
    std::vector<uint32_t> clut;

    // ---- shared ----
    std::atomic<uint64_t> serial{1};
    PacketQueue video_queue, audio_queue;

    mutable std::mutex frames_mutex;
    std::deque<std::shared_ptr<VideoFrame>> frames;
    std::shared_ptr<VideoFrame> current;
    int64_t epoch_wait_since = 0;
    std::atomic<uint64_t> dropped{0};
    int64_t last_video_pts = no_time; // video thread

    std::mutex audio_mutex;
    std::deque<AudioChunk> audio_ring;
    size_t audio_frames = 0;
    std::atomic<bool> audio_stream{false};
    bool preroll = true;
    int64_t preroll_since = 0;

    mutable std::mutex clock_mutex;
    bool clock_valid = false, paused = false;
    int64_t clock_pts = 0, clock_wall = 0, last_audio_anchor = 0;
    uint32_t clock_epoch = 0;

    mutable std::mutex graphics_mutex;
    std::deque<TimedPicture> pictures;      // PGS and DVD subtitles
    std::deque<Subpicture> spus;             // DVD subpictures, raw codes
    Overlay overlay;                         // BD menu planes
    Picture shown;
    uint64_t shown_key = 0, graphics_revision = 1;
    Highlight highlight;

    mutable std::mutex state_mutex;
    Snapshot state;
    std::vector<Title> titles;

    // ===================== commands =====================
    void post(std::function<void()> fn)
    {
        std::lock_guard lock(command_mutex);
        commands.push_back(std::move(fn));
    }

    void run_commands()
    {
        std::deque<std::function<void()>> list;
        {
            std::lock_guard lock(command_mutex);
            list.swap(commands);
        }
        for (auto &fn : list)
            fn();
    }

    void log(const std::string &text)
    {
        if (engine.options_.log)
            engine.options_.log(text);
    }

    void set_state(State s, std::string message = {})
    {
        std::lock_guard lock(state_mutex);
        state.state = s;
        if (!message.empty() || s != State::error)
            state.message = std::move(message);
    }

    // ===================== flushing =====================
    void flush(bool keep_picture)
    {
        serial.fetch_add(1);
        video_queue.clear();
        audio_queue.clear();
        video_queue.push(Packet{}); // wake and reset decoders
        {
            std::lock_guard lock(frames_mutex);
            frames.clear();
            if (!keep_picture)
                current.reset();
        }
        {
            std::lock_guard lock(audio_mutex);
            audio_ring.clear();
            audio_frames = 0;
            preroll = true;
            preroll_since = now_us();
        }
        {
            std::lock_guard lock(clock_mutex);
            clock_valid = false;
        }
        {
            std::lock_guard lock(graphics_mutex);
            pictures.clear();
            spus.clear();
            ++graphics_revision;
        }
        spu.reset();
        staging_at = staging_size = 0;
        segments.clear();
        ++epoch;
        block = Block::none;
        if (format)
        {
            // Discard buffered input and the demuxer's partial packets.
            io->buf_ptr = io->buf_end = io->buffer;
            io->eof_reached = 0;
            io->error = 0;
            avformat_flush(format);
        }
        if (subtitle_codec)
            avcodec_flush_buffers(subtitle_codec);
    }

    // ===================== input stream =====================
    static int read_packet(void *opaque, uint8_t *buf, int size)
    {
        return static_cast<Impl *>(opaque)->read_input(buf, size);
    }

    int read_input(uint8_t *buf, int size)
    {
        if (block != Block::none)
            return AVERROR_EOF;
        while (staging_at >= staging_size)
        {
            if (stop.load())
                return AVERROR_EXIT;
            std::vector<Event> events;
            const int got = engine.source_->read(staging.data(), int(staging.size()), events);
            for (auto &event : events)
                handle_event(event);
            if (got < 0)
            {
                block = Block::error;
                return AVERROR(EIO);
            }
            staging_at = 0;
            staging_size = size_t(got);
            if (got == 0)
            {
                if (block == Block::none)
                    block = Block::idle;
                return AVERROR_EOF;
            }
        }
        const size_t take = std::min(size_t(size), staging_size - staging_at);
        std::memcpy(buf, staging.data() + staging_at, take);
        staging_at += take;
        pipe_position += int64_t(take);
        return int(take);
    }

    // Position of the byte about to be handed to FFmpeg.
    int64_t data_position() const { return pipe_position + int64_t(staging_size - staging_at); }

    void handle_event(Event &event)
    {
        switch (event.kind)
        {
        case Event::segment:
            if (event.flag)
                ++epoch;
            // Bytes already staged belong to the previous mapping; this one
            // starts with the next read.
            segments.push_back({pipe_position + int64_t(staging_size - staging_at), event.offset, epoch});
            while (segments.size() > 4096)
                segments.pop_front();
            break;
        case Event::still:
            block = Block::still;
            still_seconds = int(event.value);
            break;
        case Event::wait:
            block = Block::wait;
            break;
        case Event::end:
            block = Block::end;
            break;
        case Event::error:
            log("disc: " + event.text);
            {
                std::lock_guard lock(state_mutex);
                state.message = event.text;
            }
            break;
        case Event::title:
        {
            log("title " + std::to_string(event.value));
            refresh_title_streams(int(event.value));
            break;
        }
        case Event::menu:
        {
            std::lock_guard lock(state_mutex);
            state.in_menu = event.value != 0;
            break;
        }
        case Event::audio:
            if (!user_audio || engine.source_->in_menu())
                audio_id = int(event.value);
            break;
        case Event::subtitle:
            if (engine.source_->kind() == DiscKind::dvd)
            {
                if (event.value >= 0)
                    menu_spu_id = int(event.value);
                if (!user_subtitle)
                {
                    subtitle_id = event.value >= 0 ? int(event.value) : subtitle_id;
                    subtitles_on = event.flag;
                }
            }
            else if (!user_subtitle)
            {
                if (event.value >= 0)
                    subtitle_id = int(event.value);
                subtitles_on = event.flag;
            }
            break;
        case Event::palette:
        {
            std::lock_guard lock(graphics_mutex);
            clut = event.data;
            ++graphics_revision;
            break;
        }
        case Event::highlight:
        {
            std::lock_guard lock(graphics_mutex);
            highlight = engine.source_->highlight();
            ++graphics_revision;
            break;
        }
        default:
            break;
        }
    }

    void refresh_title_streams(int number)
    {
        std::lock_guard lock(state_mutex);
        state.title = number;
        for (const auto &t : titles)
            if (t.number == number)
            {
                state.audio = t.audio;
                state.subtitles = t.subtitles;
                state.duration = t.duration;
                state.chapters = int(t.chapters.size());
                state.video = t.video;
            }
    }

    Segment segment_for(int64_t position) const
    {
        if (segments.empty())
            return {0, 0, epoch};
        if (position < 0)
            return segments.back();
        // Segments are in order; most packets map to one of the last few.
        for (auto it = segments.rbegin(); it != segments.rend(); ++it)
            if (it->position <= position)
                return *it;
        return segments.front();
    }

    bool open_demuxer()
    {
        const bool bluray = engine.source_->kind() != DiscKind::dvd;
        const int buffer_size = bluray ? 6144 * 16 : 2048 * 32;
        staging.resize(bluray ? 6144 * 2 : 2048 * 4);
        auto *buffer = static_cast<uint8_t *>(av_malloc(size_t(buffer_size)));
        io = avio_alloc_context(buffer, buffer_size, 0, this, read_packet, nullptr, nullptr);
        io->seekable = 0;
        format = avformat_alloc_context();
        format->pb = io;
        format->flags |= AVFMT_FLAG_CUSTOM_IO | AVFMT_FLAG_GENPTS;
        format->probesize = bluray ? 2 * 1024 * 1024 : 512 * 1024;
        format->max_analyze_duration = 0;
        const AVInputFormat *input = av_find_input_format(bluray ? "mpegts" : "mpeg");
        AVDictionary *opts = nullptr;
        if (bluray)
            av_dict_set(&opts, "merge_pmt_versions", "1", 0);
        const int r = avformat_open_input(&format, nullptr, input, &opts);
        av_dict_free(&opts);
        if (r < 0)
        {
            format = nullptr; // freed by avformat_open_input on failure
            log("demuxer open failed");
            return false;
        }
        block = Block::none;
        io->eof_reached = 0;
        return true;
    }

    void close_demuxer()
    {
        if (format)
            avformat_close_input(&format);
        if (io)
        {
            av_freep(&io->buffer);
            avio_context_free(&io);
        }
        if (subtitle_codec)
            avcodec_free_context(&subtitle_codec);
    }

    // ===================== routing =====================
    // The primary video: PID 0x1011 on Blu-ray, stream 0xE0 on DVD. Other
    // video PIDs (a Dolby Vision enhancement layer 0x1015, picture-in-picture
    // 0x1B00...) are ignored; any video stream is taken only if neither exists.
    bool is_video(const AVStream *st) const
    {
        if (st->codecpar->codec_type != AVMEDIA_TYPE_VIDEO)
            return false;
        if (st->id == 0x1011 || st->id == 0xe0)
            return true;
        for (unsigned i = 0; i < format->nb_streams; ++i)
            if (format->streams[i]->id == 0x1011 || format->streams[i]->id == 0xe0)
                return false;
        return video_index < 0 || video_index == st->index;
    }

    int64_t map_time(int64_t ts, const Segment &seg) const
    {
        if (ts == AV_NOPTS_VALUE)
            return no_time;
        int64_t t = ts + seg.offset;
        // MPEG timestamps are 33 bits; offsets can cross the wrap.
        while (t < -(wrap33 / 2))
            t += wrap33;
        while (t > wrap33 + wrap33 / 2)
            t -= wrap33;
        return t;
    }

    std::shared_ptr<AVCodecParameters> params_for(const AVStream *st)
    {
        if (stream_params.size() <= size_t(st->index))
            stream_params.resize(size_t(st->index) + 1);
        auto &p = stream_params[size_t(st->index)];
        if (!p || p->codec_id != st->codecpar->codec_id)
        {
            p.reset(avcodec_parameters_alloc(), [](AVCodecParameters *q) { avcodec_parameters_free(&q); });
            avcodec_parameters_copy(p.get(), st->codecpar);
            return p;
        }
        return nullptr; // unchanged
    }

    void route(AVPacket *pkt)
    {
        AVStream *st = format->streams[pkt->stream_index];
        const Segment seg = segment_for(pkt->pos);
        const int64_t pts = map_time(pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts, seg);
        const uint64_t s = serial.load();
        const bool dvd = engine.source_->kind() == DiscKind::dvd;

        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && is_video(st))
        {
            if (video_index != st->index)
            {
                video_index = st->index;
                stream_params.clear();
            }
            Packet p;
            p.params = params_for(st);
            p.packet = av_packet_clone(pkt);
            p.packet->pts = pts == no_time ? AV_NOPTS_VALUE : pts;
            p.packet->dts = map_time(pkt->dts, seg) == no_time ? AV_NOPTS_VALUE : map_time(pkt->dts, seg);
            p.packet->opaque = reinterpret_cast<void *>(uintptr_t(seg.epoch));
            p.pts = pts;
            p.epoch = seg.epoch;
            p.serial = s;
            video_queue.push(std::move(p));
            return;
        }
        if (st->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
        {
            if (audio_id < 0 && !user_audio)
                audio_id = st->id; // first audio stream until the disc says otherwise
            if (st->id != audio_id)
                return;
            audio_stream = true;
            Packet p;
            if (audio_index != st->index)
            {
                audio_index = st->index;
                stream_params.resize(std::max(stream_params.size(), size_t(st->index) + 1));
                stream_params[size_t(st->index)].reset();
            }
            p.params = params_for(st);
            p.packet = av_packet_clone(pkt);
            p.packet->pts = pts == no_time ? AV_NOPTS_VALUE : pts;
            p.packet->dts = AV_NOPTS_VALUE;
            p.packet->opaque = reinterpret_cast<void *>(uintptr_t(seg.epoch));
            p.pts = pts;
            p.epoch = seg.epoch;
            p.serial = s;
            audio_queue.push(std::move(p));
            return;
        }
        if (dvd && st->id >= 0x20 && st->id < 0x40)
        {
            const bool menu = engine.source_->in_menu();
            const int wanted = menu ? menu_spu_id : subtitle_id;
            if (st->id != wanted && !(st->id == menu_spu_id && !menu))
                return;
            Subpicture sub;
            if (spu.feed(pkt->data, size_t(pkt->size), pts == no_time ? 0 : pts, sub))
            {
                sub.epoch = seg.epoch;
                const bool show = menu || (st->id == subtitle_id && subtitles_on) || sub.forced;
                if (!show)
                    return;
                std::lock_guard lock(graphics_mutex);
                // A new subpicture replaces the previous one.
                if (!spus.empty() && spus.back().end == INT64_MAX)
                    spus.back().end = sub.start;
                spus.push_back(std::move(sub));
                while (spus.size() > 16)
                    spus.pop_front();
                ++graphics_revision;
            }
            return;
        }
        if (!dvd && st->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE && !menu_mode)
        {
            if (st->id != subtitle_id)
                return;
            decode_pgs(st, pkt, pts, seg.epoch);
        }
    }

    void decode_pgs(AVStream *st, AVPacket *pkt, int64_t pts, uint32_t ep)
    {
        if (subtitle_index != st->index || !subtitle_codec)
        {
            if (subtitle_codec)
                avcodec_free_context(&subtitle_codec);
            const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
            if (!codec)
                return;
            subtitle_codec = avcodec_alloc_context3(codec);
            avcodec_parameters_to_context(subtitle_codec, st->codecpar);
            subtitle_codec->pkt_timebase = {1, 90000};
            if (avcodec_open2(subtitle_codec, codec, nullptr) < 0)
            {
                avcodec_free_context(&subtitle_codec);
                return;
            }
            subtitle_index = st->index;
        }
        AVSubtitle sub{};
        int got = 0;
        AVPacket *copy = av_packet_clone(pkt);
        copy->pts = copy->dts = AV_NOPTS_VALUE;
        if (avcodec_decode_subtitle2(subtitle_codec, &sub, &got, copy) >= 0 && got)
        {
            TimedPicture tp;
            tp.start = pts == no_time ? 0 : pts + int64_t(sub.start_display_time) * 90;
            tp.end = sub.end_display_time && sub.end_display_time != UINT32_MAX
                         ? pts + int64_t(sub.end_display_time) * 90
                         : INT64_MAX;
            tp.epoch = ep;
            tp.picture.canvas_w = subtitle_codec->width > 0 ? subtitle_codec->width : 1920;
            tp.picture.canvas_h = subtitle_codec->height > 0 ? subtitle_codec->height : 1080;
            int x0 = INT32_MAX, y0 = INT32_MAX, x1 = 0, y1 = 0;
            for (unsigned i = 0; i < sub.num_rects; ++i)
            {
                const AVSubtitleRect *r = sub.rects[i];
                if (r->type != SUBTITLE_BITMAP || r->w <= 0 || r->h <= 0)
                    continue;
                tp.forced = tp.forced || (r->flags & AV_SUBTITLE_FLAG_FORCED);
                x0 = std::min(x0, r->x);
                y0 = std::min(y0, r->y);
                x1 = std::max(x1, r->x + r->w);
                y1 = std::max(y1, r->y + r->h);
            }
            if (x1 > x0 && y1 > y0)
            {
                tp.picture.x = x0;
                tp.picture.y = y0;
                tp.picture.w = x1 - x0;
                tp.picture.h = y1 - y0;
                tp.picture.argb.assign(size_t(tp.picture.w) * tp.picture.h, 0);
                for (unsigned i = 0; i < sub.num_rects; ++i)
                {
                    const AVSubtitleRect *r = sub.rects[i];
                    if (r->type != SUBTITLE_BITMAP)
                        continue;
                    const auto *pal = reinterpret_cast<const uint32_t *>(r->data[1]);
                    for (int y = 0; y < r->h; ++y)
                        for (int x = 0; x < r->w; ++x)
                            tp.picture.argb[size_t(r->y - y0 + y) * tp.picture.w + (r->x - x0 + x)] =
                                pal[r->data[0][y * r->linesize[0] + x]];
                }
            }
            const bool show = subtitles_on || tp.forced;
            std::lock_guard lock(graphics_mutex);
            if (!pictures.empty() && pictures.back().end == INT64_MAX)
                pictures.back().end = tp.start;
            if (show && tp.picture.w > 0)
                pictures.push_back(std::move(tp));
            while (pictures.size() > 32)
                pictures.pop_front();
            ++graphics_revision;
            avsubtitle_free(&sub);
        }
        av_packet_free(&copy);
    }

    // ===================== demux thread =====================
    bool queues_full() const
    {
        const double v = video_queue.seconds(), a = audio_queue.seconds();
        return video_queue.bytes() > 96u * 1024 * 1024 || video_queue.count() > 600 || v > 4.0 ||
               a > 4.0 || audio_queue.count() > 2000;
    }

    void demux_loop()
    {
        AVPacket *pkt = av_packet_alloc();
        while (!stop.load())
        {
            run_commands();
            if (!format)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            if (block == Block::still)
            {
                if (still_since == 0)
                {
                    // Show the last picture: drain the decoder's held frames.
                    still_since = now_us();
                    video_queue.push(drain_marker());
                    set_state(State::still);
                }
                const bool timed = still_seconds > 0 && still_seconds < 255;
                if (engine.source_->kind() != DiscKind::dvd)
                    resume_input(); // libbluray holds the still itself and reports idle
                else if (timed && now_us() - still_since > int64_t(still_seconds) * 1000000)
                {
                    engine.source_->still_done();
                    resume_input();
                }
                else if (!timed && !engine.source_->in_menu())
                {
                    // An endless still outside a menu (a credits card): continue.
                    engine.source_->still_done();
                    resume_input();
                }
                else
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            if (block == Block::wait)
            {
                if (video_queue.count() == 0 && audio_queue.count() == 0)
                {
                    engine.source_->wait_done();
                    resume_input();
                }
                else
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            if (block == Block::end)
            {
                if (still_since == 0)
                {
                    still_since = now_us();
                    video_queue.push(drain_marker());
                }
                if (video_queue.count() == 0 && audio_queue.count() == 0)
                    set_state(State::ended);
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            if (block == Block::idle || block == Block::error)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(block == Block::error ? 200 : 10));
                if (block == Block::error)
                {
                    set_state(State::error, "The disc could not be read here");
                    continue;
                }
                resume_input();
                continue;
            }
            if (queues_full())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            const int r = av_read_frame(format, pkt);
            if (r == AVERROR_EOF || r == AVERROR(EIO) || avio_feof(format->pb))
            {
                if (r >= 0)
                {
                    route(pkt);
                    av_packet_unref(pkt);
                }
                if (block == Block::none)
                    block = Block::idle;
                continue;
            }
            if (r < 0)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            route(pkt);
            av_packet_unref(pkt);
            {
                std::lock_guard lock(state_mutex);
                if (state.state == State::opening || state.state == State::still)
                    state.state = engine.source_->in_menu() ? State::playing : State::playing;
            }
        }
        av_packet_free(&pkt);
    }

    void resume_input()
    {
        block = Block::none;
        still_since = 0;
        if (format)
        {
            format->pb->eof_reached = 0;
            format->pb->error = 0;
        }
        std::lock_guard lock(state_mutex);
        if (state.state == State::still)
            state.state = State::playing;
    }

    Packet drain_marker()
    {
        Packet p;
        p.serial = serial.load();
        return p;
    }

    // ===================== video thread =====================
    struct Deinterlacer
    {
        AVFilterGraph *graph = nullptr;
        AVFilterContext *src = nullptr, *sink = nullptr;
        int w = 0, h = 0, format = -1;
        AVRational sar{0, 1};
        ~Deinterlacer() { reset(); }
        void reset()
        {
            avfilter_graph_free(&graph);
            src = sink = nullptr;
            w = h = 0;
            format = -1;
        }
        bool configure(const AVFrame *f)
        {
            reset();
            graph = avfilter_graph_alloc();
            graph->nb_threads = 4;
            char args[256];
            std::snprintf(args, sizeof(args), "video_size=%dx%d:pix_fmt=%d:time_base=1/90000:pixel_aspect=%d/%d",
                          f->width, f->height, f->format, std::max(1, f->sample_aspect_ratio.num),
                          std::max(1, f->sample_aspect_ratio.den));
            if (avfilter_graph_create_filter(&src, avfilter_get_by_name("buffer"), "in", args, nullptr, graph) < 0 ||
                avfilter_graph_create_filter(&sink, avfilter_get_by_name("buffersink"), "out", nullptr, nullptr, graph) < 0)
            {
                reset();
                return false;
            }
            AVFilterInOut *outputs = avfilter_inout_alloc(), *inputs = avfilter_inout_alloc();
            outputs->name = av_strdup("in");
            outputs->filter_ctx = src;
            inputs->name = av_strdup("out");
            inputs->filter_ctx = sink;
            const int r = avfilter_graph_parse_ptr(graph, "bwdif=mode=send_field:parity=auto:deint=interlaced",
                                                   &inputs, &outputs, nullptr);
            avfilter_inout_free(&inputs);
            avfilter_inout_free(&outputs);
            if (r < 0 || avfilter_graph_config(graph, nullptr) < 0)
            {
                reset();
                return false;
            }
            w = f->width;
            h = f->height;
            format = f->format;
            sar = f->sample_aspect_ratio;
            return true;
        }
    };

    void video_loop()
    {
        AVCodecContext *codec = nullptr;
        AVFrame *frame = av_frame_alloc();
        Deinterlacer deint;
        uint64_t codec_serial = 0;
        while (!stop.load())
        {
            Packet p;
            if (!video_queue.pop(p, stop))
                continue;
            const uint64_t current_serial = serial.load();
            if (p.serial != current_serial && p.packet)
                continue;
            if (codec_serial != current_serial)
            {
                if (codec)
                    avcodec_flush_buffers(codec);
                deint.reset();
                codec_serial = current_serial;
            }
            if (p.params)
            {
                if (codec)
                    avcodec_free_context(&codec);
                const AVCodec *decoder = avcodec_find_decoder(p.params->codec_id);
                if (decoder)
                {
                    codec = avcodec_alloc_context3(decoder);
                    avcodec_parameters_to_context(codec, p.params.get());
                    codec->pkt_timebase = {1, 90000};
                    codec->thread_count = 0; // one per core
                    codec->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
                    codec->flags |= AV_CODEC_FLAG_COPY_OPAQUE;
                    if (avcodec_open2(codec, decoder, nullptr) < 0)
                        avcodec_free_context(&codec);
                    else
                        log(std::string("video decoder: ") + decoder->name);
                }
                deint.reset();
            }
            if (!codec)
                continue;
            const bool drain = !p.packet;
            if (avcodec_send_packet(codec, p.packet) == AVERROR(EAGAIN))
            {
                // The decoder is full: take its frames first, then resend.
                receive_frames(codec, frame, deint, current_serial);
                avcodec_send_packet(codec, p.packet);
            }
            receive_frames(codec, frame, deint, current_serial);
            if (drain)
                avcodec_flush_buffers(codec);
        }
        av_frame_free(&frame);
        if (codec)
            avcodec_free_context(&codec);
    }

    void receive_frames(AVCodecContext *codec, AVFrame *frame, Deinterlacer &deint, uint64_t s)
    {
        while (!stop.load() && avcodec_receive_frame(codec, frame) == 0)
        {
            const bool interlaced = (frame->flags & AV_FRAME_FLAG_INTERLACED) != 0;
            {
                std::lock_guard lock(state_mutex);
                state.width = frame->width;
                state.height = frame->height;
                state.hdr = frame->color_trc == AVCOL_TRC_SMPTE2084 || frame->color_trc == AVCOL_TRC_ARIB_STD_B67;
                state.interlaced = interlaced;
                if (codec->framerate.num > 0 && codec->framerate.den > 0)
                    state.fps = av_q2d(codec->framerate);
            }
            if (interlaced && engine.deinterlace_.load() && frame->height <= 1088)
            {
                if (deint.w != frame->width || deint.h != frame->height || deint.format != frame->format)
                    deint.configure(frame);
                if (deint.graph && av_buffersrc_add_frame_flags(deint.src, frame, AV_BUFFERSRC_FLAG_KEEP_REF) >= 0)
                {
                    AVFrame *out = av_frame_alloc();
                    while (av_buffersink_get_frame(deint.sink, out) >= 0)
                    {
                        out->opaque = frame->opaque;
                        publish(out, s, codec);
                        out = av_frame_alloc();
                    }
                    av_frame_free(&out);
                    av_frame_unref(frame);
                    continue;
                }
            }
            AVFrame *copy = av_frame_alloc();
            av_frame_move_ref(copy, frame);
            publish(copy, s, codec);
        }
    }

    void publish(AVFrame *f, uint64_t s, AVCodecContext *codec)
    {
        auto vf = std::make_shared<VideoFrame>();
        vf->frame = f;
        vf->pts = f->best_effort_timestamp != AV_NOPTS_VALUE ? f->best_effort_timestamp : f->pts;
        // Pictures without a timestamp (some menu stills) follow the previous one.
        const int64_t step = codec->framerate.num > 0 ? int64_t(90000) * codec->framerate.den / codec->framerate.num : 3003;
        if (vf->pts == AV_NOPTS_VALUE)
            vf->pts = last_video_pts == no_time ? 0 : last_video_pts + step;
        last_video_pts = vf->pts;
        vf->epoch = uint32_t(reinterpret_cast<uintptr_t>(f->opaque));
        vf->serial = s;
        AVRational sar = f->sample_aspect_ratio.num ? f->sample_aspect_ratio : codec->sample_aspect_ratio;
        if (sar.num <= 0 || sar.den <= 0)
            sar = {1, 1};
        vf->aspect = float(f->width) * float(sar.num) / (float(f->height) * float(sar.den));
        // Keep a few frames; 4K frames are large.
        const size_t limit = f->width > 2000 ? 4 : 10;
        for (;;)
        {
            if (stop.load() || serial.load() != s)
                return;
            {
                std::lock_guard lock(frames_mutex);
                if (frames.size() < limit)
                {
                    frames.push_back(std::move(vf));
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    // ===================== audio thread =====================
    void audio_loop()
    {
        AVCodecContext *codec = nullptr;
        SwrContext *swr = nullptr;
        AVFrame *frame = av_frame_alloc();
        AVChannelLayout in_layout{};
        int in_rate = 0, in_format = -1;
        uint64_t codec_serial = 0;
        const unsigned channels = engine.options_.output_channels;
        AVChannelLayout out_layout;
        if (channels == 8)
            out_layout = AV_CHANNEL_LAYOUT_7POINT1;
        else
            out_layout = AV_CHANNEL_LAYOUT_STEREO;
        while (!stop.load())
        {
            Packet p;
            if (!audio_queue.pop(p, stop))
                continue;
            const uint64_t s = serial.load();
            if (p.serial != s)
                continue;
            if (codec_serial != s && codec)
            {
                avcodec_flush_buffers(codec);
                codec_serial = s;
            }
            if (p.params)
            {
                if (codec)
                    avcodec_free_context(&codec);
                const AVCodec *decoder = avcodec_find_decoder(p.params->codec_id);
                if (decoder)
                {
                    codec = avcodec_alloc_context3(decoder);
                    avcodec_parameters_to_context(codec, p.params.get());
                    codec->pkt_timebase = {1, 90000};
                    codec->flags |= AV_CODEC_FLAG_COPY_OPAQUE;
                    if (avcodec_open2(codec, decoder, nullptr) < 0)
                        avcodec_free_context(&codec);
                    else
                        log(std::string("audio decoder: ") + decoder->name);
                }
                codec_serial = s;
            }
            if (!codec || !p.packet)
                continue;
            if (avcodec_send_packet(codec, p.packet) < 0)
                continue;
            while (avcodec_receive_frame(codec, frame) == 0)
            {
                if (!swr || av_channel_layout_compare(&in_layout, &frame->ch_layout) ||
                    in_rate != frame->sample_rate || in_format != frame->format)
                {
                    swr_free(&swr);
                    av_channel_layout_uninit(&in_layout);
                    av_channel_layout_copy(&in_layout, &frame->ch_layout);
                    if (in_layout.order == AV_CHANNEL_ORDER_UNSPEC)
                        av_channel_layout_default(&in_layout, in_layout.nb_channels);
                    in_rate = frame->sample_rate;
                    in_format = frame->format;
                    swr_alloc_set_opts2(&swr, &out_layout, AV_SAMPLE_FMT_S16, 48000, &in_layout,
                                        AVSampleFormat(in_format), in_rate, 0, nullptr);
                    if (!swr || swr_init(swr) < 0)
                    {
                        swr_free(&swr);
                        break;
                    }
                }
                AudioChunk chunk;
                const int max_out = int(swr_get_out_samples(swr, frame->nb_samples)) + 32;
                chunk.samples.resize(size_t(max_out) * channels);
                uint8_t *out[] = {reinterpret_cast<uint8_t *>(chunk.samples.data())};
                const int got = swr_convert(swr, out, max_out, const_cast<const uint8_t **>(frame->extended_data),
                                            frame->nb_samples);
                if (got <= 0)
                    continue;
                chunk.frames = size_t(got);
                chunk.samples.resize(chunk.frames * channels);
                const int64_t ts = frame->best_effort_timestamp != AV_NOPTS_VALUE ? frame->best_effort_timestamp : frame->pts;
                chunk.pts = ts == AV_NOPTS_VALUE ? no_time : ts;
                chunk.epoch = uint32_t(reinterpret_cast<uintptr_t>(frame->opaque));
                chunk.serial = s;
                // Wait for room: about one second is buffered.
                for (;;)
                {
                    if (stop.load() || serial.load() != s)
                        break;
                    std::unique_lock lock(audio_mutex);
                    if (audio_frames < 48000)
                    {
                        audio_frames += chunk.frames;
                        audio_ring.push_back(std::move(chunk));
                        break;
                    }
                    lock.unlock();
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            }
        }
        av_channel_layout_uninit(&in_layout);
        swr_free(&swr);
        av_frame_free(&frame);
        if (codec)
            avcodec_free_context(&codec);
    }

    void begin_playback(bool menu)
    {
        menu_mode = menu;
        user_audio = user_subtitle = false;
        audio_id = subtitle_id = menu_spu_id = -1;
        audio_index = subtitle_index = video_index = -1;
        subtitles_on = false;
        stream_params.clear();
        audio_stream = false;
        std::lock_guard lock(state_mutex);
        state.menu_mode = menu;
        state.state = State::opening;
        state.message.clear();
    }

    // ===================== clock =====================
    int64_t clock_now(uint32_t *ep = nullptr) const
    {
        std::lock_guard lock(clock_mutex);
        if (ep)
            *ep = clock_epoch;
        if (!clock_valid)
            return no_time;
        if (paused)
            return clock_pts;
        return clock_pts + (now_us() - clock_wall) * 9 / 100;
    }

    void anchor(int64_t pts, uint32_t ep, bool from_audio)
    {
        std::lock_guard lock(clock_mutex);
        clock_pts = pts;
        clock_epoch = ep;
        clock_wall = now_us();
        clock_valid = true;
        if (from_audio)
            last_audio_anchor = clock_wall;
    }

    bool audio_recent() const
    {
        std::lock_guard lock(clock_mutex);
        return last_audio_anchor && now_us() - last_audio_anchor < 300000;
    }
};

// ===================== Engine =====================
Engine::Engine(EngineOptions options) : impl_(std::make_unique<Impl>(*this)), options_(std::move(options))
{
    deinterlace_ = options_.deinterlace;
    options_audio_delay_ = options_.audio_delay_ms;
}

Engine::~Engine()
{
    stop();
}

void Engine::start(std::unique_ptr<Source> source)
{
    stop();
    {
        std::lock_guard lock(impl_mutex_);
        impl_ = std::make_unique<Impl>(*this);
    }
    source_ = std::move(source);
    running_ = true;
    {
        std::lock_guard lock(impl_->state_mutex);
        impl_->state = Snapshot{};
        impl_->state.state = State::opening;
    }
    impl_->titles = source_->titles();
    impl_->demux_thread = std::thread([this] { impl_->demux_loop(); });
    impl_->video_thread = std::thread([this] { impl_->video_loop(); });
    impl_->audio_thread = std::thread([this] { impl_->audio_loop(); });
}

void Engine::stop()
{
    std::lock_guard guard(impl_mutex_); // no render() inside while threads stop
    if (!running_.exchange(false))
        return;
    impl_->stop = true;
    impl_->video_queue.wake();
    impl_->audio_queue.wake();
    impl_->demux_thread.join();
    impl_->video_thread.join();
    impl_->audio_thread.join();
    impl_->close_demuxer();
    {
        std::lock_guard lock(impl_->frames_mutex);
        impl_->frames.clear();
        impl_->current.reset();
    }
    source_.reset();
}

void Engine::play_title(int number, int64_t at)
{
    impl_->post([this, number, at] {
        auto &impl = *impl_;
        impl.flush(false);
        impl.begin_playback(false);
        if (!source_->play_title(number, at))
        {
            impl.set_state(State::error, "This title could not be played");
            return;
        }
        impl.refresh_title_streams(number);
        // Default streams by language, as a player's setup menu would.
        Title title;
        for (const auto &t : impl.titles)
            if (t.number == number)
                title = t;
        auto pick = [&](const std::vector<Stream> &list, const std::string &lang) -> int {
            for (const auto &s : list)
                if (iso639_1(s.language) == iso639_1(lang))
                    return s.id;
            return list.empty() ? -1 : list.front().id;
        };
        if (source_->kind() != DiscKind::dvd)
        {
            impl.audio_id = pick(title.audio, options_.languages.audio);
            const int sub = options_.languages.subtitle.empty() ? -1 : pick(title.subtitles, options_.languages.subtitle);
            impl.subtitle_id = sub;
            impl.subtitles_on = sub >= 0 && iso639_1(options_.languages.subtitle) != iso639_1(options_.languages.audio);
        }
        if (!impl.format && !impl.open_demuxer())
            impl.set_state(State::error, "The video stream could not be opened");
    });
}

void Engine::start_menu()
{
    impl_->post([this] {
        auto &impl = *impl_;
        impl.flush(false);
        impl.begin_playback(true);
        if (!source_->start_menu())
        {
            impl.set_state(State::error, source_->menu_status().empty() ? "The disc menu could not start"
                                                                       : source_->menu_status());
            return;
        }
        if (!impl.format && !impl.open_demuxer())
            impl.set_state(State::error, "The video stream could not be opened");
    });
}

void Engine::seek(int64_t t)
{
    impl_->post([this, t] {
        auto &impl = *impl_;
        impl.flush(true);
        source_->seek(std::max<int64_t>(0, t));
        impl.set_state(State::opening);
    });
}

void Engine::seek_relative(int64_t ticks)
{
    const int64_t now = clock();
    seek((now == INT64_MIN ? source_->current_time() : now) + ticks);
}

void Engine::chapter(int number)
{
    impl_->post([this, number] {
        impl_->flush(true);
        source_->chapter(number);
    });
}

void Engine::chapter_step(int direction)
{
    impl_->post([this, direction]() mutable {
        int current = source_->current_chapter();
        // Going back within the first seconds of a chapter goes to the previous one.
        if (direction < 0)
        {
            Title title;
            for (const auto &t : impl_->titles)
                if (t.number == source_->current_title())
                    title = t;
            const int64_t now = clock();
            if (current >= 1 && size_t(current) <= title.chapters.size() && now != INT64_MIN &&
                now - title.chapters[size_t(current - 1)] > 3 * ticks_per_second)
                direction = 0;
        }
        impl_->flush(true);
        source_->chapter(std::max(1, current + direction));
    });
}

void Engine::key(Key k)
{
    impl_->post([this, k] {
        source_->key(k);
        if (impl_->block == Impl::Block::still && source_->kind() == DiscKind::dvd)
            impl_->resume_input(); // the source skipped the still if the key ended it
        std::lock_guard lock(impl_->graphics_mutex);
        impl_->highlight = source_->highlight();
        ++impl_->graphics_revision;
    });
}

void Engine::pointer(int x, int y, bool activate)
{
    impl_->post([this, x, y, activate] { source_->pointer(x, y, activate); });
}

void Engine::set_paused(bool value)
{
    auto &impl = *impl_;
    {
        std::lock_guard lock(impl.clock_mutex);
        if (value == impl.paused)
            return;
        if (impl.clock_valid)
        {
            if (value)
                impl.clock_pts += (now_us() - impl.clock_wall) * 9 / 100;
            impl.clock_wall = now_us();
        }
        impl.paused = value;
    }
    std::lock_guard lock(impl.state_mutex);
    if (value && impl.state.state == State::playing)
        impl.state.state = State::paused;
    else if (!value && impl.state.state == State::paused)
        impl.state.state = State::playing;
}

void Engine::toggle_pause()
{
    bool paused;
    {
        std::lock_guard lock(impl_->clock_mutex);
        paused = impl_->paused;
    }
    set_paused(!paused);
}

void Engine::select_audio(int id)
{
    impl_->post([this, id] {
        auto &impl = *impl_;
        impl.user_audio = true;
        impl.audio_id = id;
        int number = 0;
        {
            std::lock_guard lock(impl.state_mutex);
            for (const auto &s : impl.state.audio)
                if (s.id == id)
                    number = s.number;
        }
        if (number)
            source_->select_audio(number);
        // Re-read from the current position so the new stream starts promptly.
        const int64_t now = clock();
        impl.flush(true);
        if (now != INT64_MIN && !impl.menu_mode)
            source_->seek(now);
    });
}

void Engine::select_subtitle(int id)
{
    impl_->post([this, id] {
        auto &impl = *impl_;
        impl.user_subtitle = true;
        impl.subtitles_on = id >= 0;
        if (id >= 0)
            impl.subtitle_id = id;
        int number = 0;
        {
            std::lock_guard lock(impl.state_mutex);
            for (const auto &s : impl.state.subtitles)
                if (s.id == id)
                    number = s.number;
        }
        source_->select_subtitle(number, id >= 0);
        std::lock_guard lock(impl.graphics_mutex);
        impl.pictures.clear();
        impl.spus.clear();
        ++impl.graphics_revision;
    });
}

Snapshot Engine::snapshot() const
{
    auto &impl = *impl_;
    Snapshot s;
    {
        std::lock_guard lock(impl.state_mutex);
        s = impl.state;
    }
    s.audio_id = impl.audio_id;
    s.subtitle_id = impl.subtitles_on ? impl.subtitle_id : -1;
    s.subtitles_on = impl.subtitles_on;
    s.dropped = impl.dropped.load();
    s.buffered = float(impl.video_queue.seconds());
    if (source_)
    {
        s.in_menu = source_->in_menu();
        s.chapter = source_->current_chapter();
        if (s.title == 0)
            s.title = source_->current_title();
    }
    const int64_t now = clock();
    s.position = now == INT64_MIN ? (source_ ? source_->current_time() : 0) : now;
    // The source reports where it is reading, seconds ahead: take the
    // chapter from the playback position instead.
    for (const auto &t : impl.titles)
        if (t.number == s.title && !t.chapters.empty() && !s.in_menu)
        {
            int chapter = 1;
            for (size_t i = 0; i < t.chapters.size(); ++i)
                if (t.chapters[i] <= s.position + 45000)
                    chapter = int(i) + 1;
            s.chapter = chapter;
        }
    {
        std::lock_guard lock(impl.clock_mutex);
        if (impl.paused && s.state == State::playing)
            s.state = State::paused;
    }
    return s;
}

int64_t Engine::clock() const
{
    return impl_->clock_now();
}

std::shared_ptr<VideoFrame> Engine::frame()
{
    auto &impl = *impl_;
    const uint64_t s = impl.serial.load();
    std::lock_guard lock(impl.frames_mutex);
    while (!impl.frames.empty() && impl.frames.front()->serial != s)
        impl.frames.pop_front();
    if (impl.frames.empty())
        return impl.current;
    uint32_t clock_epoch = 0;
    int64_t now = impl.clock_now(&clock_epoch);
    const auto &front = impl.frames.front();
    const bool audio = impl.audio_stream.load() && impl.audio_recent();
    // Video leads the clock when there is no audio (menus, stills, silent
    // titles) or when it reaches a new epoch first and audio does not follow.
    if (now == INT64_MIN || (!audio && front->epoch != clock_epoch))
    {
        impl.anchor(front->pts, front->epoch, false);
        now = front->pts;
        clock_epoch = front->epoch;
        impl.epoch_wait_since = 0;
    }
    else if (front->epoch != clock_epoch)
    {
        if (front->epoch < clock_epoch)
        {
            // Stale pictures from before a jump.
            while (impl.frames.size() > 1 && impl.frames.front()->epoch < clock_epoch)
            {
                impl.frames.pop_front();
                impl.dropped.fetch_add(1);
            }
        }
        else
        {
            if (!impl.epoch_wait_since)
                impl.epoch_wait_since = now_us();
            if (now_us() - impl.epoch_wait_since > 800000)
            {
                impl.anchor(front->pts, front->epoch, false);
                impl.epoch_wait_since = 0;
            }
            return impl.current;
        }
    }
    impl.epoch_wait_since = 0;
    // Show the newest picture that is due; a picture more than a frame late is dropped.
    const int64_t lead = 1500; // 16 ms: present slightly early rather than late
    while (!impl.frames.empty())
    {
        const auto &f = impl.frames.front();
        if (f->epoch != clock_epoch && f->epoch > clock_epoch)
            break;
        if (f->pts != INT64_MIN && f->pts > now + lead && impl.current && impl.current->serial == s)
            break;
        if (impl.current && impl.current->serial == s && impl.current->pts != INT64_MIN &&
            f->pts != INT64_MIN && impl.frames.size() > 1 && impl.frames[1]->pts <= now + lead &&
            impl.frames[1]->epoch == f->epoch)
            impl.dropped.fetch_add(1);
        impl.current = f;
        impl.frames.pop_front();
        if (impl.frames.empty() || impl.frames.front()->pts > now + lead)
            break;
    }
    return impl.current;
}

bool Engine::graphics(Picture &out, uint64_t have)
{
    auto &impl = *impl_;
    uint32_t ep = 0;
    const int64_t now = impl.clock_now(&ep);
    // BD menus: libbluray's PG and IG planes.
    Overlay ov;
    std::lock_guard lock(impl.graphics_mutex);
    if (impl.menu_mode && source_ && source_->overlay(ov, impl.overlay.revision))
    {
        impl.overlay = std::move(ov);
        ++impl.graphics_revision;
    }
    // A key that identifies what is on screen; recomposed only when it changes.
    uint64_t key = impl.graphics_revision * 1000003u;
    const Subpicture *spu = nullptr;
    const TimedPicture *pic = nullptr;
    if (now != INT64_MIN)
    {
        for (const auto &s : impl.spus)
            if (s.start <= now + 3000 && now < s.end && s.epoch == ep)
                spu = &s;
        if (!spu && !impl.spus.empty() && impl.menu_mode && impl.spus.back().end == INT64_MAX)
            spu = &impl.spus.back(); // menu pictures outlive the clock's epoch
        for (const auto &p : impl.pictures)
            if (p.start <= now && now < p.end && p.epoch == ep)
                pic = &p;
    }
    key += uint64_t(reinterpret_cast<uintptr_t>(spu)) * 31 + uint64_t(reinterpret_cast<uintptr_t>(pic));
    if (key == impl.shown_key)
    {
        if (impl.shown.revision == have)
            return false;
        out = impl.shown;
        return true;
    }
    impl.shown_key = key;
    Picture next;
    next.revision = impl.shown.revision + 1;
    const bool planes = impl.menu_mode && (!impl.overlay.argb[0].empty() || !impl.overlay.argb[1].empty());
    if (planes)
    {
        next.canvas_w = next.w = impl.overlay.width;
        next.canvas_h = next.h = impl.overlay.height;
        const size_t n = size_t(next.w) * next.h;
        const auto &pg = impl.overlay.argb[0];
        const auto &ig = impl.overlay.argb[1];
        if (ig.size() == n && pg.size() == n)
        {
            next.argb.resize(n);
            for (size_t i = 0; i < n; ++i)
                next.argb[i] = blend(pg[i], ig[i]);
        }
        else
            next.argb = ig.size() == n ? ig : pg;
    }
    else if (spu)
    {
        next.canvas_w = source_ ? source_->picture_width() : 720;
        next.canvas_h = source_ ? source_->picture_height() : 480;
        next.x = spu->x;
        next.y = spu->y;
        next.w = spu->width;
        next.h = spu->height;
        compose_subpicture(*spu, impl.clut, impl.highlight, next.argb);
    }
    else if (pic)
    {
        next = pic->picture;
        next.revision = impl.shown.revision + 1;
    }
    impl.shown = std::move(next);
    out = impl.shown;
    return true;
}

void Engine::render(int16_t *out, unsigned frames, unsigned channels)
{
    std::memset(out, 0, size_t(frames) * channels * sizeof(int16_t));
    std::unique_lock guard(impl_mutex_, std::try_to_lock);
    if (!guard.owns_lock() || !running_.load())
        return; // starting or stopping: silence for one grain
    auto &impl = *impl_;
    {
        std::lock_guard lock(impl.clock_mutex);
        if (impl.paused)
            return;
    }
    const uint64_t s = impl.serial.load();
    std::lock_guard lock(impl.audio_mutex);
    // Pre-roll: hold audio until the first picture is ready, then start both
    // together, dropping audio that precedes it.
    if (impl.preroll)
    {
        int64_t first_video = INT64_MIN;
        uint32_t video_epoch = 0;
        {
            std::lock_guard frames_lock(impl.frames_mutex);
            if (!impl.frames.empty() && impl.frames.front()->serial == s)
            {
                first_video = impl.frames.front()->pts;
                video_epoch = impl.frames.front()->epoch;
            }
        }
        const bool timed_out = now_us() - impl.preroll_since > 2000000;
        if (first_video == INT64_MIN && !timed_out)
            return;
        while (first_video != INT64_MIN && !impl.audio_ring.empty())
        {
            auto &c = impl.audio_ring.front();
            if (c.serial != s || (c.epoch == video_epoch && c.pts != INT64_MIN &&
                                  c.pts + int64_t(c.frames) * 90000 / 48000 < first_video))
            {
                impl.audio_frames -= c.frames - c.read;
                impl.audio_ring.pop_front();
                continue;
            }
            if (c.epoch == video_epoch && c.pts != INT64_MIN && c.pts < first_video && c.read == 0)
            {
                const size_t skip = size_t((first_video - c.pts) * 48000 / 90000);
                c.read = std::min(skip, c.frames);
                impl.audio_frames -= c.read;
            }
            break;
        }
        if (impl.audio_ring.empty() && !timed_out && impl.audio_stream.load())
            return;
        impl.preroll = false;
    }
    unsigned written = 0;
    bool anchored = false;
    const int64_t delay = int64_t(options_audio_delay_.load()) * 90 + 20 * 90; // + output latency
    while (written < frames && !impl.audio_ring.empty())
    {
        auto &c = impl.audio_ring.front();
        if (c.serial != s)
        {
            impl.audio_frames -= c.frames - c.read;
            impl.audio_ring.pop_front();
            continue;
        }
        if (!anchored && c.pts != INT64_MIN)
        {
            impl.anchor(c.pts + int64_t(c.read) * 90000 / 48000 - delay, c.epoch, true);
            anchored = true;
        }
        const size_t take = std::min(size_t(frames - written), c.frames - c.read);
        if (channels == impl.engine.options_.output_channels)
            std::memcpy(out + size_t(written) * channels, c.samples.data() + c.read * channels,
                        take * channels * sizeof(int16_t));
        c.read += take;
        written += unsigned(take);
        impl.audio_frames -= take;
        if (c.read >= c.frames)
            impl.audio_ring.pop_front();
    }
}
} // namespace media
