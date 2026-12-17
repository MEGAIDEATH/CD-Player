// UHD Player - Host build: a disc image file stands in for the USB drive.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc/device.hpp"
#include <cstdio>

namespace disc
{
namespace
{
class ImageDevice final : public Device
{
    FILE *file_;
    std::string path_;
    std::mutex mutex_;

  public:
    ImageDevice(FILE *file, std::string path) : file_(file), path_(std::move(path)) {}
    ~ImageDevice() override { std::fclose(file_); }
    std::string name() const override { return path_; }
    Result command(std::span<const uint8_t> cdb, Direction, std::span<uint8_t>, unsigned) override
    {
        Result result;
        if (!cdb.empty() && cdb[0] == 0x00)
        {
            result.ok = true; // TEST UNIT READY
            return result;
        }
        result.sense = {5, 0x20, 0}; // invalid command operation code
        result.error = "image: command not supported";
        return result;
    }
    Result read(uint32_t lba, uint32_t count, uint8_t *out) override
    {
        std::lock_guard lock(mutex_);
        Result result;
        if (fseeko(file_, off_t(lba) * sector_size, SEEK_SET) != 0)
        {
            result.error = "seek";
            return result;
        }
        const size_t got = std::fread(out, sector_size, count, file_);
        result.transferred = uint32_t(got * sector_size);
        result.ok = got == count;
        if (!result.ok)
            result.sense = {3, 0x11, 0}; // unrecovered read error
        return result;
    }
};
} // namespace

std::vector<std::string> device_names()
{
    return {};
}

std::unique_ptr<Device> open_device(const std::string &, std::string &error)
{
    error = "No USB drive on the host";
    return nullptr;
}

std::unique_ptr<Device> open_image(const std::string &path, std::string &error)
{
    FILE *file = std::fopen(path.c_str(), "rb");
    if (!file)
    {
        error = "cannot open " + path;
        return nullptr;
    }
    return std::make_unique<ImageDevice>(file, path);
}
} // namespace disc
