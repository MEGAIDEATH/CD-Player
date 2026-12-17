// UHD Player - External text subtitles (SRT, ASS/SSA, WebVTT, MicroDVD...) via libass.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace subs
{
struct Style
{
    std::string font = "Noto Sans";
    int size = 52;               // at 1080 lines
    uint32_t color = 0xffffff;   // 0xRRGGBB
    uint32_t outline_color = 0x000000;
    float outline = 3.f;
    float shadow = 1.f;
    int box = 0;                 // background box opacity, 0..100 (0 = outline instead)
    int margin = 64;             // from the bottom, at 1080 lines
    bool bold = false;
    bool override_ass = false;   // apply the style to .ass files too
};

enum class Encoding : uint8_t
{
    automatic,
    utf8,
    windows1256, // Arabic
    iso8859_6,   // Arabic
    windows1252, // Western European
    windows1251, // Cyrillic
    windows1253, // Greek
    windows1254, // Turkish
    windows1255, // Hebrew
    windows1250, // Central European
    count,
};
const char *encoding_name(Encoding);
const char *encoding_label(Encoding);

// Detects the encoding of subtitle bytes; `language` (ISO 639-1) breaks ties
// between legacy code pages, e.g. "ar" chooses Windows-1256.
Encoding detect_encoding(const std::string &bytes, const std::string &language);
bool to_utf8(const std::string &bytes, Encoding, std::string &out);

struct Image
{
    int x = 0, y = 0, w = 0, h = 0; // in output pixels
    std::vector<uint32_t> argb;
    uint64_t revision = 0;
};

class Renderer
{
  public:
    Renderer();
    ~Renderer();
    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;

    // fonts_dirs: folders with .ttf/.otf files (bundled, then the user's).
    bool init(const std::vector<std::string> &fonts_dirs, const std::string &cache_dir);
    std::vector<std::string> font_families() const;

    // Loads a subtitle file. Returns false and an error message on failure.
    bool load(const std::string &path, Encoding, const std::string &language, std::string &error);
    void unload();
    bool loaded() const;
    const std::string &path() const { return path_; }
    size_t events() const;

    void set_style(const Style &);
    const Style &style() const { return style_; }

    // Renders the subtitles at `ms` for an output of width x height pixels.
    // Returns true when the image changed since the last call.
    bool render(int64_t ms, int width, int height, Image &out);

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    Style style_;
    std::string path_;
    uint64_t revision_ = 0;
};

// Lists subtitle files (and archives) in a folder, for the USB browser.
struct FileEntry
{
    std::string path, name;
    bool directory = false;
    uint64_t size = 0;
};
std::vector<FileEntry> list_folder(const std::string &path);
bool is_subtitle_name(const std::string &name);
// Extracts the best subtitle from a .zip/.rar archive into `dir`; returns its path.
std::string extract_archive(const std::string &archive, const std::string &dir, const std::string &language,
                            std::string &error);
} // namespace subs
