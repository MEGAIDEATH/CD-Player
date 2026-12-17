// UHD Player - External text subtitles via FFmpeg (parsing) and libass (rendering).
// Arabic and other complex scripts are shaped by HarfBuzz and ordered by
// FriBidi inside libass; base direction is detected per line (Encoding -1).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "subs/subtitles.hpp"
#include <algorithm>
#include <archive.h>
#include <archive_entry.h>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <iconv.h>
#include <sys/stat.h>

extern "C"
{
#include <ass/ass.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace subs
{
namespace
{
struct EncodingInfo
{
    const char *iconv, *label;
};
constexpr EncodingInfo encodings[] = {
    {"UTF-8", "Automatic"},
    {"UTF-8", "UTF-8"},
    {"WINDOWS-1256", "Arabic (Windows-1256)"},
    {"ISO-8859-6", "Arabic (ISO-8859-6)"},
    {"WINDOWS-1252", "Western (Windows-1252)"},
    {"WINDOWS-1251", "Cyrillic (Windows-1251)"},
    {"WINDOWS-1253", "Greek (Windows-1253)"},
    {"WINDOWS-1254", "Turkish (Windows-1254)"},
    {"WINDOWS-1255", "Hebrew (Windows-1255)"},
    {"WINDOWS-1250", "Central European (Windows-1250)"},
};

bool valid_utf8(const std::string &s)
{
    size_t i = 0;
    while (i < s.size())
    {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        size_t n = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : 9;
        if (n == 9 || i + n >= s.size() + (n ? 0 : 1))
            return false;
        for (size_t k = 1; k <= n; ++k)
            if ((static_cast<unsigned char>(s[i + k]) >> 6) != 2)
                return false;
        i += n + 1;
    }
    return true;
}

std::string lower(std::string s)
{
    for (auto &c : s)
        c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string extension(const std::string &name)
{
    const auto dot = name.rfind('.');
    return dot == std::string::npos ? std::string() : lower(name.substr(dot + 1));
}

bool read_file(const std::string &path, std::string &out, size_t limit = 16u << 20)
{
    FILE *file = std::fopen(path.c_str(), "rb");
    if (!file)
        return false;
    out.clear();
    char buffer[1 << 16];
    size_t got;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0 && out.size() <= limit)
        out.append(buffer, got);
    std::fclose(file);
    return out.size() <= limit;
}

bool write_file(const std::string &path, const std::string &data)
{
    FILE *file = std::fopen(path.c_str(), "wb");
    if (!file)
        return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), file) == data.size();
    return std::fclose(file) == 0 && ok;
}

std::string ass_color(uint32_t rgb, int alpha_percent_transparent)
{
    const int a = std::clamp(alpha_percent_transparent, 0, 100) * 255 / 100;
    char text[16];
    std::snprintf(text, sizeof(text), "&H%02X%02X%02X%02X", a, rgb & 255, (rgb >> 8) & 255, (rgb >> 16) & 255);
    return text;
}
} // namespace

const char *encoding_name(Encoding e) { return encodings[size_t(e)].iconv; }
const char *encoding_label(Encoding e) { return encodings[size_t(e)].label; }

Encoding detect_encoding(const std::string &bytes, const std::string &language)
{
    if (bytes.size() >= 3 && static_cast<unsigned char>(bytes[0]) == 0xef &&
        static_cast<unsigned char>(bytes[1]) == 0xbb && static_cast<unsigned char>(bytes[2]) == 0xbf)
        return Encoding::utf8;
    if (valid_utf8(bytes))
        return Encoding::utf8;
    const std::string lang = lower(language);
    if (lang == "ar" || lang == "fa" || lang == "ur")
        return Encoding::windows1256;
    if (lang == "ru" || lang == "uk" || lang == "bg" || lang == "sr")
        return Encoding::windows1251;
    if (lang == "el")
        return Encoding::windows1253;
    if (lang == "tr")
        return Encoding::windows1254;
    if (lang == "he")
        return Encoding::windows1255;
    if (lang == "pl" || lang == "cs" || lang == "hu" || lang == "sk" || lang == "hr" || lang == "ro")
        return Encoding::windows1250;
    // No hint: Arabic text in Windows-1256 is dense in 0xC1-0xED with few
    // Latin-1 vowel accents; count letters typical of each.
    size_t arabic = 0, latin = 0, cyrillic = 0;
    for (unsigned char c : bytes)
    {
        if (c < 0x80)
            continue;
        if ((c >= 0xc1 && c <= 0xda) || (c >= 0xdc && c <= 0xdf) || c == 0xe1 || (c >= 0xe3 && c <= 0xe6) ||
            (c >= 0xec && c <= 0xed))
            ++arabic;
        if (c == 0xe0 || c == 0xe2 || c == 0xe7 || c == 0xe8 || c == 0xe9 || c == 0xea || c == 0xeb ||
            c == 0xee || c == 0xef || c == 0xf4 || c == 0xf9 || c == 0xfb || c == 0xfc || c == 0xf1)
            ++latin;
        if (c >= 0xc0)
            ++cyrillic;
    }
    if (arabic > latin * 3 && arabic >= 6)
        return Encoding::windows1256;
    if (cyrillic > 40 && latin * 4 < cyrillic && arabic * 2 < cyrillic)
        return Encoding::windows1251;
    return Encoding::windows1252;
}

bool to_utf8(const std::string &bytes, Encoding encoding, std::string &out)
{
    if (encoding == Encoding::utf8 || encoding == Encoding::automatic)
    {
        out = bytes;
        if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xef)
            out.erase(0, 3);
        return true;
    }
    iconv_t cd = iconv_open("UTF-8", encoding_name(encoding));
    if (cd == iconv_t(-1))
        return false;
    out.clear();
    std::string input = bytes;
    char *in = input.data();
    size_t in_left = input.size();
    std::vector<char> buffer(4096);
    while (in_left)
    {
        char *o = buffer.data();
        size_t o_left = buffer.size();
        const size_t r = iconv(cd, &in, &in_left, &o, &o_left);
        out.append(buffer.data(), buffer.size() - o_left);
        if (r == size_t(-1))
        {
            if (errno == E2BIG)
                continue;
            // Invalid byte: keep going after it, as players do.
            out += "\xEF\xBF\xBD";
            ++in;
            --in_left;
        }
    }
    iconv_close(cd);
    return true;
}

// ===================== Renderer =====================
struct Renderer::Impl
{
    ASS_Library *library = nullptr;
    ASS_Renderer *renderer = nullptr;
    ASS_Track *track = nullptr;
    bool styled_by_us = false; // the track came from SRT-like text
    std::vector<std::string> families;
    std::string cache_dir;
    int width = 0, height = 0;

    ~Impl()
    {
        if (track)
            ass_free_track(track);
        if (renderer)
            ass_renderer_done(renderer);
        if (library)
            ass_library_done(library);
    }
};

Renderer::Renderer() : impl_(std::make_unique<Impl>()) {}
Renderer::~Renderer() = default;

namespace
{
// Reads a font's family name from its 'name' table (ID 1, Windows Unicode).
std::string font_family(const std::string &data)
{
    auto u16 = [&](size_t at) { return at + 2 <= data.size() ? unsigned(uint8_t(data[at])) << 8 | uint8_t(data[at + 1]) : 0u; };
    auto u32 = [&](size_t at) { return size_t(u16(at)) << 16 | u16(at + 2); };
    const unsigned tables = u16(4);
    for (unsigned i = 0; i < tables; ++i)
    {
        const size_t rec = 12 + size_t(i) * 16;
        if (data.compare(rec, 4, "name") != 0)
            continue;
        const size_t base = u32(rec + 8);
        const unsigned count = u16(base + 2), strings = u16(base + 4);
        std::string fallback;
        for (unsigned n = 0; n < count; ++n)
        {
            const size_t r = base + 6 + size_t(n) * 12;
            const unsigned platform = u16(r), name_id = u16(r + 6), len = u16(r + 8), off = u16(r + 10);
            if (name_id != 1)
                continue;
            const size_t at = base + strings + off;
            if (at + len > data.size())
                continue;
            if (platform == 3)
            {
                std::string name;
                for (unsigned k = 0; k + 1 < len; k += 2)
                {
                    const unsigned ch = u16(at + k);
                    if (ch < 0x80)
                        name += char(ch);
                }
                return name;
            }
            if (platform == 1)
                fallback = data.substr(at, len);
        }
        return fallback;
    }
    return {};
}
} // namespace

bool Renderer::init(const std::vector<std::string> &fonts_dirs, const std::string &cache_dir)
{
    auto &m = *impl_;
    m.cache_dir = cache_dir;
    m.library = ass_library_init();
    if (!m.library)
        return false;
    ass_set_extract_fonts(m.library, 1); // fonts embedded in .ass files
    m.renderer = ass_renderer_init(m.library);
    if (!m.renderer)
        return false;
    std::string fallback_font;
    for (const auto &dir : fonts_dirs)
    {
        for (const auto &entry : list_folder(dir))
        {
            const std::string ext = extension(entry.name);
            if (entry.directory || (ext != "ttf" && ext != "otf" && ext != "ttc"))
                continue;
            std::string data;
            if (!read_file(entry.path, data, 64u << 20))
                continue;
            const std::string family = font_family(data);
            if (!family.empty() && std::find(m.families.begin(), m.families.end(), family) == m.families.end())
                m.families.push_back(family);
            // DejaVu Sans covers Latin, Arabic, Hebrew, Greek and Cyrillic:
            // the last resort when fontconfig finds nothing better.
            if (entry.name == "DejaVuSans.ttf")
                fallback_font = entry.path;
        }
    }
    std::sort(m.families.begin(), m.families.end());
    // fontconfig, limited to the app's font folders, finds a font for every
    // character the chosen font lacks (Arabic inside a Latin font and so on).
    const std::string config = cache_dir + "/fonts.conf";
    {
        std::string conf = "<?xml version=\"1.0\"?>\n<fontconfig>\n";
        for (const auto &dir : fonts_dirs)
            conf += "  <dir>" + dir + "</dir>\n";
        conf += "  <cachedir>" + cache_dir + "/fontconfig</cachedir>\n";
        conf += "  <config><rescan><int>0</int></rescan></config>\n</fontconfig>\n";
        write_file(config, conf);
    }
    setenv("FONTCONFIG_FILE", config.c_str(), 1);
    ass_set_fonts(m.renderer, fallback_font.empty() ? nullptr : fallback_font.c_str(), "Noto Sans",
                  ASS_FONTPROVIDER_AUTODETECT, config.c_str(), 1);
    ass_set_shaper(m.renderer, ASS_SHAPING_COMPLEX);
    ass_set_hinting(m.renderer, ASS_HINTING_NONE);
    ass_set_line_spacing(m.renderer, 0);
    return true;
}

std::vector<std::string> Renderer::font_families() const
{
    return impl_->families;
}

bool Renderer::loaded() const { return impl_->track != nullptr; }
size_t Renderer::events() const { return impl_->track ? size_t(impl_->track->n_events) : 0; }

void Renderer::unload()
{
    if (impl_->track)
        ass_free_track(impl_->track);
    impl_->track = nullptr;
    path_.clear();
    ++revision_;
}

namespace
{
std::string header_for(const Style &s)
{
    const bool box = s.box > 0;
    std::string h;
    h += "[Script Info]\nScriptType: v4.00+\nPlayResX: 1920\nPlayResY: 1080\n"
         "ScaledBorderAndShadow: yes\nWrapStyle: 0\nYCbCr Matrix: None\n\n";
    h += "[V4+ Styles]\nFormat: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, "
         "OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, "
         "Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n";
    char line[512];
    std::snprintf(line, sizeof(line),
                  "Style: Default,%s,%d,%s,&H000000FF,%s,%s,%d,0,0,0,100,100,0,0,%d,%.1f,%.1f,2,96,96,%d,-1\n\n",
                  s.font.c_str(), s.size, ass_color(s.color, 0).c_str(),
                  box ? ass_color(0x000000, 100 - s.box).c_str() : ass_color(s.outline_color, 0).c_str(),
                  ass_color(0x000000, 50).c_str(), s.bold ? -1 : 0, box ? 3 : 1,
                  double(box ? std::max(6.f, s.outline * 3) : s.outline), double(box ? 0.f : s.shadow), s.margin);
    h += line;
    h += "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";
    return h;
}

void enable_features(ASS_Track *track)
{
    ass_track_set_feature(track, ASS_FEATURE_BIDI_BRACKETS, 1);
    ass_track_set_feature(track, ASS_FEATURE_WHOLE_TEXT_LAYOUT, 1);
    ass_track_set_feature(track, ASS_FEATURE_WRAP_UNICODE, 1);
}
} // namespace

bool Renderer::load(const std::string &path, Encoding encoding, const std::string &language, std::string &error)
{
    auto &m = *impl_;
    std::string raw;
    if (!read_file(path, raw))
    {
        error = "The subtitle file could not be read";
        return false;
    }
    if (encoding == Encoding::automatic)
        encoding = detect_encoding(raw, language);
    std::string text;
    if (!to_utf8(raw, encoding, text))
    {
        error = std::string("This system cannot convert ") + encoding_label(encoding);
        return false;
    }
    ASS_Track *track = nullptr;
    const std::string ext = extension(path);
    if (ext == "ass" || ext == "ssa")
    {
        track = ass_read_memory(m.library, text.data(), text.size(), nullptr);
        m.styled_by_us = false;
    }
    else
    {
        // Let FFmpeg parse the format (SRT, WebVTT, MicroDVD, SubViewer...)
        // into ASS dialogue lines, then style them ourselves.
        const std::string temporary = m.cache_dir + "/subtitle-utf8." + (ext.empty() ? "srt" : ext);
        write_file(temporary, text);
        AVFormatContext *format = nullptr;
        if (avformat_open_input(&format, temporary.c_str(), nullptr, nullptr) < 0)
        {
            error = "This subtitle format is not recognised";
            return false;
        }
        avformat_find_stream_info(format, nullptr);
        const int index = av_find_best_stream(format, AVMEDIA_TYPE_SUBTITLE, -1, -1, nullptr, 0);
        const AVCodec *codec = index >= 0 ? avcodec_find_decoder(format->streams[index]->codecpar->codec_id) : nullptr;
        AVCodecContext *ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
        if (!ctx || avcodec_parameters_to_context(ctx, format->streams[index]->codecpar) < 0 ||
            (ctx->pkt_timebase = format->streams[index]->time_base, avcodec_open2(ctx, codec, nullptr) < 0))
        {
            avcodec_free_context(&ctx);
            avformat_close_input(&format);
            error = "This subtitle file has no text that can be shown";
            return false;
        }
        track = ass_new_track(m.library);
        const std::string header = header_for(style_);
        ass_process_codec_private(track, const_cast<char *>(header.data()), int(header.size()));
        AVPacket *pkt = av_packet_alloc();
        const AVRational ms = {1, 1000};
        while (av_read_frame(format, pkt) >= 0)
        {
            if (pkt->stream_index == index)
            {
                AVSubtitle sub{};
                int got = 0;
                if (avcodec_decode_subtitle2(ctx, &sub, &got, pkt) >= 0 && got)
                {
                    const AVRational tb = format->streams[index]->time_base;
                    const int64_t start = av_rescale_q(pkt->pts, tb, ms);
                    int64_t duration = pkt->duration > 0 ? av_rescale_q(pkt->duration, tb, ms) : 0;
                    if (!duration)
                        duration = sub.end_display_time ? int64_t(sub.end_display_time) : 4000;
                    for (unsigned i = 0; i < sub.num_rects; ++i)
                        if (sub.rects[i]->ass)
                            ass_process_chunk(track, sub.rects[i]->ass, int(std::strlen(sub.rects[i]->ass)),
                                              start, duration);
                    avsubtitle_free(&sub);
                }
            }
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
        avcodec_free_context(&ctx);
        avformat_close_input(&format);
        std::remove(temporary.c_str());
        m.styled_by_us = true;
    }
    if (!track || track->n_events == 0)
    {
        if (track)
            ass_free_track(track);
        error = "No subtitle lines were found in this file";
        return false;
    }
    enable_features(track);
    if (m.track)
        ass_free_track(m.track);
    m.track = track;
    path_ = path;
    set_style(style_);
    ++revision_;
    return true;
}

void Renderer::set_style(const Style &style)
{
    style_ = style;
    auto &m = *impl_;
    ++revision_;
    if (!m.track)
        return;
    if (m.styled_by_us || style.override_ass)
    {
        // Selective overrides are read on libass's 288-line reference scale.
        const double k = 288.0 / 1080.0;
        ASS_Style s{};
        s.FontName = const_cast<char *>(style.font.c_str());
        s.FontSize = style.size * k;
        s.PrimaryColour = style.color << 8; // 0xRRGGBBAA, opaque
        const bool box = style.box > 0;
        const uint32_t box_alpha = uint32_t((100 - style.box) * 255 / 100);
        s.OutlineColour = box ? box_alpha : style.outline_color << 8;
        s.BackColour = 0x00000080;
        s.Bold = style.bold ? -1 : 0;
        s.ScaleX = s.ScaleY = 1.0;
        s.BorderStyle = box ? 3 : 1;
        s.Outline = (box ? std::max(6.0, double(style.outline) * 3) : double(style.outline)) * k;
        s.Shadow = (box ? 0.0 : double(style.shadow)) * k;
        s.Alignment = 2;
        s.MarginV = int(style.margin * k + 0.5);
        s.Encoding = -1;
        // Font, size, colours, border and the bottom margin; the scale
        // follows the 1080-line canvas of our own tracks.
        ass_set_selective_style_override(m.renderer, &s);
        ass_set_selective_style_override_enabled(
            m.renderer, ASS_OVERRIDE_BIT_FONT_NAME | ASS_OVERRIDE_BIT_FONT_SIZE_FIELDS | ASS_OVERRIDE_BIT_COLORS |
                            ASS_OVERRIDE_BIT_BORDER | ASS_OVERRIDE_BIT_ATTRIBUTES |
                            (m.styled_by_us ? ASS_OVERRIDE_BIT_MARGINS : 0));
    }
    else
        ass_set_selective_style_override_enabled(m.renderer, ASS_OVERRIDE_DEFAULT);
}

bool Renderer::render(int64_t ms, int width, int height, Image &out)
{
    auto &m = *impl_;
    if (!m.track)
    {
        const bool changed = !out.argb.empty() || out.revision != revision_;
        out = Image{};
        out.revision = revision_;
        return changed;
    }
    if (width != m.width || height != m.height)
    {
        m.width = width;
        m.height = height;
        ass_set_frame_size(m.renderer, width, height);
        ass_set_storage_size(m.renderer, width, height);
        ++revision_;
    }
    int change = 0;
    ASS_Image *images = ass_render_frame(m.renderer, m.track, ms, &change);
    if (!change && out.revision == revision_)
        return false;
    out = Image{};
    out.revision = ++revision_;
    int x0 = INT32_MAX, y0 = INT32_MAX, x1 = 0, y1 = 0;
    for (auto *img = images; img; img = img->next)
    {
        if (img->w <= 0 || img->h <= 0)
            continue;
        x0 = std::min(x0, img->dst_x);
        y0 = std::min(y0, img->dst_y);
        x1 = std::max(x1, img->dst_x + img->w);
        y1 = std::max(y1, img->dst_y + img->h);
    }
    if (x1 <= x0 || y1 <= y0)
        return true;
    out.x = x0;
    out.y = y0;
    out.w = x1 - x0;
    out.h = y1 - y0;
    out.argb.assign(size_t(out.w) * out.h, 0);
    for (auto *img = images; img; img = img->next)
    {
        const uint32_t r = img->color >> 24, g = (img->color >> 16) & 255, b = (img->color >> 8) & 255;
        const uint32_t opacity = 255 - (img->color & 255);
        for (int y = 0; y < img->h; ++y)
        {
            const uint8_t *src = img->bitmap + size_t(y) * img->stride;
            uint32_t *dst = out.argb.data() + size_t(img->dst_y - y0 + y) * out.w + (img->dst_x - x0);
            for (int x = 0; x < img->w; ++x)
            {
                const uint32_t a = src[x] * opacity / 255;
                if (!a)
                    continue;
                const uint32_t d = dst[x];
                const uint32_t da = d >> 24;
                const uint32_t oa = a + da * (255 - a) / 255;
                if (!oa)
                    continue;
                auto mix = [&](uint32_t c, int shift) {
                    const uint32_t dc = (d >> shift) & 255;
                    return ((c * a + dc * da * (255 - a) / 255) / oa) & 255;
                };
                dst[x] = oa << 24 | mix(r, 16) << 16 | mix(g, 8) << 8 | mix(b, 0);
            }
        }
    }
    return true;
}

// ===================== files =====================
bool is_subtitle_name(const std::string &name)
{
    static const char *const known[] = {"srt", "ass", "ssa", "vtt", "sub", "txt", "smi", "zip", "rar"};
    const std::string ext = extension(name);
    return std::any_of(std::begin(known), std::end(known), [&](const char *k) { return ext == k; });
}

std::vector<FileEntry> list_folder(const std::string &path)
{
    std::vector<FileEntry> entries;
    DIR *dir = opendir(path.c_str());
    if (!dir)
        return entries;
    while (dirent *e = readdir(dir))
    {
        const std::string name = e->d_name;
        if (name == "." || name == ".." || (name[0] == '.' && name != ".."))
            continue;
        FileEntry entry;
        entry.name = name;
        entry.path = path + (path.empty() || path.back() == '/' ? "" : "/") + name;
        struct stat st
        {
        };
        if (stat(entry.path.c_str(), &st) == 0)
        {
            entry.directory = S_ISDIR(st.st_mode);
            entry.size = uint64_t(st.st_size);
        }
        entries.push_back(std::move(entry));
    }
    closedir(dir);
    std::sort(entries.begin(), entries.end(), [](const FileEntry &a, const FileEntry &b) {
        if (a.directory != b.directory)
            return a.directory;
        return lower(a.name) < lower(b.name);
    });
    return entries;
}

std::string extract_archive(const std::string &path, const std::string &dir, const std::string &language,
                            std::string &error)
{
    archive *a = archive_read_new();
    archive_read_support_format_all(a);
    archive_read_support_filter_all(a);
    if (archive_read_open_filename(a, path.c_str(), 1 << 16) != ARCHIVE_OK)
    {
        error = "The downloaded archive could not be opened";
        archive_read_free(a);
        return {};
    }
    std::string best, best_data;
    int best_score = -1;
    archive_entry *entry = nullptr;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK)
    {
        const char *name_c = archive_entry_pathname(entry);
        const std::string name = name_c ? name_c : "";
        const std::string ext = extension(name);
        if (archive_entry_filetype(entry) != AE_IFREG ||
            (ext != "srt" && ext != "ass" && ext != "ssa" && ext != "vtt" && ext != "sub"))
        {
            archive_read_data_skip(a);
            continue;
        }
        std::string data;
        data.resize(size_t(std::max<int64_t>(0, archive_entry_size(entry))));
        if (!data.empty())
            archive_read_data(a, data.data(), data.size());
        // Prefer the requested language in the name, then SRT, then size.
        int score = ext == "srt" ? 2 : 1;
        if (!language.empty() && lower(name).find(lower(language)) != std::string::npos)
            score += 4;
        if (score > best_score || (score == best_score && data.size() > best_data.size()))
        {
            best_score = score;
            best = name;
            best_data = std::move(data);
        }
    }
    archive_read_free(a);
    if (best.empty())
    {
        error = "The archive has no subtitle file";
        return {};
    }
    const auto slash = best.find_last_of("/\\");
    const std::string out = dir + "/" + (slash == std::string::npos ? best : best.substr(slash + 1));
    return write_file(out, best_data) ? out : std::string();
}
} // namespace subs
