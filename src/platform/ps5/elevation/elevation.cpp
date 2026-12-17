/*
 * UHD Player - etaHEN jailbreak-on-demand client.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "elevation.hpp"

#include <array>
#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace
{
// Watched by etaHEN and by the bundled Lapy JB Daemon. Both read it from the
// console side as /mnt/sandbox/<title>/download0/etahen_jailbreak, which is
// exactly this path from inside the app sandbox.
constexpr char request_path[] = "/download0/etahen_jailbreak";

// A sandbox escape is near-immediate once the daemon acts; allow generous
// headroom for the daemon's own poll interval (250 ms) plus console load.
constexpr unsigned ready_polls = 120;         // 120 * 50 ms = 6 s
constexpr useconds_t poll_interval_us = 50000;

const char *selected_path = "none";

class File
{
  public:
    explicit File(int descriptor) noexcept : descriptor_{descriptor}
    {
    }
    ~File()
    {
        if (descriptor_ >= 0)
            (void)close(descriptor_);
    }
    File(const File &) = delete;
    File &operator=(const File &) = delete;
    [[nodiscard]] int get() const noexcept
    {
        return descriptor_;
    }
    int release() noexcept
    {
        const int descriptor = descriptor_;
        descriptor_ = -1;
        return descriptor;
    }

  private:
    int descriptor_;
};

bool write_all(int descriptor, const void *data, std::size_t length) noexcept
{
    auto *bytes = static_cast<const char *>(data);
    while (length != 0)
    {
        const auto count = write(descriptor, bytes, length);
        if (count <= 0 || static_cast<std::size_t>(count) > length)
            return false;
        bytes += count;
        length -= static_cast<std::size_t>(count);
    }
    return true;
}

// /data is only writable, and listable, once the sandbox escape is applied.
// ShadowMountPlus can mount /data read/write into a still-sandboxed app, so a
// plain open() is not proof; opendir() on /data is refused until the escape.
bool data_ready(pid_t pid, int &open_error) noexcept
{
    std::array<char, 80> path{};
    constexpr std::array<char, 8> token{'U', 'H', 'D', 'P', 'R', 'O', 'B', '\n'};
    std::array<char, token.size()> actual{};
    const int length =
        std::snprintf(path.data(), path.size(), "/data/.uhd_probe_%ld", static_cast<long>(pid));
    if (length <= 0 || static_cast<std::size_t>(length) >= path.size())
    {
        open_error = EOVERFLOW;
        return false;
    }
    (void)unlink(path.data());
    File file{open(path.data(), O_RDWR | O_CREAT | O_EXCL, 0600)};
    open_error = file.get() < 0 ? errno : 0;
    const bool wrote =
        file.get() >= 0 && write_all(file.get(), token.data(), token.size()) &&
        lseek(file.get(), 0, SEEK_SET) == 0 &&
        read(file.get(), actual.data(), actual.size()) == static_cast<ssize_t>(actual.size()) &&
        actual == token;
    (void)unlink(path.data());
    if (!wrote)
        return false;
    DIR *folder = opendir("/data");
    if (!folder)
    {
        open_error = errno != 0 ? errno : EPERM;
        return false;
    }
    (void)closedir(folder);
    return true;
}

// Write {"PID":<pid>} atomically so the daemon never reads a partial request.
bool publish_request(pid_t pid) noexcept
{
    std::array<char, 80> temporary{};
    std::array<char, 48> body{};
    const int body_length =
        std::snprintf(body.data(), body.size(), "{\"PID\":%ld}\n", static_cast<long>(pid));
    const int path_length = std::snprintf(temporary.data(), temporary.size(),
                                          "/download0/.etahen_jailbreak.%ld", static_cast<long>(pid));
    if (body_length <= 0 || static_cast<std::size_t>(body_length) >= body.size() ||
        path_length <= 0 || static_cast<std::size_t>(path_length) >= temporary.size())
        return false;

    (void)unlink(temporary.data());
    File output{open(temporary.data(), O_WRONLY | O_CREAT | O_EXCL, 0644)};
    if (output.get() < 0 ||
        !write_all(output.get(), body.data(), static_cast<std::size_t>(body_length)))
    {
        (void)unlink(temporary.data());
        return false;
    }
    const int descriptor = output.release();
    if (close(descriptor) != 0 || rename(temporary.data(), request_path) != 0)
    {
        (void)unlink(temporary.data());
        return false;
    }
    return true;
}
} // namespace

elevation::Status elevation::request(Capability capability) noexcept
{
    selected_path = "none";
    if (capability != Capability::filesystem)
        return Status::invalid_request;

    const pid_t pid = getpid();
    if (pid <= 1)
        return Status::invalid_request;

    int open_error = 0;
    if (data_ready(pid, open_error))
    {
        selected_path = "existing";
        return Status::ok;
    }

    if (!publish_request(pid))
        return Status::unavailable;

    selected_path = "daemon";
    bool answered = false;
    for (unsigned poll = 0; poll < ready_polls; ++poll)
    {
        if (data_ready(pid, open_error))
            return Status::ok;
        // A vanished request file means a daemon consumed it; keep waiting for
        // the escape to take effect rather than giving up at the first miss.
        if (!answered && access(request_path, F_OK) != 0 && errno == ENOENT)
            answered = true;
        (void)usleep(poll_interval_us);
    }

    (void)unlink(request_path);
    return answered ? Status::apply_failed : Status::timeout;
}

const char *elevation::path() noexcept
{
    return selected_path;
}
