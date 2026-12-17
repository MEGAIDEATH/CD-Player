// UHD Player - Online subtitle search and download: OpenSubtitles.com and SubDL.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace subs
{
enum class Provider : uint8_t
{
    opensubtitles,
    subdl,
};

struct Accounts
{
    std::string opensubtitles_key, opensubtitles_user, opensubtitles_password;
    std::string subdl_key;
    std::string opensubtitles_token, opensubtitles_base; // filled after login
};

struct Result
{
    Provider provider = Provider::opensubtitles;
    std::string id;       // OpenSubtitles file_id; SubDL relative download URL
    std::string title;    // release name
    std::string language; // ISO 639-1 when known
    std::string detail;   // downloads, fps, hearing impaired...
    int downloads = 0;
    bool hearing_impaired = false;
};

struct Query
{
    std::string text;      // film or show name
    int year = 0;
    int season = 0, episode = 0;
    std::vector<std::string> languages; // ISO 639-1, e.g. {"ar", "en"}
};

const char *provider_name(Provider);
bool configured(Provider, const Accounts &);

// Blocking calls; run them off the render thread.
std::vector<Result> search(Provider, const Query &, Accounts &, std::string &error);
// Downloads into `dir` and returns the subtitle file's path (archives are unpacked).
std::string fetch(const Result &, Accounts &, const std::string &dir, std::string &error);

// Turns a disc label ("THE_DARK_KNIGHT_DISC1") into a search text ("The Dark Knight").
std::string clean_title(const std::string &label);
} // namespace subs
