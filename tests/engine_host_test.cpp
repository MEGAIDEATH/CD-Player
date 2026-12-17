// UHD Player - Host integration test: DVD image -> reader -> libdvdnav -> engine,
// menus with button highlights, and external Arabic subtitles through libass.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "disc/reader.hpp"
#include "media/engine.hpp"
#include "media/regions.hpp"
#include "subs/subtitles.hpp"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <thread>

extern "C"
{
#include <libavutil/frame.h>
}

using namespace std::chrono_literals;

static int failures = 0;
#define CHECK(cond, ...)                                                                                     \
    do                                                                                                       \
    {                                                                                                        \
        if (!(cond))                                                                                         \
        {                                                                                                    \
            std::printf("FAIL %s:%d: %s ", __FILE__, __LINE__, #cond);                                       \
            std::printf(__VA_ARGS__);                                                                        \
            std::printf("\n");                                                                               \
            ++failures;                                                                                      \
        }                                                                                                    \
    } while (0)

static void write_ppm(const std::string &path, const std::vector<uint32_t> &argb, int w, int h)
{
    std::ofstream out(path, std::ios::binary);
    out << "P6\n" << w << " " << h << "\n255\n";
    for (uint32_t p : argb)
    {
        const uint32_t a = p >> 24;
        auto ch = [&](int s) { return char(((p >> s) & 255) * a / 255 + 40 * (255 - a) / 255); };
        out << ch(16) << ch(8) << ch(0);
    }
}

// Runs the engine like the app: an audio thread at real-time pace, frames at 60 Hz.
struct Harness
{
    media::Engine &engine;
    std::atomic<bool> stop{false};
    std::thread audio;
    explicit Harness(media::Engine &e) : engine(e)
    {
        audio = std::thread([this] {
            std::vector<int16_t> buffer(512 * 2);
            while (!stop)
            {
                engine.render(buffer.data(), 512, 2);
                std::this_thread::sleep_for(std::chrono::microseconds(10666));
            }
        });
    }
    ~Harness()
    {
        stop = true;
        audio.join();
    }
    // Pulls frames for `ms`; returns distinct frames seen.
    int run(int ms, int64_t *first_pts = nullptr, int64_t *last_pts = nullptr)
    {
        int distinct = 0;
        const media::VideoFrame *last = nullptr;
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end)
        {
            auto f = engine.frame();
            if (f && f.get() != last)
            {
                if (!last && first_pts)
                    *first_pts = f->pts;
                last = f.get();
                ++distinct;
                if (last_pts)
                    *last_pts = f->pts;
            }
            std::this_thread::sleep_for(16ms);
        }
        return distinct;
    }
};

int main(int argc, char **argv)
{
    const std::string iso = argc > 1 ? argv[1] : "build/test-media/test-dvd.iso";
    const std::string out_dir = argc > 2 ? argv[2] : "/tmp";
    std::string error;
    auto device = std::shared_ptr<disc::Device>(disc::open_image(iso, error));
    CHECK(device, "%s", error.c_str());
    if (!device)
        return 1;
    auto reader = std::make_shared<disc::Reader>(device);

    // ---- region detection ----
    const int mask = media::dvd_disc_regions(*reader);
    std::printf("DVD region mask %d (%s)\n", mask, media::dvd_regions_text(mask).c_str());
    CHECK(mask >= 0, "no VMG");
    CHECK(media::choose_dvd_region(0xfd, 1) == 2, "region 2-only disc should pick 2");
    CHECK(media::choose_bluray_region(1, 'B') == 'A', "A-only disc");
    CHECK(media::choose_bluray_region(0, 'B') == 'B', "unchecked disc keeps preference");

    // ---- titles ----
    media::Region region;
    region.dvd = media::choose_dvd_region(mask, 2);
    auto source = media::open_dvd(reader, region, {}, error);
    CHECK(source, "%s", error.c_str());
    if (!source)
        return 1;
    std::printf("disc '%s' id %s\n", source->name().c_str(), source->disc_id().c_str());
    auto titles = source->titles();
    for (const auto &t : titles)
        std::printf("title %d %s chapters %zu audio %zu main %d video %s\n", t.number,
                    media::format_time(t.duration).c_str(), t.chapters.size(), t.audio.size(), t.main,
                    t.video.c_str());
    CHECK(titles.size() == 2, "expected 2 titles, got %zu", titles.size());
    CHECK(!titles.empty() && titles[0].main, "title 1 is the longest");
    CHECK(!titles.empty() && titles[0].chapters.size() == 4, "4 chapters");

    media::EngineOptions options;
    options.output_channels = 2;
    options.log = [](const std::string &s) { std::printf("  [engine] %s\n", s.c_str()); };
    media::Engine engine(options);
    engine.start(std::move(source));
    Harness harness(engine);

    // ---- title playback ----
    engine.play_title(1);
    int64_t first = 0, last = 0;
    int frames = harness.run(3000, &first, &last);
    auto snap = engine.snapshot();
    std::printf("title 1: %d frames, pts %.2f..%.2f s, clock %.2f s, state %d, %dx%d fps %.2f interlaced %d\n",
                frames, first / 90000.0, last / 90000.0, engine.clock() / 90000.0, int(snap.state), snap.width,
                snap.height, snap.fps, snap.interlaced);
    CHECK(frames > 60, "expected ~90 frames in 3 s, got %d", frames);
    CHECK(engine.clock() > 2 * 90000 && engine.clock() < 4 * 90000, "clock %lld", (long long)engine.clock());
    CHECK(snap.width == 720 && snap.height == 480, "size %dx%d", snap.width, snap.height);

    // ---- seek ----
    engine.seek(12 * 90000);
    harness.run(1500, &first, &last);
    std::printf("after seek to 12 s: frames from %.2f to %.2f, clock %.2f\n", first / 90000.0, last / 90000.0,
                engine.clock() / 90000.0);
    CHECK(engine.clock() > 11 * 90000 && engine.clock() < 15 * 90000, "seek landed at %.2f", engine.clock() / 90000.0);

    // ---- chapter ----
    engine.chapter(2);
    harness.run(1000, &first, &last);
    std::printf("chapter 2: clock %.2f s, chapter %d\n", engine.clock() / 90000.0, engine.snapshot().chapter);
    CHECK(engine.clock() > 4 * 90000 && engine.clock() < 8 * 90000, "chapter 2 starts at 5 s");

    // ---- pause ----
    engine.set_paused(true);
    const int64_t paused_at = engine.clock();
    harness.run(500);
    CHECK(std::llabs(engine.clock() - paused_at) < 900, "clock moved while paused");
    engine.set_paused(false);

    // ---- menu ----
    engine.start_menu();
    harness.run(2500);
    snap = engine.snapshot();
    media::Picture picture;
    bool have = engine.graphics(picture, 0);
    std::printf("menu: in_menu %d state %d graphics %d (%dx%d at %d,%d canvas %dx%d)\n", snap.in_menu,
                int(snap.state), have, picture.w, picture.h, picture.x, picture.y, picture.canvas_w, picture.canvas_h);
    CHECK(snap.in_menu, "menu domain");
    CHECK(have && picture.w > 0, "menu subpicture visible");
    if (have && picture.w > 0)
        write_ppm(out_dir + "/menu-highlight-1.ppm", picture.argb, picture.w, picture.h);
    // The first button is highlighted (yellow); move down and the second is.
    auto lit_row = [&](const media::Picture &p) {
        int best = -1;
        for (int y = 0; y < p.h; ++y)
            for (int x = 0; x < p.w; ++x)
            {
                const uint32_t c = p.argb[size_t(y) * p.w + x];
                if ((c >> 24) > 128 && ((c >> 16) & 255) > 200 && ((c >> 8) & 255) > 200 && (c & 255) < 80)
                    return y + p.y;
            }
        return best;
    };
    const int row1 = lit_row(picture);
    engine.key(media::Key::down);
    harness.run(300);
    engine.graphics(picture, picture.revision);
    const int row2 = lit_row(picture);
    write_ppm(out_dir + "/menu-highlight-2.ppm", picture.argb, picture.w, picture.h);
    std::printf("highlight rows: %d then %d\n", row1, row2);
    CHECK(row1 >= 0 && row2 > row1 + 50, "highlight moved down");
    engine.key(media::Key::enter);
    harness.run(2000);
    snap = engine.snapshot();
    std::printf("after enter: title %d in_menu %d clock %.2f\n", snap.title, snap.in_menu, engine.clock() / 90000.0);
    CHECK(snap.title == 2 && !snap.in_menu, "button 2 plays title 2");
    engine.stop();

    // ---- external subtitles: Arabic in Windows-1256 ----
    const std::string arabic = "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 \xd8\xa8\xd8\xa7\xd9\x84\xd8\xb9\xd8\xa7\xd9\x84\xd9\x85!"; // مرحبا بالعالم!
    std::string cp1256;
    {
        // Convert our UTF-8 sample to Windows-1256 with iconv via the library's own path in reverse.
        FILE *p = popen(("printf '1\\n00:00:01,000 --> 00:00:04,000\\n" + arabic +
                         "\\nHello, world.\\n\\n' | iconv -f UTF-8 -t WINDOWS-1256 > " + out_dir + "/arabic-1256.srt")
                            .c_str(),
                        "r");
        pclose(p);
    }
    std::ifstream sample(out_dir + "/arabic-1256.srt", std::ios::binary);
    std::string bytes((std::istreambuf_iterator<char>(sample)), {});
    CHECK(subs::detect_encoding(bytes, "") == subs::Encoding::windows1256, "detects Windows-1256 without a hint");
    CHECK(subs::detect_encoding(bytes, "ar") == subs::Encoding::windows1256, "detects with hint");

    subs::Renderer renderer;
    CHECK(renderer.init({std::filesystem::absolute("assets/subtitle-fonts").string()}, std::filesystem::absolute(out_dir).string()), "libass init");
    std::printf("fonts: ");
    for (const auto &f : renderer.font_families())
        std::printf("%s; ", f.c_str());
    std::printf("\n");
    CHECK(renderer.load(out_dir + "/arabic-1256.srt", subs::Encoding::automatic, "", error), "%s", error.c_str());
    subs::Style style;
    style.font = "Noto Sans";
    style.size = 56;
    style.color = 0xffff00;
    renderer.set_style(style);
    subs::Image image;
    CHECK(renderer.render(2000, 1920, 1080, image) && image.w > 0, "rendered text");
    std::printf("subtitle image %dx%d at %d,%d (%zu events)\n", image.w, image.h, image.x, image.y, renderer.events());
    if (image.w)
        write_ppm(out_dir + "/subtitle-arabic.ppm", image.argb, image.w, image.h);
    CHECK(image.y > 800, "bottom of the frame");
    CHECK(!renderer.render(2100, 1920, 1080, image), "unchanged frame is not re-rendered");
    renderer.render(5000, 1920, 1080, image);
    CHECK(image.w == 0, "nothing after the event");
    style.box = 60;
    renderer.set_style(style);
    renderer.render(2000, 1920, 1080, image);
    if (image.w)
        write_ppm(out_dir + "/subtitle-box.ppm", image.argb, image.w, image.h);

    std::printf(failures ? "%d FAILURES\n" : "ALL PASSED\n", failures);
    return failures ? 1 : 0;
}
