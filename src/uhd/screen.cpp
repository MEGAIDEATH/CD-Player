// UHD Player - Disc page and player, in CD Player's dot-matrix design language.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "uhd/screen.hpp"
#include "core/save_file.hpp"
#include "platform/ps5/system.hpp"
#include "uhd/accent_palette.hpp"
#include "uhd/dot_icons.hpp"
#include "third_party/stb/image_write.hpp"
#include "third_party/stb/stb_image.h"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <sys/stat.h>

namespace uhd
{
using namespace hui;

namespace
{
const gfx::Color ink = gfx::Color::rgb(0xffffff), muted = gfx::Color::rgb(0x999999);

// Create a directory and every missing parent. Returns true if it exists after.
bool make_dirs(const std::string &path)
{
    if (path.empty())
        return false;
    std::string partial;
    for (size_t i = 0; i <= path.size(); ++i)
    {
        if (i == path.size() || path[i] == '/')
        {
            if (!partial.empty() && partial != "/")
                if (mkdir(partial.c_str(), 0777) != 0 && errno != EEXIST)
                    return false;
        }
        if (i < path.size())
            partial += path[i];
    }
    struct stat st{};
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

float centered_baseline(const gfx::Font &font, std::string_view text, float size, float center)
{
    std::vector<gfx::GlyphQuad> glyphs;
    font.layout(text, 0, 0, size, gfx::Align::left, glyphs);
    if (glyphs.empty())
        return center;
    float top = glyphs.front().y0, bottom = glyphs.front().y1;
    for (const auto &g : glyphs)
    {
        top = std::min(top, g.y0);
        bottom = std::max(bottom, g.y1);
    }
    return center - (top + bottom) * .5f;
}

const char *kind_label(media::DiscKind kind)
{
    switch (kind)
    {
    case media::DiscKind::dvd: return "DVD";
    case media::DiscKind::bluray: return "Blu-ray";
    case media::DiscKind::uhd: return "4K Ultra HD Blu-ray";
    }
    return "";
}

std::string streams_summary(const media::Title &t)
{
    std::string text = t.video;
    if (!t.chapters.empty())
        text += (text.empty() ? "" : "  ·  ") + std::to_string(t.chapters.size()) +
                (t.chapters.size() == 1 ? " chapter" : " chapters");
    std::vector<std::string> langs;
    for (const auto &a : t.audio)
    {
        const auto label = media::language_label(a.language);
        if (std::find(langs.begin(), langs.end(), label) == langs.end() && langs.size() < 4)
            langs.push_back(label);
    }
    if (!langs.empty())
    {
        text += "  ·  ";
        for (size_t i = 0; i < langs.size(); ++i)
            text += (i ? ", " : "") + langs[i];
    }
    return text;
}

bool file_exists(const std::string &path)
{
    struct stat st
    {
    };
    return !path.empty() && stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}
} // namespace

Screen::Screen(Paths &paths, Settings &settings, DiscManager &discs, media::DiscStore &store, media::Engine &engine)
    : paths_(paths), settings_(settings), discs_(discs), store_(store), engine_(engine)
{
}

Screen::~Screen()
{
    if (worker_.joinable())
        worker_.join();
    if (graphics_tex_)
        glDeleteTextures(1, &graphics_tex_);
    if (subs_tex_)
        glDeleteTextures(1, &subs_tex_);
    for (auto &t : thumbs_)
        if (t.tex)
            glDeleteTextures(1, &t.tex);
    for (auto &r : recents_)
        if (r.tex)
            glDeleteTextures(1, &r.tex);
}

bool Screen::load_font(const std::string &path, gfx::Font &font, ui::FontRef &ref)
{
    std::string bytes;
    if (!save::read_file(path, &bytes) || !font.load(bytes))
        return false;
    ref = {&font, renderer_.batch().create_font_texture(font)};
    return true;
}

ui::GlyphStyle Screen::dot_style() const
{
    auto style = ui::GlyphStyle::dots();
    style.label = accent_;
    return style;
}

void Screen::apply_accent(unsigned index)
{
    settings_.accent = std::min(index, unsigned(accent_colors.size() - 1));
    accent_ = gfx::Color::rgb(accent_colors[settings_.accent].rgb);
    theme_.primary = theme_.accent = theme_.focus = accent_;
    titles_.style.theme = actions_.style.theme = settings_form_.style.theme = panel_.style.theme = style_.style.theme =
        results_.style.theme = files_.style.theme = keyboard_.style.theme = theme_;
}

bool Screen::init()
{
    if (!renderer_.init() || !video_.init())
        return false;
    const std::string &assets = paths_.assets;
    ui::FontRef regular, display;
    if (!load_font(assets + "/fonts/inter-regular.huifont", regular_, regular) ||
        !load_font(assets + "/fonts/doto-semibold.huifont", doto_, display))
        return false;
    doto_.add_fallback(&regular_, regular.texture);
    fonts_.regular = fonts_.semibold = fonts_.display = fonts_.mono = fonts_.pixel = fonts_.hand = display;

    theme_ = ui::themes().front();
    theme_.page = gfx::Color::rgb(0x000000);
    theme_.surface = gfx::Color::rgb(0x111111);
    theme_.surface_high = gfx::Color::rgb(0x222222);
    theme_.text = ink;
    theme_.text_muted = muted;
    theme_.on_primary = gfx::Color::rgb(0xffffff);
    theme_.secondary = gfx::Color::rgb(0x191919);
    theme_.on_secondary = ink;
    theme_.outline = gfx::Color::rgb(0x333333);
    theme_.style = ui::SurfaceStyle::flat;
    theme_.radius = 16;

    // ---- disc page: actions and the title list ----
    actions_.style.sounds.rumble = 0;
    actions_.style.height = 76;
    actions_.style.gap = 20;
    actions_.style.icon_width = 52;
    actions_.set_bounds({902, 222, 900, 76});
    actions_.set_items({{""}, {""}, {""}, {""}, {""}});
    actions_.icon = [this](ui::Canvas &canvas, const gfx::Rect &box, const ui::GroupItem &, int index,
                           gfx::Color color, float focus) {
        const DotIcon symbols[] = {DotIcon::play, DotIcon::menu, DotIcon::subtitles, DotIcon::settings, DotIcon::eject};
        draw_icon(canvas.list, box, symbols[index], gfx::mix(color, accent_, focus * .6f));
    };
    actions_.set_focus(0);

    titles_.style.row_height = 86;
    titles_.style.gap = 6;
    titles_.style.leading_width = 68;
    titles_.style.subtitle_size = 19;
    titles_.style.title_size = 27;
    titles_.style.highlight.kind = ui::HighlightKind::bar;
    titles_.style.highlight.bar_fill = 0;
    titles_.style.highlight.thickness = 3;
    titles_.style.dividers = true;
    titles_.style.sounds.rumble = 0;
    titles_.set_bounds({902, 340, 900, 600});
    titles_.leading = [this](ui::Canvas &canvas, const gfx::Rect &row, const ui::ListItem &item, int, float) {
        char number[16];
        std::snprintf(number, sizeof(number), "%02d", item.tag % 100);
        ui::text(canvas.list, canvas.fonts.display, number, row.x + 24,
                 centered_baseline(*canvas.fonts.display.font, number, 26, row.cy()), 26, accent_);
    };
    titles_.trailing = [this](ui::Canvas &canvas, const gfx::Rect &row, const ui::ListItem &item, int, float) {
        float right = row.x + row.w - 26;
        ui::text(canvas.list, canvas.fonts.display, item.value, right,
                 centered_baseline(*canvas.fonts.display.font, item.value, 24, row.cy()), 24, muted,
                 gfx::Align::right);
        if (!item.badge.empty())
        {
            right -= doto_.measure(item.value, 24) + 24;
            ui::text(canvas.list, canvas.fonts.display, item.badge, right,
                     centered_baseline(*canvas.fonts.display.font, item.badge, 20, row.cy()), 20, accent_,
                     gfx::Align::right);
        }
    };
    results_.style = titles_.style;
    results_.style.leading_width = 92;
    results_.set_bounds({96, 300, 1728, 640});
    results_.leading = [this](ui::Canvas &canvas, const gfx::Rect &row, const ui::ListItem &item, int, float) {
        ui::text(canvas.list, canvas.fonts.display, item.badge, row.x + 26,
                 centered_baseline(*canvas.fonts.display.font, item.badge, 24, row.cy()), 24, accent_);
    };
    results_.trailing = [](ui::Canvas &canvas, const gfx::Rect &row, const ui::ListItem &item, int, float) {
        ui::text(canvas.list, canvas.fonts.display, item.value, row.x + row.w - 26,
                 centered_baseline(*canvas.fonts.display.font, item.value, 22, row.cy()), 22, muted, gfx::Align::right);
    };
    files_.style = titles_.style;
    files_.style.row_height = 70;
    files_.style.leading_width = 76;
    files_.set_bounds({96, 260, 1728, 680});
    files_.leading = [this](ui::Canvas &canvas, const gfx::Rect &row, const ui::ListItem &item, int, float) {
        draw_icon(canvas.list, {row.x + 22, row.cy() - 16, 32, 32}, item.chevron ? DotIcon::folder : DotIcon::subtitles,
                  item.chevron ? muted : accent_);
    };
    files_.trailing = titles_.trailing;

    // ---- forms ----
    ui::FormStyle form;
    form.row_height = 78;
    form.gap = 6;
    form.header_height = 38;
    form.label_size = 25;
    form.value_size = 24;
    form.number_width = 150;
    form.header_size = 20;
    form.sounds.rumble = 0;
    form.toggle_text = false;
    form.focus_values = true;
    form.label_ratio = .5f;
    form.description_inline = false;
    form.entrance_step = 0;
    form.on_page = false;
    form.control_width = 342;
    form.highlight.kind = ui::HighlightKind::ring;
    settings_form_.style = panel_.style = style_.style = form;
    settings_form_.set_bounds({1034, 186, 758, 732});
    panel_.set_bounds({1034, 186, 758, 732});
    style_.set_bounds({96, 186, 800, 760});

    keyboard_.style.sounds.rumble = 0;
    keyboard_.set_bounds({360, 560, 1200, 420});
    keyboard_.on_text = [this](std::string_view t) { text_ += t; };
    keyboard_.on_backspace = [this] {
        // Remove one UTF-8 code point.
        while (!text_.empty())
        {
            const unsigned char c = static_cast<unsigned char>(text_.back());
            text_.pop_back();
            if ((c & 0xc0) != 0x80)
                break;
        }
    };
    keyboard_.on_done = [this] { finish_text(); };

    apply_accent(settings_.accent);

    // ---- subtitles ----
    mkdir(paths_.cache.c_str(), 0700);
    std::vector<std::string> font_dirs = {assets + "/subtitle-fonts", paths_.fonts};
    subtitles_.init(font_dirs, paths_.cache);
    subtitles_.set_style(settings_.subtitle_style);
    preview_subtitles_.init(font_dirs, paths_.cache);
    {
        const std::string sample = paths_.cache + "/style-preview.srt";
        FILE *f = std::fopen(sample.c_str(), "wb");
        if (f)
        {
            std::fputs("1\n00:00:00,000 --> 01:00:00,000\n"
                       "\xd9\x83\xd9\x8a\xd9\x81 \xd8\xad\xd8\xa7\xd9\x84\xd9\x83\xd8\x9f \xd9\x87\xd8\xb0\xd9\x87 "
                       "\xd8\xaa\xd8\xb1\xd8\xac\xd9\x85\xd8\xa9 \xd8\xb9\xd8\xb1\xd8\xa8\xd9\x8a\xd8\xa9.\n"
                       "The quick brown fox jumps over the lazy dog.\n\n",
                       f);
            std::fclose(f);
        }
        std::string error;
        preview_subtitles_.load(sample, subs::Encoding::utf8, "ar", error);
        preview_subtitles_.set_style(settings_.subtitle_style);
    }
    build_settings();
    build_style();
    return true;
}

// ===================== playback =====================
void Screen::play(Request request)
{
    pending_ = request;
    pending_valid_ = true;
    opening_ = true;
    playing_ = false;
    page_ = Page::player;
    osd_ = 1;
    idle_ = 0;
    graphics_ = {};
    external_on_ = false;
    // Re-select the tracks last used with this disc, once the title opens.
    // Only for a disc with history, so a first play keeps the disc defaults.
    const auto stored = store_.get(disc_.id);
    const bool remembered = stored.last_played > 0 && !request.menu;
    want_audio_ = remembered ? stored.audio : -1;
    want_subtitle_ = remembered ? stored.subtitle : -3;
    tracks_applied_ = false;
    // Fresh thumbnails and poster for this playback.
    for (auto &t : thumbs_)
        t.used = false;
    thumb_title_ = -1;
    last_chapter_ = 0;
    poster_saved_ = false;
    if (!request.menu && request.at > 0)
    {
        toast_ = "Resuming from " + media::format_time(request.at, request.at >= 3600 * 90000);
        toast_time_ = 4;
    }
    discs_.prepare();
}

void Screen::start_pending()
{
    if (!pending_valid_)
        return;
    auto source = discs_.take_source();
    if (!source)
    {
        if (!discs_.preparing() && disc_.state == DriveState::ready)
            discs_.prepare();
        return;
    }
    pending_valid_ = false;
    engine_.start(std::move(source));
    engine_.set_audio_delay(settings_.audio_delay_ms);
    engine_.set_deinterlace(settings_.deinterlace);
    if (pending_.menu)
        engine_.start_menu();
    else
        engine_.play_title(pending_.title, pending_.at);
    playing_ = true;
    opening_ = false;
    video_.clear();
    // A subtitle file used with this disc before comes back with it.
    const auto stored = store_.get(disc_.id);
    subtitle_delay_ms_ = stored.subtitle_delay_ms;
    std::string error;
    if (file_exists(stored.external_subtitle) && load_subtitle(stored.external_subtitle, error))
        external_on_ = true;
    panel_signature_ = -1;
}

void Screen::stop_playback()
{
    if (engine_.running())
    {
        const auto s = engine_.snapshot();
        auto stored = store_.get(disc_.id);
        if (!s.menu_mode && s.duration > 0 && s.position > 60 * media::ticks_per_second &&
            s.position < s.duration - 120 * media::ticks_per_second)
        {
            stored.resume = s.position;
            stored.resume_title = s.title;
            stored.duration = s.duration;
        }
        else
            stored.resume = 0;
        stored.subtitle_delay_ms = subtitle_delay_ms_;
        // Remember the chosen tracks for next time.
        if (s.audio_id >= 0)
            stored.audio = s.audio_id;
        stored.subtitle = external_on_ ? -1 : s.subtitle_id;
        // Recent-discs bookkeeping.
        stored.name = disc_.search_name.empty() ? disc_.name : disc_.search_name;
        stored.kind = int(disc_.kind);
        stored.last_played = int64_t(std::time(nullptr));
        store_.put(disc_.id, stored);
        engine_.stop();
    }
    for (auto &t : thumbs_)
    {
        if (t.tex)
            glDeleteTextures(1, &t.tex);
        t = {};
    }
    recents_loaded_ = false;
    playing_ = opening_ = pending_valid_ = false;
    video_.clear();
    subtitles_.unload();
    external_on_ = false;
    graphics_ = {};
    page_ = Page::home;
    if (disc_.state == DriveState::ready)
        discs_.prepare();
}

void Screen::apply_stored_tracks()
{
    if (tracks_applied_ || !playing_)
        return;
    if (snap_.state == media::State::opening || snap_.menu_mode)
        return;
    if (snap_.audio.empty() && snap_.subtitles.empty())
        return; // streams not known yet
    if (want_audio_ >= 0)
        for (const auto &a : snap_.audio)
            if (a.id == want_audio_ && a.id != snap_.audio_id)
            {
                engine_.select_audio(want_audio_);
                break;
            }
    if (!external_on_ && want_subtitle_ != -3)
    {
        if (want_subtitle_ < 0)
            engine_.select_subtitle(-1);
        else
            for (const auto &s : snap_.subtitles)
                if (s.id == want_subtitle_)
                {
                    engine_.select_subtitle(want_subtitle_);
                    break;
                }
    }
    tracks_applied_ = true;
    panel_signature_ = -1;
}

void Screen::nudge_subtitle_delay(int ms, ui::Feedback &feedback)
{
    if (!external_on_ || !subtitles_.loaded())
    {
        toast_ = "Load an external subtitle to adjust its timing";
        toast_time_ = 3;
        feedback.play(audio::Cue::back);
        return;
    }
    subtitle_delay_ms_ = std::clamp<int64_t>(subtitle_delay_ms_ + ms, -60000, 60000);
    char text[48];
    std::snprintf(text, sizeof(text), "Subtitles %+.1f s", double(subtitle_delay_ms_) / 1000.0);
    toast_ = text;
    toast_time_ = 2;
    panel_signature_ = -1;
    feedback.play(audio::Cue::focus);
}

std::string Screen::capture_dir(const char *kind) const
{
    // Prefer a USB root so the user can pull files off easily; else app data.
    for (const auto &root : paths_.usb_roots())
    {
        const std::string dir = root + "/UHD Player/" + kind;
        if (make_dirs(dir))
            return dir;
    }
    const std::string dir = paths_.data + "/" + kind;
    return make_dirs(dir) ? dir : paths_.data;
}

void Screen::save_screenshot()
{
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!video_.capture(rgba, w, h))
    {
        toast_ = "Nothing to capture yet";
        toast_time_ = 3;
        return;
    }
    const std::string base = disc_.search_name.empty() ? "screenshot" : disc_.search_name;
    std::string safe;
    for (char c : base)
        safe += (std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' || c == '_') ? c : '_';
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm);
    const std::string path = capture_dir("Screenshots") + "/" + safe + " " + stamp + ".png";
    if (img::write_png(path, w, h, rgba))
    {
        const auto slash = path.find("/UHD Player/");
        toast_ = "Saved " + (slash == std::string::npos ? path : path.substr(slash + 1));
    }
    else
        toast_ = "Could not save the screenshot";
    toast_time_ = 4;
}

// Downscale an RGBA image to at most max_w wide with a simple box filter.
static std::vector<uint8_t> downscale_rgba(const std::vector<uint8_t> &src, int sw, int sh, int max_w,
                                           int &dw, int &dh)
{
    dw = std::min(max_w, sw);
    dh = sw > 0 ? std::max(1, int(int64_t(sh) * dw / sw)) : 1;
    std::vector<uint8_t> out(size_t(dw) * size_t(dh) * 4);
    for (int y = 0; y < dh; ++y)
    {
        const int sy0 = int(int64_t(y) * sh / dh), sy1 = std::max(sy0 + 1, int(int64_t(y + 1) * sh / dh));
        for (int x = 0; x < dw; ++x)
        {
            const int sx0 = int(int64_t(x) * sw / dw), sx1 = std::max(sx0 + 1, int(int64_t(x + 1) * sw / dw));
            uint32_t r = 0, g = 0, b = 0, a = 0, n = 0;
            for (int sy = sy0; sy < sy1; ++sy)
                for (int sx = sx0; sx < sx1; ++sx)
                {
                    const uint8_t *p = &src[(size_t(sy) * sw + sx) * 4];
                    r += p[0]; g += p[1]; b += p[2]; a += p[3]; ++n;
                }
            uint8_t *o = &out[(size_t(y) * dw + x) * 4];
            o[0] = uint8_t(r / n); o[1] = uint8_t(g / n); o[2] = uint8_t(b / n); o[3] = uint8_t(a / n);
        }
    }
    return out;
}

void Screen::capture_thumbnail(bool force)
{
    if (!playing_ || snap_.menu_mode || snap_.duration <= 0 || snap_.position < 0)
        return;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!video_.capture(rgba, w, h))
        return;
    int tw = 0, th = 0;
    auto thumb = downscale_rgba(rgba, w, h, 320, tw, th);
    const int bucket = int(std::clamp<int64_t>(snap_.position * int64_t(thumbs_.size()) / snap_.duration, 0,
                                               int64_t(thumbs_.size()) - 1));
    Thumb &slot = thumbs_[size_t(bucket)];
    if (slot.used && !force)
        return;
    if (!slot.tex)
        glGenTextures(1, &slot.tex);
    glBindTexture(GL_TEXTURE_2D, slot.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, thumb.data());
    slot.w = tw;
    slot.h = th;
    slot.at = snap_.position;
    slot.used = true;
    if (!poster_saved_)
        save_poster();
}

void Screen::save_poster()
{
    if (poster_saved_ || disc_.id.empty())
        return;
    std::vector<uint8_t> rgba;
    int w = 0, h = 0;
    if (!video_.capture(rgba, w, h))
        return;
    int tw = 0, th = 0;
    auto small = downscale_rgba(rgba, w, h, 480, tw, th);
    const std::string dir = paths_.data + "/posters";
    if (!make_dirs(dir))
        return;
    if (img::write_png(dir + "/" + disc_.id + ".png", tw, th, small))
        poster_saved_ = true;
}

void Screen::load_recents()
{
    for (auto &r : recents_)
        if (r.tex)
            glDeleteTextures(1, &r.tex);
    recents_.clear();
    for (const auto &[id, s] : store_.recent(6))
    {
        Recent r;
        r.id = id;
        r.name = s.name.empty() ? kind_label(media::DiscKind(s.kind)) : s.name;
        r.kind = s.kind;
        r.resume = s.resume;
        r.duration = s.duration;
        const std::string poster = paths_.data + "/posters/" + id + ".png";
        int w = 0, h = 0, channels = 0;
        if (unsigned char *pixels = stbi_load(poster.c_str(), &w, &h, &channels, 4))
        {
            glGenTextures(1, &r.tex);
            glBindTexture(GL_TEXTURE_2D, r.tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
            r.w = w;
            r.h = h;
            stbi_image_free(pixels);
        }
        recents_.push_back(std::move(r));
    }
    recents_loaded_ = true;
}

void Screen::refresh_titles()
{
    std::vector<ui::ListItem> items;
    for (const auto &t : disc_.titles)
    {
        ui::ListItem item;
        item.tag = t.number;
        item.title = t.main ? "Main feature" : "Title " + std::to_string(t.number);
        item.subtitle = streams_summary(t);
        item.value = media::format_time(t.duration, true);
        item.badge = t.main ? "MAIN" : "";
        items.push_back(item);
    }
    titles_.set_items(std::move(items));
    const auto main = std::find_if(disc_.titles.begin(), disc_.titles.end(), [](const auto &t) { return t.main; });
    titles_.set_focus(main == disc_.titles.end() ? 0 : int(main - disc_.titles.begin()));
}

void Screen::refresh_disc()
{
    const DiscInfo next = discs_.info();
    if (next.revision == disc_revision_)
        return;
    const bool changed_disc = next.id != disc_.id || next.state != DriveState::ready;
    if (changed_disc && (playing_ || opening_) && next.state != DriveState::ready)
        stop_playback();
    const bool newly_ready = next.state == DriveState::ready && (disc_.state != DriveState::ready || next.id != disc_.id);
    disc_ = next;
    disc_revision_ = next.revision;
    refresh_titles();
    build_settings();
    if (newly_ready && settings_.autoplay && page_ == Page::home)
    {
        Request r;
        r.menu = settings_.use_menus && disc_.menu_available;
        const auto main = std::find_if(disc_.titles.begin(), disc_.titles.end(), [](const auto &t) { return t.main; });
        r.title = main == disc_.titles.end() ? 1 : main->number;
        play(r);
    }
}

// ===================== input =====================
void Screen::handle(const InputFrame &input, ui::Feedback &feedback)
{
    const bool any = input.pressed || input.nav != Direction::none || std::abs(input.stick2_y) > .1f;
    if (any)
    {
        idle_ = 0;
        osd_ = 1;
    }
    // Right stick: volume, everywhere.
    if (std::isfinite(input.stick2_y) && std::abs(input.stick2_y) > .25f)
    {
        const float amount = std::copysign((std::abs(input.stick2_y) - .25f) / .75f, input.stick2_y);
        settings_.volume = std::clamp(settings_.volume - amount * .35f * std::min(last_dt_, .05f), 0.f, 1.f);
        volume_feedback_ = 1.8f;
    }
    if (keyboard_open_)
    {
        if (input.is_pressed(Action::back))
        {
            keyboard_open_ = false;
            feedback.play(audio::Cue::back);
            return;
        }
        keyboard_.handle(input, feedback);
        return;
    }
    if (settings_open_)
    {
        handle_settings(input, feedback);
        return;
    }
    if (panel_open_)
    {
        handle_panel(input, feedback);
        return;
    }
    switch (page_)
    {
    case Page::home: handle_home(input, feedback); break;
    case Page::player: handle_player(input, feedback); break;
    case Page::search: handle_search(input, feedback); break;
    case Page::files: handle_files(input, feedback); break;
    case Page::style: handle_style(input, feedback); break;
    }
}

void Screen::handle_home(const InputFrame &input, ui::Feedback &feedback)
{
    if (input.is_pressed(Action::menu))
    {
        open_settings(true);
        feedback.play(audio::Cue::modal_open);
        return;
    }
    if (input.is_pressed(Action::north))
    {
        stop_playback();
        discs_.eject();
        feedback.play(audio::Cue::back);
        return;
    }
    const bool ready = disc_.state == DriveState::ready;
    if (input.is_pressed(Action::west) && ready && disc_.menu_available)
    {
        play({true, 0, 0});
        feedback.play(audio::Cue::launch);
        return;
    }
    if (input.is_pressed(Action::back) && input.is_held(Action::menu))
    {
        quit_ = true;
        return;
    }
    if (!list_focus_)
    {
        if (input.nav == Direction::down && ready && !disc_.titles.empty())
        {
            list_focus_ = true;
            actions_.set_active(false);
            titles_.set_active(true);
            feedback.play(audio::Cue::focus);
            return;
        }
        const auto event = actions_.handle(input, feedback);
        if (event != ui::Event::activated)
            return;
        switch (actions_.focus())
        {
        case 0: // play: the menu, or the main feature with resume
            if (!ready)
                break;
            {
                Request r;
                r.menu = settings_.use_menus && disc_.menu_available;
                const auto main = std::find_if(disc_.titles.begin(), disc_.titles.end(), [](const auto &t) { return t.main; });
                r.title = main == disc_.titles.end() ? (disc_.titles.empty() ? 1 : disc_.titles.front().number) : main->number;
                const auto stored = store_.get(disc_.id);
                if (!r.menu && stored.resume > 0 && stored.resume_title == r.title)
                    r.at = stored.resume;
                play(r);
            }
            break;
        case 1:
            if (ready && disc_.menu_available)
                play({true, 0, 0});
            else if (ready)
            {
                toast_ = disc_.menu_status.empty() ? "This disc has no menu" : disc_.menu_status;
                toast_time_ = 6;
            }
            break;
        case 2:
            return_page_ = Page::home;
            page_ = Page::style;
            build_style();
            break;
        case 3:
            open_settings(true);
            break;
        case 4:
            stop_playback();
            discs_.eject();
            break;
        }
        return;
    }
    if (input.nav == Direction::up && titles_.focus() == 0)
    {
        list_focus_ = false;
        titles_.set_active(false);
        actions_.set_active(true);
        feedback.play(audio::Cue::focus);
        return;
    }
    if (titles_.handle(input, feedback) == ui::Event::activated && !titles_.items().empty())
    {
        Request r;
        r.title = titles_.items()[size_t(titles_.focus())].tag;
        const auto stored = store_.get(disc_.id);
        if (stored.resume > 0 && stored.resume_title == r.title)
            r.at = stored.resume;
        play(r);
    }
}

void Screen::handle_player(const InputFrame &input, ui::Feedback &feedback)
{
    if (input.is_pressed(Action::menu))
    {
        open_settings(true);
        feedback.play(audio::Cue::modal_open);
        return;
    }
    if (input.is_pressed(Action::back))
    {
        stop_playback();
        feedback.play(audio::Cue::back);
        return;
    }
    if (!playing_)
        return;
    const bool menu = snap_.in_menu || (snap_.menu_mode && snap_.state == media::State::still);
    if (input.is_pressed(Action::north))
    {
        open_panel(true);
        feedback.play(audio::Cue::modal_open);
        return;
    }
    if (input.is_pressed(Action::west))
    {
        // The disc's menu: the title menu on DVD, the pop-up menu on BD.
        if (snap_.menu_mode)
            engine_.key(disc_.kind == media::DiscKind::dvd ? media::Key::menu : media::Key::popup);
        else if (disc_.menu_available)
        {
            stop_playback();
            play({true, 0, 0});
        }
        feedback.play(audio::Cue::select);
        return;
    }
    if (menu || (snap_.menu_mode && snap_.in_menu))
    {
        switch (input.nav)
        {
        case Direction::up: engine_.key(media::Key::up); break;
        case Direction::down: engine_.key(media::Key::down); break;
        case Direction::left: engine_.key(media::Key::left); break;
        case Direction::right: engine_.key(media::Key::right); break;
        default: break;
        }
        if (input.nav != Direction::none)
            feedback.play(audio::Cue::focus);
        if (input.is_pressed(Action::confirm))
        {
            engine_.key(media::Key::enter);
            feedback.play(audio::Cue::select);
        }
        return;
    }
    if (input.is_pressed(Action::confirm) || input.is_pressed(Action::touch))
    {
        engine_.toggle_pause();
        feedback.play(audio::Cue::select);
    }
    if (input.is_pressed(Action::page_prev))
        engine_.chapter_step(-1);
    if (input.is_pressed(Action::page_next))
        engine_.chapter_step(1);
    if (input.is_pressed(Action::l3))
        nudge_subtitle_delay(-100, feedback);
    if (input.is_pressed(Action::r3))
        nudge_subtitle_delay(+100, feedback);
    if (input.is_pressed(Action::jump_prev))
        engine_.seek_relative(-10 * media::ticks_per_second);
    if (input.is_pressed(Action::jump_next))
        engine_.seek_relative(30 * media::ticks_per_second);
    if (input.nav == Direction::left && !input.nav_from_stick)
        engine_.seek_relative(-60 * media::ticks_per_second);
    if (input.nav == Direction::right && !input.nav_from_stick)
        engine_.seek_relative(60 * media::ticks_per_second);
    if (input.nav == Direction::up && !input.nav_from_stick)
        engine_.seek_relative(5 * 60 * media::ticks_per_second);
    if (input.nav == Direction::down && !input.nav_from_stick)
        engine_.seek_relative(-5 * 60 * media::ticks_per_second);
}

// ===================== update =====================
void Screen::update(float dt)
{
    last_dt_ = dt;
    time_ += dt;
    idle_ += dt;
    volume_feedback_ = std::max(0.f, volume_feedback_ - dt);
    toast_time_ = std::max(0.f, toast_time_ - dt);
    refresh_disc();
    start_pending();
    if (playing_)
    {
        snap_ = engine_.snapshot();
        apply_stored_tracks();
        // Capture preview thumbnails: periodically, and once per new chapter.
        if (snap_.state == media::State::playing && !snap_.menu_mode)
        {
            thumb_timer_ += dt;
            const bool new_chapter = snap_.chapter > 0 && snap_.chapter != last_chapter_;
            if (new_chapter || thumb_timer_ >= 6.f)
            {
                capture_thumbnail(new_chapter);
                thumb_timer_ = 0;
                last_chapter_ = snap_.chapter;
            }
        }
    }
    const bool hold_osd = !playing_ || snap_.state == media::State::paused || snap_.state == media::State::opening ||
                          snap_.state == media::State::error || snap_.state == media::State::ended;
    if (!hold_osd && idle_ > 4.f)
        osd_ = std::max(0.f, osd_ - dt * 3);
    else if (hold_osd)
        osd_ = std::min(1.f, osd_ + dt * 4);
    if (playing_ && snap_.state == media::State::ended && !snap_.menu_mode)
        stop_playback();
    drawer_.target = (settings_open_ || panel_open_) ? 1.f : 0.f;
    if (settings_.reduced_motion)
        drawer_.snap(drawer_.target);
    else
        drawer_.update(dt, 16);
    const float target_speed = disc_.state == DriveState::ready ? 0.35f : disc_.state == DriveState::loading ? 1.4f : 0.f;
    spin_speed_ += (target_speed - spin_speed_) * std::min(1.f, dt * 2);
    if (!settings_.reduced_motion)
        spin_ += spin_speed_ * dt;
    actions_.update(dt);
    titles_.update(dt);
    settings_form_.update(dt);
    panel_.update(dt);
    style_.update(dt);
    results_.update(dt);
    files_.update(dt);
    keyboard_.update(dt);
    if (panel_open_)
        build_panel();
    // Finished downloads are loaded here, on the render thread.
    std::string downloaded;
    {
        std::lock_guard lock(search_->mutex);
        if (search_->revision != search_revision_)
        {
            search_revision_ = search_->revision;
            std::vector<ui::ListItem> items;
            for (const auto &r : search_->results)
            {
                ui::ListItem item;
                item.title = r.title;
                item.subtitle = media::language_label(r.language) + (r.detail.empty() ? "" : "  ·  " + r.detail);
                item.badge = ui::upper(r.language.empty() ? "--" : r.language);
                item.value = subs::provider_name(r.provider);
                items.push_back(item);
            }
            results_.set_items(std::move(items));
            results_.set_focus(0);
        }
        downloaded.swap(search_->downloaded);
        if (!search_->token.empty())
        {
            settings_.accounts.opensubtitles_token = search_->token;
            settings_.accounts.opensubtitles_base = search_->base;
        }
    }
    if (!downloaded.empty())
    {
        std::string error;
        if (load_subtitle(downloaded, error))
        {
            page_ = playing_ || opening_ ? Page::player : Page::home;
            toast_ = "Subtitles loaded";
        }
        else
            toast_ = error;
        toast_time_ = 4;
    }
}

bool Screen::load_subtitle(const std::string &path, std::string &error)
{
    std::string file = path;
    const std::string lower_path = [&] {
        std::string l = path;
        for (auto &c : l)
            c = char(std::tolower(static_cast<unsigned char>(c)));
        return l;
    }();
    if (lower_path.size() > 4 && (lower_path.ends_with(".zip") || lower_path.ends_with(".rar")))
    {
        file = subs::extract_archive(path, paths_.subtitles, settings_.search_languages.empty() ? "" : settings_.search_languages.front(), error);
        if (file.empty())
            return false;
    }
    const std::string language = settings_.search_languages.empty() ? settings_.languages.subtitle : settings_.search_languages.front();
    if (!subtitles_.load(file, subs::Encoding(settings_.subtitle_encoding), language, error))
        return false;
    subtitles_.set_style(settings_.subtitle_style);
    external_on_ = true;
    if (playing_)
        engine_.select_subtitle(-1); // one subtitle at a time
    auto stored = store_.get(disc_.id);
    stored.external_subtitle = file;
    store_.put(disc_.id, stored);
    panel_signature_ = -1;
    return true;
}

GLuint Screen::upload_argb(GLuint texture, int &tw, int &th, const std::vector<uint32_t> &argb, int w, int h)
{
    if (w <= 0 || h <= 0 || argb.size() < size_t(w) * h)
        return texture;
    if (!texture)
        glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    if (tw != w || th != h)
    {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, argb.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        tw = w;
        th = h;
    }
    else
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, argb.data());
    return texture;
}

// ===================== drawing =====================
void Screen::draw_header(gfx::DrawList &list, const std::string &title, const std::string &clock)
{
    ui::text(list, fonts_.display, title, 96, 130, 56, ink);
    ui::text(list, fonts_.display, clock, 1824, 130, 56, ink, gfx::Align::right);
}

void Screen::draw_disc(gfx::DrawList &list, float cx, float cy, float r)
{
    // A blue data side: concentric bands with two slow sheens, a clear hub.
    const bool present = disc_.state == DriveState::ready || disc_.state == DriveState::loading;
    const float alpha = present ? 1.f : .35f;
    list.glow({cx - r, cy - r, r * 2, r * 2}, r, r * .25f, gfx::Color::rgb(0x1d4ed8, .22f * alpha));
    list.circle(cx, cy, r, gfx::Color::rgb(0x0b1b3d, alpha));
    for (int band = 0; band < 26; ++band)
    {
        const float t = float(band) / 25.f;
        const float rr = r * (0.38f + 0.6f * t);
        const float wave = .5f + .5f * std::sin(t * 9.f + 1.3f);
        const auto color = gfx::mix(gfx::Color::rgb(0x1e40af, alpha), gfx::Color::rgb(0x60a5fa, alpha), wave);
        list.ring(cx, cy, rr, r * .018f, gfx::Color{color.r, color.g, color.b, (.35f + .35f * wave) * alpha});
    }
    for (int sheen = 0; sheen < 2; ++sheen)
    {
        const float start = spin_ + float(sheen) * 3.14159f;
        list.arc(cx, cy, r * .69f, r * .58f, start, .55f, gfx::Color::rgb(0xbfdbfe, .16f * alpha), false);
        list.arc(cx, cy, r * .69f, r * .58f, start + .08f, .22f, gfx::Color::rgb(0xe0f2fe, .20f * alpha), false);
    }
    list.ring(cx, cy, r - 1.5f, 3, gfx::Color::rgb(0x93c5fd, .55f * alpha));
    list.circle(cx, cy, r * .34f, gfx::Color::rgb(0x111827, alpha));
    list.ring(cx, cy, r * .33f, 2, gfx::Color::rgb(0x6b7280, .7f * alpha));
    list.circle(cx, cy, r * .22f, gfx::Color::rgb(0x9ca3af, .30f * alpha));
    list.circle(cx, cy, r * .085f, gfx::Color::rgb(0x000000));
}

void Screen::draw_home(const std::string &clock)
{
    auto &list = page_list_;
    draw_header(list, "UHD Player", clock);
    draw_disc(list, 450, 470, 262);
    const bool ready = disc_.state == DriveState::ready;
    std::string name = ready ? (disc_.name.empty() ? kind_label(disc_.kind) : disc_.search_name) : "No disc";
    ui::text(list, fonts_.display, doto_.fit(name, 44, 730), 100, 820, 44, ink);
    if (ready)
    {
        std::string kind = kind_label(disc_.kind);
        ui::text(list, fonts_.display, doto_.fit(kind, 27, 730), 100, 866, 27, muted);
        std::string region;
        if (disc_.kind == media::DiscKind::dvd)
            region = "Region " + std::to_string(disc_.player_dvd_region);
        else
            region = std::string("Region ") + disc_.player_bluray_region;
        region += disc_.region_override ? " (set for this disc)" : " (auto)";
        int64_t longest = 0;
        for (const auto &t : disc_.titles)
            longest = std::max(longest, t.duration);
        const std::string details = region + "  ·  " + std::to_string(disc_.titles.size()) + " titles  ·  " +
                                    media::format_time(longest, true);
        ui::text(list, fonts_.display, doto_.fit(details, 23, 730), 100, 910, 23, ink);
    }
    else if (!disc_.drive.empty())
        ui::text(list, fonts_.display, doto_.fit(disc_.drive, 23, 730), 100, 866, 23, muted);

    ui::Canvas canvas{list, fonts_, 0, time_};
    actions_.draw(canvas);
    if (ready && !disc_.titles.empty())
    {
        ui::text(list, fonts_.display, "Titles", 928, 322, 22, muted);
        titles_.draw(canvas);
    }
    else
    {
        if (!recents_loaded_)
            load_recents();
        const std::string message = disc_.message.empty() ? "Insert a disc" : disc_.message;
        if (!recents_.empty() && disc_.state != DriveState::error && disc_.state != DriveState::loading)
        {
            draw_recents(list);
        }
        else
        {
            auto lines = doto_.wrap(message, 30, 860);
            float y = 435;
            for (const auto &line : lines)
            {
                ui::text(list, fonts_.display, line, 940, y, 30, disc_.state == DriveState::error ? ink : muted);
                y += 44;
            }
            if (disc_.state == DriveState::error)
                ui::text(list, fonts_.display, "Press Options for settings", 940, y + 20, 24, muted);
        }
    }
    if (ready && !disc_.menu_status.empty())
    {
        auto lines = doto_.wrap(disc_.menu_status, 19, 860);
        float y = 960 - 26 * float(lines.size() - 1);
        for (const auto &line : lines)
        {
            ui::text(list, fonts_.display, line, 928, y, 19, muted);
            y += 26;
        }
    }
    std::vector<ui::Hint> hints = {{ui::Button::cross, list_focus_ ? "Play title" : "Select"}};
    if (ready && disc_.menu_available)
        hints.push_back({ui::Button::square, "Disc menu"});
    hints.push_back({ui::Button::triangle, "Eject"});
    hints.push_back({ui::Button::options, "Settings"});
    ui::HintLayout layout;
    layout.size = 32;
    layout.text_size = 23;
    layout.cy = 1025;
    layout.item_gap = 32;
    ui::draw_hints(list, fonts_, dot_style(), hints.data(), int(hints.size()), 96, false, layout);
}

void Screen::draw_recents(gfx::DrawList &list)
{
    ui::text(list, fonts_.display, "Recently played", 928, 342, 22, muted);
    const float x = 928, w = 872, thumb_w = 160, thumb_h = 90, row_h = 104, gap = 12;
    float y = 372;
    for (const auto &r : recents_)
    {
        if (y + thumb_h > 980)
            break;
        list.bordered_rect({x, y, w, row_h - gap}, 10, gfx::Color::rgb(0xffffff, .05f), 1,
                           gfx::Color::rgb(0xffffff, .10f));
        const gfx::Rect thumb{x + 8, y + 7, thumb_w, thumb_h};
        if (r.tex)
            list.image(r.tex, thumb, gfx::kFullUv, {1, 1, 1, 1}, 6);
        else
        {
            list.rounded_rect(thumb, 6, gfx::Color::rgb(0x0b1b3d));
            draw_icon(list, {thumb.x + thumb_w / 2 - 16, thumb.y + thumb_h / 2 - 16, 32, 32}, DotIcon::play,
                      gfx::Color::rgb(0x6b7280));
        }
        const float tx = x + thumb_w + 28;
        ui::text(list, fonts_.display, doto_.fit(r.name, 28, w - thumb_w - 60), tx, y + 32, 28, ink);
        std::string meta = kind_label(media::DiscKind(r.kind));
        if (r.resume > 0)
            meta += "  ·  Resume at " + media::format_time(r.resume, r.resume >= 3600 * 90000);
        else if (r.duration > 0)
            meta += "  ·  " + media::format_time(r.duration, true);
        ui::text(list, fonts_.display, doto_.fit(meta, 21, w - thumb_w - 60), tx, y + 66, 21, muted);
        y += row_h;
    }
}

void Screen::draw_video(gfx::DrawList &list, int width, int height, gfx::Rect &rect)
{
    rect = {0, 0, 1920, 1080};
    if (!playing_)
        return;
    auto frame = engine_.frame();
    if (!frame)
        return;
    float x, y, w, h;
    video::VideoOut::fit(frame->aspect, float(width), float(height), x, y, w, h);
    const GLuint texture = video_.render(frame, int(std::lround(w)), int(std::lround(h)), settings_.tuning);
    const float sx = 1920.f / float(width), sy = 1080.f / float(height);
    rect = {x * sx, y * sy, w * sx, h * sy};
    if (texture)
        list.image(texture, rect, gfx::kFullUv, {1, 1, 1, 1});
}

void Screen::draw_player(int width, int height, const std::string &clock)
{
    auto &list = page_list_;
    gfx::Rect video_rect;
    draw_video(list, width, height, video_rect);

    // Disc graphics: menus, PGS and DVD subtitles, in picture coordinates.
    if (playing_ && engine_.graphics(graphics_, graphics_.revision))
        graphics_tex_ = upload_argb(graphics_tex_, graphics_w_, graphics_h_, graphics_.argb, graphics_.w, graphics_.h);
    if (playing_ && graphics_tex_ && graphics_.w > 0 && graphics_.canvas_w > 0)
    {
        const float kx = video_rect.w / float(graphics_.canvas_w), ky = video_rect.h / float(graphics_.canvas_h);
        list.image(graphics_tex_,
                   {video_rect.x + graphics_.x * kx, video_rect.y + graphics_.y * ky, graphics_.w * kx, graphics_.h * ky},
                   gfx::kFullUv, {1, 1, 1, 1});
    }
    // External subtitles, rendered by libass at the display's resolution.
    if (playing_ && external_on_ && subtitles_.loaded())
    {
        const int64_t now = engine_.clock();
        if (now != INT64_MIN &&
            subtitles_.render(now / 90 - subtitle_delay_ms_, width, height, subs_image_))
            subs_tex_ = upload_argb(subs_tex_, subs_w_, subs_h_, subs_image_.argb, subs_image_.w, subs_image_.h);
        if (subs_tex_ && subs_image_.w > 0)
        {
            const float sx = 1920.f / float(width), sy = 1080.f / float(height);
            list.image(subs_tex_, {subs_image_.x * sx, subs_image_.y * sy, subs_image_.w * sx, subs_image_.h * sy},
                       gfx::kFullUv, {1, 1, 1, 1});
        }
    }

    const bool menu = playing_ && snap_.in_menu;
    const std::string status = opening_ ? "Opening the disc…"
                               : snap_.state == media::State::opening && !snap_.in_menu ? "Loading…"
                               : snap_.state == media::State::error ? snap_.message
                                                                    : std::string();
    if (!status.empty())
    {
        auto lines = doto_.wrap(status, 32, 1300);
        float y = 540 - 22 * float(lines.size() - 1);
        for (const auto &line : lines)
        {
            ui::text(list, fonts_.display, line, 960, y, 32, ink, gfx::Align::center);
            y += 46;
        }
    }
    const float osd = menu ? std::min(osd_, .0f) : osd_;
    if (osd > .01f)
    {
        list.push_opacity(osd);
        list.gradient_rect({0, 0, 1920, 240}, 0, {0, 0, 0, .75f}, {0, 0, 0, 0});
        list.gradient_rect({0, 760, 1920, 320}, 0, {0, 0, 0, 0}, {0, 0, 0, .85f});
        const std::string name = disc_.search_name.empty() ? kind_label(disc_.kind) : disc_.search_name;
        ui::text(list, fonts_.display, doto_.fit(name, 44, 1300), 96, 120, 44, ink);
        ui::text(list, fonts_.display, clock, 1824, 120, 44, ink, gfx::Align::right);
        std::string line;
        if (snap_.title > 0)
            line = "Title " + std::to_string(snap_.title);
        if (snap_.chapters > 0 && snap_.chapter > 0)
            line += "  ·  Chapter " + std::to_string(snap_.chapter) + " of " + std::to_string(snap_.chapters);
        if (snap_.width > 0)
        {
            line += "  ·  " + std::to_string(snap_.width) + "×" + std::to_string(snap_.height);
            if (snap_.hdr)
                line += " HDR → SDR";
            if (snap_.interlaced)
                line += " deinterlaced";
        }
        ui::text(list, fonts_.display, doto_.fit(line, 23, 1700), 98, 164, 23, muted);
        // Progress: dots, as in CD Player, with chapter marks above.
        const float x0 = 270, x1 = 1650, y = 922;
        ui::text(list, fonts_.display, media::format_time(snap_.position, snap_.duration >= 3600 * 90000), 96, y + 9, 26, ink);
        ui::text(list, fonts_.display, media::format_time(snap_.duration, true), 1824, y + 9, 26, muted, gfx::Align::right);
        const float progress = snap_.duration > 0 ? float(std::clamp(double(snap_.position) / double(snap_.duration), 0., 1.)) : 0.f;
        const int dots = 200;
        const float lit_to = progress * float(dots - 1);
        for (int dot = 0; dot < dots; ++dot)
        {
            const float lit = std::clamp(lit_to - float(dot) + 1, 0.f, 1.f);
            const float cursor = std::max(0.f, 1 - std::abs(lit_to - float(dot)));
            auto color = gfx::mix(gfx::Color::rgb(0xffffff, .20f), ink, lit);
            color = gfx::mix(color, accent_, cursor);
            list.circle(x0 + (x1 - x0) * float(dot) / float(dots - 1), y, 1.9f, color);
        }
        for (const auto &t : disc_.titles)
            if (t.number == snap_.title && snap_.duration > 0)
                for (const auto start : t.chapters)
                {
                    const float cx = x0 + (x1 - x0) * float(double(start) / double(snap_.duration));
                    list.circle(cx, y - 14, 2.2f, muted);
                }
        // Preview thumbnail of the position nearest the playhead.
        const Thumb *preview = nullptr;
        int64_t best = INT64_MAX;
        for (const auto &t : thumbs_)
            if (t.used && t.tex)
            {
                const int64_t d = std::llabs(t.at - snap_.position);
                if (d < best)
                {
                    best = d;
                    preview = &t;
                }
            }
        if (preview && snap_.duration > 0)
        {
            const float pw = 200, ph = pw * float(preview->h) / float(std::max(1, preview->w));
            const float px = std::clamp(x0 + (x1 - x0) * progress - pw / 2, x0 - 40, x1 - pw + 40);
            const float py = y - 34 - ph;
            list.bordered_rect({px - 4, py - 4, pw + 8, ph + 8}, 8, gfx::Color::rgb(0x000000, .55f), 2,
                               gfx::Color::rgb(0xffffff, .35f));
            list.image(preview->tex, {px, py, pw, ph}, gfx::kFullUv, {1, 1, 1, 1}, 4);
        }
        if (snap_.state == media::State::paused)
            draw_icon(list, {936, 470, 48, 48}, DotIcon::pause, ink);
        std::vector<ui::Hint> hints;
        if (menu)
            hints = {{ui::Button::dpad, "Choose"}, {ui::Button::cross, "Select"}};
        else
            hints = {{ui::Button::cross, snap_.state == media::State::paused ? "Play" : "Pause"},
                     {ui::Button::l1, "Chapter", ui::Button::r1},
                     {ui::Button::l2, "-10 / +30 s", ui::Button::r2},
                     {ui::Button::triangle, "Audio & subtitles"}};
        if (disc_.menu_available)
            hints.push_back({ui::Button::square, "Disc menu"});
        hints.push_back({ui::Button::options, "Settings"});
        hints.push_back({ui::Button::circle, "Stop"});
        ui::HintLayout layout;
        layout.size = 30;
        layout.text_size = 22;
        layout.cy = 1025;
        layout.item_gap = 30;
        ui::draw_hints(list, fonts_, dot_style(), hints.data(), int(hints.size()), 96, false, layout);
        list.pop_opacity();
    }
    else if (menu && idle_ < 6)
    {
        // A quiet reminder while a disc menu is on screen.
        ui::Hint hints[] = {{ui::Button::triangle, "Audio & subtitles"}, {ui::Button::circle, "Stop"}};
        ui::HintLayout layout;
        layout.size = 26;
        layout.text_size = 20;
        layout.cy = 1040;
        list.push_opacity(std::clamp(6 - idle_, 0.f, 1.f) * .8f);
        ui::draw_hints(list, fonts_, dot_style(), hints, 2, 96, false, layout);
        list.pop_opacity();
    }
}

void Screen::draw(int width, int height, const std::string &clock)
{
    page_list_.clear();
    overlay_list_.clear();
    top_list_.clear();
    page_list_.rounded_rect({0, 0, 1920, 1080}, 0, gfx::Color::rgb(0));
    switch (page_)
    {
    case Page::home: draw_home(clock); break;
    case Page::player: draw_player(width, height, clock); break;
    case Page::search: draw_search(clock); break;
    case Page::files: draw_files(clock); break;
    case Page::style: draw_style(width, height, clock); break;
    }
    renderer_.begin();
    renderer_.draw(page_list_);
    const float amount = std::clamp(drawer_.value, 0.f, 1.f);
    if (amount > .001f)
    {
        renderer_.glass();
        overlay_list_.image(renderer_.glass_texture(), {0, 0, 1920, 1080}, gfx::kCanvasUv, {1, 1, 1, amount});
        overlay_list_.rounded_rect({0, 0, 1920, 1080}, 0, {0, 0, 0, .36f * amount});
        overlay_list_.push_opacity(amount);
        overlay_list_.push_transform(1, 0, 0, (1 - amount) * 940, 0);
        if (drawer_panel_)
            draw_drawer(overlay_list_, "Audio & subtitles", panel_);
        else
            draw_drawer(overlay_list_, "Settings", settings_form_);
        overlay_list_.pop_transform();
        overlay_list_.pop_opacity();
        renderer_.draw(overlay_list_);
    }
    if (keyboard_open_)
        draw_keyboard(top_list_);
    if (volume_feedback_ > 0)
    {
        const float a = std::min(1.f, volume_feedback_);
        top_list_.push_opacity(a);
        top_list_.rounded_rect({1560, 60, 264, 64}, 18, gfx::Color::rgb(0x1c1c1c));
        draw_icon(top_list_, {1580, 72, 40, 40}, DotIcon::audio, ink);
        char text[16];
        std::snprintf(text, sizeof(text), "%d %%", int(std::lround(settings_.volume * 100)));
        ui::text(top_list_, fonts_.display, text, 1800, 102, 26, ink, gfx::Align::right);
        top_list_.pop_opacity();
    }
    if (toast_time_ > 0 && !toast_.empty())
    {
        const float a = std::min(1.f, toast_time_);
        const float w = std::min(1500.f, doto_.measure(toast_, 24) + 64);
        top_list_.push_opacity(a);
        top_list_.rounded_rect({960 - w / 2, 40, w, 64}, 18, gfx::Color::rgb(0x1c1c1c));
        ui::text(top_list_, fonts_.display, doto_.fit(toast_, 24, w - 48), 960, 80, 24, ink, gfx::Align::center);
        top_list_.pop_opacity();
    }
    if (!top_list_.empty())
        renderer_.draw(top_list_);
    renderer_.present(framebuffer, width, height);
}
} // namespace uhd
