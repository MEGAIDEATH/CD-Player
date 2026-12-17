// UHD Player - DVD subpicture (SPU) decoding with menu button highlights.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "media/source.hpp"
#include <cstdint>
#include <vector>

namespace media
{
// One decoded subpicture: 2-bit pixel codes and the colour/contrast nibbles
// each code maps to. Colours index the 16-entry CLUT of the current PGC.
struct Subpicture
{
    int x = 0, y = 0, width = 0, height = 0;
    std::vector<uint8_t> codes; // width * height, values 0..3
    uint8_t color[4]{};         // CLUT index per code
    uint8_t alpha[4]{};         // 0..15 per code
    int64_t start = 0, end = INT64_MAX; // 90 kHz, title time
    bool forced = false;
    uint32_t epoch = 0;
};

// Reassembles SPU packets (they span several PES packets) and decodes them.
class SpuDecoder
{
  public:
    // Appends PES payload; returns true and fills `out` when a unit is complete.
    bool feed(const uint8_t *data, size_t size, int64_t pts, Subpicture &out);
    void reset() { buffer_.clear(); }

  private:
    bool decode(int64_t pts, Subpicture &out);
    std::vector<uint8_t> buffer_;
    size_t expected_ = 0;
    int64_t pts_ = 0;
};

// Converts a subpicture to straight ARGB (0xAARRGGBB), applying the button
// highlight inside its rectangle. clut holds 16 entries of 0x00YYCrCb.
void compose_subpicture(const Subpicture &, const std::vector<uint32_t> &clut, const Highlight &,
                        std::vector<uint32_t> &argb);
} // namespace media
