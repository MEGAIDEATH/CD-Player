// UHD Player - Disc navigation sources (Blu-ray and DVD) behind one interface.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "disc/reader.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace media
{
constexpr int64_t ticks_per_second = 90000;

enum class DiscKind : uint8_t
{
    dvd,
    bluray,
    uhd,
};

struct Stream
{
    int id = -1;        // DVD: MPEG stream id (0x80 AC-3, 0x20 SPU...); BD: transport PID
    int number = 0;     // the disc's stream number, from 1 (0 = none)
    std::string language, codec, detail;
    int channels = 0;
    bool forced = false;
};

struct Title
{
    int number = 0; // DVD title / BD playlist number
    int64_t duration = 0; // 90 kHz
    std::vector<int64_t> chapters; // starts, 90 kHz
    int angles = 1;
    std::vector<Stream> audio, subtitles;
    std::string video; // codec and size, for display
    bool main = false; // the longest title, probably the feature
};

// What the engine learns from the source while reading.
struct Event
{
    enum Kind : uint8_t
    {
        segment,      // following bytes map pts -> title time by `offset`; `epoch` if discontinuous
        still,        // hold the current picture; value = seconds (255 = until input)
        title,        // a new title/playlist started; value = title number
        menu,         // value 1: a menu is on screen and accepts navigation
        audio,        // the disc selected audio stream `value` (stream id)
        subtitle,     // the disc selected subtitle stream `value` (id), `flag` = shown
        palette,      // DVD CLUT changed (16 YCbCr entries in `data`)
        highlight,    // DVD button highlight changed
        overlay,      // BD overlay plane changed
        end,          // end of the title or the disc's program
        error,
        wait,         // DVD: the decoder buffers must be empty before continuing
    } kind;
    int64_t value = 0;
    int64_t offset = 0;
    bool flag = false;
    std::vector<uint32_t> data;
    std::string text;
    Event(Kind k, int64_t v = 0, int64_t o = 0, bool f = false, std::vector<uint32_t> d = {},
          std::string t = {})
        : kind(k), value(v), offset(o), flag(f), data(std::move(d)), text(std::move(t))
    {
    }
};

enum class Key : uint8_t
{
    up,
    down,
    left,
    right,
    enter,
    menu,       // top menu / title menu
    popup,      // BD pop-up menu / DVD root menu
    back,       // DVD "go up" / return
};

// DVD button highlight, in picture coordinates.
struct Highlight
{
    bool visible = false;
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    uint32_t palette = 0; // 4 x (color nibble), as dvdnav reports it
};

// BD graphics planes composited over the video (0 = PG, 1 = IG).
struct Overlay
{
    int width = 1920, height = 1080;
    std::vector<uint32_t> argb[2];
    uint64_t revision = 0;
};

class Source
{
  public:
    virtual ~Source() = default;
    virtual DiscKind kind() const = 0;
    virtual std::string name() const = 0; // disc title for display and subtitle search
    virtual std::string disc_id() const = 0;
    virtual std::vector<Title> titles() = 0;
    virtual std::string menu_status() const = 0; // empty if menus work
    virtual bool menu_available() const = 0;

    // Playback control. Called from the engine's demux thread only.
    virtual bool start_menu() = 0;
    virtual bool play_title(int number, int64_t at = 0) = 0;
    virtual bool seek(int64_t title_time) = 0;
    virtual bool chapter(int number) = 0; // from 1
    virtual void key(Key) = 0;
    virtual void pointer(int x, int y, bool activate) = 0;
    virtual void select_audio(int number) = 0;
    virtual void select_subtitle(int number, bool show) = 0;
    virtual void still_done() = 0;
    virtual void wait_done() = 0;

    // Fills up to `size` bytes of MPEG-TS (BD, 192-byte packets) or MPEG-PS
    // (DVD) data and appends events. Returns bytes, 0 at the end, -1 on error.
    virtual int read(uint8_t *out, int size, std::vector<Event> &events) = 0;

    virtual int current_title() const = 0;
    virtual int current_chapter() const = 0;
    virtual int64_t current_time() const = 0; // 90 kHz, title-relative
    virtual bool in_menu() const = 0;
    virtual Highlight highlight() const { return {}; }
    // Copies the BD graphics planes if they changed since revision `have`.
    virtual bool overlay(Overlay &, uint64_t have) const { (void)have; return false; }
    virtual std::vector<uint32_t> palette() const { return {}; }
    virtual int picture_width() const { return 720; }
    virtual int picture_height() const { return 576; }
};

struct Region
{
    // DVD: player region 1..8 (0 = automatic from the disc);
    // BD: 'A', 'B', 'C' (0 = automatic from the console's area).
    int dvd = 0;
    char bluray = 0;
};

struct Languages
{
    std::string audio = "en", subtitle = "en", menu = "en";
};

std::unique_ptr<Source> open_bluray(std::shared_ptr<disc::Reader>, const Region &, const Languages &,
                                    const std::string &config_dir, std::string &error);
std::unique_ptr<Source> open_dvd(std::shared_ptr<disc::Reader>, const Region &, const Languages &,
                                 std::string &error);
// The disc's own DVD region mask (bit n set = region n+1 NOT allowed), or -1.
int dvd_disc_regions(disc::Reader &);
// Two-letter code from an ISO 639-2 code (eng -> en); unchanged otherwise.
std::string language_name(const std::string &code);
std::string format_time(int64_t ticks, bool hours = false);
} // namespace media
