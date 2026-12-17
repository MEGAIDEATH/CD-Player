// UHD Player - Region detection, per-disc overrides and language codes.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/regions.hpp"
#include "media/source.hpp"
#include "third_party/nlohmann/json.hpp"
#include <algorithm>
#include <cstdio>
#include "core/save_file.hpp"
#include <set>

namespace media
{
namespace
{
uint32_t be32(const uint8_t *p)
{
    return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3];
}
constexpr uint32_t psr20 = 0x80000014;
} // namespace

int movie_object_regions(const uint8_t *data, size_t size)
{
    if (size < 50 || std::string_view(reinterpret_cast<const char *>(data), 4) != "MOBJ")
        return 0;
    size_t at = 40;
    const uint32_t length = be32(data + at);
    if (at + 4 + length > size)
        return 0;
    const unsigned objects = unsigned(data[at + 8]) << 8 | data[at + 9];
    at += 10;
    int mask = 0;
    for (unsigned o = 0; o < objects && at + 4 <= size; ++o)
    {
        const unsigned commands = unsigned(data[at + 2]) << 8 | data[at + 3];
        at += 4;
        std::set<uint32_t> holds; // GPRs currently holding PSR20
        for (unsigned c = 0; c < commands && at + 12 <= size; ++c, at += 12)
        {
            const uint32_t word = be32(data + at), dst = be32(data + at + 4), src = be32(data + at + 8);
            const unsigned grp = (word >> 27) & 3, set_opt = word & 31, cmp_opt = (word >> 8) & 15;
            const bool imm_dst = (word >> 23) & 1, imm_src = (word >> 22) & 1;
            auto is_region = [&](uint32_t operand, bool immediate) {
                return !immediate && (operand == psr20 || holds.count(operand));
            };
            auto note = [&](uint32_t value) {
                if (value >= 1 && value <= 7)
                    mask |= int(value);
            };
            if (grp == 2 && ((word >> 24) & 7) == 0) // set
            {
                if (set_opt == 1 && !imm_src && src == psr20 && !imm_dst)
                    holds.insert(dst); // move GPR, PSR20
                else if (set_opt == 1 && !imm_dst)
                    holds.erase(dst);
                else if ((set_opt == 9 || set_opt == 10) && is_region(dst, imm_dst) && imm_src)
                    note(src); // and/or with a region bit
            }
            else if (grp == 1 && cmp_opt >= 1 && cmp_opt <= 7) // compare
            {
                if (is_region(dst, imm_dst) && imm_src)
                    note(src);
                else if (is_region(src, imm_src) && imm_dst)
                    note(dst);
            }
        }
    }
    return mask == 7 ? 0 : mask;
}

int choose_dvd_region(int disc_mask, int preferred)
{
    if (disc_mask < 0)
        return preferred >= 1 && preferred <= 8 ? preferred : 2;
    auto allowed = [&](int r) { return r >= 1 && r <= 8 && !(disc_mask & (1 << (r - 1))); };
    if (allowed(preferred))
        return preferred;
    for (int r = 1; r <= 8; ++r)
        if (allowed(r))
            return r;
    return preferred >= 1 && preferred <= 8 ? preferred : 1;
}

char choose_bluray_region(int disc_mask, char preferred)
{
    const int bit = preferred == 'A' ? 1 : preferred == 'C' ? 4 : 2;
    if (!disc_mask || (disc_mask & bit))
        return preferred ? preferred : 'B';
    return disc_mask & 1 ? 'A' : disc_mask & 2 ? 'B' : 'C';
}

std::string dvd_regions_text(int disc_mask)
{
    if (disc_mask < 0)
        return "Unknown";
    std::string text;
    for (int r = 1; r <= 8; ++r)
        if (!(disc_mask & (1 << (r - 1))))
            text += (text.empty() ? "" : ", ") + std::to_string(r);
    if (text == "1, 2, 3, 4, 5, 6, 7, 8")
        return "All regions";
    return text.empty() ? "None" : text;
}

std::string bluray_regions_text(int disc_mask)
{
    if (!disc_mask)
        return "Not checked";
    std::string text;
    for (int i = 0; i < 3; ++i)
        if (disc_mask & (1 << i))
            text += (text.empty() ? "" : ", ") + std::string(1, char('A' + i));
    return text;
}

namespace
{
struct Language
{
    const char *one, *two, *alt, *name;
};
constexpr Language languages[] = {
    {"en", "eng", "eng", "English"},   {"ar", "ara", "ara", "Arabic"},
    {"fr", "fra", "fre", "French"},    {"de", "deu", "ger", "German"},
    {"es", "spa", "spa", "Spanish"},   {"it", "ita", "ita", "Italian"},
    {"pt", "por", "por", "Portuguese"},{"ru", "rus", "rus", "Russian"},
    {"ja", "jpn", "jpn", "Japanese"},  {"zh", "zho", "chi", "Chinese"},
    {"ko", "kor", "kor", "Korean"},    {"tr", "tur", "tur", "Turkish"},
    {"fa", "fas", "per", "Persian"},   {"ur", "urd", "urd", "Urdu"},
    {"hi", "hin", "hin", "Hindi"},     {"he", "heb", "heb", "Hebrew"},
    {"nl", "nld", "dut", "Dutch"},     {"sv", "swe", "swe", "Swedish"},
    {"no", "nor", "nor", "Norwegian"}, {"da", "dan", "dan", "Danish"},
    {"fi", "fin", "fin", "Finnish"},   {"pl", "pol", "pol", "Polish"},
    {"cs", "ces", "cze", "Czech"},     {"hu", "hun", "hun", "Hungarian"},
    {"el", "ell", "gre", "Greek"},     {"th", "tha", "tha", "Thai"},
    {"id", "ind", "ind", "Indonesian"},{"ms", "msa", "may", "Malay"},
    {"vi", "vie", "vie", "Vietnamese"},{"uk", "ukr", "ukr", "Ukrainian"},
    {"ro", "ron", "rum", "Romanian"},  {"bg", "bul", "bul", "Bulgarian"},
    {"hr", "hrv", "hrv", "Croatian"},  {"sr", "srp", "srp", "Serbian"},
    {"sk", "slk", "slo", "Slovak"},    {"sl", "slv", "slv", "Slovenian"},
    {"is", "isl", "ice", "Icelandic"}, {"ta", "tam", "tam", "Tamil"},
    {"te", "tel", "tel", "Telugu"},    {"bn", "ben", "ben", "Bengali"},
};
std::string lower(std::string s)
{
    for (auto &c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
} // namespace

std::string iso639_2(const std::string &code)
{
    const auto c = lower(code);
    for (const auto &l : languages)
        if (c == l.one)
            return l.two;
    return c.size() == 3 ? c : "eng";
}

std::string iso639_1(const std::string &code)
{
    const auto c = lower(code);
    for (const auto &l : languages)
        if (c == l.two || c == l.alt || c == l.one)
            return l.one;
    return c;
}

std::string language_label(const std::string &code)
{
    const auto c = lower(code);
    if (c.empty() || c == "und" || c == "xx")
        return "Unknown";
    for (const auto &l : languages)
        if (c == l.one || c == l.two || c == l.alt)
            return l.name;
    std::string upper = code;
    for (auto &ch : upper)
        ch = char(std::toupper(static_cast<unsigned char>(ch)));
    return upper;
}

std::string language_name(const std::string &code)
{
    return iso639_1(code);
}

std::string format_time(int64_t ticks, bool hours)
{
    const int64_t s = std::max<int64_t>(0, ticks / ticks_per_second);
    char text[32];
    if (hours || s >= 3600)
        std::snprintf(text, sizeof(text), "%d:%02d:%02d", int(s / 3600), int(s / 60 % 60), int(s % 60));
    else
        std::snprintf(text, sizeof(text), "%d:%02d", int(s / 60), int(s % 60));
    return text;
}

// ---- per-disc settings ----
DiscSettings DiscStore::get(const std::string &id) const
{
    auto found = discs_.find(id);
    return found == discs_.end() ? DiscSettings{} : found->second;
}

void DiscStore::put(const std::string &id, const DiscSettings &settings)
{
    if (id.empty())
        return;
    discs_[id] = settings;
    save();
}

void DiscStore::load()
{
    std::string text;
    if (!hui::save::read_file(path_, &text, 8u << 20))
        return;
    const auto json = nlohmann::json::parse(text, nullptr, false);
    if (!json.is_object())
        return;
    for (const auto &[id, d] : json.items())
    {
        DiscSettings s;
        s.dvd_region = d.value("dvd_region", 0);
        const std::string br = d.value("bluray_region", std::string());
        s.bluray_region = br.empty() ? 0 : br[0];
        s.audio = d.value("audio", -1);
        s.subtitle = d.value("subtitle", -1);
        s.external_subtitle = d.value("external_subtitle", std::string());
        s.subtitle_delay_ms = d.value("subtitle_delay_ms", int64_t(0));
        s.resume = d.value("resume", int64_t(0));
        s.resume_title = d.value("resume_title", 0);
        s.name = d.value("name", std::string());
        s.kind = d.value("kind", 0);
        s.duration = d.value("duration", int64_t(0));
        s.last_played = d.value("last_played", int64_t(0));
        discs_[id] = s;
    }
}

void DiscStore::save() const
{
    nlohmann::json json = nlohmann::json::object();
    for (const auto &[id, s] : discs_)
        json[id] = {{"dvd_region", s.dvd_region},
                    {"bluray_region", s.bluray_region ? std::string(1, s.bluray_region) : ""},
                    {"audio", s.audio},
                    {"subtitle", s.subtitle},
                    {"external_subtitle", s.external_subtitle},
                    {"subtitle_delay_ms", s.subtitle_delay_ms},
                    {"resume", s.resume},
                    {"resume_title", s.resume_title},
                    {"name", s.name},
                    {"kind", s.kind},
                    {"duration", s.duration},
                    {"last_played", s.last_played}};
    hui::save::write_atomic(path_, json.dump(1));
}

std::vector<std::pair<std::string, DiscSettings>> DiscStore::recent(size_t max) const
{
    std::vector<std::pair<std::string, DiscSettings>> list;
    for (const auto &[id, s] : discs_)
        if (s.last_played > 0)
            list.emplace_back(id, s);
    std::sort(list.begin(), list.end(),
              [](const auto &a, const auto &b) { return a.second.last_played > b.second.last_played; });
    if (list.size() > max)
        list.resize(max);
    return list;
}
} // namespace media
