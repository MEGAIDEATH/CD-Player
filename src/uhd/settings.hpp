// UHD Player - Saved preferences.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "media/source.hpp"
#include "subs/providers.hpp"
#include "subs/subtitles.hpp"
#include "video/video_out.hpp"
#include <string>
#include <vector>

namespace uhd
{
struct Settings
{
    // Regions used when a disc does not say which it needs.
    int dvd_region = 2;
    char bluray_region = 'B';
    bool use_menus = true;   // play the disc's own menu when it has one
    bool autoplay = false;   // start a disc as soon as it is inserted
    media::Languages languages{"en", "", "en"};
    subs::Style subtitle_style;
    int subtitle_encoding = 0; // subs::Encoding
    std::vector<std::string> search_languages{"ar", "en"};
    subs::Accounts accounts;
    video::Tuning tuning;
    bool deinterlace = true;
    int audio_delay_ms = 0;
    float volume = 1.f;
    unsigned accent = 24; // "Blue"
    bool reduced_motion = false;

    bool load(const std::string &path);
    bool save(const std::string &path) const;
    // Merges keys from a JSON file a user copied over (USB or FTP); returns
    // the number of values taken.
    int import_accounts(const std::string &path);
};

// Folders the app reads and writes.
struct Paths
{
    std::string assets;   // read-only: fonts, sounds
    std::string data;     // settings.json, discs.json, logs
    std::string config;   // libaacs/libbdplus XDG folder: aacs/KEYDB.cfg, bdplus/vm0
    std::string cache;
    std::string subtitles; // downloads
    std::string fonts;     // the user's own subtitle fonts
    std::vector<std::string> usb_roots() const;
};
} // namespace uhd
