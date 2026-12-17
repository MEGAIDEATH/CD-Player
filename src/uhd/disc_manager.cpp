// UHD Player - Watches the USB drive and prepares discs for playback.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "uhd/disc_manager.hpp"
#include "platform/ps5/system.hpp"
#include "subs/providers.hpp"
#include <chrono>

namespace uhd
{
DiscManager::DiscManager(const Paths &paths, Settings &settings, media::DiscStore &store)
    : paths_(paths), settings_(settings), store_(store)
{
}

DiscManager::~DiscManager()
{
    stop();
}

void DiscManager::start()
{
    stop_ = false;
    thread_ = std::thread([this] { loop(); });
}

void DiscManager::stop()
{
    if (!thread_.joinable())
        return;
    stop_ = true;
    wake_.notify_all();
    thread_.join();
}

DiscInfo DiscManager::info() const
{
    std::lock_guard lock(mutex_);
    return info_;
}

void DiscManager::set(const DiscInfo &info)
{
    std::lock_guard lock(mutex_);
    const uint64_t revision = info_.revision + 1;
    info_ = info;
    info_.revision = revision;
}

void DiscManager::prepare()
{
    want_source_ = true;
    preparing_ = true;
    wake_.notify_all();
}

std::unique_ptr<media::Source> DiscManager::take_source()
{
    std::lock_guard lock(mutex_);
    return std::move(ready_);
}

void DiscManager::eject()
{
    want_eject_ = true;
    wake_.notify_all();
}

void DiscManager::reload()
{
    want_reload_ = true;
    wake_.notify_all();
}

void DiscManager::set_region(int dvd_region, char bluray_region)
{
    DiscInfo now = info();
    auto s = store_.get(now.id);
    s.dvd_region = dvd_region;
    s.bluray_region = bluray_region;
    store_.put(now.id, s);
    reload();
}

void DiscManager::unload()
{
    {
        std::lock_guard lock(mutex_);
        ready_.reset();
    }
    reader_.reset();
    loaded_ = false;
}

std::unique_ptr<media::Source> DiscManager::make_source(std::string &error)
{
    const DiscInfo now = info();
    media::Region region;
    region.dvd = now.player_dvd_region;
    region.bluray = now.player_bluray_region;
    if (now.kind == media::DiscKind::dvd)
        return media::open_dvd(reader_, region, settings_.languages, error);
    return media::open_bluray(reader_, region, settings_.languages, paths_.config, error);
}

void DiscManager::load_disc()
{
    DiscInfo next = info();
    next.state = DriveState::loading;
    next.message = "Reading the disc…";
    set(next);
    reader_ = std::make_shared<disc::Reader>(device_);
    unsigned profile = 0;
    const disc::Media media_type = image_.empty() ? disc::current_media(*device_, &profile) : disc::Media::unknown;
    if (media_type == disc::Media::cd)
    {
        next.state = DriveState::error;
        next.message = "This is an audio CD. Use CD Player for music discs.";
        set(next);
        loaded_ = true;
        return;
    }
    std::string error, bd_error;
    std::unique_ptr<media::Source> source;
    // Blu-ray first when the drive says so (or cannot say); DVD otherwise.
    const bool try_bluray = media_type == disc::Media::bluray || media_type == disc::Media::unknown;
    media::Region region;
    if (try_bluray)
    {
        const int regions = media::bluray_disc_regions(reader_);
        next.disc_regions = regions;
        next.regions_text = media::bluray_regions_text(regions);
        region.bluray = media::choose_bluray_region(regions, settings_.bluray_region);
        source = media::open_bluray(reader_, region, settings_.languages, paths_.config, bd_error);
    }
    if (!source && media_type != disc::Media::bluray)
    {
        const int regions = media::dvd_disc_regions(*reader_);
        if (regions >= 0 || media_type == disc::Media::dvd)
        {
            next.disc_regions = regions;
            next.regions_text = media::dvd_regions_text(regions);
            region.dvd = media::choose_dvd_region(regions, settings_.dvd_region);
            source = media::open_dvd(reader_, region, settings_.languages, error);
        }
    }
    if (!source)
    {
        next.state = DriveState::error;
        next.message = !bd_error.empty() ? bd_error : !error.empty() ? error : "This disc is not a DVD or Blu-ray video disc";
        hui::sys::log("[UHD] disc not playable: %s", next.message.c_str());
        set(next);
        loaded_ = true;
        return;
    }
    next.kind = source->kind();
    next.name = source->name();
    next.id = source->disc_id();
    next.search_name = subs::clean_title(next.name);
    // A user's choice for this disc wins over detection; the source is opened
    // again with it when it differs.
    const auto stored = store_.get(next.id);
    next.region_override = false;
    if (next.kind == media::DiscKind::dvd)
    {
        next.player_dvd_region = stored.dvd_region ? stored.dvd_region : region.dvd;
        next.region_override = stored.dvd_region != 0;
        if (next.player_dvd_region != region.dvd)
        {
            region.dvd = next.player_dvd_region;
            source = media::open_dvd(reader_, region, settings_.languages, error);
        }
    }
    else
    {
        next.player_bluray_region = stored.bluray_region ? stored.bluray_region : region.bluray;
        next.region_override = stored.bluray_region != 0;
        if (next.player_bluray_region != region.bluray)
        {
            region.bluray = next.player_bluray_region;
            source = media::open_bluray(reader_, region, settings_.languages, paths_.config, error);
        }
    }
    if (!source)
    {
        next.state = DriveState::error;
        next.message = error;
        set(next);
        loaded_ = true;
        return;
    }
    next.titles = source->titles();
    next.menu_available = source->menu_available();
    next.menu_status = source->menu_status();
    next.state = DriveState::ready;
    next.message.clear();
    hui::sys::log("[UHD] disc '%s' (%s) kind %d, %zu titles, menu %d, regions %s",
                  next.name.c_str(), next.id.c_str(), int(next.kind), next.titles.size(), next.menu_available,
                  next.regions_text.c_str());
    {
        std::lock_guard lock(mutex_);
        ready_ = std::move(source);
    }
    set(next);
    loaded_ = true;
}

void DiscManager::loop()
{
    int64_t last_poll = 0;
    bool had_medium = false;
    while (!stop_.load())
    {
        {
            std::unique_lock lock(mutex_);
            wake_.wait_for(lock, std::chrono::milliseconds(250));
        }
        if (stop_.load())
            break;
        // ---- the drive ----
        if (!device_)
        {
            std::string error;
            if (!image_.empty())
                device_ = disc::open_image(image_, error);
            else
                for (const auto &name : disc::device_names())
                    if ((device_ = disc::open_device(name, error)))
                        break;
            if (!device_)
            {
                DiscInfo none;
                none.state = DriveState::no_drive;
                const bool limited = paths_.data.rfind("/download0", 0) == 0;
                if (!image_.empty())
                    none.message = "Could not open the disc image: " + error;
                else if (!error.empty())
                    none.message = "A drive was found but could not be opened (" + error + ")";
                else if (limited)
                    none.message = "No drives are visible: UHD Player started without system access. "
                                   "Enable your homebrew enabler's app jailbreak, then relaunch";
                else
                    none.message = "Connect a USB Blu-ray or DVD drive";
                if (info().state != DriveState::no_drive || info().message != none.message)
                    set(none);
                std::this_thread::sleep_for(std::chrono::milliseconds(1000));
                continue;
            }
            disc::Shared::set(device_);
            DiscInfo found;
            disc::Inquiry inquiry;
            if (disc::inquiry(*device_, inquiry).ok)
                found.drive = inquiry.vendor + " " + inquiry.product;
            found.state = DriveState::empty;
            found.message = "Insert a DVD, Blu-ray or 4K UHD Blu-ray";
            set(found);
            hui::sys::log("[UHD] drive %s", found.drive.c_str());
        }
        if (want_eject_.exchange(false))
        {
            unload();
            disc::allow_removal(*device_, true);
            disc::start_stop(*device_, false, true);
            DiscInfo empty;
            empty.drive = info().drive;
            empty.state = DriveState::empty;
            empty.message = "Insert a DVD, Blu-ray or 4K UHD Blu-ray";
            set(empty);
            had_medium = false;
            continue;
        }
        if (want_reload_.exchange(false) && loaded_)
        {
            unload();
            load_disc();
            continue;
        }
        if (want_source_.exchange(false))
        {
            std::string error;
            bool have = false;
            {
                std::lock_guard lock(mutex_);
                have = ready_ != nullptr;
            }
            if (loaded_ && reader_ && !have)
            {
                auto source = make_source(error);
                std::lock_guard lock(mutex_);
                ready_ = std::move(source);
                if (!ready_)
                {
                    info_.message = error;
                    ++info_.revision;
                }
            }
            preparing_ = false;
            continue;
        }
        // ---- the disc ----
        const int64_t now = hui::sys::monotonic_us();
        if (now - last_poll < 1000000)
            continue;
        last_poll = now;
        const auto ready = disc::test_unit_ready(*device_);
        if (!ready.ok && ready.sense.key == 0 && !ready.error.empty())
        {
            // No sense data at all: the drive was unplugged.
            hui::sys::log("[UHD] drive lost: %s", ready.error.c_str());
            unload();
            device_.reset();
            disc::Shared::set(nullptr);
            had_medium = false;
            continue;
        }
        const bool medium = ready.ok || ready.sense.changed();
        if (ready.sense.becoming_ready())
        {
            DiscInfo spinning = info();
            if (spinning.state != DriveState::loading)
            {
                spinning.state = DriveState::loading;
                spinning.message = "The disc is spinning up…";
                set(spinning);
            }
            continue;
        }
        if (medium && (!had_medium || ready.sense.changed()) && !ready.sense.becoming_ready())
        {
            had_medium = true;
            unload();
            load_disc();
        }
        else if (!medium && had_medium && ready.sense.no_medium())
        {
            had_medium = false;
            unload();
            DiscInfo empty;
            empty.drive = info().drive;
            empty.state = DriveState::empty;
            empty.message = "Insert a DVD, Blu-ray or 4K UHD Blu-ray";
            set(empty);
        }
    }
}
} // namespace uhd
