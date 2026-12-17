// UHD Player - Native PS5 application entry and lifecycle.
// DVD, Blu-ray and 4K UHD Blu-ray from an external USB drive.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio/cues.hpp"
#include "audio/mixer.hpp"
#include "media/engine.hpp"
#include "platform/ps5/audio_sink.hpp"
#include "platform/ps5/display_egl.hpp"
#include "platform/ps5/elevation/elevation.hpp"
#include "platform/ps5/pad.hpp"
#include "platform/ps5/system.hpp"
#include "uhd/disc_manager.hpp"
#include "uhd/screen.hpp"
#include <cstdio>
#include <ctime>
#include <sys/stat.h>
#include <unistd.h>

extern "C" int sceKernelConvertUtcToLocaltime(int64_t, int64_t *, void *, uint64_t *);
extern "C" size_t hui_heap_size(void);

namespace
{
constexpr const char *title_id = "PPSA74826";

std::string app_root()
{
    struct stat st
    {
    };
    if (stat("/app0/assets/fonts", &st) == 0)
        return "/app0";
    return std::string("/data/homebrew/") + title_id;
}

std::string clock_text()
{
    int64_t utc = std::time(nullptr), local = utc;
    uint64_t summer = 0;
    sceKernelConvertUtcToLocaltime(utc, &local, nullptr, &summer);
    const int64_t day = (local % 86400 + 86400) % 86400;
    char text[16];
    std::snprintf(text, sizeof(text), "%02d:%02d", int(day / 3600), int(day / 60 % 60));
    return text;
}
} // namespace

int main()
{
    // Crash breadcrumb: written and flushed before anything that might fault,
    // so an early crash still leaves a record of the last stage reached.
    // Lives in the sandbox (/download0), which is writable without elevation.
    mkdir("/download0/uhdplayer", 0700);
    std::FILE *boot = std::fopen("/download0/uhdplayer/boot.log", "w");
    auto stage = [&](const char *text) {
        if (boot)
        {
            std::fprintf(boot, "%s\n", text);
            std::fflush(boot);
        }
    };
    stage("entered main");

    stage("requesting elevation");
    const auto elevation_status = elevation::request(elevation::Capability::filesystem);
    stage("elevation returned");
    uhd::Paths paths;
    paths.assets = app_root() + "/assets";
    paths.data = elevation_status == elevation::Status::ok ? "/data/uhdplayer" : "/download0/uhdplayer";
    paths.config = paths.data + "/config";
    paths.cache = paths.data + "/cache";
    paths.subtitles = paths.data + "/subtitles";
    paths.fonts = paths.data + "/fonts";
    for (const auto &dir : {paths.data, paths.config, paths.config + "/aacs", paths.config + "/bdplus", paths.cache,
                            paths.subtitles, paths.fonts})
        mkdir(dir.c_str(), 0700);
    FILE *log = std::freopen((paths.data + "/session.log").c_str(), "w", stdout);
    if (log)
        std::setvbuf(log, nullptr, _IOLBF, 8192);
    hui::sys::log("[UHD] title %s; filesystem status %u; assets %s; heap %zu MiB", title_id,
                  unsigned(elevation_status), paths.assets.c_str(), hui_heap_size() >> 20);

    uhd::Settings settings;
    settings.load(paths.data + "/settings.json");
    media::DiscStore store(paths.data + "/discs.json");
    stage("settings and store loaded");

    hui::ps5::Display display;
    if (!display.open(3840, 2160, 120) && !display.open(1920, 1080, 60))
    {
        stage("display FAILED");
        hui::sys::log("[UHD] display unavailable");
        hui::sys::quit();
    }
    stage("display open");

    hui::audio::Mixer mixer;
    hui::audio::SoundBank sounds;
    sounds.load(paths.assets + "/audio/sfx");
    mixer.set_bus_gain(hui::audio::Bus::ui, .16f);

    // The sink is opened first: the engine decodes for its channel layout.
    media::EngineOptions options;
    options.deinterlace = settings.deinterlace;
    options.audio_delay_ms = settings.audio_delay_ms;
    options.languages = settings.languages;
    options.log = [](const std::string &text) { hui::sys::log("[UHD engine] %s", text.c_str()); };
    uhd::AudioSink sink(mixer, settings.volume);
    const bool audio_open = sink.open();
    options.output_channels = audio_open ? sink.channels() : 2;
    stage("audio sink opened");
    media::Engine engine(options);
    const bool audio_ok = audio_open && sink.start(engine);
    hui::sys::log("[UHD] audio %s, %u channels", audio_ok ? "ready" : "unavailable", sink.channels());
    stage("engine and audio started");

    uhd::DiscManager discs(paths, settings, store);
    uhd::Screen screen(paths, settings, discs, store, engine);
    screen.audio_channels = sink.channels();
    stage("screen constructed; initialising renderer");
    if (!screen.init())
    {
        stage("renderer FAILED");
        hui::sys::log("[UHD] renderer unavailable");
        hui::sys::quit();
    }
    stage("renderer ready");
    discs.start();
    stage("entering main loop");
    bool logged_first_frame = false;

    hui::ps5::Pad pad;
    pad.open();
    hui::InputTracker tracker;
    int64_t previous = hui::sys::monotonic_us();
    bool splash = true;
    int64_t measurement_start = previous;
    unsigned frames = 0;
    int64_t longest = 0;
    for (;;)
    {
        const int64_t now = hui::sys::monotonic_us();
        const float dt = float(now - previous) / 1000000.f;
        longest = std::max(longest, now - previous);
        previous = now;
        std::array<hui::PadSample, 64> samples;
        const size_t count = pad.read(samples);
        const auto input = tracker.update(std::span(samples).first(count), uint64_t(now));
        hui::ui::Feedback feedback;
        screen.handle(input, feedback);
        for (const auto &cue : feedback.cues)
            sounds.play(mixer, hui::audio::SoundSet::glass, cue);
        screen.update(dt);
        screen.draw(display.width(), display.height(), clock_text());
        if (!logged_first_frame)
        {
            stage("first frame drawn");
            logged_first_frame = true;
        }
        if (!display.swap())
            break;
        if (splash)
        {
            hui::sys::hide_splash_screen();
            splash = false;
            hui::sys::log("[UHD] display %dx%d @ %d Hz", display.width(), display.height(), display.refresh());
        }
        // Hold Options and press Circle to leave the app.
        if (screen.quit() || (input.is_held(hui::Action::menu) && input.is_pressed(hui::Action::back)))
            break;
        ++frames;
        if (now - measurement_start >= 10000000)
        {
            const auto s = engine.snapshot();
            hui::sys::log("[UHD] %.1f fps; longest frame %.1f ms; video %dx%d %.3f fps; dropped %llu; buffered %.1f s",
                          double(frames) * 1e6 / double(now - measurement_start), double(longest) / 1000, s.width,
                          s.height, s.fps, (unsigned long long)s.dropped, double(s.buffered));
            frames = 0;
            longest = 0;
            measurement_start = now;
            std::fflush(stdout);
        }
    }
    settings.save(paths.data + "/settings.json");
    engine.stop();
    discs.stop();
    sink.stop();
    pad.close();
    std::fflush(nullptr);
    hui::sys::quit();
    return 0;
}
