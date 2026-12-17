// UHD Player - Cached, read-ahead sector reader.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc/reader.hpp"
#include <algorithm>
#include <cstring>

namespace disc
{
Reader::Reader(std::shared_ptr<Device> device) : device_(std::move(device))
{
    thread_ = std::thread([this] { worker(); });
}

Reader::~Reader()
{
    {
        std::lock_guard lock(mutex_);
        stop_ = true;
    }
    changed_.notify_all();
    thread_.join();
}

uint32_t Reader::capacity()
{
    std::lock_guard lock(mutex_);
    if (capacity_)
        return capacity_;
    uint8_t data[8]{};
    const uint8_t cdb[10] = {0x25};
    if (device_->command(cdb, Direction::in, data).ok)
        capacity_ = (uint32_t(data[0]) << 24 | data[1] << 16 | data[2] << 8 | data[3]) + 1;
    return capacity_;
}

std::shared_ptr<Reader::Chunk> Reader::load(uint32_t index)
{
    auto chunk = std::make_shared<Chunk>();
    chunk->index = index;
    chunk->data.resize(size_t(chunk_sectors) * sector_size);
    const uint32_t first = index * chunk_sectors;
    uint32_t count = chunk_sectors;
    if (capacity_ && first + count > capacity_)
        count = first < capacity_ ? capacity_ - first : 0;
    if (!count)
        return chunk;
    if (device_->read(first, count, chunk->data.data()).ok)
    {
        chunk->valid = count;
        return chunk;
    }
    // Damaged area: read sector by sector, retrying once, so that one bad
    // sector costs only itself.
    for (uint32_t i = 0; i < count; ++i)
    {
        uint8_t *at = chunk->data.data() + size_t(i) * sector_size;
        bool ok = device_->read(first + i, 1, at).ok || device_->read(first + i, 1, at).ok;
        if (ok)
            ++chunk->valid;
        else
        {
            std::memset(at, 0, sector_size);
            errors_.fetch_add(1);
        }
    }
    return chunk;
}

void Reader::touch(uint32_t index)
{
    order_.remove(index);
    order_.push_front(index);
    while (order_.size() > cache_chunks)
    {
        chunks_.erase(order_.back());
        order_.pop_back();
    }
}

std::shared_ptr<Reader::Chunk> Reader::fetch(uint32_t index, bool)
{
    std::unique_lock lock(mutex_);
    for (;;)
    {
        auto found = chunks_.find(index);
        if (found == chunks_.end())
            break;
        if (found->second->ready)
        {
            touch(index);
            return found->second;
        }
        changed_.wait(lock); // the worker is reading it
    }
    // Read it here: a placeholder keeps the worker from reading it too.
    auto placeholder = std::make_shared<Chunk>();
    placeholder->index = index;
    chunks_[index] = placeholder;
    lock.unlock();
    auto chunk = load(index);
    chunk->ready = true;
    lock.lock();
    chunks_[index] = chunk;
    touch(index);
    changed_.notify_all();
    return chunk;
}

void Reader::worker()
{
    std::unique_lock lock(mutex_);
    while (!stop_)
    {
        if (wanted_.empty())
        {
            changed_.wait(lock);
            continue;
        }
        const uint32_t index = wanted_.front();
        wanted_.pop_front();
        if (chunks_.count(index))
            continue;
        auto placeholder = std::make_shared<Chunk>();
        chunks_[index] = placeholder;
        lock.unlock();
        auto chunk = load(index);
        chunk->ready = true;
        lock.lock();
        if (chunks_.count(index)) // not invalidated meanwhile
        {
            chunks_[index] = chunk;
            touch(index);
        }
        changed_.notify_all();
    }
}

uint32_t Reader::read(uint32_t lba, uint32_t count, uint8_t *out)
{
    uint32_t good = 0;
    while (count)
    {
        const uint32_t index = lba / chunk_sectors, offset = lba % chunk_sectors;
        const uint32_t take = std::min(count, chunk_sectors - offset);
        const auto chunk = fetch(index, true);
        std::memcpy(out, chunk->data.data() + size_t(offset) * sector_size,
                    size_t(take) * sector_size);
        good += std::min(take, chunk->valid > offset ? chunk->valid - offset : 0);
        {
            std::lock_guard lock(mutex_);
            if (index == last_index_ + 1 || index == last_index_)
            {
                wanted_.clear();
                for (unsigned i = 1; i <= read_ahead; ++i)
                    if (!chunks_.count(index + i))
                        wanted_.push_back(index + i);
            }
            last_index_ = index;
        }
        changed_.notify_all();
        lba += take;
        count -= take;
        out += size_t(take) * sector_size;
    }
    return good;
}

int64_t Reader::read_bytes(uint64_t offset, uint8_t *out, size_t bytes)
{
    size_t done = 0;
    std::vector<uint8_t> sector(sector_size);
    while (done < bytes)
    {
        const uint64_t at = offset + done;
        const uint32_t lba = uint32_t(at / sector_size), skip = uint32_t(at % sector_size);
        if (skip == 0 && bytes - done >= sector_size)
        {
            const uint32_t whole = uint32_t((bytes - done) / sector_size);
            read(lba, whole, out + done);
            done += size_t(whole) * sector_size;
            continue;
        }
        read(lba, 1, sector.data());
        const size_t take = std::min(bytes - done, size_t(sector_size - skip));
        std::memcpy(out + done, sector.data() + skip, take);
        done += take;
    }
    return int64_t(done);
}

void Reader::invalidate()
{
    std::lock_guard lock(mutex_);
    chunks_.clear();
    order_.clear();
    wanted_.clear();
    last_index_ = UINT32_MAX;
    capacity_ = 0;
}
} // namespace disc
