// UHD Player - DVD-Video through libdvdnav (VM menus, titles) with libdvdcss.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/source.hpp"
#include "media/regions.hpp"
#include <dvdnav/dvdnav.h>
#include <dvdread/dvd_reader.h>
#include <dvdread/ifo_read.h>
#include <dvdread/ifo_types.h>
#include <dvdread/nav_types.h>
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace media
{
namespace
{
// Byte stream over the cached reader, for libdvdread/libdvdcss.
struct StreamState
{
    std::shared_ptr<disc::Reader> reader;
    uint64_t position = 0;
};

int stream_seek(void *opaque, uint64_t position)
{
    static_cast<StreamState *>(opaque)->position = position;
    return 0;
}

int stream_read(void *opaque, void *buffer, int bytes)
{
    auto *s = static_cast<StreamState *>(opaque);
    const int64_t got = s->reader->read_bytes(s->position, static_cast<uint8_t *>(buffer), size_t(bytes));
    s->position += uint64_t(got);
    return int(got);
}

dvd_reader_stream_cb stream_callbacks = {stream_seek, stream_read, nullptr};

std::string lang_of(uint16_t code)
{
    if (!code || code == 0xffff)
        return {};
    const char text[3] = {char(code >> 8), char(code & 0xff), 0};
    return text;
}

const char *dvd_audio_codec(int format)
{
    switch (format)
    {
    case 0: return "Dolby Digital";
    case 2:
    case 3: return "MPEG audio";
    case 4: return "LPCM";
    case 6: return "DTS";
    default: return "Audio";
    }
}

int physical_audio_id(int format, int physical)
{
    switch (format)
    {
    case 0: return 0x80 + physical;
    case 6: return 0x88 + physical;
    case 4: return 0xa0 + physical;
    default: return 0xc0 + physical;
    }
}

class DvdSource final : public Source
{
    std::shared_ptr<disc::Reader> reader_;
    StreamState stream_;
    dvdnav_t *nav_ = nullptr;
    std::string name_, id_;
    std::atomic<bool> in_menu_{false};
    std::atomic<int> title_{0}, chapter_{0};
    std::atomic<int64_t> time_{0};
    int64_t offset_ = INT64_MIN;
    bool still_ = false, ended_ = false;
    mutable std::mutex state_mutex_;
    Highlight highlight_;
    std::vector<uint32_t> clut_;
    uint32_t width_ = 720, height_ = 480;
    std::vector<uint8_t> block_;
    Region region_;
    Languages languages_;
    bool used_ = false; // the VM has left First Play

  public:
    explicit DvdSource(std::shared_ptr<disc::Reader> reader) : reader_(std::move(reader))
    {
        stream_.reader = reader_;
        block_.resize(DVD_VIDEO_LB_LEN);
    }
    ~DvdSource() override
    {
        if (nav_)
            dvdnav_close(nav_);
    }

    bool open(const Region &region, const Languages &languages, std::string &error)
    {
        region_ = region;
        languages_ = languages;
        stream_.position = 0;
        if (dvdnav_open_stream(&nav_, &stream_, &stream_callbacks) != DVDNAV_STATUS_OK)
        {
            error = "This disc could not be read as a DVD-Video";
            nav_ = nullptr;
            return false;
        }
        const int player = region.dvd >= 1 && region.dvd <= 8 ? region.dvd : 2;
        dvdnav_set_region_mask(nav_, 1 << (player - 1));
        dvdnav_set_readahead_flag(nav_, 0); // the reader caches already
        dvdnav_set_PGC_positioning_flag(nav_, 1);
        dvdnav_menu_language_select(nav_, const_cast<char *>(iso639_1(languages.menu).c_str()));
        dvdnav_audio_language_select(nav_, const_cast<char *>(iso639_1(languages.audio).c_str()));
        dvdnav_spu_language_select(nav_, const_cast<char *>(iso639_1(languages.subtitle).c_str()));
        const char *title = nullptr;
        if (dvdnav_get_title_string(nav_, &title) == DVDNAV_STATUS_OK && title)
            name_ = title;
        if (id_.empty())
        {
            // A stable ID (MD5 of the IFO files) and, if the VM had no title,
            // the volume label.
            StreamState probe{reader_, 0};
            if (dvd_reader_t *dvd = DVDOpenStream(&probe, &stream_callbacks))
            {
                unsigned char md5[16];
                if (DVDDiscID(dvd, md5) == 0)
                {
                    char hex[33];
                    for (int i = 0; i < 16; ++i)
                        std::snprintf(hex + i * 2, 3, "%02x", md5[i]);
                    id_ = std::string("dvd-") + hex;
                }
                char volume[33] = {};
                if (name_.empty() && (DVDUDFVolumeInfo(dvd, volume, sizeof(volume), nullptr, 0) == 0 ||
                                      DVDISOVolumeInfo(dvd, volume, sizeof(volume), nullptr, 0) == 0))
                    name_ = volume;
                DVDClose(dvd);
            }
            while (!name_.empty() && name_.back() == ' ')
                name_.pop_back();
            if (id_.empty())
                id_ = "dvd-" + name_;
        }
        return true;
    }

    DiscKind kind() const override { return DiscKind::dvd; }
    std::string name() const override { return name_; }
    std::string disc_id() const override { return id_; }
    std::string menu_status() const override { return {}; }
    bool menu_available() const override { return true; }
    bool in_menu() const override { return in_menu_.load(); }
    int current_title() const override { return title_.load(); }
    int current_chapter() const override { return chapter_.load(); }
    int64_t current_time() const override { return time_.load(); }
    int picture_width() const override { return int(width_); }
    int picture_height() const override { return int(height_); }
    Highlight highlight() const override
    {
        std::lock_guard lock(state_mutex_);
        return highlight_;
    }
    std::vector<uint32_t> palette() const override
    {
        std::lock_guard lock(state_mutex_);
        return clut_;
    }

    std::vector<Title> titles() override
    {
        std::vector<Title> list;
        int32_t count = 0;
        dvdnav_get_number_of_titles(nav_, &count);
        // Stream attributes come from the title sets' IFO files.
        StreamState probe{reader_, 0};
        dvd_reader_t *dvd = DVDOpenStream(&probe, &stream_callbacks);
        ifo_handle_t *vmg = dvd ? ifoOpen(dvd, 0) : nullptr;
        int64_t longest = 0;
        for (int32_t t = 1; t <= count; ++t)
        {
            Title title;
            title.number = t;
            uint64_t *parts = nullptr, duration = 0;
            const uint32_t n = dvdnav_describe_title_chapters(nav_, t, &parts, &duration);
            title.duration = int64_t(duration);
            if (n)
            {
                title.chapters.push_back(0);
                for (uint32_t i = 0; i + 1 < n; ++i)
                    title.chapters.push_back(int64_t(parts[i]));
            }
            std::free(parts);
            int32_t angles = 1;
            dvdnav_get_number_of_angles(nav_, t, &angles);
            title.angles = std::max(1, angles);
            if (vmg && vmg->tt_srpt && t <= vmg->tt_srpt->nr_of_srpts)
            {
                const int vts = vmg->tt_srpt->title[t - 1].title_set_nr;
                if (ifo_handle_t *ifo = ifoOpen(dvd, vts))
                {
                    const auto *mat = ifo->vtsi_mat;
                    for (int a = 0; mat && a < mat->nr_of_vts_audio_streams && a < 8; ++a)
                    {
                        const auto &attr = mat->vts_audio_attr[a];
                        Stream s;
                        s.number = a + 1;
                        s.language = lang_of(attr.lang_code);
                        s.codec = dvd_audio_codec(attr.audio_format);
                        s.channels = attr.channels + 1;
                        title.audio.push_back(s);
                    }
                    for (int p = 0; mat && p < mat->nr_of_vts_subp_streams && p < 32; ++p)
                    {
                        Stream s;
                        s.number = p + 1;
                        s.language = lang_of(mat->vts_subp_attr[p].lang_code);
                        s.codec = "DVD";
                        title.subtitles.push_back(s);
                    }
                    if (mat)
                        title.video = std::string(mat->vts_video_attr.mpeg_version ? "MPEG-2" : "MPEG-1") +
                                      (mat->vts_video_attr.video_format ? " 576i" : " 480i");
                    ifoClose(ifo);
                }
            }
            if (title.duration > longest)
                longest = title.duration;
            list.push_back(std::move(title));
        }
        for (auto &title : list)
            title.main = title.duration == longest && longest > 0;
        if (vmg)
            ifoClose(vmg);
        if (dvd)
            DVDClose(dvd);
        return list;
    }

    bool start_menu() override
    {
        ended_ = false;
        still_ = false;
        offset_ = INT64_MIN;
        // Starting from First Play runs the disc's own program: warnings,
        // trailers and then the menu, as on a set-top player. dvdnav_reset()
        // would drop the stream callbacks, so the VM is opened again instead.
        if (used_)
        {
            dvdnav_close(nav_);
            nav_ = nullptr;
            std::string error;
            if (!open(region_, languages_, error))
                return false;
        }
        used_ = true;
        return true;
    }

    bool play_title(int number, int64_t at) override
    {
        ended_ = false;
        used_ = true;
        if (dvdnav_title_play(nav_, number) != DVDNAV_STATUS_OK)
            return false;
        title_ = number;
        if (at > 0)
            seek(at);
        return true;
    }

    bool seek(int64_t t) override
    {
        return dvdnav_time_search(nav_, uint64_t(std::max<int64_t>(0, t))) == DVDNAV_STATUS_OK;
    }

    bool chapter(int number) override
    {
        int32_t title = 0, part = 0;
        if (dvdnav_current_title_info(nav_, &title, &part) != DVDNAV_STATUS_OK || title <= 0)
            return false;
        return dvdnav_part_play(nav_, title, number) == DVDNAV_STATUS_OK;
    }

    void key(Key k) override
    {
        pci_t *pci = dvdnav_get_current_nav_pci(nav_);
        switch (k)
        {
        case Key::up: dvdnav_upper_button_select(nav_, pci); break;
        case Key::down: dvdnav_lower_button_select(nav_, pci); break;
        case Key::left: dvdnav_left_button_select(nav_, pci); break;
        case Key::right: dvdnav_right_button_select(nav_, pci); break;
        case Key::enter:
            dvdnav_button_activate(nav_, pci);
            if (still_)
            {
                dvdnav_still_skip(nav_);
                still_ = false;
            }
            break;
        case Key::menu:
            if (dvdnav_menu_call(nav_, DVD_MENU_Title) != DVDNAV_STATUS_OK)
                dvdnav_menu_call(nav_, DVD_MENU_Root);
            break;
        case Key::popup:
            if (dvdnav_menu_call(nav_, DVD_MENU_Root) != DVDNAV_STATUS_OK)
                dvdnav_menu_call(nav_, DVD_MENU_Title);
            break;
        case Key::back: dvdnav_go_up(nav_); break;
        }
        update_highlight();
    }

    void pointer(int x, int y, bool activate) override
    {
        pci_t *pci = dvdnav_get_current_nav_pci(nav_);
        if (activate)
            dvdnav_mouse_activate(nav_, pci, x, y);
        else
            dvdnav_mouse_select(nav_, pci, x, y);
        update_highlight();
    }

    void select_audio(int) override {}     // the engine picks the MPEG stream itself
    void select_subtitle(int, bool) override {}
    void still_done() override
    {
        if (still_)
            dvdnav_still_skip(nav_);
        still_ = false;
    }
    void wait_done() override { dvdnav_wait_skip(nav_); }

    void update_highlight()
    {
        Highlight h;
        int32_t button = 0;
        pci_t *pci = dvdnav_get_current_nav_pci(nav_);
        if (pci && pci->hli.hl_gi.hli_ss && dvdnav_get_current_highlight(nav_, &button) == DVDNAV_STATUS_OK &&
            button > 0 && button <= pci->hli.hl_gi.btn_ns)
        {
            dvdnav_highlight_area_t area{};
            if (dvdnav_get_highlight_area(pci, button, 0, &area) == DVDNAV_STATUS_OK)
            {
                h.visible = true;
                h.x0 = area.sx;
                h.y0 = area.sy;
                h.x1 = area.ex;
                h.y1 = area.ey;
                h.palette = area.palette;
            }
        }
        std::lock_guard lock(state_mutex_);
        highlight_ = h;
    }

    void refresh_position()
    {
        int32_t title = 0, part = 0;
        const bool menu = dvdnav_is_domain_vmgm(nav_) || dvdnav_is_domain_vtsm(nav_) || dvdnav_is_domain_fp(nav_);
        in_menu_ = menu;
        if (menu)
            title_ = 0;
        else if (dvdnav_current_title_info(nav_, &title, &part) == DVDNAV_STATUS_OK)
        {
            title_ = title;
            chapter_ = part;
        }
        uint32_t w = 0, h = 0;
        if (dvdnav_get_video_resolution(nav_, &w, &h) == DVDNAV_STATUS_OK && w && h)
        {
            width_ = w;
            height_ = h;
        }
    }

    int read(uint8_t *out, int size, std::vector<Event> &events) override
    {
        if (ended_)
        {
            events.push_back({Event::end});
            return 0;
        }
        int written = 0;
        // Several NAV/event steps may pass before a data block; stop after the
        // first data block so that events stay in byte order.
        for (int guard = 0; guard < 64 && written + DVD_VIDEO_LB_LEN <= size; ++guard)
        {
            int32_t event = 0, length = 0;
            uint8_t *block = block_.data();
            if (dvdnav_get_next_block(nav_, block, &event, &length) != DVDNAV_STATUS_OK)
            {
                events.push_back({Event::error, 0, 0, false, {}, dvdnav_err_to_string(nav_)});
                return -1;
            }
            switch (event)
            {
            case DVDNAV_BLOCK_OK:
                std::memcpy(out + written, block, size_t(length));
                written += length;
                return written;
            case DVDNAV_NOP:
                break;
            case DVDNAV_STILL_FRAME:
            {
                const auto *still = reinterpret_cast<dvdnav_still_event_t *>(block);
                still_ = true;
                events.push_back({Event::still, still->length});
                return written;
            }
            case DVDNAV_WAIT:
                events.push_back({Event::wait});
                return written;
            case DVDNAV_SPU_CLUT_CHANGE:
            {
                std::vector<uint32_t> clut(16);
                std::memcpy(clut.data(), block, 16 * sizeof(uint32_t));
                {
                    std::lock_guard lock(state_mutex_);
                    clut_ = clut;
                }
                events.push_back({Event::palette, 0, 0, false, std::move(clut)});
                break;
            }
            case DVDNAV_SPU_STREAM_CHANGE:
            {
                const auto *e = reinterpret_cast<dvdnav_spu_stream_change_event_t *>(block);
                const int physical = e->physical_wide & 0x1f;
                const bool forced_only = (e->physical_wide & 0x80) != 0;
                events.push_back({Event::subtitle, 0x20 + physical, 0, !forced_only});
                break;
            }
            case DVDNAV_AUDIO_STREAM_CHANGE:
            {
                const auto *e = reinterpret_cast<dvdnav_audio_stream_change_event_t *>(block);
                if (e->physical >= 0)
                {
                    audio_attr_t attr{};
                    int format = 0;
                    if (dvdnav_get_audio_attr(nav_, uint8_t(e->logical), &attr) == DVDNAV_STATUS_OK)
                        format = attr.audio_format;
                    events.push_back({Event::audio, physical_audio_id(format, e->physical)});
                }
                break;
            }
            case DVDNAV_VTS_CHANGE:
            case DVDNAV_CELL_CHANGE:
            {
                const int before = title_;
                refresh_position();
                if (title_ != before)
                    events.push_back({Event::title, title_});
                events.push_back({Event::menu, in_menu_ ? 1 : 0});
                break;
            }
            case DVDNAV_HOP_CHANNEL:
                offset_ = INT64_MIN; // force a new epoch
                break;
            case DVDNAV_NAV_PACKET:
            {
                pci_t *pci = dvdnav_get_current_nav_pci(nav_);
                const int64_t now = dvdnav_get_current_time(nav_);
                time_ = now;
                if (pci)
                {
                    const int64_t offset = now - int64_t(pci->pci_gi.vobu_s_ptm);
                    const bool jump = offset_ == INT64_MIN || std::llabs(offset - offset_) > ticks_per_second / 2;
                    if (jump || offset != offset_)
                        events.push_back({Event::segment, jump ? 1 : 0, offset, jump});
                    offset_ = offset;
                    // Menus show their default button without a HIGHLIGHT event.
                    if (in_menu_ && pci->hli.hl_gi.hli_ss)
                    {
                        const Highlight before = highlight();
                        update_highlight();
                        const Highlight after = highlight();
                        if (before.visible != after.visible || before.y0 != after.y0 || before.x0 != after.x0 ||
                            before.palette != after.palette)
                            events.push_back({Event::highlight});
                    }
                }
                // The NAV pack itself is valid MPEG-PS: pass it through.
                std::memcpy(out + written, block, size_t(length));
                written += length;
                return written;
            }
            case DVDNAV_HIGHLIGHT:
                update_highlight();
                events.push_back({Event::highlight});
                break;
            case DVDNAV_STOP:
                ended_ = true;
                events.push_back({Event::end});
                return written;
            default:
                break;
            }
        }
        return written;
    }
};
} // namespace

std::unique_ptr<Source> open_dvd(std::shared_ptr<disc::Reader> reader, const Region &region,
                                 const Languages &languages, std::string &error)
{
    auto source = std::make_unique<DvdSource>(std::move(reader));
    if (!source->open(region, languages, error))
        return nullptr;
    return source;
}

int dvd_disc_regions(disc::Reader &reader)
{
    // Opens a throwaway stream; the shared_ptr does not own the reader.
    StreamState probe{std::shared_ptr<disc::Reader>(&reader, [](disc::Reader *) {}), 0};
    dvd_reader_t *dvd = DVDOpenStream(&probe, &stream_callbacks);
    if (!dvd)
        return -1;
    int mask = -1;
    if (ifo_handle_t *vmg = ifoOpen(dvd, 0))
    {
        if (vmg->vmgi_mat)
            mask = int((vmg->vmgi_mat->vmg_category >> 16) & 0xff);
        ifoClose(vmg);
    }
    DVDClose(dvd);
    return mask;
}
} // namespace media
