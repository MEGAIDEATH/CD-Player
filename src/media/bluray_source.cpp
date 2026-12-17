// UHD Player - Blu-ray and UHD Blu-ray through libbluray (HDMV menus, playlists).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/source.hpp"
#include "media/regions.hpp"
#include <libbluray/bluray.h>
#include <libbluray/keys.h>
#include <libbluray/meta_data.h>
#include <libbluray/overlay.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace media
{
namespace
{
const char *audio_codec(uint8_t type)
{
    switch (type)
    {
    case 0x80: return "LPCM";
    case 0x81: return "Dolby Digital";
    case 0x82: return "DTS";
    case 0x83: return "Dolby TrueHD";
    case 0x84: return "Dolby Digital Plus";
    case 0x85: return "DTS-HD HR";
    case 0x86: return "DTS-HD MA";
    case 0xa1: return "Dolby Digital Plus";
    case 0xa2: return "DTS Express";
    case 0x03:
    case 0x04: return "MPEG audio";
    default: return "Audio";
    }
}

int channels_of(uint8_t format)
{
    switch (format)
    {
    case 1: return 1;
    case 3: return 2;
    case 6: return 6;
    case 12: return 8;
    default: return 0;
    }
}

const char *video_codec(uint8_t type)
{
    switch (type)
    {
    case 0x24: return "HEVC";
    case 0x1b: return "AVC";
    case 0xea: return "VC-1";
    case 0x02: return "MPEG-2";
    default: return "Video";
    }
}

const char *video_size(uint8_t format)
{
    switch (format)
    {
    case 1: return "480i";
    case 2: return "576i";
    case 3: return "480p";
    case 4: return "1080i";
    case 5: return "720p";
    case 6: return "1080p";
    case 7: return "576p";
    case 8: return "2160p";
    default: return "";
    }
}

std::string lang3(const uint8_t lang[4])
{
    std::string code(reinterpret_cast<const char *>(lang), strnlen(reinterpret_cast<const char *>(lang), 3));
    return code;
}

uint32_t ycc_to_argb(const BD_PG_PALETTE_ENTRY &e)
{
    // BT.709 limited range, as used by HD graphics.
    const float y = (float(e.Y) - 16.f) * 1.164f, cb = float(e.Cb) - 128.f, cr = float(e.Cr) - 128.f;
    auto clamp = [](float v) { return uint32_t(std::clamp(v, 0.f, 255.f)); };
    const uint32_t r = clamp(y + 1.793f * cr), g = clamp(y - 0.213f * cb - 0.533f * cr),
                   b = clamp(y + 2.112f * cb);
    return uint32_t(e.T) << 24 | r << 16 | g << 8 | b;
}

class BluraySource final : public Source
{
    std::shared_ptr<disc::Reader> reader_;
    BLURAY *bd_ = nullptr;
    const BLURAY_DISC_INFO *info_ = nullptr;
    DiscKind kind_ = DiscKind::bluray;
    std::string name_, id_, menu_status_;
    bool menu_mode_ = false;
    std::atomic<bool> in_menu_{false};
    std::atomic<int> title_{0}, chapter_{0};
    std::atomic<int64_t> time_{0};
    BLURAY_TITLE_INFO *playlist_ = nullptr;
    int playitem_ = 0;
    bool pending_segment_ = true;
    bool end_ = false;

    mutable std::mutex overlay_mutex_;
    Overlay overlay_;                 // shown planes
    std::vector<uint32_t> stage_[2];  // planes being drawn
    int plane_w_[2] = {1920, 1920}, plane_h_[2] = {1080, 1080};

  public:
    explicit BluraySource(std::shared_ptr<disc::Reader> reader) : reader_(std::move(reader)) {}
    ~BluraySource() override
    {
        if (playlist_)
            bd_free_title_info(playlist_);
        if (bd_)
            bd_close(bd_);
    }

    static int read_blocks(void *handle, void *buf, int lba, int blocks)
    {
        auto *reader = static_cast<disc::Reader *>(handle);
        reader->read(uint32_t(lba), uint32_t(blocks), static_cast<uint8_t *>(buf));
        return blocks;
    }

    static void overlay_proc(void *handle, const BD_OVERLAY *ov)
    {
        static_cast<BluraySource *>(handle)->on_overlay(ov);
    }

    void on_overlay(const BD_OVERLAY *ov)
    {
        if (!ov)
        {
            std::lock_guard lock(overlay_mutex_);
            for (auto &plane : overlay_.argb)
                plane.clear();
            ++overlay_.revision;
            return;
        }
        const int p = ov->plane & 1;
        auto &stage = stage_[p];
        switch (ov->cmd)
        {
        case BD_OVERLAY_INIT:
            plane_w_[p] = ov->w ? ov->w : 1920;
            plane_h_[p] = ov->h ? ov->h : 1080;
            stage.assign(size_t(plane_w_[p]) * plane_h_[p], 0);
            break;
        case BD_OVERLAY_CLOSE:
            stage.clear();
            [[fallthrough]];
        case BD_OVERLAY_HIDE:
        {
            std::lock_guard lock(overlay_mutex_);
            overlay_.argb[p].clear();
            ++overlay_.revision;
            break;
        }
        case BD_OVERLAY_CLEAR:
            std::fill(stage.begin(), stage.end(), 0);
            break;
        case BD_OVERLAY_WIPE:
            for (int y = ov->y; y < ov->y + ov->h && y < plane_h_[p]; ++y)
                std::fill_n(stage.begin() + size_t(y) * plane_w_[p] + ov->x,
                            std::min<int>(ov->w, plane_w_[p] - ov->x), 0u);
            break;
        case BD_OVERLAY_DRAW:
        {
            if (stage.empty() || !ov->img || !ov->palette)
                break;
            uint32_t colors[256];
            for (int i = 0; i < 256; ++i)
                colors[i] = ycc_to_argb(ov->palette[i]);
            // Same walk as VLC's bluray module: runs fill each line exactly.
            const BD_PG_RLE_ELEM *rle = ov->img;
            for (int y = 0; y < ov->h; ++y)
            {
                const int py = ov->y + y;
                for (int x = 0; x < ov->w;)
                {
                    if (!rle->len)
                    {
                        ++rle;
                        break;
                    }
                    const uint32_t c = colors[rle->color & 255];
                    for (int i = 0; i < rle->len && x + i < ov->w; ++i)
                    {
                        const int px = ov->x + x + i;
                        if (px < plane_w_[p] && py < plane_h_[p])
                            stage[size_t(py) * plane_w_[p] + px] = c;
                    }
                    x += rle->len;
                    ++rle;
                }
            }
            break;
        }
        case BD_OVERLAY_FLUSH:
        {
            std::lock_guard lock(overlay_mutex_);
            overlay_.width = plane_w_[1] ? plane_w_[1] : 1920;
            overlay_.height = plane_h_[1] ? plane_h_[1] : 1080;
            if (plane_w_[p] == overlay_.width && plane_h_[p] == overlay_.height)
                overlay_.argb[p] = stage;
            else
                overlay_.argb[p].clear();
            ++overlay_.revision;
            break;
        }
        default:
            break;
        }
    }

    bool open(const Region &region, const Languages &languages, const std::string &config_dir,
              std::string &error)
    {
        // libaacs reads $XDG_CONFIG_HOME/aacs/KEYDB.cfg, libbdplus
        // $XDG_CONFIG_HOME/bdplus/vm0; both live in the app's data folder.
        setenv("XDG_CONFIG_HOME", config_dir.c_str(), 1);
        setenv("XDG_CACHE_HOME", (config_dir + "/cache").c_str(), 1);
        setenv("HOME", config_dir.c_str(), 1);
        bd_ = bd_init();
        if (!bd_)
        {
            error = "libbluray could not start";
            return false;
        }
        apply_settings(region, languages);
        if (!bd_open_stream(bd_, reader_.get(), read_blocks))
        {
            error = "This disc could not be read as a Blu-ray";
            return false;
        }
        info_ = bd_get_disc_info(bd_);
        if (!info_ || !info_->bluray_detected)
        {
            error = "No Blu-ray structure was found on this disc";
            return false;
        }
        if (info_->aacs_detected && !info_->aacs_handled)
        {
            error = aacs_message(info_->aacs_error_code, config_dir);
            return false;
        }
        if (info_->bdplus_detected && !info_->bdplus_handled)
        {
            error = "This disc uses BD+. Put the BD+ VM files in " + config_dir +
                    "/bdplus/vm0 (see the README).";
            return false;
        }
        // UHD discs carry index.bdmv version 0300.
        void *data = nullptr;
        int64_t size = 0;
        if (bd_read_file(bd_, "/BDMV/index.bdmv", &data, &size) && size >= 8 &&
            std::memcmp(static_cast<char *>(data) + 4, "0300", 4) == 0)
            kind_ = DiscKind::uhd;
        std::free(data);

        if (const auto *meta = bd_get_meta(bd_); meta && meta->di_name && *meta->di_name)
            name_ = meta->di_name;
        else if (info_->disc_name && *info_->disc_name)
            name_ = info_->disc_name;
        else if (info_->udf_volume_id)
            name_ = info_->udf_volume_id;
        char hex[41];
        for (int i = 0; i < 20; ++i)
            std::snprintf(hex + i * 2, 3, "%02x", info_->disc_id[i]);
        id_ = hex;
        if (id_ == std::string(40, '0'))
            id_ = "bd-" + name_;

        if (info_->bdj_detected && !info_->bdj_handled)
            menu_status_ = "This disc's menus are written in Java (BD-J), which can't run on the "
                           "PS5. Choose a title from the list instead.";
        else if (info_->no_menu_support || !info_->first_play_supported)
            menu_status_ = "This disc has no menu that can be played here.";
        bd_register_overlay_proc(bd_, this, overlay_proc);
        // Title-list playback (bd_read) reports play items and chapters only
        // through the event queue, which starts disabled.
        bd_get_event(bd_, nullptr);
        return true;
    }

    void apply_settings(const Region &region, const Languages &languages)
    {
        const int code = region.bluray == 'A' ? 1 : region.bluray == 'C' ? 4 : 2;
        bd_set_player_setting(bd_, BLURAY_PLAYER_SETTING_REGION_CODE, uint32_t(code));
        bd_set_player_setting_str(bd_, BLURAY_PLAYER_SETTING_AUDIO_LANG, iso639_2(languages.audio).c_str());
        bd_set_player_setting_str(bd_, BLURAY_PLAYER_SETTING_PG_LANG, iso639_2(languages.subtitle).c_str());
        bd_set_player_setting_str(bd_, BLURAY_PLAYER_SETTING_MENU_LANG, iso639_2(languages.menu).c_str());
        bd_set_player_setting(bd_, BLURAY_PLAYER_SETTING_PARENTAL, 99);
        bd_set_player_setting(bd_, BLURAY_PLAYER_SETTING_DECODE_PG, 1);
        bd_set_player_setting(bd_, BLURAY_PLAYER_SETTING_PERSISTENT_STORAGE, 0);
        // Present as a UHD player with an HDR display: the app tone-maps
        // HDR10 to the SDR output itself.
        bd_set_player_setting(bd_, BLURAY_PLAYER_SETTING_UHD_CAP, 1);
        bd_set_player_setting(bd_, BLURAY_PLAYER_SETTING_UHD_DISPLAY_CAP, 1);
        bd_set_player_setting(bd_, BLURAY_PLAYER_SETTING_HDR_PREFERENCE, 1);
    }

    static std::string aacs_message(int code, const std::string &dir)
    {
        switch (code)
        {
        case -2:
            return "AACS keys are missing. Copy KEYDB.cfg to " + dir + "/aacs/KEYDB.cfg";
        case -3:
        case -4:
            return "KEYDB.cfg has no key for this disc. Add its VUK (volume unique key) or "
                   "newer processing keys.";
        case -5:
            return "The AACS certificate in KEYDB.cfg has been revoked by this disc.";
        case -6:
            return "The drive refused AACS authentication. UHD discs need LibreDrive firmware.";
        default:
            return "This disc's AACS encryption could not be opened (code " + std::to_string(code) + ").";
        }
    }

    // ---- Source ----
    DiscKind kind() const override { return kind_; }
    std::string name() const override { return name_; }
    std::string disc_id() const override { return id_; }
    std::string menu_status() const override { return menu_status_; }
    bool menu_available() const override { return menu_status_.empty(); }
    bool in_menu() const override { return in_menu_.load(); }
    int current_title() const override { return title_.load(); }
    int current_chapter() const override { return chapter_.load(); }
    int64_t current_time() const override { return time_.load(); }
    bool overlay(Overlay &out, uint64_t have) const override
    {
        std::lock_guard lock(overlay_mutex_);
        if (overlay_.revision == have)
            return false;
        out = overlay_;
        return true;
    }
    int picture_width() const override { return 1920; }
    int picture_height() const override { return 1080; }

    std::vector<Title> titles() override
    {
        std::vector<Title> list;
        const uint32_t count = bd_get_titles(bd_, TITLES_RELEVANT, 30);
        const int main = bd_get_main_title(bd_);
        for (uint32_t i = 0; i < count; ++i)
        {
            BLURAY_TITLE_INFO *ti = bd_get_title_info(bd_, i, 0);
            if (!ti)
                continue;
            Title t;
            t.number = int(ti->playlist);
            t.duration = int64_t(ti->duration);
            t.angles = std::max<int>(1, ti->angle_count);
            t.main = int(i) == main;
            for (uint32_t c = 0; c < ti->chapter_count; ++c)
                t.chapters.push_back(int64_t(ti->chapters[c].start));
            if (ti->clip_count)
            {
                const auto &clip = ti->clips[0];
                if (clip.video_stream_count)
                {
                    const auto &v = clip.video_streams[0];
                    t.video = std::string(video_codec(v.coding_type)) + " " + video_size(v.format);
                }
                for (int a = 0; a < clip.audio_stream_count; ++a)
                {
                    const auto &s = clip.audio_streams[a];
                    Stream st;
                    st.id = s.pid;
                    st.number = a + 1;
                    st.language = lang3(s.lang);
                    st.codec = audio_codec(s.coding_type);
                    st.channels = channels_of(s.format);
                    t.audio.push_back(st);
                }
                for (int p = 0; p < clip.pg_stream_count; ++p)
                {
                    const auto &s = clip.pg_streams[p];
                    Stream st;
                    st.id = s.pid;
                    st.number = p + 1;
                    st.language = lang3(s.lang);
                    st.codec = s.coding_type == 0x92 ? "Text" : "PGS";
                    t.subtitles.push_back(st);
                }
            }
            list.push_back(std::move(t));
            bd_free_title_info(ti);
        }
        return list;
    }

    bool start_menu() override
    {
        if (!menu_available())
            return false;
        menu_mode_ = true;
        end_ = false;
        pending_segment_ = true;
        return bd_play(bd_) == 1;
    }

    bool play_title(int playlist, int64_t at) override
    {
        menu_mode_ = false;
        in_menu_ = false;
        end_ = false;
        on_overlay(nullptr);
        if (!bd_select_playlist(bd_, uint32_t(playlist)))
            return false;
        load_playlist(uint32_t(playlist));
        title_ = playlist;
        if (at > 0)
            bd_seek_time(bd_, uint64_t(at));
        pending_segment_ = true;
        return true;
    }

    void load_playlist(uint32_t playlist)
    {
        if (playlist_)
            bd_free_title_info(playlist_);
        playlist_ = bd_get_playlist_info(bd_, playlist, 0);
        playitem_ = 0;
    }

    bool seek(int64_t t) override
    {
        if (bd_seek_time(bd_, uint64_t(std::max<int64_t>(0, t))) < 0)
            return false;
        pending_segment_ = true;
        return true;
    }

    bool chapter(int number) override
    {
        if (bd_seek_chapter(bd_, unsigned(std::max(0, number - 1))) < 0)
            return false;
        pending_segment_ = true;
        return true;
    }

    void key(Key k) override
    {
        if (!menu_mode_)
            return;
        if (k == Key::menu)
        {
            bd_menu_call(bd_, -1);
            return;
        }
        static constexpr uint32_t keys[] = {BD_VK_UP, BD_VK_DOWN, BD_VK_LEFT, BD_VK_RIGHT,
                                            BD_VK_ENTER, BD_VK_ROOT_MENU, BD_VK_POPUP, BD_VK_POPUP};
        bd_user_input(bd_, -1, keys[size_t(k)]);
    }

    void pointer(int x, int y, bool activate) override
    {
        if (!menu_mode_)
            return;
        bd_mouse_select(bd_, -1, uint16_t(x), uint16_t(y));
        if (activate)
            bd_user_input(bd_, -1, BD_VK_MOUSE_ACTIVATE);
    }

    void select_audio(int number) override { bd_select_stream(bd_, BLURAY_AUDIO_STREAM, uint32_t(number), 1); }
    void select_subtitle(int number, bool show) override
    {
        bd_select_stream(bd_, BLURAY_PG_TEXTST_STREAM, uint32_t(std::max(1, number)), show ? 1 : 0);
    }
    void still_done() override { bd_read_skip_still(bd_); }
    void wait_done() override {}

    int64_t segment_offset() const
    {
        if (!playlist_ || playitem_ < 0 || uint32_t(playitem_) >= playlist_->clip_count)
            return 0;
        const auto &clip = playlist_->clips[playitem_];
        return int64_t(clip.start_time) - int64_t(clip.in_time);
    }

    int stream_pid(bool audio, int number) const
    {
        if (!playlist_ || uint32_t(playitem_) >= playlist_->clip_count || number < 1)
            return -1;
        const auto &clip = playlist_->clips[playitem_];
        if (audio)
            return number <= clip.audio_stream_count ? clip.audio_streams[number - 1].pid : -1;
        return number <= clip.pg_stream_count ? clip.pg_streams[number - 1].pid : -1;
    }

    void translate(const BD_EVENT &ev, std::vector<Event> &events)
    {
        switch (ev.event)
        {
        case BD_EVENT_ERROR:
            events.push_back({Event::error, 0, 0, false, {}, "The disc's program stopped with an error"});
            break;
        case BD_EVENT_ENCRYPTED:
            events.push_back({Event::error, 0, 0, false, {}, "This part of the disc is still encrypted"});
            break;
        case BD_EVENT_READ_ERROR:
            break; // the reader already zero-filled the damage
        case BD_EVENT_TITLE:
            title_ = int(ev.param);
            break;
        case BD_EVENT_PLAYLIST:
            load_playlist(ev.param);
            title_ = int(ev.param);
            events.push_back({Event::title, int64_t(ev.param)});
            pending_segment_ = true;
            break;
        case BD_EVENT_PLAYITEM:
            playitem_ = int(ev.param);
            pending_segment_ = true;
            break;
        case BD_EVENT_CHAPTER:
            chapter_ = int(ev.param);
            break;
        case BD_EVENT_END_OF_TITLE:
            if (!menu_mode_)
                end_ = true;
            break;
        case BD_EVENT_AUDIO_STREAM:
            if (ev.param != 0xff)
                events.push_back({Event::audio, stream_pid(true, int(ev.param))});
            break;
        case BD_EVENT_PG_TEXTST_STREAM:
            if (ev.param != 0xfff)
                events.push_back({Event::subtitle, stream_pid(false, int(ev.param)), 0, true});
            break;
        case BD_EVENT_PG_TEXTST:
            events.push_back({Event::subtitle, -1, 0, ev.param != 0});
            break;
        case BD_EVENT_DISCONTINUITY:
        case BD_EVENT_SEEK:
            pending_segment_ = true;
            events.push_back({Event::segment, 1, segment_offset(), true});
            pending_segment_ = false;
            break;
        case BD_EVENT_STILL:
            if (ev.param)
                events.push_back({Event::still, 255});
            break;
        case BD_EVENT_STILL_TIME:
            events.push_back({Event::still, ev.param ? int64_t(ev.param) : 255});
            break;
        case BD_EVENT_MENU:
        case BD_EVENT_POPUP:
            in_menu_ = ev.param != 0;
            events.push_back({Event::menu, int64_t(ev.param)});
            break;
        case BD_EVENT_IDLE:
            break;
        default:
            break;
        }
    }

    int read(uint8_t *out, int size, std::vector<Event> &events) override
    {
        if (end_)
        {
            events.push_back({Event::end});
            return 0;
        }
        BD_EVENT ev{};
        int got;
        if (menu_mode_)
        {
            got = bd_read_ext(bd_, out, std::min(size, 6144 * 2), &ev);
            if (ev.event != BD_EVENT_NONE)
                translate(ev, events);
            while (bd_get_event(bd_, &ev) && ev.event != BD_EVENT_NONE)
                translate(ev, events);
        }
        else
        {
            got = bd_read(bd_, out, std::min(size, 6144 * 2));
            while (bd_get_event(bd_, &ev) && ev.event != BD_EVENT_NONE)
                translate(ev, events);
        }
        if (pending_segment_)
        {
            events.push_back({Event::segment, 0, segment_offset(), false});
            pending_segment_ = false;
        }
        time_ = int64_t(bd_tell_time(bd_));
        if (!menu_mode_ && got == 0)
            end_ = true;
        if (got < 0)
            return -1;
        return got;
    }
};
} // namespace

std::unique_ptr<Source> open_bluray(std::shared_ptr<disc::Reader> reader, const Region &region,
                                    const Languages &languages, const std::string &config_dir,
                                    std::string &error)
{
    auto source = std::make_unique<BluraySource>(std::move(reader));
    if (!source->open(region, languages, config_dir, error))
        return nullptr;
    return source;
}

int bluray_disc_regions(std::shared_ptr<disc::Reader> reader)
{
    BLURAY *bd = bd_init();
    if (!bd)
        return 0;
    int mask = 0;
    if (bd_open_stream(bd, reader.get(), [](void *h, void *buf, int lba, int n) {
            static_cast<disc::Reader *>(h)->read(uint32_t(lba), uint32_t(n), static_cast<uint8_t *>(buf));
            return n;
        }))
    {
        void *data = nullptr;
        int64_t size = 0;
        if (bd_read_file(bd, "/BDMV/MovieObject.bdmv", &data, &size) && size > 0)
            mask = movie_object_regions(static_cast<const uint8_t *>(data), size_t(size));
        std::free(data);
    }
    bd_close(bd);
    return mask;
}
} // namespace media
