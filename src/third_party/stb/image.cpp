// stb_image - Image decoding for cover artwork.
// Public domain or MIT; see LICENSE and stb_image.h.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_MAX_DIMENSIONS 4096
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#include "image_write.hpp"
#include <cstdio>

namespace
{
void append_bytes(void *context, void *data, int size)
{
    auto *out = static_cast<std::vector<uint8_t> *>(context);
    const auto *bytes = static_cast<const uint8_t *>(data);
    out->insert(out->end(), bytes, bytes + size);
}
} // namespace

bool img::write_png(const std::string &path, int w, int h, const std::vector<uint8_t> &rgba)
{
    if (w <= 0 || h <= 0 || rgba.size() < size_t(w) * size_t(h) * 4)
        return false;
    std::vector<uint8_t> encoded;
    if (!stbi_write_png_to_func(append_bytes, &encoded, w, h, 4, rgba.data(), w * 4) || encoded.empty())
        return false;
    const std::string temporary = path + ".tmp";
    std::FILE *file = std::fopen(temporary.c_str(), "wb");
    if (!file)
        return false;
    const bool ok = std::fwrite(encoded.data(), 1, encoded.size(), file) == encoded.size();
    const bool closed = std::fclose(file) == 0;
    if (!ok || !closed)
    {
        std::remove(temporary.c_str());
        return false;
    }
    if (std::rename(temporary.c_str(), path.c_str()) != 0)
    {
        std::remove(temporary.c_str());
        return false;
    }
    return true;
}
