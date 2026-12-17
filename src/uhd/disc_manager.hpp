// UHD Player - Watches the USB drive and prepares discs for playback.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "media/regions.hpp"
#include "media/source.hpp"
#include "uhd/settings.hpp"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace uhd
{
enum class DriveState : uint8_t
{
    no_drive,
    empty,
    loading,
    ready,
    error,
};

struct DiscInfo
{
    DriveState state = DriveState::no_drive;
    std::string drive;       // "PIONEER BD-RW BDR-XD08"
    std::string message;     // status or error for the user
    media::DiscKind kind = media::DiscKind::dvd;
    std::string name, id, search_name;
    std::vector<media::Title> titles;
    bool menu_available = false;
    std::string menu_status;
    int disc_regions = 0;     // DVD: mask of regions NOT allowed (-1 unknown); BD: regions tested
    std::string regions_text; // what the disc allows
    int player_dvd_region = 0;
    char player_bluray_region = 0;
    bool region_override = false;
    uint64_t revision = 0;
};

class DiscManager
{
  public:
    DiscManager(const Paths &, Settings &, media::DiscStore &);
    ~DiscManager();
    void start();
    void stop();
    // Host tests: use a disc image instead of the USB drive.
    void use_image(const std::string &path) { image_ = path; }

    DiscInfo info() const;
    // Asks for a playable source in the background; ready() hands it over.
    void prepare();
    std::unique_ptr<media::Source> take_source();
    bool preparing() const { return preparing_.load(); }
    void eject();
    // Changes the region for the current disc (0 = automatic) and reloads it.
    void set_region(int dvd_region, char bluray_region);
    void reload();

  private:
    void loop();
    void load_disc();
    void unload();
    std::unique_ptr<media::Source> make_source(std::string &error);
    void set(const DiscInfo &);

    const Paths &paths_;
    Settings &settings_;
    media::DiscStore &store_;
    std::string image_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    DiscInfo info_;
    std::shared_ptr<disc::Device> device_;
    std::shared_ptr<disc::Reader> reader_;
    std::unique_ptr<media::Source> ready_;
    std::atomic<bool> preparing_{false}, want_source_{false}, want_eject_{false}, want_reload_{false};
    std::atomic<bool> stop_{false};
    bool loaded_ = false;
    std::thread thread_;
};
} // namespace uhd
