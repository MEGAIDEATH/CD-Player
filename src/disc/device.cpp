// UHD Player - Portable MMC helpers, the shared drive and the decryption hooks.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc/device.hpp"
#include <cstdio>
#include <cstring>

namespace disc
{
Result Device::read(uint32_t lba, uint32_t count, uint8_t *out)
{
    const uint8_t cdb[12] = {0xa8, 0, uint8_t(lba >> 24), uint8_t(lba >> 16), uint8_t(lba >> 8),
                             uint8_t(lba), uint8_t(count >> 24), uint8_t(count >> 16),
                             uint8_t(count >> 8), uint8_t(count), 0, 0};
    return command(cdb, Direction::in, std::span(out, size_t(count) * sector_size), 20000);
}

Result test_unit_ready(Device &device)
{
    const uint8_t cdb[6] = {};
    return device.command(cdb, Direction::none, {});
}

Result inquiry(Device &device, Inquiry &out)
{
    uint8_t data[36]{};
    const uint8_t cdb[6] = {0x12, 0, 0, 0, sizeof(data), 0};
    auto result = device.command(cdb, Direction::in, data);
    auto text = [&](size_t at, size_t length) {
        std::string value(reinterpret_cast<const char *>(data + at), length);
        while (!value.empty() && (value.back() == ' ' || value.back() == 0))
            value.pop_back();
        return value;
    };
    if (result.ok || result.transferred >= 36)
    {
        out.vendor = text(8, 8);
        out.product = text(16, 16);
        out.revision = text(32, 4);
        result.ok = true;
    }
    return result;
}

Media current_media(Device &device, unsigned *profile_out)
{
    // GET CONFIGURATION, RT=1, starting at feature 0: the header carries the
    // current profile.
    uint8_t data[8]{};
    const uint8_t cdb[10] = {0x46, 0x01, 0, 0, 0, 0, 0, 0, sizeof(data), 0};
    const auto result = device.command(cdb, Direction::in, data);
    if (!result.ok && result.transferred < 8)
        return result.sense.no_medium() ? Media::none : Media::unknown;
    const unsigned profile = unsigned(data[6]) << 8 | data[7];
    if (profile_out)
        *profile_out = profile;
    if (profile == 0)
        return Media::none;
    if (profile >= 0x08 && profile <= 0x0a)
        return Media::cd;
    if ((profile >= 0x10 && profile <= 0x15) || (profile >= 0x1a && profile <= 0x2b))
        return Media::dvd;
    if (profile >= 0x40 && profile <= 0x43)
        return Media::bluray;
    return Media::unknown;
}

Result start_stop(Device &device, bool load, bool eject)
{
    const uint8_t cdb[6] = {0x1b, 0, 0, 0, uint8_t((eject ? 2 : 0) | (load ? 1 : 0)), 0};
    return device.command(cdb, Direction::none, {}, 30000);
}

Result allow_removal(Device &device, bool allow)
{
    const uint8_t cdb[6] = {0x1e, 0, 0, 0, uint8_t(allow ? 0 : 1), 0};
    return device.command(cdb, Direction::none, {});
}

RegionState dvd_region(Device &device)
{
    RegionState state;
    uint8_t data[8]{};
    const uint8_t cdb[12] = {0xa4, 0, 0, 0, 0, 0, 0, 0, 0, sizeof(data), 0x08, 0};
    if (device.command(cdb, Direction::in, data).ok)
    {
        state.valid = true;
        state.changes_left = data[4] & 7;
        state.mask = data[5];
        state.rpc_scheme = data[6];
    }
    return state;
}

namespace
{
std::mutex shared_mutex;
std::shared_ptr<Device> shared_device;
} // namespace

void Shared::set(std::shared_ptr<Device> device)
{
    std::lock_guard lock(shared_mutex);
    shared_device = std::move(device);
}

std::shared_ptr<Device> Shared::get()
{
    std::lock_guard lock(shared_mutex);
    return shared_device;
}
} // namespace disc

// ---- hooks for libdvdcss and libaacs (tools/media-overrides) ----
namespace
{
struct Hold
{
    std::shared_ptr<disc::Device> device;
};
} // namespace

extern "C" void *uhd_mmc_open(void)
{
    auto device = disc::Shared::get();
    return device ? new Hold{std::move(device)} : nullptr;
}

extern "C" int uhd_mmc_command(void *handle, const uint8_t *cdb, uint8_t *buf, size_t tx, size_t rx)
{
    auto *hold = static_cast<Hold *>(handle);
    if (!hold || !hold->device)
        return -1;
    // MMC command length from the operation code's group.
    const uint8_t group = cdb[0] >> 5;
    const size_t length = group == 0 ? 6 : group == 5 ? 12 : group == 4 ? 16 : 10;
    const auto direction = tx ? disc::Direction::out : rx ? disc::Direction::in : disc::Direction::none;
    const auto result = hold->device->command(std::span(cdb, length), direction,
                                              std::span(buf, tx ? tx : rx));
    return result.ok ? 0 : -1;
}

extern "C" void uhd_mmc_close(void *handle)
{
    delete static_cast<Hold *>(handle);
}
