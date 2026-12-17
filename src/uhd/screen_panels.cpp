// UHD Player - Settings, audio & subtitle panel, subtitle style, search and files.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "uhd/screen.hpp"
#include "uhd/accent_palette.hpp"
#include "uhd/dot_icons.hpp"
#include "platform/ps5/system.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include "core/save_file.hpp"
#include <sys/stat.h>

extern "C" size_t hui_heap_size(void) __attribute__((weak));

namespace uhd
{
using namespace hui;

namespace
{
const gfx::Color ink = gfx::Color::rgb(0xffffff), muted = gfx::Color::rgb(0x999999);

enum Id : int
{
    disc_region = 1,
    reload_disc,
    use_menus,
    autoplay,
    default_dvd = 10,
    default_bd,
    audio_lang,
    subtitle_lang,
    menu_lang,
    style_page = 20,
    encoding,
    search_langs,
    hdr_white = 30,
    hdr_peak,
    saturation,
    scaling,
    deinterlace,
    volume = 40,
    audio_delay,
    os_key = 50,
    os_user,
    os_pass,
    subdl_key,
    import_keys,
    keydb = 60,
    import_keydb_id,
    accent = 70,
    reduced_motion,
    about = 80,
    // panel
    p_audio = 100,
    p_subtitle,
    p_delay,
    p_online,
    p_files,
    p_style,
    p_audio_delay,
    p_titles,
    p_screenshot,
    // style page
    s_font = 200,
    s_size,
    s_color,
    s_outline,
    s_shadow,
    s_box,
    s_margin,
    s_bold,
    s_override,
    s_encoding,
    s_reload,
};

struct Named
{
    const char *name;
    uint32_t rgb;
};
constexpr Named text_colors[] = {{"White", 0xffffff}, {"Yellow", 0xffe14d}, {"Light yellow", 0xfff3a0},
                                 {"Light grey", 0xd0d0d0}, {"Cyan", 0x6ee7ff}, {"Green", 0x7cf29c},
                                 {"Orange", 0xffb347}, {"Pink", 0xff9ecb}};

const char *const language_codes[] = {"en", "ar", "fr", "de", "es", "it", "pt", "ru", "tr", "fa", "ur", "hi",
                                       "ja", "ko", "zh", "nl", "sv", "pl", "el", "he"};

struct SearchPreset
{
    const char *name;
    std::vector<std::string> languages;
};
const SearchPreset search_presets[] = {{"Arabic + English", {"ar", "en"}}, {"Arabic", {"ar"}},
                                       {"English", {"en"}},               {"French", {"fr"}},
                                       {"Spanish", {"es"}},               {"Turkish", {"tr"}},
                                       {"Persian", {"fa"}},               {"Urdu", {"ur"}}};

std::vector<std::string> language_names(bool with_off)
{
    std::vector<std::string> names;
    if (with_off)
        names.push_back("Off");
    for (const char *c : language_codes)
        names.push_back(media::language_label(c));
    return names;
}

int language_index(const std::string &code, bool with_off)
{
    if (with_off && code.empty())
        return 0;
    for (size_t i = 0; i < std::size(language_codes); ++i)
        if (media::iso639_1(code) == language_codes[i])
            return int(i) + (with_off ? 1 : 0);
    return with_off ? 0 : 0;
}

std::string masked(const std::string &value)
{
    if (value.empty())
        return "Not set";
    if (value.size() <= 4)
        return "••••";
    return "••••" + value.substr(value.size() - 4);
}

bool copy_file(const std::string &from, const std::string &to)
{
    std::string data;
    return hui::save::read_file(from, &data, 64u << 20) && hui::save::write_atomic(to, data).empty();
}

bool exists(const std::string &path)
{
    struct stat st
    {
    };
    return stat(path.c_str(), &st) == 0;
}

std::string stream_label(const media::Stream &s, bool audio)
{
    std::string text = media::language_label(s.language);
    if (!s.codec.empty())
        text += " · " + s.codec;
    if (audio && s.channels > 0)
        text += s.channels == 8 ? " 7.1" : s.channels == 6 ? " 5.1" : s.channels == 2 ? " 2.0" : s.channels == 1 ? " mono" : "";
    return text;
}
} // namespace

// ===================== drawers =====================
void Screen::open_settings(bool open)
{
    settings_open_ = open;
    panel_open_ = false;
    if (open)
    {
        drawer_panel_ = false;
        build_settings();
        settings_form_.set_focus(0);
        settings_form_.set_active(true);
    }
    else
        save_settings();
}

void Screen::open_panel(bool open)
{
    panel_open_ = open;
    settings_open_ = false;
    if (open)
    {
        drawer_panel_ = true;
        panel_signature_ = -1;
        build_panel();
        panel_.set_focus(0);
        panel_.set_active(true);
    }
    else
        save_settings();
}

void Screen::draw_drawer(gfx::DrawList &list, const char *title, ui::Form &form)
{
    list.shadow({998, 78, 826, 930}, 26, 44, {0, 0, 0, .48f});
    list.rounded_rect({998, 78, 826, 930}, 26, gfx::Color::rgb(0x1c1c1c));
    ui::text(list, fonts_.display, title, 1056, 148, 40, ink);
    ui::Canvas canvas{list, fonts_, 0, time_};
    form.draw(canvas);
    ui::text(list, fonts_.display, doto_.fit(form.help_text(), 21, 700), 1058, 948, 21, muted);
    ui::Hint hints[] = {{ui::Button::dpad, "Adjust"}, {ui::Button::cross, "Select"}, {ui::Button::circle, "Back"}};
    ui::HintLayout layout;
    layout.cy = 979;
    layout.size = 28;
    layout.text_size = 21;
    ui::draw_hints(list, fonts_, dot_style(), hints, 3, 1056, false, layout);
}

void Screen::build_settings()
{
    const int focus = settings_form_.focus();
    settings_form_.clear();
    const bool ready = disc_.state == DriveState::ready;
    if (ready)
    {
        settings_form_.add_header("This disc");
        std::vector<std::string> options;
        if (disc_.kind == media::DiscKind::dvd)
        {
            options.push_back("Automatic");
            for (int r = 1; r <= 8; ++r)
                options.push_back("Region " + std::to_string(r));
            auto &row = settings_form_.add_choice(disc_region, "Region", options,
                                              disc_.region_override ? disc_.player_dvd_region : 0);
            row.description = "Disc allows: " + disc_.regions_text + ". Now playing as region " +
                              std::to_string(disc_.player_dvd_region) + ".";
        }
        else
        {
            options = {"Automatic", "Region A", "Region B", "Region C"};
            const int index = disc_.region_override ? disc_.player_bluray_region - 'A' + 1 : 0;
            auto &row = settings_form_.add_choice(disc_region, "Region", options, index);
            row.description = "Disc checks: " + disc_.regions_text + ". Now playing as region " +
                              std::string(1, disc_.player_bluray_region) + ". Title list playback ignores regions.";
        }
        settings_form_.add_action(reload_disc, "Reload disc").description = "Read the disc again with the current settings";
    }
    settings_form_.add_header("Playback");
    settings_form_.add_toggle(use_menus, "Use disc menus", settings_.use_menus).description =
        "Play starts the disc's own menu when it has one";
    settings_form_.add_toggle(autoplay, "Autoplay disc", settings_.autoplay).description = "Start a disc as soon as it is ready";
    std::vector<std::string> dvd_regions;
    for (int r = 1; r <= 8; ++r)
        dvd_regions.push_back("Region " + std::to_string(r));
    settings_form_.add_choice(default_dvd, "DVD region", dvd_regions, std::clamp(settings_.dvd_region, 1, 8) - 1).description =
        "Used when a disc allows it; otherwise the disc's own region is chosen";
    settings_form_.add_choice(default_bd, "Blu-ray region", {"Region A", "Region B", "Region C"},
                         std::clamp(settings_.bluray_region - 'A', 0, 2))
        .description = "Used when a disc allows it; otherwise the disc's own region is chosen";
    settings_form_.add_choice(audio_lang, "Audio language", language_names(false), language_index(settings_.languages.audio, false));
    settings_form_.add_choice(subtitle_lang, "Subtitle language", language_names(true),
                         language_index(settings_.languages.subtitle, true));
    settings_form_.add_choice(menu_lang, "Menu language", language_names(false), language_index(settings_.languages.menu, false));

    settings_form_.add_header("Subtitles");
    auto &style = settings_form_.add_action(style_page, "Subtitle style");
    style.chevron = true;
    style.text = settings_.subtitle_style.font + " · " + std::to_string(settings_.subtitle_style.size);
    std::vector<std::string> encodings;
    for (int e = 0; e < int(subs::Encoding::count); ++e)
        encodings.push_back(subs::encoding_label(subs::Encoding(e)));
    settings_form_.add_choice(encoding, "Text encoding", encodings, settings_.subtitle_encoding).description =
        "Automatic detects UTF-8 and older Arabic files (Windows-1256)";
    std::vector<std::string> presets;
    int preset = 0;
    for (size_t i = 0; i < std::size(search_presets); ++i)
    {
        presets.push_back(search_presets[i].name);
        if (search_presets[i].languages == settings_.search_languages)
            preset = int(i);
    }
    settings_form_.add_choice(search_langs, "Search languages", presets, preset);

    settings_form_.add_header("Video");
    auto &white = settings_form_.add_slider(hdr_white, "HDR brightness", settings_.tuning.sdr_white, 80, 400, 10);
    white.format = [](float v) { return std::to_string(int(v)) + " nits"; };
    white.description = "HDR level shown as white; lower is brighter";
    auto &peak = settings_form_.add_slider(hdr_peak, "HDR peak (fallback)", settings_.tuning.hdr_peak, 400, 4000, 100);
    peak.format = [](float v) { return std::to_string(int(v)) + " nits"; };
    peak.description = "Assumed when a disc gives no mastering data";
    auto &sat = settings_form_.add_slider(saturation, "Saturation", settings_.tuning.saturation * 100, 50, 150, 5);
    sat.unit = " %";
    settings_form_.add_choice(scaling, "Upscaling", {"Bilinear", "Bicubic"}, std::clamp(settings_.tuning.scaling, 0, 1));
    settings_form_.add_toggle(deinterlace, "Deinterlace", settings_.deinterlace).description =
        "Interlaced DVD and 1080i Blu-ray video, at full field rate";

    settings_form_.add_header("Audio");
    auto &vol = settings_form_.add_slider(volume, "Volume", settings_.volume * 100, 0, 100, 5);
    vol.unit = " %";
    vol.description = "Right stick up/down adjusts volume";
    auto &delay = settings_form_.add_slider(audio_delay, "Audio delay", float(settings_.audio_delay_ms), -500, 500, 10);
    delay.unit = " ms";
    delay.description = "Positive values play the sound later";

    settings_form_.add_header("Subtitle services");
    auto &k1 = settings_form_.add_action(os_key, "OpenSubtitles API key");
    k1.text = masked(settings_.accounts.opensubtitles_key);
    k1.description = "Free key from opensubtitles.com (Profile › API consumers)";
    settings_form_.add_action(os_user, "OpenSubtitles username").text =
        settings_.accounts.opensubtitles_user.empty() ? "Optional" : settings_.accounts.opensubtitles_user;
    settings_form_.add_action(os_pass, "OpenSubtitles password").text = masked(settings_.accounts.opensubtitles_password);
    auto &k2 = settings_form_.add_action(subdl_key, "SubDL API key");
    k2.text = masked(settings_.accounts.subdl_key);
    k2.description = "Free key from subdl.com (Account › API)";
    settings_form_.add_action(import_keys, "Import keys from USB").description =
        "Reads uhdplayer-keys.json from the root of a USB drive";

    settings_form_.add_header("Decryption");
    const std::string keydb_path = paths_.config + "/aacs/KEYDB.cfg";
    settings_form_.add_value(keydb, "KEYDB.cfg", exists(keydb_path) ? "Installed" : "Missing").description =
        "Needed for Blu-ray and UHD. Location: " + keydb_path;
    settings_form_.add_action(import_keydb_id, "Import KEYDB.cfg from USB").description =
        "Copies KEYDB.cfg from the root of a USB drive";

    settings_form_.add_header("Interface");
    std::vector<std::string> color_names;
    for (const auto &color : accent_colors)
        color_names.emplace_back(color.name);
    auto &color = settings_form_.add_choice(accent, "Accent color", std::move(color_names), int(settings_.accent));
    color.choice.option = [](ui::Canvas &canvas, const gfx::Rect &area, int index, float) {
        const auto &c = accent_colors[size_t(index)];
        const float size = 24, swatch = 22, gap = 12;
        const float w = canvas.fonts.display.measure(c.name, size);
        const float x = area.cx() - (swatch + gap + w) * .5f;
        canvas.list.rounded_rect({x, area.cy() - swatch * .5f, swatch, swatch}, 0, gfx::Color::rgb(c.rgb));
        ui::text(canvas.list, canvas.fonts.display, c.name, x + swatch + gap, area.cy() + size * .35f, size, ink);
    };
    settings_form_.add_toggle(reduced_motion, "Reduced motion", settings_.reduced_motion);
    char about_text[96];
    std::snprintf(about_text, sizeof(about_text), "1.0 · %s", disc_.drive.empty() ? "no drive" : disc_.drive.c_str());
    settings_form_.add_value(about, "UHD Player", about_text).description =
        hui_heap_size ? "Memory for video: " + std::to_string(hui_heap_size() >> 20) + " MiB" : "";
    settings_form_.set_active(true);
    if (focus > 0 && focus < settings_form_.row_count())
        settings_form_.set_focus(focus);
}

void Screen::build_panel()
{
    // Rebuild only when the streams change, so the focus stays put.
    int signature = int(snap_.audio.size() * 131 + snap_.subtitles.size() * 7 + (external_on_ ? 3 : 0) +
                        (subtitles_.loaded() ? 5 : 0) + snap_.title * 1000);
    signature ^= snap_.audio_id * 17 + snap_.subtitle_id * 29;
    if (signature == panel_signature_)
        return;
    panel_signature_ = signature;
    const int focus = panel_.focus();
    panel_.clear();
    panel_.add_header("Audio");
    std::vector<std::string> audio;
    audio_ids_.clear();
    int audio_index = 0;
    for (const auto &s : snap_.audio)
    {
        audio.push_back(stream_label(s, true));
        audio_ids_.push_back(s.id);
        if (s.id == snap_.audio_id)
            audio_index = int(audio_ids_.size()) - 1;
    }
    if (audio.empty())
    {
        audio.push_back("Disc default");
        audio_ids_.push_back(-1);
    }
    panel_.add_choice(p_audio, "Audio track", audio, audio_index);
    auto &ad = panel_.add_slider(p_audio_delay, "Audio delay", float(settings_.audio_delay_ms), -500, 500, 10);
    ad.unit = " ms";

    panel_.add_header("Subtitles");
    std::vector<std::string> subtitles = {"Off"};
    subtitle_ids_ = {-1};
    int sub_index = 0;
    for (const auto &s : snap_.subtitles)
    {
        subtitles.push_back(stream_label(s, false));
        subtitle_ids_.push_back(s.id);
        if (!external_on_ && s.id == snap_.subtitle_id)
            sub_index = int(subtitle_ids_.size()) - 1;
    }
    if (subtitles_.loaded())
    {
        const std::string path = subtitles_.path();
        const auto slash = path.find_last_of('/');
        subtitles.push_back("File: " + (slash == std::string::npos ? path : path.substr(slash + 1)));
        subtitle_ids_.push_back(-2);
        if (external_on_)
            sub_index = int(subtitle_ids_.size()) - 1;
    }
    panel_.add_choice(p_subtitle, "Subtitles", subtitles, sub_index);
    auto &delay = panel_.add_slider(p_delay, "Subtitle delay", float(subtitle_delay_ms_) / 1000.f, -10, 10, .1f);
    delay.decimals = 1;
    delay.unit = " s";
    delay.description = "For downloaded and USB subtitles; positive shows them later";
    auto &online = panel_.add_action(p_online, "Find subtitles online");
    online.chevron = true;
    online.description = "OpenSubtitles.com and SubDL";
    auto &files = panel_.add_action(p_files, "Load subtitle file");
    files.chevron = true;
    files.description = "SRT, ASS, SSA, VTT or a ZIP from a USB drive";
    auto &style = panel_.add_action(p_style, "Subtitle style");
    style.chevron = true;
    style.text = settings_.subtitle_style.font + " · " + std::to_string(settings_.subtitle_style.size);
    auto &shot = panel_.add_action(p_screenshot, "Save screenshot");
    shot.description = "Writes a PNG to the USB drive (or app data)";
    if (disc_.menu_available)
        panel_.add_action(p_titles, "Go to the disc menu");
    panel_.set_active(true);
    if (focus > 0 && focus < panel_.row_count())
        panel_.set_focus(focus);
}

void Screen::apply_subtitle_choice(int index)
{
    if (index < 0 || size_t(index) >= subtitle_ids_.size())
        return;
    const int id = subtitle_ids_[size_t(index)];
    if (id == -2)
    {
        external_on_ = true;
        engine_.select_subtitle(-1);
    }
    else
    {
        external_on_ = false;
        engine_.select_subtitle(id);
    }
}

void Screen::handle_panel(const InputFrame &input, ui::Feedback &feedback)
{
    if (input.is_pressed(Action::back) || input.is_pressed(Action::north))
    {
        open_panel(false);
        feedback.play(audio::Cue::back);
        return;
    }
    const auto event = panel_.handle(input, feedback);
    if (event != ui::Event::changed && event != ui::Event::activated)
        return;
    const int id = panel_.changed_id();
    switch (id)
    {
    case p_audio:
    {
        const int index = panel_.choice_index(p_audio);
        if (index >= 0 && size_t(index) < audio_ids_.size() && audio_ids_[size_t(index)] >= 0)
            engine_.select_audio(audio_ids_[size_t(index)]);
        break;
    }
    case p_audio_delay:
        settings_.audio_delay_ms = int(panel_.slider_value(p_audio_delay));
        engine_.set_audio_delay(settings_.audio_delay_ms);
        break;
    case p_subtitle:
        apply_subtitle_choice(panel_.choice_index(p_subtitle));
        break;
    case p_delay:
        subtitle_delay_ms_ = int64_t(std::lround(panel_.slider_value(p_delay) * 1000));
        break;
    case p_online:
        if (event == ui::Event::activated)
        {
            open_panel(false);
            return_page_ = page_;
            page_ = Page::search;
            if (query_.empty())
                query_ = disc_.search_name;
            if (!search_->busy && results_.items().empty())
                start_search();
        }
        break;
    case p_files:
        if (event == ui::Event::activated)
        {
            open_panel(false);
            return_page_ = page_;
            open_file_page();
        }
        break;
    case p_style:
        if (event == ui::Event::activated)
        {
            open_panel(false);
            return_page_ = page_;
            page_ = Page::style;
            build_style();
        }
        break;
    case p_screenshot:
        if (event == ui::Event::activated)
        {
            open_panel(false);
            save_screenshot();
        }
        break;
    case p_titles:
        if (event == ui::Event::activated)
        {
            open_panel(false);
            stop_playback();
            play({true, 0, 0});
        }
        break;
    default:
        break;
    }
}

void Screen::handle_settings(const InputFrame &input, ui::Feedback &feedback)
{
    if (input.is_pressed(Action::back) || input.is_pressed(Action::menu))
    {
        open_settings(false);
        feedback.play(audio::Cue::back);
        return;
    }
    const auto event = settings_form_.handle(input, feedback);
    if (event == ui::Event::changed || event == ui::Event::activated)
        apply_setting(settings_form_.changed_id(), event);
}

void Screen::apply_setting(int id, ui::Event event)
{
    const bool activated = event == ui::Event::activated;
    switch (id)
    {
    case disc_region:
    {
        const int index = settings_form_.choice_index(disc_region);
        if (disc_.kind == media::DiscKind::dvd)
            discs_.set_region(index, 0);
        else
            discs_.set_region(0, index ? char('A' + index - 1) : 0);
        stop_playback();
        toast_ = "Reloading the disc with the new region…";
        toast_time_ = 4;
        break;
    }
    case reload_disc:
        if (activated)
        {
            stop_playback();
            discs_.reload();
        }
        break;
    case use_menus: settings_.use_menus = settings_form_.toggle_value(use_menus); break;
    case autoplay: settings_.autoplay = settings_form_.toggle_value(autoplay); break;
    case default_dvd: settings_.dvd_region = settings_form_.choice_index(default_dvd) + 1; break;
    case default_bd: settings_.bluray_region = char('A' + settings_form_.choice_index(default_bd)); break;
    case audio_lang: settings_.languages.audio = language_codes[settings_form_.choice_index(audio_lang)]; break;
    case subtitle_lang:
    {
        const int i = settings_form_.choice_index(subtitle_lang);
        settings_.languages.subtitle = i == 0 ? "" : language_codes[i - 1];
        break;
    }
    case menu_lang: settings_.languages.menu = language_codes[settings_form_.choice_index(menu_lang)]; break;
    case style_page:
        if (activated)
        {
            open_settings(false);
            return_page_ = page_;
            page_ = Page::style;
            build_style();
        }
        break;
    case encoding: settings_.subtitle_encoding = settings_form_.choice_index(encoding); break;
    case search_langs:
        settings_.search_languages = search_presets[settings_form_.choice_index(search_langs)].languages;
        break;
    case hdr_white: settings_.tuning.sdr_white = settings_form_.slider_value(hdr_white); break;
    case hdr_peak: settings_.tuning.hdr_peak = settings_form_.slider_value(hdr_peak); break;
    case saturation: settings_.tuning.saturation = settings_form_.slider_value(saturation) / 100.f; break;
    case scaling: settings_.tuning.scaling = settings_form_.choice_index(scaling); break;
    case deinterlace:
        settings_.deinterlace = settings_form_.toggle_value(deinterlace);
        engine_.set_deinterlace(settings_.deinterlace);
        break;
    case volume: settings_.volume = settings_form_.slider_value(volume) / 100.f; break;
    case audio_delay:
        settings_.audio_delay_ms = int(settings_form_.slider_value(audio_delay));
        engine_.set_audio_delay(settings_.audio_delay_ms);
        break;
    case os_key:
        if (activated)
            edit_text(os_key, settings_.accounts.opensubtitles_key, false);
        break;
    case os_user:
        if (activated)
            edit_text(os_user, settings_.accounts.opensubtitles_user, false);
        break;
    case os_pass:
        if (activated)
            edit_text(os_pass, "", true);
        break;
    case subdl_key:
        if (activated)
            edit_text(subdl_key, settings_.accounts.subdl_key, false);
        break;
    case import_keys:
        if (activated)
            import_accounts();
        break;
    case import_keydb_id:
        if (activated)
            import_keydb();
        break;
    case accent: apply_accent(unsigned(settings_form_.choice_index(accent))); break;
    case reduced_motion: settings_.reduced_motion = settings_form_.toggle_value(reduced_motion); break;
    default: break;
    }
}

void Screen::save_settings()
{
    settings_.save(paths_.data + "/settings.json");
}

void Screen::import_keydb()
{
    for (const auto &root : paths_.usb_roots())
        for (const char *name : {"/KEYDB.cfg", "/keydb.cfg", "/aacs/KEYDB.cfg"})
            if (exists(root + name))
            {
                mkdir((paths_.config + "/aacs").c_str(), 0700);
                if (copy_file(root + name, paths_.config + "/aacs/KEYDB.cfg"))
                {
                    toast_ = "KEYDB.cfg installed from " + root;
                    toast_time_ = 5;
                    build_settings();
                    if (disc_.state == DriveState::error)
                        discs_.reload();
                    return;
                }
            }
    toast_ = "No KEYDB.cfg found at the root of a USB drive";
    toast_time_ = 5;
}

void Screen::import_accounts()
{
    for (const auto &root : paths_.usb_roots())
    {
        const int taken = settings_.import_accounts(root + "/uhdplayer-keys.json");
        if (taken)
        {
            save_settings();
            build_settings();
            toast_ = std::to_string(taken) + " keys imported from " + root;
            toast_time_ = 5;
            return;
        }
    }
    toast_ = "No uhdplayer-keys.json found at the root of a USB drive";
    toast_time_ = 5;
}

// ===================== text entry =====================
void Screen::edit_text(int target, const std::string &value, bool secret)
{
    text_target_ = target;
    text_ = value;
    keyboard_secret_ = secret;
    keyboard_open_ = true;
    keyboard_.set_active(true);
    keyboard_.enter();
}

void Screen::preview_keyboard(int target)
{
    edit_text(target, target == 0 ? query_ : "", false);
}

void Screen::finish_text()
{
    keyboard_open_ = false;
    switch (text_target_)
    {
    case 0:
        query_ = text_;
        start_search();
        return;
    case os_key: settings_.accounts.opensubtitles_key = text_; break;
    case os_user: settings_.accounts.opensubtitles_user = text_; break;
    case os_pass: settings_.accounts.opensubtitles_password = text_; break;
    case subdl_key: settings_.accounts.subdl_key = text_; break;
    default: break;
    }
    settings_.accounts.opensubtitles_token.clear();
    save_settings();
    build_settings();
}

void Screen::draw_keyboard(gfx::DrawList &list)
{
    list.rounded_rect({0, 0, 1920, 1080}, 0, {0, 0, 0, .7f});
    list.rounded_rect({330, 330, 1260, 680}, 26, gfx::Color::rgb(0x1c1c1c));
    const char *title = text_target_ == 0 ? "Search for" : text_target_ == os_pass ? "Password" : "Enter text";
    ui::text(list, fonts_.display, title, 380, 400, 34, ink);
    ui::Painter paint(list, fonts_, theme_);
    std::string shown = keyboard_secret_ ? std::string(text_.size(), '*') : text_;
    paint.field({380, 430, 1160, 80}, doto_.fit(shown, 28, 1100), true, {1, 0, false});
    ui::Canvas canvas{list, fonts_, 0, time_};
    keyboard_.draw(canvas);
}

// ===================== subtitle style =====================
void Screen::build_style()
{
    const int focus = style_.focus();
    style_.clear();
    const auto &s = settings_.subtitle_style;
    style_.add_header("Text");
    auto families = subtitles_.font_families();
    if (families.empty())
        families = {s.font};
    int font_index = 0;
    for (size_t i = 0; i < families.size(); ++i)
        if (families[i] == s.font)
            font_index = int(i);
    style_.add_choice(s_font, "Font", families, font_index).description =
        "Arabic text uses an Arabic font automatically when this one lacks it";
    style_.add_slider(s_size, "Size", float(s.size), 24, 110, 2);
    std::vector<std::string> colors;
    int color_index = 0;
    for (size_t i = 0; i < std::size(text_colors); ++i)
    {
        colors.push_back(text_colors[i].name);
        if (text_colors[i].rgb == s.color)
            color_index = int(i);
    }
    auto &color = style_.add_choice(s_color, "Color", colors, color_index);
    color.choice.option = [](ui::Canvas &canvas, const gfx::Rect &area, int index, float) {
        const auto &c = text_colors[size_t(index)];
        const float size = 24, swatch = 22, gap = 12;
        const float w = canvas.fonts.display.measure(c.name, size);
        const float x = area.cx() - (swatch + gap + w) * .5f;
        canvas.list.rounded_rect({x, area.cy() - swatch * .5f, swatch, swatch}, 0, gfx::Color::rgb(c.rgb));
        ui::text(canvas.list, canvas.fonts.display, c.name, x + swatch + gap, area.cy() + size * .35f, size, ink);
    };
    style_.add_toggle(s_bold, "Bold", s.bold);
    style_.add_header("Legibility");
    auto &outline = style_.add_slider(s_outline, "Outline", s.outline, 0, 8, .5f);
    outline.decimals = 1;
    auto &shadow = style_.add_slider(s_shadow, "Shadow", s.shadow, 0, 6, .5f);
    shadow.decimals = 1;
    auto &box = style_.add_slider(s_box, "Background box", float(s.box), 0, 100, 10);
    box.unit = " %";
    box.description = "A dark box behind the text instead of an outline";
    auto &margin = style_.add_slider(s_margin, "Height from bottom", float(s.margin), 0, 400, 8);
    margin.unit = " px";
    style_.add_header("Files");
    style_.add_toggle(s_override, "Restyle .ass files", s.override_ass).description =
        "Apply this style to styled subtitles too";
    std::vector<std::string> encodings;
    for (int e = 0; e < int(subs::Encoding::count); ++e)
        encodings.push_back(subs::encoding_label(subs::Encoding(e)));
    style_.add_choice(s_encoding, "Text encoding", encodings, settings_.subtitle_encoding);
    style_.add_action(s_reload, "Reload subtitle file").description = "Apply a new encoding to the loaded file";
    style_.set_active(true);
    if (focus > 0 && focus < style_.row_count())
        style_.set_focus(focus);
}

void Screen::apply_style(int id)
{
    auto &s = settings_.subtitle_style;
    switch (id)
    {
    case s_font: s.font = style_.choice_text(s_font); break;
    case s_size: s.size = int(style_.slider_value(s_size)); break;
    case s_color: s.color = text_colors[size_t(style_.choice_index(s_color))].rgb; break;
    case s_bold: s.bold = style_.toggle_value(s_bold); break;
    case s_outline: s.outline = style_.slider_value(s_outline); break;
    case s_shadow: s.shadow = style_.slider_value(s_shadow); break;
    case s_box: s.box = int(style_.slider_value(s_box)); break;
    case s_margin: s.margin = int(style_.slider_value(s_margin)); break;
    case s_override: s.override_ass = style_.toggle_value(s_override); break;
    case s_encoding: settings_.subtitle_encoding = style_.choice_index(s_encoding); return;
    case s_reload:
        if (subtitles_.loaded())
        {
            std::string error;
            const std::string path = subtitles_.path();
            if (!load_subtitle(path, error))
            {
                toast_ = error;
                toast_time_ = 4;
            }
        }
        return;
    default: return;
    }
    subtitles_.set_style(s);
    preview_subtitles_.set_style(s);
}

void Screen::handle_style(const InputFrame &input, ui::Feedback &feedback)
{
    if (input.is_pressed(Action::back))
    {
        save_settings();
        page_ = return_page_ == Page::style ? Page::home : return_page_;
        feedback.play(audio::Cue::back);
        return;
    }
    const auto event = style_.handle(input, feedback);
    if (event == ui::Event::changed || event == ui::Event::activated)
        apply_style(style_.changed_id());
}

void Screen::draw_style(int width, int height, const std::string &clock)
{
    auto &list = page_list_;
    gfx::Rect video;
    // The preview sits on the current picture when something is playing.
    if (playing_)
        draw_video(list, width, height, video);
    else
        list.gradient_rect({0, 0, 1920, 1080}, 0, gfx::Color::rgb(0x10213f), gfx::Color::rgb(0x000000));
    list.gradient_rect({0, 0, 960, 1080}, 0, {0, 0, 0, .92f}, {0, 0, 0, .92f});
    draw_header(list, "Subtitle style", clock);
    ui::Canvas canvas{list, fonts_, 0, time_};
    style_.draw(canvas);
    ui::text(list, fonts_.display, doto_.fit(style_.help_text(), 21, 800), 98, 978, 21, muted);
    // Live preview on the right half, at the display's resolution.
    if (preview_subtitles_.render(1000, width, height, subs_image_) || !subs_tex_)
        subs_tex_ = upload_argb(subs_tex_, subs_w_, subs_h_, subs_image_.argb, subs_image_.w, subs_image_.h);
    if (subs_tex_ && subs_image_.w > 0)
    {
        const float sx = 1920.f / float(width), sy = 1080.f / float(height);
        // The preview text is centred on the whole frame; shift it to the right half.
        const float w = subs_image_.w * sx, h = subs_image_.h * sy;
        const float scale = std::min(1.f, 900.f / w);
        list.image(subs_tex_, {1440 - w * scale / 2, subs_image_.y * sy + h * (1 - scale), w * scale, h * scale},
                   gfx::kFullUv, {1, 1, 1, 1});
    }
    ui::Hint hints[] = {{ui::Button::dpad, "Adjust"}, {ui::Button::circle, "Done"}};
    ui::HintLayout layout;
    layout.size = 30;
    layout.text_size = 22;
    layout.cy = 1030;
    ui::draw_hints(list, fonts_, dot_style(), hints, 2, 96, false, layout);
}

// ===================== online search =====================
void Screen::start_search()
{
    if (worker_.joinable())
    {
        {
            std::lock_guard lock(search_->mutex);
            if (search_->busy)
                return;
        }
        worker_.join();
    }
    auto state = search_;
    {
        std::lock_guard lock(state->mutex);
        state->busy = true;
        state->status = std::string("Searching ") + subs::provider_name(subs::Provider(provider_)) + "…";
        state->results.clear();
        ++state->revision;
    }
    subs::Query query;
    query.text = query_;
    query.languages = settings_.search_languages;
    const subs::Provider provider = subs::Provider(provider_);
    worker_ = std::thread([this, state, query, provider] {
        std::string error;
        subs::Accounts accounts = settings_.accounts;
        auto results = subs::search(provider, query, accounts, error);
        std::lock_guard lock(state->mutex);
        state->results = std::move(results);
        state->status = !error.empty() ? error
                        : state->results.empty() ? "Nothing found. Press □ to change the search."
                                                 : std::to_string(state->results.size()) + " results";
        state->busy = false;
        ++state->revision;
        state->token = accounts.opensubtitles_token;
        state->base = accounts.opensubtitles_base;
    });
}

void Screen::start_download(int index)
{
    if (worker_.joinable())
    {
        {
            std::lock_guard lock(search_->mutex);
            if (search_->busy)
                return;
        }
        worker_.join();
    }
    auto state = search_;
    subs::Result result;
    {
        std::lock_guard lock(state->mutex);
        if (index < 0 || size_t(index) >= state->results.size())
            return;
        result = state->results[size_t(index)];
        state->busy = true;
        state->status = "Downloading…";
        ++state->revision;
    }
    mkdir(paths_.subtitles.c_str(), 0700);
    worker_ = std::thread([this, state, result] {
        std::string error;
        subs::Accounts accounts = settings_.accounts;
        const std::string path = subs::fetch(result, accounts, paths_.subtitles, error);
        std::lock_guard lock(state->mutex);
        state->token = accounts.opensubtitles_token;
        state->base = accounts.opensubtitles_base;
        state->busy = false;
        state->status = path.empty() ? error : "Downloaded";
        if (!path.empty())
            state->downloaded = path;
        ++state->revision;
    });
}

void Screen::preview_search(std::vector<subs::Result> results, std::string status)
{
    std::lock_guard lock(search_->mutex);
    search_->results = std::move(results);
    search_->status = std::move(status);
    ++search_->revision;
    page_ = Page::search;
    if (query_.empty())
        query_ = disc_.search_name;
}

void Screen::handle_search(const InputFrame &input, ui::Feedback &feedback)
{
    if (input.is_pressed(Action::back))
    {
        page_ = return_page_ == Page::search ? Page::home : return_page_;
        feedback.play(audio::Cue::back);
        return;
    }
    if (input.is_pressed(Action::west))
    {
        edit_text(0, query_, false);
        return;
    }
    if (input.is_pressed(Action::page_prev) || input.is_pressed(Action::page_next))
    {
        provider_ = 1 - provider_;
        feedback.play(audio::Cue::tab);
        start_search();
        return;
    }
    if (input.is_pressed(Action::north))
    {
        start_search();
        return;
    }
    if (results_.handle(input, feedback) == ui::Event::activated)
        start_download(results_.focus());
}

void Screen::draw_search(const std::string &clock)
{
    auto &list = page_list_;
    draw_header(list, "Find subtitles", clock);
    ui::Painter paint(list, fonts_, theme_);
    paint.field({96, 176, 1100, 72}, doto_.fit(query_.empty() ? "Title" : query_, 26, 1040), false, {0, 0, false});
    const char *names[] = {"OpenSubtitles", "SubDL"};
    float x = 1230;
    for (int i = 0; i < 2; ++i)
    {
        const float w = doto_.measure(names[i], 24) + 48;
        list.rounded_rect({x, 184, w, 56}, 28, i == provider_ ? accent_ : gfx::Color::rgb(0x222222));
        ui::text(list, fonts_.display, names[i], x + w / 2, 221, 24, ink, gfx::Align::center);
        x += w + 16;
    }
    std::string status;
    bool busy;
    {
        std::lock_guard lock(search_->mutex);
        status = search_->status;
        busy = search_->busy;
    }
    std::string langs;
    for (const auto &l : settings_.search_languages)
        langs += (langs.empty() ? "" : ", ") + media::language_label(l);
    ui::text(list, fonts_.display, doto_.fit(status + "   ·   " + langs, 22, 1700), 98, 284, 22, busy ? accent_ : muted);
    ui::Canvas canvas{list, fonts_, 0, time_};
    if (!results_.items().empty())
        results_.draw(canvas);
    ui::Hint hints[] = {{ui::Button::cross, "Download"},     {ui::Button::square, "Edit search"},
                        {ui::Button::l1, "Service", ui::Button::r1}, {ui::Button::triangle, "Search again"},
                        {ui::Button::circle, "Back"}};
    ui::HintLayout layout;
    layout.size = 30;
    layout.text_size = 22;
    layout.cy = 1025;
    ui::draw_hints(list, fonts_, dot_style(), hints, 5, 96, false, layout);
}

// ===================== files =====================
void Screen::open_file_page()
{
    page_ = Page::files;
    open_folder("");
}

void Screen::open_folder(const std::string &path)
{
    folder_ = path;
    entries_.clear();
    std::vector<ui::ListItem> items;
    if (path.empty())
    {
        // Roots: USB drives, then the app's downloads.
        for (const auto &root : paths_.usb_roots())
            entries_.push_back({root, "USB drive " + root.substr(root.size() - 1), true, 0});
        entries_.push_back({paths_.subtitles, "Downloaded subtitles", true, 0});
        entries_.push_back({paths_.data, "App folder", true, 0});
    }
    else
    {
        for (auto &e : subs::list_folder(path))
            if (e.directory || subs::is_subtitle_name(e.name))
                entries_.push_back(std::move(e));
    }
    for (const auto &e : entries_)
    {
        ui::ListItem item;
        item.title = e.name;
        item.chevron = e.directory;
        if (!e.directory)
        {
            char size[32];
            std::snprintf(size, sizeof(size), "%.0f KB", double(e.size) / 1024.0);
            item.value = size;
        }
        items.push_back(item);
    }
    files_.set_items(std::move(items));
    files_.set_focus(0);
    files_.set_active(true);
}

void Screen::handle_files(const InputFrame &input, ui::Feedback &feedback)
{
    if (input.is_pressed(Action::back))
    {
        feedback.play(audio::Cue::back);
        if (folder_.empty())
        {
            page_ = return_page_ == Page::files ? Page::home : return_page_;
            return;
        }
        bool root = false;
        for (const auto &r : paths_.usb_roots())
            root = root || folder_ == r;
        if (root || folder_ == paths_.subtitles || folder_ == paths_.data)
            open_folder("");
        else
            open_folder(folder_.substr(0, folder_.find_last_of('/')));
        return;
    }
    if (files_.handle(input, feedback) != ui::Event::activated || entries_.empty())
        return;
    const auto entry = entries_[size_t(files_.focus())];
    if (entry.directory)
    {
        open_folder(entry.path);
        return;
    }
    std::string error;
    if (load_subtitle(entry.path, error))
    {
        toast_ = "Subtitles loaded: " + entry.name;
        page_ = return_page_ == Page::files ? Page::home : return_page_;
    }
    else
        toast_ = error;
    toast_time_ = 4;
}

void Screen::draw_files(const std::string &clock)
{
    auto &list = page_list_;
    draw_header(list, "Load subtitle file", clock);
    ui::text(list, fonts_.display, doto_.fit(folder_.empty() ? "Choose a drive" : folder_, 24, 1700), 98, 226, 24, muted);
    ui::Canvas canvas{list, fonts_, 0, time_};
    if (entries_.empty())
        ui::text(list, fonts_.display, "No folders or subtitle files here", 98, 320, 28, muted);
    else
        files_.draw(canvas);
    ui::Hint hints[] = {{ui::Button::cross, "Open"}, {ui::Button::circle, "Back"}};
    ui::HintLayout layout;
    layout.size = 30;
    layout.text_size = 22;
    layout.cy = 1025;
    ui::draw_hints(list, fonts_, dot_style(), hints, 2, 96, false, layout);
}
} // namespace uhd
