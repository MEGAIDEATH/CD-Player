// UHD Player - Cached, read-ahead sector reader shared by libbluray and libdvdnav.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "disc/device.hpp"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <list>
#include <thread>
#include <unordered_map>

namespace disc
{
// Disc libraries ask for a few sectors at a time; over USB each command
// costs about a millisecond, so reads are grouped into 192 KiB chunks and
// the chunks after a sequential read are fetched in the background.
class Reader
{
  public:
    static constexpr uint32_t chunk_sectors = 96;
    static constexpr size_t cache_chunks = 96; // 18 MiB
    static constexpr unsigned read_ahead = 6;

    explicit Reader(std::shared_ptr<Device>);
    ~Reader();
    Reader(const Reader &) = delete;
    Reader &operator=(const Reader &) = delete;

    // Reads count sectors starting at lba into out. Unreadable sectors are
    // zero-filled after retries so that playback can skip damage; returns the
    // number of sectors read without error.
    uint32_t read(uint32_t lba, uint32_t count, uint8_t *out);
    // Byte-oriented access for stream callbacks (dvdcss, avio).
    int64_t read_bytes(uint64_t offset, uint8_t *out, size_t bytes);
    void invalidate();
    uint64_t errors() const { return errors_.load(); }
    uint32_t capacity(); // in sectors; 0 if unknown
    Device &device() { return *device_; }

  private:
    struct Chunk
    {
        uint32_t index = 0;
        std::vector<uint8_t> data;
        uint32_t valid = 0; // sectors that were read without error
        bool ready = false;
    };
    std::shared_ptr<Chunk> fetch(uint32_t index, bool wait);
    std::shared_ptr<Chunk> load(uint32_t index);
    void worker();
    void touch(uint32_t index);

    std::shared_ptr<Device> device_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::unordered_map<uint32_t, std::shared_ptr<Chunk>> chunks_;
    std::list<uint32_t> order_; // most recent first
    std::list<uint32_t> wanted_;
    uint32_t last_index_ = UINT32_MAX;
    uint32_t capacity_ = 0;
    std::atomic<uint64_t> errors_{0};
    bool stop_ = false;
    std::thread thread_;
};
} // namespace disc
