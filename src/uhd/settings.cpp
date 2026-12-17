// UHD Player - Saved preferences.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "uhd/settings.hpp"
#include "third_party/nlohmann/json.hpp"
#include <cstdio>
#include "core/save_file.hpp"
#include <sys/stat.h>

namespace uhd
{
using nlohmann::json;

namespace
{
template <typename T> void get(const json &j, const char *key, T &out)
{
    if (j.contains(key) && !j[key].is_null())
    {
        if constexpr (std::is_same_v<T, std::string>)
        {
            if (j[key].is_string())
                out = j[key].get<std::string>();
        }
        else if constexpr (std::is_same_v<T, bool>)
        {
            if (j[key].is_boolean())
                out = j[key].get<bool>();
        }
        else
        {
            if (j[key].is_number())
                out = j[key].get<T>();
        }
    }
}
} // namespace

bool Settings::load(const std::string &path)
{
    std::string text;
    if (!hui::save::read_file(path, &text, 1u << 20))
        return false;
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object())
        return false;
    get(j, "dvd_region", dvd_region);
    std::string br;
    get(j, "bluray_region", br);
    if (br == "A" || br == "B" || br == "C")
        bluray_region = br[0];
    get(j, "use_menus", use_menus);
    get(j, "autoplay", autoplay);
    get(j, "audio_language", languages.audio);
    get(j, "subtitle_language", languages.subtitle);
    get(j, "menu_language", languages.menu);
    if (j.contains("subtitle_style") && j["subtitle_style"].is_object())
    {
        const auto &s = j["subtitle_style"];
        get(s, "font", subtitle_style.font);
        get(s, "size", subtitle_style.size);
        get(s, "color", subtitle_style.color);
        get(s, "outline_color", subtitle_style.outline_color);
        get(s, "outline", subtitle_style.outline);
        get(s, "shadow", subtitle_style.shadow);
        get(s, "box", subtitle_style.box);
        get(s, "margin", subtitle_style.margin);
        get(s, "bold", subtitle_style.bold);
        get(s, "override_ass", subtitle_style.override_ass);
    }
    get(j, "subtitle_encoding", subtitle_encoding);
    if (j.contains("search_languages") && j["search_languages"].is_array())
    {
        search_languages.clear();
        for (const auto &l : j["search_languages"])
            if (l.is_string())
                search_languages.push_back(l.get<std::string>());
    }
    if (j.contains("accounts") && j["accounts"].is_object())
    {
        const auto &a = j["accounts"];
        get(a, "opensubtitles_api_key", accounts.opensubtitles_key);
        get(a, "opensubtitles_username", accounts.opensubtitles_user);
        get(a, "opensubtitles_password", accounts.opensubtitles_password);
        get(a, "subdl_api_key", accounts.subdl_key);
    }
    get(j, "hdr_peak", tuning.hdr_peak);
    get(j, "sdr_white", tuning.sdr_white);
    get(j, "saturation", tuning.saturation);
    get(j, "scaling", tuning.scaling);
    get(j, "deinterlace", deinterlace);
    get(j, "audio_delay_ms", audio_delay_ms);
    get(j, "volume", volume);
    get(j, "accent", accent);
    get(j, "reduced_motion", reduced_motion);
    return true;
}

bool Settings::save(const std::string &path) const
{
    const json j = {
        {"dvd_region", dvd_region},
        {"bluray_region", std::string(1, bluray_region)},
        {"use_menus", use_menus},
        {"autoplay", autoplay},
        {"audio_language", languages.audio},
        {"subtitle_language", languages.subtitle},
        {"menu_language", languages.menu},
        {"subtitle_style",
         {{"font", subtitle_style.font},
          {"size", subtitle_style.size},
          {"color", subtitle_style.color},
          {"outline_color", subtitle_style.outline_color},
          {"outline", subtitle_style.outline},
          {"shadow", subtitle_style.shadow},
          {"box", subtitle_style.box},
          {"margin", subtitle_style.margin},
          {"bold", subtitle_style.bold},
          {"override_ass", subtitle_style.override_ass}}},
        {"subtitle_encoding", subtitle_encoding},
        {"search_languages", search_languages},
        {"accounts",
         {{"opensubtitles_api_key", accounts.opensubtitles_key},
          {"opensubtitles_username", accounts.opensubtitles_user},
          {"opensubtitles_password", accounts.opensubtitles_password},
          {"subdl_api_key", accounts.subdl_key}}},
        {"hdr_peak", tuning.hdr_peak},
        {"sdr_white", tuning.sdr_white},
        {"saturation", tuning.saturation},
        {"scaling", tuning.scaling},
        {"deinterlace", deinterlace},
        {"audio_delay_ms", audio_delay_ms},
        {"volume", volume},
        {"accent", accent},
        {"reduced_motion", reduced_motion},
    };
    if (!hui::save::write_atomic(path, j.dump(2)).empty())
        return false;
    chmod(path.c_str(), 0600); // it holds the services' keys
    return true;
}

int Settings::import_accounts(const std::string &path)
{
    std::string text;
    if (!hui::save::read_file(path, &text, 1u << 20))
        return 0;
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object())
        return 0;
    int taken = 0;
    auto take = [&](const char *key, std::string &out) {
        if (j.contains(key) && j[key].is_string() && !j[key].get<std::string>().empty())
        {
            out = j[key].get<std::string>();
            ++taken;
        }
    };
    take("opensubtitles_api_key", accounts.opensubtitles_key);
    take("opensubtitles_username", accounts.opensubtitles_user);
    take("opensubtitles_password", accounts.opensubtitles_password);
    take("subdl_api_key", accounts.subdl_key);
    accounts.opensubtitles_token.clear();
    return taken;
}

std::vector<std::string> Paths::usb_roots() const
{
    std::vector<std::string> roots;
    for (int i = 0; i < 8; ++i)
    {
        const std::string path = "/mnt/usb" + std::to_string(i);
        struct stat st
        {
        };
        if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
            roots.push_back(path);
    }
    return roots;
}
} // namespace uhd
