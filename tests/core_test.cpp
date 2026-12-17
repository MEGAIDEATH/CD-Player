// UHD Player - Unit checks: region detection, DVD subpictures, subtitle
// encodings, disc titles, settings and the MMC command hooks.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc/device.hpp"
#include "media/regions.hpp"
#include "media/spu.hpp"
#include "subs/providers.hpp"
#include "subs/subtitles.hpp"
#include "uhd/settings.hpp"
#include <cstdio>
#include <cstring>
#include <filesystem>

static int failures = 0;
#define CHECK(cond)                                                                                          \
    do                                                                                                       \
    {                                                                                                        \
        if (!(cond))                                                                                         \
        {                                                                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                      \
            ++failures;                                                                                      \
        }                                                                                                    \
    } while (0)

// Builds a MovieObject.bdmv with the given commands in one object.
static std::vector<uint8_t> movie_object(const std::vector<std::array<uint32_t, 3>> &commands)
{
    std::vector<uint8_t> d(40, 0);
    std::memcpy(d.data(), "MOBJ0200", 8);
    auto be32 = [&](uint32_t v) {
        for (int s = 24; s >= 0; s -= 8)
            d.push_back(uint8_t(v >> s));
    };
    const uint32_t length = uint32_t(4 + 2 + 4 + commands.size() * 12);
    be32(length);
    be32(0);
    d.push_back(0);
    d.push_back(1); // one object
    d.push_back(0);
    d.push_back(0); // flags
    d.push_back(uint8_t(commands.size() >> 8));
    d.push_back(uint8_t(commands.size()));
    for (const auto &c : commands)
        for (uint32_t v : c)
            be32(v);
    return d;
}

// HDMV instruction words.
static uint32_t set_move(bool imm_src) { return (2u << 29) | (2u << 27) | (0u << 24) | (imm_src ? 1u << 22 : 0) | 1u; }
static uint32_t set_and_imm() { return (2u << 29) | (2u << 27) | (1u << 22) | 9u; }
static uint32_t compare_eq_imm() { return (2u << 29) | (1u << 27) | (1u << 22) | (2u << 8); }

// A fake drive recording the commands the decryption hooks send.
struct Recorder final : disc::Device
{
    std::vector<std::vector<uint8_t>> commands;
    std::vector<disc::Direction> directions;
    std::vector<size_t> sizes;
    disc::Result command(std::span<const uint8_t> cdb, disc::Direction dir, std::span<uint8_t> data,
                         unsigned) override
    {
        commands.emplace_back(cdb.begin(), cdb.end());
        directions.push_back(dir);
        sizes.push_back(data.size());
        if (dir == disc::Direction::in && !data.empty())
            data[data.size() - 1] = 0x40; // something to read back
        disc::Result r;
        r.ok = true;
        r.transferred = uint32_t(data.size());
        return r;
    }
    std::string name() const override { return "recorder"; }
};

extern "C" void *uhd_mmc_open(void);
extern "C" int uhd_mmc_command(void *, const uint8_t *, uint8_t *, size_t, size_t);
extern "C" void uhd_mmc_close(void *);

int main()
{
    // ---- Blu-ray region detection from movie objects ----
    {
        // move GPR0, PSR20; and GPR0, 2; compare GPR0 == 2  -> region B
        auto d = movie_object({{set_move(false), 0x00000000, 0x80000014},
                               {set_and_imm(), 0x00000000, 2},
                               {compare_eq_imm(), 0x00000000, 2}});
        CHECK(media::movie_object_regions(d.data(), d.size()) == 2);
        // Direct compare of PSR20 with 1 -> region A
        auto a = movie_object({{compare_eq_imm(), 0x80000014, 1}});
        CHECK(media::movie_object_regions(a.data(), a.size()) == 1);
        // Testing all three is the same as not checking at all.
        auto all = movie_object({{compare_eq_imm(), 0x80000014, 1},
                                 {compare_eq_imm(), 0x80000014, 2},
                                 {compare_eq_imm(), 0x80000014, 4}});
        CHECK(media::movie_object_regions(all.data(), all.size()) == 0);
        // A GPR overwritten by an immediate no longer holds the region.
        auto other = movie_object({{set_move(false), 0x00000000, 0x80000014},
                                   {set_move(true), 0x00000000, 7},
                                   {compare_eq_imm(), 0x00000000, 4}});
        CHECK(media::movie_object_regions(other.data(), other.size()) == 0);
        CHECK(media::movie_object_regions(nullptr, 0) == 0);
        uint8_t junk[64] = {'X'};
        CHECK(media::movie_object_regions(junk, sizeof(junk)) == 0);
    }
    // ---- region choice ----
    CHECK(media::choose_dvd_region(0x00, 2) == 2);   // region-free disc keeps the preference
    CHECK(media::choose_dvd_region(0xfe, 2) == 1);   // region-1 disc
    CHECK(media::choose_dvd_region(0xf5, 4) == 4);   // regions 2 and 4; prefers 4
    CHECK(media::choose_dvd_region(-1, 3) == 3);     // unknown
    CHECK(media::choose_bluray_region(4, 'B') == 'C');
    CHECK(media::choose_bluray_region(3, 'B') == 'B');
    CHECK(media::dvd_regions_text(0xfd) == "2");
    CHECK(media::dvd_regions_text(0) == "All regions");
    CHECK(media::bluray_regions_text(5) == "A, C");

    // ---- languages ----
    CHECK(media::iso639_2("ar") == "ara");
    CHECK(media::iso639_1("fre") == "fr");
    CHECK(media::language_label("ara") == "Arabic");
    CHECK(media::format_time(90000 * 3725, true) == "1:02:05");

    // ---- DVD subpicture: 4x2 picture, two lines, with a highlight ----
    {
        // Pixel data: line 0 "1 1 2 2" (codes), line 1 "3 3 3 3".
        // RLE: run 2 of code 1 = nibble 0b1001 (9); run 2 of code 2 = 0b1010 (A) -> byte 0x9A.
        //      run 4 of code 3 = 8 bits: 0b00010011 = 0x13.
        std::vector<uint8_t> unit = {0, 0, 0, 0, 0x9A, 0x13};
        const size_t control = unit.size();
        unit.insert(unit.end(), {0x00, 0x00, uint8_t(control >> 8), uint8_t(control), // delay, next = self
                                 0x01,                                                // start
                                 0x03, 0x32, 0x10,                                    // colours 3,2,1,0
                                 0x04, 0xff, 0xf0,                                    // contrast 15,15,15,0
                                 0x05, 0x00, 0x00, 0x03, 0x00, 0x00, 0x01,            // area 0..3, 0..1
                                 0x06, 0x00, 0x04, 0x00, 0x05,                        // top 4, bottom 5
                                 0xff});
        unit[0] = uint8_t(unit.size() >> 8);
        unit[1] = uint8_t(unit.size());
        unit[2] = uint8_t(control >> 8);
        unit[3] = uint8_t(control);
        media::SpuDecoder decoder;
        media::Subpicture spu;
        CHECK(decoder.feed(unit.data(), 3, 1000, spu) == false); // split across packets
        CHECK(decoder.feed(unit.data() + 3, unit.size() - 3, 0, spu));
        CHECK(spu.width == 4 && spu.height == 2);
        CHECK(spu.codes.size() == 8 && spu.codes[0] == 1 && spu.codes[2] == 2 && spu.codes[4] == 3);
        CHECK(spu.alpha[0] == 0 && spu.alpha[1] == 15 && spu.color[3] == 3);
        CHECK(spu.start == 1000);
        std::vector<uint32_t> clut(16, 0x00eb8080); // white
        clut[1] = 0x00108080;                       // black
        std::vector<uint32_t> argb;
        media::Highlight none;
        media::compose_subpicture(spu, clut, none, argb);
        CHECK(argb.size() == 8 && (argb[0] >> 24) == 255 && (argb[0] & 0xffffff) < 0x202020);
        media::Highlight lit;
        lit.visible = true;
        lit.x0 = 0;
        lit.x1 = 1;
        lit.y0 = 0;
        lit.y1 = 0;
        lit.palette = 0x2222'ffff; // every code: colour 2 (white), opaque
        media::compose_subpicture(spu, clut, lit, argb);
        CHECK((argb[0] & 0xffffff) > 0xe0e0e0); // highlighted pixel is white now
        CHECK((argb[4] & 0xffffff) < 0x202020 || (argb[4] >> 24) == 255);
    }

    // ---- subtitle encodings ----
    {
        std::string utf8 = "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7";
        CHECK(subs::detect_encoding(utf8, "") == subs::Encoding::utf8);
        std::string cp1256 = "1\n00:00:01,000 --> 00:00:02,000\n\xe3\xd1\xcd\xc8\xc7 \xc8\xc7\xe1\xda\xc7\xe1\xe3\n";
        CHECK(subs::detect_encoding(cp1256, "") == subs::Encoding::windows1256);
        std::string out;
        CHECK(subs::to_utf8(cp1256, subs::Encoding::windows1256, out));
        CHECK(out.find(utf8) != std::string::npos);
        std::string latin = "Caf\xe9 cr\xe8me br\xfb" "l\xe9" "e \xe0 la fran\xe7" "aise";
        CHECK(subs::detect_encoding(latin, "") == subs::Encoding::windows1252);
        CHECK(subs::detect_encoding("\xef\xbb\xbfHello", "") == subs::Encoding::utf8);
    }

    // ---- disc titles ----
    CHECK(subs::clean_title("THE_DARK_KNIGHT_DISC1") == "The Dark Knight");
    CHECK(subs::clean_title("BLADE_RUNNER_2049") == "Blade Runner 2049");
    CHECK(subs::clean_title("Inception") == "Inception");
    CHECK(subs::clean_title("DUNE_PART_TWO_UHD") == "Dune Part Two");

    // ---- settings round trip ----
    {
        const std::string path = "build/core-test-settings.json";
        uhd::Settings s;
        s.dvd_region = 4;
        s.bluray_region = 'A';
        s.subtitle_style.font = "Amiri";
        s.subtitle_style.color = 0xffe14d;
        s.accounts.subdl_key = "abc";
        s.search_languages = {"ar"};
        CHECK(s.save(path));
        uhd::Settings t;
        CHECK(t.load(path));
        CHECK(t.dvd_region == 4 && t.bluray_region == 'A' && t.subtitle_style.font == "Amiri" &&
              t.subtitle_style.color == 0xffe14d && t.accounts.subdl_key == "abc" && t.search_languages.size() == 1);
        std::FILE *f = std::fopen("build/core-test-keys.json", "w");
        std::fputs("{\"opensubtitles_api_key\":\"K1\",\"subdl_api_key\":\"K2\"}", f);
        std::fclose(f);
        CHECK(t.import_accounts("build/core-test-keys.json") == 2 && t.accounts.subdl_key == "K2");
        media::DiscStore store("build/core-test-discs.json");
        media::DiscSettings d;
        d.dvd_region = 1;
        d.bluray_region = 'C';
        d.resume = 123456;
        store.put("disc-x", d);
        media::DiscStore again("build/core-test-discs.json");
        CHECK(again.get("disc-x").bluray_region == 'C' && again.get("disc-x").resume == 123456);
        CHECK(again.get("missing").dvd_region == 0);
    }

    // ---- decryption hooks reach the shared drive with the right command sizes ----
    {
        auto recorder = std::make_shared<Recorder>();
        disc::Shared::set(recorder);
        void *h = uhd_mmc_open();
        CHECK(h != nullptr);
        uint8_t report_key[12] = {0xa4};
        uint8_t buffer[16] = {};
        CHECK(uhd_mmc_command(h, report_key, buffer, 0, 8) == 0);
        uint8_t send_key[12] = {0xa3};
        CHECK(uhd_mmc_command(h, send_key, buffer, 16, 0) == 0);
        uint8_t inquiry[6] = {0x12};
        CHECK(uhd_mmc_command(h, inquiry, buffer, 0, 16) == 0);
        uint8_t config[10] = {0x46};
        CHECK(uhd_mmc_command(h, config, buffer, 0, 8) == 0);
        uhd_mmc_close(h);
        CHECK(recorder->commands.size() == 4);
        CHECK(recorder->commands[0].size() == 12 && recorder->directions[0] == disc::Direction::in);
        CHECK(recorder->commands[1].size() == 12 && recorder->directions[1] == disc::Direction::out &&
              recorder->sizes[1] == 16);
        CHECK(recorder->commands[2].size() == 6 && recorder->commands[3].size() == 10);
        disc::Shared::set(nullptr);
        CHECK(uhd_mmc_open() == nullptr);
    }

    std::printf(failures ? "%d FAILURES\n" : "core: all checks passed\n", failures);
    return failures ? 1 : 0;
}
