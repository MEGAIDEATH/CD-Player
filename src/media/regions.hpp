// UHD Player - Region detection, per-disc overrides and language codes.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "disc/reader.hpp"
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace media
{
// Blu-ray: scans HDMV movie objects for tests of PSR20 (the player region:
// 1 = A, 2 = B, 4 = C) and returns the regions the disc checks for. 0 if the
// disc doesn't test the region in HDMV (region-free, or BD-J).
int movie_object_regions(const uint8_t *data, size_t size);
int bluray_disc_regions(std::shared_ptr<disc::Reader>);

// Picks the player region for a disc: the user's per-disc choice, otherwise
// the preferred region when the disc allows it, otherwise the first region
// the disc allows.
int choose_dvd_region(int disc_mask, int preferred); // returns 1..8
char choose_bluray_region(int disc_mask, char preferred); // 'A' / 'B' / 'C'
std::string dvd_regions_text(int disc_mask);  // "2, 4" ("All" when region-free)
std::string bluray_regions_text(int disc_mask);

std::string iso639_2(const std::string &two_letter); // en -> eng
std::string iso639_1(const std::string &three_letter); // eng -> en
std::string language_label(const std::string &code); // en / eng -> English

// Per-disc settings that persist between launches.
struct DiscSettings
{
    int dvd_region = 0;      // 0 automatic
    char bluray_region = 0;  // 0 automatic
    int audio = -1;          // disc stream id, -1 = disc default / unknown
    int subtitle = -1;       // -1 = off/automatic, disc stream id otherwise
    std::string external_subtitle; // path of the last external file used
    int64_t subtitle_delay_ms = 0;
    int64_t resume = 0;      // 90 kHz
    int resume_title = 0;
    // For the recent-discs list.
    std::string name;        // disc display name
    int kind = 0;            // media::DiscKind
    int64_t duration = 0;    // 90 kHz, of the resumed title
    int64_t last_played = 0; // unix seconds; 0 = never played
};

class DiscStore
{
  public:
    explicit DiscStore(std::string path) : path_(std::move(path)) { load(); }
    DiscSettings get(const std::string &disc_id) const;
    void put(const std::string &disc_id, const DiscSettings &);
    // Discs played before, newest first (only those with last_played > 0).
    std::vector<std::pair<std::string, DiscSettings>> recent(size_t max) const;

  private:
    void load();
    void save() const;
    std::string path_;
    std::map<std::string, DiscSettings> discs_;
};
} // namespace media
