// UHD Player - Online subtitle search and download: OpenSubtitles.com and SubDL.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "subs/providers.hpp"
#include "media/regions.hpp"
#include "net/http.hpp"
#include "subs/subtitles.hpp"
#include "third_party/nlohmann/json.hpp"
#include <algorithm>
#include <cctype>

namespace subs
{
using nlohmann::json;

const char *provider_name(Provider p)
{
    return p == Provider::opensubtitles ? "OpenSubtitles" : "SubDL";
}

bool configured(Provider p, const Accounts &a)
{
    return p == Provider::opensubtitles ? !a.opensubtitles_key.empty() : !a.subdl_key.empty();
}

namespace
{
std::string join(const std::vector<std::string> &items, const char *separator, bool upper)
{
    std::string out;
    for (auto item : items)
    {
        if (upper)
            for (auto &c : item)
                c = char(std::toupper(static_cast<unsigned char>(c)));
        out += (out.empty() ? "" : separator) + item;
    }
    return out;
}

std::string api_message(const net::Response &r)
{
    if (!r.status)
        return r.error.empty() ? "No connection" : r.error;
    const auto body = json::parse(r.body, nullptr, false);
    if (body.is_object())
    {
        if (body.contains("message") && body["message"].is_string())
            return body["message"].get<std::string>();
        if (body.contains("error") && body["error"].is_string())
            return body["error"].get<std::string>();
        if (body.contains("errors") && body["errors"].is_array() && !body["errors"].empty() &&
            body["errors"][0].is_string())
            return body["errors"][0].get<std::string>();
    }
    if (r.status == 401 || r.status == 403)
        return "The API key was refused";
    if (r.status == 429)
        return "Too many requests; try again shortly";
    return "The service answered " + std::to_string(r.status);
}

// ---------------- OpenSubtitles ----------------
std::string os_base(const Accounts &a)
{
    return a.opensubtitles_base.empty() ? "https://api.opensubtitles.com/api/v1"
                                        : "https://" + a.opensubtitles_base + "/api/v1";
}

net::Headers os_headers(const Accounts &a, bool json_body)
{
    net::Headers h = {{"Api-Key", a.opensubtitles_key}, {"Accept", "application/json"}};
    if (json_body)
        h.push_back({"Content-Type", "application/json"});
    if (!a.opensubtitles_token.empty())
        h.push_back({"Authorization", "Bearer " + a.opensubtitles_token});
    return h;
}

bool os_login(Accounts &a, std::string &error)
{
    if (a.opensubtitles_user.empty() || !a.opensubtitles_token.empty())
        return true; // anonymous use is allowed, with a smaller daily quota
    const json body = {{"username", a.opensubtitles_user}, {"password", a.opensubtitles_password}};
    const auto r = net::request("POST", "https://api.opensubtitles.com/api/v1/login", os_headers(a, true), body.dump());
    if (r.status != 200)
    {
        error = "OpenSubtitles login: " + api_message(r);
        return false;
    }
    const auto j = json::parse(r.body, nullptr, false);
    if (!j.is_object() || !j.contains("token") || !j["token"].is_string())
    {
        error = "OpenSubtitles login: unexpected answer";
        return false;
    }
    a.opensubtitles_token = j["token"].get<std::string>();
    if (j.contains("base_url") && j["base_url"].is_string())
        a.opensubtitles_base = j["base_url"].get<std::string>();
    return true;
}

std::vector<Result> os_search(const Query &q, Accounts &a, std::string &error)
{
    std::vector<Result> results;
    if (!os_login(a, error))
        return results;
    std::vector<std::string> langs = q.languages;
    std::sort(langs.begin(), langs.end()); // the API wants them sorted
    std::string url = os_base(a) + "/subtitles?query=" + net::escape(q.text);
    if (!langs.empty())
        url += "&languages=" + join(langs, ",", false);
    if (q.year)
        url += "&year=" + std::to_string(q.year);
    if (q.season)
        url += "&season_number=" + std::to_string(q.season);
    if (q.episode)
        url += "&episode_number=" + std::to_string(q.episode);
    const auto r = net::request("GET", url, os_headers(a, false));
    if (r.status != 200)
    {
        error = "OpenSubtitles: " + api_message(r);
        return results;
    }
    const auto j = json::parse(r.body, nullptr, false);
    if (!j.is_object() || !j.contains("data") || !j["data"].is_array())
    {
        error = "OpenSubtitles: unexpected answer";
        return results;
    }
    for (const auto &item : j["data"])
    {
        if (!item.contains("attributes"))
            continue;
        const auto &at = item["attributes"];
        if (!at.contains("files") || !at["files"].is_array() || at["files"].empty())
            continue;
        const auto &file = at["files"][0];
        Result res;
        res.provider = Provider::opensubtitles;
        if (file.contains("file_id") && file["file_id"].is_number())
            res.id = std::to_string(file["file_id"].get<int64_t>());
        else
            continue;
        res.title = at.value("release", std::string());
        if (res.title.empty())
            res.title = file.value("file_name", std::string("Subtitle"));
        res.language = at.value("language", std::string());
        res.downloads = at.value("download_count", 0);
        res.hearing_impaired = at.value("hearing_impaired", false);
        const bool machine = at.value("machine_translated", false) || at.value("ai_translated", false);
        res.detail = std::to_string(res.downloads) + " downloads";
        if (res.hearing_impaired)
            res.detail += " · SDH";
        if (machine)
            res.detail += " · machine translated";
        results.push_back(std::move(res));
    }
    return results;
}

std::string os_fetch(const Result &res, Accounts &a, const std::string &dir, std::string &error)
{
    if (!os_login(a, error))
        return {};
    const json body = {{"file_id", std::strtoll(res.id.c_str(), nullptr, 10)}};
    const auto r = net::request("POST", os_base(a) + "/download", os_headers(a, true), body.dump());
    if (r.status != 200)
    {
        error = "OpenSubtitles: " + api_message(r);
        return {};
    }
    const auto j = json::parse(r.body, nullptr, false);
    if (!j.is_object() || !j.contains("link") || !j["link"].is_string())
    {
        error = "OpenSubtitles: " + api_message(r);
        return {};
    }
    std::string name = j.value("file_name", std::string("subtitle.srt"));
    for (auto &c : name)
        if (c == '/' || c == '\\')
            c = '_';
    const std::string path = dir + "/" + name;
    if (!net::download(j["link"].get<std::string>(), path, {}, error))
        return {};
    return path;
}

// ---------------- SubDL ----------------
std::string lower(std::string t)
{
    for (auto &c : t)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return t;
}

// SubDL reports "EN", "eng" or "english"; returns ISO 639-1.
std::string language_code(const std::string &value)
{
    const std::string l = lower(value);
    if (l.size() <= 3)
        return media::iso639_1(l);
    for (const char *code : {"en", "ar", "fr", "de", "es", "it", "pt", "ru", "tr", "fa", "ur", "he", "nl", "sv",
                             "no", "da", "fi", "pl", "cs", "hu", "el", "ro", "bg", "hr", "sr", "ja", "ko", "zh",
                             "th", "id", "ms", "vi", "uk", "hi", "bn"})
        if (l.rfind(lower(media::language_label(code)), 0) == 0)
            return code;
    return l;
}
std::vector<Result> subdl_search(const Query &q, const Accounts &a, std::string &error)
{
    std::vector<Result> results;
    std::string url = "https://api.subdl.com/api/v1/subtitles?api_key=" + net::escape(a.subdl_key) +
                      "&film_name=" + net::escape(q.text) + "&subs_per_page=30";
    if (!q.languages.empty())
        url += "&languages=" + join(q.languages, ",", true);
    if (q.year)
        url += "&year=" + std::to_string(q.year);
    if (q.season)
        url += "&type=tv&season_number=" + std::to_string(q.season);
    if (q.episode)
        url += "&episode_number=" + std::to_string(q.episode);
    const auto r = net::request("GET", url);
    const auto j = json::parse(r.body, nullptr, false);
    if (r.status != 200 || !j.is_object() || !j.value("status", false))
    {
        error = "SubDL: " + api_message(r);
        return results;
    }
    if (!j.contains("subtitles") || !j["subtitles"].is_array())
        return results;
    for (const auto &s : j["subtitles"])
    {
        Result res;
        res.provider = Provider::subdl;
        res.id = s.value("url", std::string());
        if (res.id.empty())
            continue;
        res.title = s.value("release_name", s.value("name", std::string("Subtitle")));
        res.language = language_code(s.value("language", s.value("lang", std::string())));
        res.hearing_impaired = s.value("hi", false);
        res.detail = res.hearing_impaired ? "SDH" : "";
        if (s.contains("full_season") && s["full_season"].is_boolean() && s["full_season"].get<bool>())
            res.detail += res.detail.empty() ? "Season pack" : " · season pack";
        results.push_back(std::move(res));
    }
    return results;
}

std::string subdl_fetch(const Result &res, const Accounts &a, const std::string &dir, const std::string &lang,
                        std::string &error)
{
    const std::string url = res.id.rfind("/subtitle/", 0) == 0 ? "https://dl.subdl.com" + res.id
                                                               : "https://dl.subdl.com/subtitle/" + res.id;
    const std::string archive = dir + "/subdl-download.zip";
    if (!net::download(url, archive, {{"x-api-key", a.subdl_key}}, error))
    {
        error = "SubDL: " + error;
        return {};
    }
    const std::string path = extract_archive(archive, dir, lang, error);
    std::remove(archive.c_str());
    return path;
}
} // namespace

std::vector<Result> search(Provider p, const Query &q, Accounts &a, std::string &error)
{
    if (!configured(p, a))
    {
        error = std::string(provider_name(p)) + " needs an API key (Settings › Subtitle services)";
        return {};
    }
    if (q.text.empty())
    {
        error = "Enter a title to search for";
        return {};
    }
    return p == Provider::opensubtitles ? os_search(q, a, error) : subdl_search(q, a, error);
}

std::string fetch(const Result &r, Accounts &a, const std::string &dir, std::string &error)
{
    return r.provider == Provider::opensubtitles ? os_fetch(r, a, dir, error)
                                                 : subdl_fetch(r, a, dir, r.language, error);
}

std::string clean_title(const std::string &label)
{
    std::string text;
    for (char c : label)
        text += (c == '_' || c == '.') ? ' ' : c;
    // Drop trailing disc/side markers and common release words.
    static const char *const noise[] = {" DISC", " DISK", " D1", " D2", " BLURAY", " BLU RAY", " UHD", " 4K",
                                        " BD", " DVD", " SIDE A", " SIDE B", " WS", " FS", " PAL", " NTSC"};
    std::string upper = text;
    for (auto &c : upper)
        c = char(std::toupper(static_cast<unsigned char>(c)));
    for (const char *n : noise)
    {
        const auto at = upper.find(n);
        if (at != std::string::npos && at > 2)
        {
            text.resize(at);
            upper.resize(at);
        }
    }
    while (!text.empty() && text.back() == ' ')
        text.pop_back();
    // Title Case when the label is all capitals.
    bool all_caps = std::none_of(text.begin(), text.end(), [](char c) { return std::islower(static_cast<unsigned char>(c)); });
    if (all_caps)
    {
        bool start = true;
        for (auto &c : text)
        {
            c = start ? char(std::toupper(static_cast<unsigned char>(c))) : char(std::tolower(static_cast<unsigned char>(c)));
            start = c == ' ';
        }
    }
    return text;
}
} // namespace subs
