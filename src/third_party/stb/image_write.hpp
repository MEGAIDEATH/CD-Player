// stb_image_write wrapper - saves an RGBA image as PNG.
// Public domain or MIT; see LICENSE and stb_image_write.h.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace img
{
// Writes w x h RGBA8 pixels to `path` as a PNG. Returns false on failure.
bool write_png(const std::string &path, int w, int h, const std::vector<uint8_t> &rgba);
} // namespace img
