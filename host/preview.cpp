// UHD Player - Off-screen previews with the same interface code and shaders as
// the PS5 build. A DVD image stands in for the USB drive.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "gfx/canvas.hpp"
#include "gfx/gl_program.hpp"
#include "media/engine.hpp"
#include "uhd/disc_manager.hpp"
#include "uhd/screen.hpp"
#include "third_party/stb/image_write.hpp"
#include "video/video_out.hpp"
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wmissing-field-initializers"
// Implementation lives in src/third_party/stb/image.cpp (also linked here);
// include declarations only to avoid a duplicate implementation.
#include "third_party/stb/stb_image_write.h"
#pragma clang diagnostic pop
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <thread>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

extern "C" size_t hui_heap_size(void) { return size_t(1024) << 20; }

namespace
{
void save(const std::string &path, GLuint framebuffer, int w, int h)
{
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    std::vector<uint8_t> rgba(size_t(w) * h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    stbi_flip_vertically_on_write(1);
    stbi_write_png(path.c_str(), w, h, 4, rgba.data(), w * 4);
    std::printf("%s GL=0x%x\n", path.c_str(), glGetError());
}

// Decodes the first frame of a file, for the tone-mapping preview.
std::shared_ptr<media::VideoFrame> first_frame(const std::string &path)
{
    AVFormatContext *format = nullptr;
    if (avformat_open_input(&format, path.c_str(), nullptr, nullptr) < 0)
        return nullptr;
    avformat_find_stream_info(format, nullptr);
    const int index = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const AVCodec *codec = avcodec_find_decoder(format->streams[index]->codecpar->codec_id);
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(ctx, format->streams[index]->codecpar);
    avcodec_open2(ctx, codec, nullptr);
    AVPacket *pkt = av_packet_alloc();
    auto vf = std::make_shared<media::VideoFrame>();
    vf->frame = av_frame_alloc();
    bool got = false;
    while (!got && av_read_frame(format, pkt) >= 0)
    {
        if (pkt->stream_index == index && avcodec_send_packet(ctx, pkt) >= 0)
            got = avcodec_receive_frame(ctx, vf->frame) == 0;
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    avformat_close_input(&format);
    if (!got)
        return nullptr;
    vf->aspect = float(vf->frame->width) / float(vf->frame->height);
    return vf;
}
} // namespace

int main(int argc, char **argv)
{
    const std::string iso = argc > 1 ? argv[1] : "build/test-media/test-dvd.iso";
    const std::string hdr_clip = argc > 2 ? argv[2] : "";
    const auto get = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    EGLDisplay display = get(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr);
    EGLint major = 0, minor = 0;
    if (!eglInitialize(display, &major, &minor) || !eglBindAPI(EGL_OPENGL_API))
        return 2;
    const EGLint attrs[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5,
                            EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
    EGLContext context = eglCreateContext(display, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attrs);
    if (!eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
        return 3;
    hui::gfx::set_glsl_prefix("#version 450 core\n");

    std::filesystem::remove_all("build/preview-data");
    uhd::Paths paths;
    paths.assets = std::filesystem::absolute("assets").string();
    paths.data = std::filesystem::absolute("build/preview-data").string();
    paths.config = paths.data + "/config";
    paths.cache = paths.data + "/cache";
    paths.subtitles = paths.data + "/subtitles";
    paths.fonts = paths.data + "/fonts";
    for (const auto &d : {paths.data, paths.config, paths.cache, paths.subtitles, paths.fonts})
        std::filesystem::create_directories(d);
    std::filesystem::create_directories("build/previews");

    uhd::Settings settings;
    settings.accent = 24;
    // Seed a couple of recently played discs (with posters) so the home page
    // and recent list can be previewed before a disc is inserted.
    {
        std::filesystem::create_directories(paths.data + "/posters");
        auto poster = [&](const std::string &id, int r, int g, int b) {
            std::vector<uint8_t> px(480 * 270 * 4);
            for (int y = 0; y < 270; ++y)
                for (int x = 0; x < 480; ++x)
                {
                    uint8_t *p = &px[(size_t(y) * 480 + x) * 4];
                    p[0] = uint8_t(r * (x + 40) / 520);
                    p[1] = uint8_t(g * (y + 40) / 310);
                    p[2] = uint8_t(b);
                    p[3] = 255;
                }
            img::write_png(paths.data + "/posters/" + id + ".png", 480, 270, px);
        };
        media::DiscStore seed(paths.data + "/discs.json");
        media::DiscSettings a;
        a.name = "Blade Runner 2049";
        a.kind = int(media::DiscKind::uhd);
        a.resume = int64_t(54 * 60 + 12) * 90000;
        a.duration = int64_t(2 * 3600 + 44 * 60) * 90000;
        a.last_played = 2000;
        seed.put("demo-bluray-1", a);
        poster("demo-bluray-1", 60, 90, 200);
        media::DiscSettings b;
        b.name = "Spirited Away";
        b.kind = int(media::DiscKind::bluray);
        b.duration = int64_t(2 * 3600 + 5 * 60) * 90000;
        b.last_played = 1000;
        seed.put("demo-bluray-2", b);
        poster("demo-bluray-2", 200, 120, 60);
    }
    media::DiscStore store(paths.data + "/discs.json");
    media::EngineOptions options;
    options.output_channels = 2;
    media::Engine engine(options);
    uhd::DiscManager discs(paths, settings, store);
    discs.use_image(iso);
    uhd::Screen screen(paths, settings, discs, store, engine);
    if (!screen.init())
        return 4;

    // Real-time audio pull, as the PS5 sink does; it moves the clock.
    std::atomic<bool> stop{false};
    std::thread audio([&] {
        std::vector<int16_t> buffer(512 * 2);
        while (!stop)
        {
            engine.render(buffer.data(), 512, 2);
            std::this_thread::sleep_for(std::chrono::microseconds(10666));
        }
    });

    hui::gfx::Canvas target;
    if (!target.create(1920, 1080, 1))
        return 6;
    screen.framebuffer = target.framebuffer();
    auto frames = [&](int count, int width = 1920, int height = 1080) {
        for (int i = 0; i < count; ++i)
        {
            screen.update(1.f / 60);
            screen.draw(width, height, "21:30");
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
    };
    auto capture = [&](const char *name) { save(std::string("build/previews/") + name + ".png", target.framebuffer(), 1920, 1080); };
    auto press = [&](hui::Action action, hui::Direction nav = hui::Direction::none) {
        hui::InputFrame input;
        if (action != hui::Action::count)
            input.pressed = hui::action_bit(action);
        input.nav = nav;
        hui::ui::Feedback feedback;
        screen.handle(input, feedback);
    };

    // Home without a disc: shows the recently played list.
    frames(20);
    capture("recents");
    discs.start();
    for (int i = 0; i < 300 && discs.info().state != uhd::DriveState::ready; ++i)
        frames(1);
    frames(60);
    capture("home");
    press(hui::Action::count, hui::Direction::down);
    frames(30);
    capture("home-titles");

    screen.preview_settings(true);
    frames(40);
    capture("settings");
    for (int i = 0; i < 12; ++i)
        press(hui::Action::count, hui::Direction::down);
    frames(30);
    capture("settings-scrolled");
    screen.preview_settings(false);
    frames(30);

    // Title 1 with the on-screen display and Arabic subtitles.
    press(hui::Action::confirm);
    for (int i = 0; i < 180; ++i)
        frames(1);
    std::string error;
    if (!screen.load_subtitle(std::filesystem::absolute("build/hosttest/arabic-1256.srt").string(), error))
        std::printf("subtitle: %s\n", error.c_str());
    screen.preview_osd();
    frames(10);
    capture("player");
    screen.preview_panel(true);
    frames(40);
    capture("panel");
    screen.preview_panel(false);
    frames(30);

    screen.preview_page(uhd::Screen::Page::style);
    frames(30);
    capture("style");

    subs::Result a{subs::Provider::opensubtitles, "1", "Test.Movie.2019.1080p.BluRay.x264-GROUP", "ar", "12034 downloads", 12034, false};
    subs::Result b{subs::Provider::opensubtitles, "2", "Test.Movie.2019.720p.WEB-DL", "en", "8840 downloads · SDH", 8840, true};
    subs::Result c{subs::Provider::opensubtitles, "3", "Test Movie 2019 BDRip", "ar", "910 downloads · machine translated", 910, false};
    screen.preview_search({a, b, c}, "3 results");
    frames(30);
    capture("search");
    screen.preview_keyboard(0);
    frames(40);
    capture("keyboard");
    press(hui::Action::back);
    screen.preview_page(uhd::Screen::Page::player);
    frames(5);

    // The disc's menu with its button highlight.
    press(hui::Action::back); // stop
    frames(30);
    press(hui::Action::west); // disc menu
    for (int i = 0; i < 200; ++i)
        frames(1);
    capture("menu");
    press(hui::Action::count, hui::Direction::down);
    frames(30);
    capture("menu-down");

    // The player at 4K, as on the console.
    {
        hui::gfx::Canvas big;
        big.create(3840, 2160, 1);
        screen.framebuffer = big.framebuffer();
        screen.preview_osd();
        frames(3, 3840, 2160);
        save("build/previews/menu-4k.png", big.framebuffer(), 3840, 2160);
        screen.framebuffer = target.framebuffer();
    }

    // Tone mapping of an HDR10 frame.
    if (!hdr_clip.empty())
    {
        auto frame = first_frame(hdr_clip);
        if (frame)
        {
            video::VideoOut out;
            out.init();
            for (float white : {203.f, 120.f})
            {
                video::Tuning tuning;
                tuning.sdr_white = white;
                const GLuint texture = out.render(frame, 1920, 1080, tuning);
                GLuint fbo = 0;
                glGenFramebuffers(1, &fbo);
                glBindFramebuffer(GL_FRAMEBUFFER, fbo);
                glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
                std::vector<uint8_t> rgba(1920 * 1080 * 4);
                glReadPixels(0, 0, 1920, 1080, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
                stbi_flip_vertically_on_write(0);
                const std::string name = "build/previews/hdr-tonemap-" + std::to_string(int(white)) + ".png";
                stbi_write_png(name.c_str(), 1920, 1080, 4, rgba.data(), 1920 * 4);
                std::printf("%s hdr=%d GL=0x%x\n", name.c_str(), out.hdr(), glGetError());
                glDeleteFramebuffers(1, &fbo);
            }
        }
    }

    engine.stop();
    discs.stop();
    stop = true;
    audio.join();
    return 0;
}
