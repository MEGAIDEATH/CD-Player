// UHD Player - Optical drive access: MMC commands and 2048-byte data sectors.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace disc
{
constexpr unsigned sector_size = 2048;

enum class Direction : uint8_t
{
    none,
    in,  // drive to host
    out, // host to drive
};

struct Sense
{
    unsigned key = 0, asc = 0, ascq = 0;
    bool no_medium() const { return key == 2 && asc == 0x3a; }
    bool becoming_ready() const { return key == 2 && asc == 0x04; }
    bool changed() const { return key == 6; }
};

struct Result
{
    bool ok = false;
    uint32_t transferred = 0;
    Sense sense;
    std::string error;
};

// One physical drive. Implementations serialise their own commands.
class Device
{
  public:
    virtual ~Device() = default;
    virtual Result command(std::span<const uint8_t> cdb, Direction, std::span<uint8_t> data,
                           unsigned timeout_ms = 8000) = 0;
    virtual std::string name() const = 0;
    // Reads whole 2048-byte sectors (READ(12)); file-backed devices override.
    virtual Result read(uint32_t lba, uint32_t count, uint8_t *out);
};

enum class Media : uint8_t
{
    none,
    unknown,
    cd,
    dvd,
    bluray,
};

struct Inquiry
{
    std::string vendor, product, revision;
};

// PS5: every external USB optical drive; the internal drive is skipped.
std::vector<std::string> device_names();
std::unique_ptr<Device> open_device(const std::string &name, std::string &error);
// Host tests and previews: an ISO image or a raw sector dump.
std::unique_ptr<Device> open_image(const std::string &path, std::string &error);

Result test_unit_ready(Device &);
Result inquiry(Device &, Inquiry &);
Media current_media(Device &, unsigned *profile = nullptr);
Result start_stop(Device &, bool load, bool eject);
Result allow_removal(Device &, bool allow);
// Reads the drive's DVD region state (REPORT KEY format 8).
struct RegionState
{
    bool valid = false;
    unsigned rpc_scheme = 0;  // 0 unknown, 1 RPC-II
    unsigned changes_left = 0; // vendor resets
    uint8_t mask = 0xff;      // bit set = region NOT playable
};
RegionState dvd_region(Device &);

// The drive shared by the playback engine and the decryption libraries
// (libdvdcss and libaacs reach it through extern "C" hooks in hooks.cpp).
class Shared
{
  public:
    static void set(std::shared_ptr<Device>);
    static std::shared_ptr<Device> get();
};
} // namespace disc
