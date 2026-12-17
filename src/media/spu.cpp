// UHD Player - DVD subpicture (SPU) decoding with menu button highlights.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "media/spu.hpp"
#include <algorithm>

namespace media
{
bool SpuDecoder::feed(const uint8_t *data, size_t size, int64_t pts, Subpicture &out)
{
    if (buffer_.empty())
    {
        if (size < 2)
            return false;
        expected_ = size_t(data[0]) << 8 | data[1];
        pts_ = pts;
        if (expected_ < 4)
            return false;
    }
    buffer_.insert(buffer_.end(), data, data + size);
    if (buffer_.size() < expected_)
        return false;
    const bool ok = decode(pts_, out);
    buffer_.clear();
    return ok;
}

namespace
{
struct Nibbles
{
    const uint8_t *data;
    size_t size, at; // at counts nibbles
    unsigned get()
    {
        if (at / 2 >= size)
            return 0;
        const uint8_t byte = data[at / 2];
        const unsigned value = (at & 1) ? byte & 15 : byte >> 4;
        ++at;
        return value;
    }
    void align()
    {
        at = (at + 1) & ~size_t(1);
    }
};

void decode_field(const uint8_t *data, size_t size, size_t offset, Subpicture &out, int first_line)
{
    Nibbles n{data, size, offset * 2};
    for (int y = first_line; y < out.height; y += 2)
    {
        int x = 0;
        while (x < out.width)
        {
            unsigned v = n.get();
            if (v < 0x4)
            {
                v = v << 4 | n.get();
                if (v < 0x10)
                {
                    v = v << 4 | n.get();
                    if (v < 0x40)
                    {
                        v = v << 4 | n.get();
                        if (v < 0x4) // run to the end of the line
                            v |= unsigned(out.width - x) << 2;
                    }
                }
            }
            const int run = std::min(int(v >> 2), out.width - x);
            std::fill_n(out.codes.begin() + size_t(y) * out.width + x, std::max(run, 0), uint8_t(v & 3));
            x += std::max(run, 1);
        }
        n.align();
    }
}
} // namespace

bool SpuDecoder::decode(int64_t pts, Subpicture &out)
{
    const uint8_t *d = buffer_.data();
    const size_t size = std::min(buffer_.size(), expected_);
    size_t control = size_t(d[2]) << 8 | d[3];
    size_t top_offset = 0, bottom_offset = 0;
    bool have_area = false, have_offsets = false;
    out = Subpicture{};
    out.start = pts;
    for (int sequences = 0; control + 4 <= size && sequences < 32; ++sequences)
    {
        const int delay = int(d[control]) << 8 | d[control + 1]; // in 1024/90000 s units
        const size_t next = size_t(d[control + 2]) << 8 | d[control + 3];
        size_t at = control + 4;
        bool stop = false;
        while (at < size && !stop)
        {
            const uint8_t command = d[at++];
            switch (command)
            {
            case 0x00: out.forced = true; break;              // forced start
            case 0x01: out.start = pts + int64_t(delay) * 1024; break;
            case 0x02: out.end = pts + int64_t(delay) * 1024; break;
            case 0x03: // colours
                if (at + 2 > size) return false;
                out.color[3] = d[at] >> 4;
                out.color[2] = d[at] & 15;
                out.color[1] = d[at + 1] >> 4;
                out.color[0] = d[at + 1] & 15;
                at += 2;
                break;
            case 0x04: // contrast
                if (at + 2 > size) return false;
                out.alpha[3] = d[at] >> 4;
                out.alpha[2] = d[at] & 15;
                out.alpha[1] = d[at + 1] >> 4;
                out.alpha[0] = d[at + 1] & 15;
                at += 2;
                break;
            case 0x05: // display area
            {
                if (at + 6 > size) return false;
                const int x0 = (d[at] << 4) | (d[at + 1] >> 4);
                const int x1 = ((d[at + 1] & 15) << 8) | d[at + 2];
                const int y0 = (d[at + 3] << 4) | (d[at + 4] >> 4);
                const int y1 = ((d[at + 4] & 15) << 8) | d[at + 5];
                out.x = x0;
                out.y = y0;
                out.width = x1 - x0 + 1;
                out.height = y1 - y0 + 1;
                have_area = out.width > 0 && out.height > 0 && out.width <= 1920 && out.height <= 1080;
                at += 6;
                break;
            }
            case 0x06: // pixel data offsets
                if (at + 4 > size) return false;
                top_offset = size_t(d[at]) << 8 | d[at + 1];
                bottom_offset = size_t(d[at + 2]) << 8 | d[at + 3];
                have_offsets = true;
                at += 4;
                break;
            case 0x07: // colour/contrast change: skip its block
                if (at + 2 > size) return false;
                at += size_t(d[at]) << 8 | d[at + 1];
                break;
            case 0xff:
                stop = true;
                break;
            default:
                stop = true;
                break;
            }
        }
        if (next == control)
            break;
        control = next;
    }
    if (!have_area || !have_offsets)
        return false;
    out.codes.assign(size_t(out.width) * out.height, 0);
    decode_field(d, size, top_offset, out, 0);
    decode_field(d, size, bottom_offset, out, 1);
    return true;
}

void compose_subpicture(const Subpicture &spu, const std::vector<uint32_t> &clut,
                        const Highlight &highlight, std::vector<uint32_t> &argb)
{
    argb.assign(size_t(spu.width) * spu.height, 0);
    auto rgb = [&](unsigned index) -> uint32_t {
        if (clut.size() < 16)
            return index ? 0xffffff : 0;
        const uint32_t e = clut[index & 15];
        const float y = float((e >> 16) & 255), cr = float((e >> 8) & 255) - 128.f, cb = float(e & 255) - 128.f;
        // BT.601, as DVD palettes use full-range-ish Y in practice.
        auto c = [](float v) { return uint32_t(std::clamp(v, 0.f, 255.f)); };
        return c(y + 1.402f * cr) << 16 | c(y - .344f * cb - .714f * cr) << 8 | c(y + 1.772f * cb);
    };
    uint32_t normal[4], lit[4];
    for (unsigned i = 0; i < 4; ++i)
    {
        normal[i] = uint32_t(spu.alpha[i] * 17) << 24 | rgb(spu.color[i]);
        const unsigned color = (highlight.palette >> (16 + 4 * i)) & 15;
        const unsigned alpha = (highlight.palette >> (4 * i)) & 15;
        lit[i] = uint32_t(alpha * 17) << 24 | rgb(color);
    }
    for (int y = 0; y < spu.height; ++y)
    {
        const int py = spu.y + y;
        const bool row_lit = highlight.visible && py >= highlight.y0 && py <= highlight.y1;
        for (int x = 0; x < spu.width; ++x)
        {
            const int px = spu.x + x;
            const uint8_t code = spu.codes[size_t(y) * spu.width + x] & 3;
            const bool in = row_lit && px >= highlight.x0 && px <= highlight.x1;
            argb[size_t(y) * spu.width + x] = in ? lit[code] : normal[code];
        }
    }
}
} // namespace media
