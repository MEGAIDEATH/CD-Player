// UHD Player - External USB optical drive through FreeBSD CAM pass-through.
// Based on CD Player's cd_drive.cpp (adapted from PSSwanStation); adds
// host-to-drive transfers for CSS/AACS key exchange and 2048-byte reads.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc/device.hpp"
#include "platform/ps5/system.hpp"
#include <cam/cam.h>
#include <cam/cam_ccb.h>
#include <cam/scsi/scsi_all.h>
#include <cam/scsi/scsi_message.h>
#include <cam/scsi/scsi_pass.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstring>

namespace disc
{
namespace
{
class CamDevice final : public Device
{
    int fd_ = -1, pass_ = -1;
    path_id_t path_ = 0;
    target_id_t target_ = 0;
    lun_id_t lun_ = 0;
    std::vector<uint8_t> bounce_;
    std::string name_;
    std::mutex mutex_;

  public:
    CamDevice(int fd, int pass, const ccb_hdr &header, std::string name)
        : fd_(fd), pass_(pass), path_(header.path_id), target_(header.target_id),
          lun_(header.target_lun), name_(std::move(name))
    {
    }
    ~CamDevice() override
    {
        ::close(pass_);
        ::close(fd_);
    }
    std::string name() const override { return name_; }

    Result command(std::span<const uint8_t> cdb, Direction direction, std::span<uint8_t> data,
                   unsigned timeout_ms) override
    {
        Result result;
        if (cdb.empty() || cdb.size() > 16)
        {
            result.error = "invalid command";
            return result;
        }
        std::lock_guard lock(mutex_);
        const size_t bytes = direction == Direction::none ? 0 : data.size();
        uint8_t *buffer = nullptr;
        if (bytes)
        {
            // Page-aligned bounce buffer: USB mass storage rejects some
            // unaligned user buffers.
            bounce_.resize(((bytes + 4095) & ~size_t(4095)) + 4096);
            buffer = reinterpret_cast<uint8_t *>(
                (reinterpret_cast<uintptr_t>(bounce_.data()) + 4095) & ~uintptr_t(4095));
            if (direction == Direction::out)
                std::memcpy(buffer, data.data(), bytes);
            else
                std::memset(buffer, 0, bytes);
        }
        union ccb ccb
        {
        };
        ccb.ccb_h.path_id = path_;
        ccb.ccb_h.target_id = target_;
        ccb.ccb_h.target_lun = lun_;
        const uint32_t flags = !bytes ? CAM_DIR_NONE
                               : direction == Direction::in ? CAM_DIR_IN
                                                            : CAM_DIR_OUT;
        cam_fill_csio(&ccb.csio, 0, nullptr, flags, MSG_SIMPLE_Q_TAG, buffer, uint32_t(bytes),
                      SSD_FULL_SIZE, uint8_t(cdb.size()), timeout_ms);
        std::memcpy(ccb.csio.cdb_io.cdb_bytes, cdb.data(), cdb.size());
        ccb.ccb_h.flags |= CAM_DEV_QFRZDIS;
        const int status = ioctl(pass_, CAMIOCOMMAND, &ccb);
        const int error = status ? errno : 0;
        const auto *sense = reinterpret_cast<const uint8_t *>(&ccb.csio.sense_data);
        if ((sense[0] & 0x7f) == 0x70 || (sense[0] & 0x7f) == 0x71)
            result.sense = {unsigned(sense[2] & 15), sense[12], sense[13]};
        else if ((sense[0] & 0x7f) == 0x72 || (sense[0] & 0x7f) == 0x73)
            result.sense = {unsigned(sense[1] & 15), sense[2], sense[3]};
        const bool residual_ok = ccb.csio.resid >= 0 && size_t(ccb.csio.resid) <= bytes;
        result.transferred = residual_ok ? uint32_t(bytes - size_t(ccb.csio.resid)) : 0;
        result.ok = status == 0 && (ccb.ccb_h.status & CAM_STATUS_MASK) == CAM_REQ_CMP &&
                    residual_ok;
        if (direction == Direction::in && result.transferred)
            std::memcpy(data.data(), buffer, result.transferred);
        if (!result.ok)
        {
            char reason[160];
            std::snprintf(reason, sizeof(reason), "SCSI %02X: %s; CAM %X; sense %X/%02X/%02X",
                          cdb[0], status ? std::strerror(error) : "drive response",
                          unsigned(ccb.ccb_h.status & CAM_STATUS_MASK), result.sense.key,
                          result.sense.asc, result.sense.ascq);
            result.error = reason;
        }
        return result;
    }
};
} // namespace

std::vector<std::string> device_names()
{
    std::vector<std::string> names;
    for (unsigned i = 0; i < 16; ++i)
    {
        std::string path = "/dev/cd" + std::to_string(i);
        struct stat st
        {
        };
        if (stat(path.c_str(), &st) == 0)
            names.push_back(std::move(path));
    }
    return names;
}

std::unique_ptr<Device> open_device(const std::string &name, std::string &error)
{
    const auto names = device_names();
    if (std::find(names.begin(), names.end(), name) == names.end())
    {
        error = "USB drive unavailable";
        return nullptr;
    }
    const int fd = ::open(name.c_str(), O_RDONLY | O_NONBLOCK);
    if (fd < 0)
    {
        error = std::strerror(errno);
        return nullptr;
    }
    union ccb ccb
    {
    };
    ccb.ccb_h.func_code = XPT_GDEVLIST;
    if (ioctl(fd, CAMGETPASSTHRU, &ccb) || ccb.cgdl.status == CAM_GDEVLIST_ERROR ||
        !ccb.cgdl.periph_name[0])
    {
        error = "SCSI access to the drive is unavailable";
        ::close(fd);
        return nullptr;
    }
    const std::string pass_name =
        "/dev/" + std::string(ccb.cgdl.periph_name) + std::to_string(ccb.cgdl.unit_number);
    const int pass = ::open(pass_name.c_str(), O_RDWR);
    if (pass < 0)
    {
        error = pass_name + ": " + std::strerror(errno);
        ::close(fd);
        return nullptr;
    }
    ccb = {};
    ccb.ccb_h.func_code = XPT_GDEVLIST;
    if (ioctl(pass, CAMGETPASSTHRU, &ccb))
    {
        error = "Unable to identify the USB bus";
        ::close(pass);
        ::close(fd);
        return nullptr;
    }
    const ccb_hdr address = ccb.ccb_h;
    // Accept only drives on a USB mass-storage bus, never the console's own.
    union ccb path
    {
    };
    path.ccb_h = address;
    path.ccb_h.func_code = XPT_PATH_INQ;
    const int status = ioctl(pass, CAMIOCOMMAND, &path);
    const std::string sim(path.cpi.dev_name, strnlen(path.cpi.dev_name, sizeof(path.cpi.dev_name)));
    if (status || (path.ccb_h.status & CAM_STATUS_MASK) != CAM_REQ_CMP ||
        sim.find("umass") == std::string::npos)
    {
        error = "The internal console drive is not used";
        ::close(pass);
        ::close(fd);
        return nullptr;
    }
    hui::sys::log("[UHD] drive %s via %s (%s)", name.c_str(), pass_name.c_str(), sim.c_str());
    return std::make_unique<CamDevice>(fd, pass, address, name);
}

std::unique_ptr<Device> open_image(const std::string &, std::string &error)
{
    error = "Disc images are a host test feature";
    return nullptr;
}
} // namespace disc
