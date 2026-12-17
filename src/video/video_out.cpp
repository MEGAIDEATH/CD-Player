// UHD Player - GPU colour conversion, scaling and HDR10 tone mapping.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "video/video_out.hpp"
#include "gfx/gl_program.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

extern "C"
{
#include <libavutil/frame.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

namespace video
{
namespace
{
const char *vertex_source = R"(
out vec2 v_uv;
void main()
{
    // One triangle covering the target; uv 0..1 over the visible part.
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    v_uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

// Y'CbCr -> R'G'B' with the stream's matrix and range; HDR10 (PQ) is
// linearised, tone mapped with the BT.2390 EETF, converted from BT.2020 to
// BT.709 primaries and re-encoded for an SDR display.
const char *fragment_source = R"(
in vec2 v_uv;
out vec4 color;
uniform sampler2D u_y, u_cb, u_cr;
uniform vec2 u_size;        // luma size in texels
uniform float u_scale;      // 65535/1023 for 10-bit in 16-bit textures, else 1
uniform mat3 u_matrix;      // Y'CbCr -> R'G'B'
uniform vec3 u_offset;
uniform int u_pq;           // 1 = SMPTE ST 2084
uniform int u_hlg;          // 1 = ARIB STD-B67
uniform int u_bt2020;       // primaries to convert
uniform float u_peak;       // source peak, nits
uniform float u_white;      // nits shown as SDR white
uniform float u_saturation;
uniform int u_bicubic;

vec4 catmull_rom(float t)
{
    float t2 = t * t, t3 = t2 * t;
    return vec4(-0.5 * t3 + t2 - 0.5 * t, 1.5 * t3 - 2.5 * t2 + 1.0,
                -1.5 * t3 + 2.0 * t2 + 0.5 * t, 0.5 * t3 - 0.5 * t2);
}

float luma_bicubic(vec2 uv)
{
    vec2 pos = uv * u_size - 0.5;
    vec2 f = fract(pos);
    ivec2 base = ivec2(floor(pos));
    ivec2 last = ivec2(u_size) - 1;
    vec4 wx = catmull_rom(f.x), wy = catmull_rom(f.y);
    float sum = 0.0;
    for (int j = 0; j < 4; ++j)
    {
        float row = 0.0;
        for (int i = 0; i < 4; ++i)
            row += texelFetch(u_y, clamp(base + ivec2(i - 1, j - 1), ivec2(0), last), 0).r * wx[i];
        sum += row * wy[j];
    }
    return sum;
}

vec3 pq_to_linear(vec3 e) // -> nits
{
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    vec3 p = pow(max(e, 0.0), vec3(1.0 / m2));
    return 10000.0 * pow(max(p - c1, 0.0) / (c2 - c3 * p), vec3(1.0 / m1));
}

float linear_to_pq(float nits)
{
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    float y = pow(max(nits, 0.0) / 10000.0, m1);
    return pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
}

vec3 hlg_to_linear(vec3 e) // -> nits, 1000-nit display
{
    const float a = 0.17883277, b = 0.28466892, c = 0.55991073;
    vec3 lo = e * e / 3.0;
    vec3 hi = (exp((e - c) / a) + b) / 12.0;
    vec3 scene = mix(lo, hi, step(vec3(0.5), e));
    float ys = dot(scene, vec3(0.2627, 0.6780, 0.0593));
    return 1000.0 * scene * pow(max(ys, 1e-6), 0.2);
}

// BT.2390 EETF on PQ-encoded luminance: maps [0, peak] into [0, target].
float eetf(float nits, float peak, float target)
{
    float src = linear_to_pq(peak), dst = linear_to_pq(target);
    float e = linear_to_pq(nits) / src;
    float max_l = dst / src;
    float ks = 1.5 * max_l - 0.5;
    if (e > ks)
    {
        float t = (e - ks) / (1.0 - ks);
        float t2 = t * t, t3 = t2 * t;
        e = (2.0 * t3 - 3.0 * t2 + 1.0) * ks + (t3 - 2.0 * t2 + t) * (1.0 - ks) +
            (-2.0 * t3 + 3.0 * t2) * max_l;
    }
    return pq_to_linear(vec3(e * src)).x;
}

void main()
{
    float y = u_bicubic == 1 ? luma_bicubic(v_uv) : texture(u_y, v_uv).r;
    vec3 ycc = vec3(y, texture(u_cb, v_uv).r, texture(u_cr, v_uv).r) * u_scale;
    vec3 rgb = u_matrix * (ycc - u_offset);
    if (u_pq == 1 || u_hlg == 1)
    {
        vec3 nits = u_pq == 1 ? pq_to_linear(clamp(rgb, 0.0, 1.0)) : hlg_to_linear(clamp(rgb, 0.0, 1.0));
        // Tone map the luminance into [0, SDR white], keeping the hue.
        float l = dot(nits, vec3(0.2627, 0.6780, 0.0593));
        float target = u_white;
        float peak = max(u_peak, target * 1.01);
        float mapped = eetf(l, peak, target);
        vec3 lin = l > 0.0 ? nits * (mapped / l) / target : vec3(0.0);
        // Highlights desaturate towards white instead of clipping in hue.
        float over = max(max(lin.r, max(lin.g, lin.b)) - 1.0, 0.0);
        lin = mix(lin, vec3(dot(lin, vec3(0.2627, 0.6780, 0.0593))), clamp(over * 0.5, 0.0, 1.0));
        if (u_bt2020 == 1)
            lin = mat3(1.6605, -0.1246, -0.0182, -0.5876, 1.1329, -0.1006, -0.0728, -0.0083, 1.1187) * lin;
        lin = max(lin, 0.0);
        float g = dot(lin, vec3(0.2126, 0.7152, 0.0722));
        lin = max(mix(vec3(g), lin, u_saturation), 0.0);
        rgb = pow(clamp(lin, 0.0, 1.0), vec3(1.0 / 2.4));
    }
    else if (u_saturation != 1.0)
    {
        float g = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
        rgb = mix(vec3(g), rgb, u_saturation);
    }
    color = vec4(clamp(rgb, 0.0, 1.0), 1.0);
}
)";

struct Matrix
{
    float m[9]; // column-major for glUniformMatrix3fv
};

// Y'CbCr to R'G'B' for normalised inputs (Y in 0..1, Cb/Cr centred).
Matrix ycc_matrix(float kr, float kb, bool full, int bits)
{
    const float kg = 1.f - kr - kb;
    const float top = float((1 << bits) - 1), unit = float(1 << (bits - 8));
    const float ys = full ? 1.f : top / (219.f * unit), cs = full ? 1.f : top / (224.f * unit);
    const float rv = 2.f * (1.f - kr) * cs, bu = 2.f * (1.f - kb) * cs;
    const float gu = -2.f * (1.f - kb) * kb / kg * cs, gv = -2.f * (1.f - kr) * kr / kg * cs;
    return {{ys, ys, ys, 0, gu, bu, rv, gv, 0}};
}

GLenum internal_format(int bits) { return bits > 8 ? GL_R16 : GL_R8; }
GLenum pixel_type(int bits) { return bits > 8 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE; }
} // namespace

VideoOut::~VideoOut()
{
    clear();
    if (program_)
        glDeleteProgram(program_);
    if (vao_)
        glDeleteVertexArrays(1, &vao_);
    sws_freeContext(sws_);
    av_frame_free(&converted_);
}

bool VideoOut::init()
{
    program_ = hui::gfx::build_program("video", vertex_source, fragment_source);
    if (!program_)
        return false;
    glGenVertexArrays(1, &vao_);
    return true;
}

void VideoOut::clear()
{
    if (planes_[0])
        glDeleteTextures(3, planes_);
    std::memset(planes_, 0, sizeof(planes_));
    if (target_)
        glDeleteTextures(1, &target_);
    if (fbo_)
        glDeleteFramebuffers(1, &fbo_);
    target_ = fbo_ = 0;
    target_w_ = target_h_ = 0;
    plane_format_ = -1;
    uploaded_ = nullptr;
    keep_.reset();
}

void VideoOut::fit(float aspect, float box_w, float box_h, float &x, float &y, float &w, float &h)
{
    if (!(aspect > 0.1f))
        aspect = 16.f / 9;
    w = box_w;
    h = box_w / aspect;
    if (h > box_h)
    {
        h = box_h;
        w = box_h * aspect;
    }
    x = (box_w - w) * .5f;
    y = (box_h - h) * .5f;
}

bool VideoOut::upload(const AVFrame *frame)
{
    const AVFrame *src = frame;
    const auto format = AVPixelFormat(frame->format);
    const bool direct = format == AV_PIX_FMT_YUV420P || format == AV_PIX_FMT_YUVJ420P ||
                        format == AV_PIX_FMT_YUV420P10LE || format == AV_PIX_FMT_YUV422P ||
                        format == AV_PIX_FMT_YUV422P10LE || format == AV_PIX_FMT_YUV444P ||
                        format == AV_PIX_FMT_YUV444P10LE || format == AV_PIX_FMT_YUVJ422P ||
                        format == AV_PIX_FMT_YUVJ444P;
    if (!direct)
    {
        // Anything else (NV12, 12-bit, odd layouts): convert on the CPU.
        const bool deep = av_pix_fmt_desc_get(format) && av_pix_fmt_desc_get(format)->comp[0].depth > 8;
        const AVPixelFormat to = deep ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
        sws_ = sws_getCachedContext(sws_, frame->width, frame->height, format, frame->width, frame->height, to,
                                    SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws_)
            return false;
        if (!converted_ || converted_->width != frame->width || converted_->height != frame->height ||
            converted_->format != to)
        {
            av_frame_free(&converted_);
            converted_ = av_frame_alloc();
            converted_->width = frame->width;
            converted_->height = frame->height;
            converted_->format = to;
            av_frame_get_buffer(converted_, 64);
        }
        sws_scale(sws_, frame->data, frame->linesize, 0, frame->height, converted_->data, converted_->linesize);
        av_frame_copy_props(converted_, frame);
        src = converted_;
    }
    const auto *desc = av_pix_fmt_desc_get(AVPixelFormat(src->format));
    const int bits = desc->comp[0].depth;
    const int bytes = bits > 8 ? 2 : 1;
    if (plane_format_ != src->format || plane_w_[0] != src->width || plane_h_[0] != src->height)
    {
        if (planes_[0])
            glDeleteTextures(3, planes_);
        glGenTextures(3, planes_);
        for (int p = 0; p < 3; ++p)
        {
            plane_w_[p] = p ? AV_CEIL_RSHIFT(src->width, desc->log2_chroma_w) : src->width;
            plane_h_[p] = p ? AV_CEIL_RSHIFT(src->height, desc->log2_chroma_h) : src->height;
            glBindTexture(GL_TEXTURE_2D, planes_[p]);
            glTexImage2D(GL_TEXTURE_2D, 0, internal_format(bits), plane_w_[p], plane_h_[p], 0, GL_RED,
                         pixel_type(bits), nullptr);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        plane_format_ = src->format;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int p = 0; p < 3; ++p)
    {
        glBindTexture(GL_TEXTURE_2D, planes_[p]);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, src->linesize[p] / bytes);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, plane_w_[p], plane_h_[p], GL_RED, pixel_type(bits), src->data[p]);
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    bits_ = bits;

    // Colour description; unspecified streams follow their size.
    const bool uhd = frame->width > 1920 || frame->height > 1088;
    const bool sd = frame->height <= 576;
    switch (frame->colorspace)
    {
    case AVCOL_SPC_BT2020_NCL:
    case AVCOL_SPC_BT2020_CL: matrix_ = 2020; break;
    case AVCOL_SPC_BT470BG:
    case AVCOL_SPC_SMPTE170M: matrix_ = 601; break;
    case AVCOL_SPC_BT709: matrix_ = 709; break;
    default: matrix_ = uhd ? 2020 : sd ? 601 : 709; break;
    }
    range_full_ = frame->color_range == AVCOL_RANGE_JPEG || format == AV_PIX_FMT_YUVJ420P ||
                  format == AV_PIX_FMT_YUVJ422P || format == AV_PIX_FMT_YUVJ444P;
    transfer_ = frame->color_trc == AVCOL_TRC_SMPTE2084 ? 2 : frame->color_trc == AVCOL_TRC_ARIB_STD_B67 ? 3 : 1;
    primaries_ = frame->color_primaries == AVCOL_PRI_BT2020 || (frame->color_primaries == AVCOL_PRI_UNSPECIFIED && transfer_ > 1)
                     ? 2020
                     : 709;
    hdr_ = transfer_ > 1;
    peak_ = 0;
    if (const auto *sd_light = av_frame_get_side_data(frame, AV_FRAME_DATA_CONTENT_LIGHT_LEVEL))
        peak_ = float(reinterpret_cast<const AVContentLightMetadata *>(sd_light->data)->MaxCLL);
    if (peak_ <= 0)
        if (const auto *sd_md = av_frame_get_side_data(frame, AV_FRAME_DATA_MASTERING_DISPLAY_METADATA))
        {
            const auto *md = reinterpret_cast<const AVMasteringDisplayMetadata *>(sd_md->data);
            if (md->has_luminance)
                peak_ = float(av_q2d(md->max_luminance));
        }
    return true;
}

GLuint VideoOut::render(const std::shared_ptr<media::VideoFrame> &frame, int width, int height, const Tuning &tuning)
{
    if (!frame || !frame->frame || width <= 0 || height <= 0 || !program_)
        return target_;
    const bool new_frame = frame.get() != uploaded_;
    if (new_frame)
    {
        if (!upload(frame->frame))
            return target_;
        uploaded_ = frame.get();
        keep_ = frame;
    }
    const bool resized = width != target_w_ || height != target_h_;
    if (!new_frame && !resized && std::memcmp(&tuning, &last_tuning_, sizeof(Tuning)) == 0)
        return target_;
    last_tuning_ = tuning;
    if (resized)
    {
        if (!fbo_)
            glGenFramebuffers(1, &fbo_);
        if (target_)
            glDeleteTextures(1, &target_);
        glGenTextures(1, &target_);
        glBindTexture(GL_TEXTURE_2D, target_);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target_, 0);
        target_w_ = width;
        target_h_ = height;
    }
    GLint previous_fbo = 0, viewport[4];
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous_fbo);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, width, height);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    glUseProgram(program_);
    glBindVertexArray(vao_);
    for (int p = 0; p < 3; ++p)
    {
        glActiveTexture(GLenum(GL_TEXTURE0 + p));
        glBindTexture(GL_TEXTURE_2D, planes_[p]);
    }
    glUniform1i(glGetUniformLocation(program_, "u_y"), 0);
    glUniform1i(glGetUniformLocation(program_, "u_cb"), 1);
    glUniform1i(glGetUniformLocation(program_, "u_cr"), 2);
    glUniform2f(glGetUniformLocation(program_, "u_size"), float(plane_w_[0]), float(plane_h_[0]));
    glUniform1f(glGetUniformLocation(program_, "u_scale"), bits_ > 8 ? 65535.f / float((1 << bits_) - 1) : 1.f);
    const float kr = matrix_ == 2020 ? .2627f : matrix_ == 601 ? .299f : .2126f;
    const float kb = matrix_ == 2020 ? .0593f : matrix_ == 601 ? .114f : .0722f;
    const Matrix m = ycc_matrix(kr, kb, range_full_, bits_);
    glUniformMatrix3fv(glGetUniformLocation(program_, "u_matrix"), 1, GL_FALSE, m.m);
    const float top = float((1 << bits_) - 1), unit = float(1 << (bits_ - 8));
    const float black = range_full_ ? 0.f : 16.f * unit / top;
    glUniform3f(glGetUniformLocation(program_, "u_offset"), black, 128.f * unit / top, 128.f * unit / top);
    glUniform1i(glGetUniformLocation(program_, "u_pq"), transfer_ == 2);
    glUniform1i(glGetUniformLocation(program_, "u_hlg"), transfer_ == 3);
    glUniform1i(glGetUniformLocation(program_, "u_bt2020"), primaries_ == 2020);
    glUniform1f(glGetUniformLocation(program_, "u_peak"), peak_ > 100 ? std::min(peak_, 10000.f) : tuning.hdr_peak);
    glUniform1f(glGetUniformLocation(program_, "u_white"), tuning.sdr_white);
    glUniform1f(glGetUniformLocation(program_, "u_saturation"), tuning.saturation);
    glUniform1i(glGetUniformLocation(program_, "u_bicubic"), tuning.scaling == 1 && width > plane_w_[0]);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glActiveTexture(GL_TEXTURE0);
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(previous_fbo));
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glEnable(GL_BLEND);
    return target_;
}

bool VideoOut::capture(std::vector<uint8_t> &rgba, int &w, int &h) const
{
    if (!fbo_ || target_w_ <= 0 || target_h_ <= 0)
        return false;
    w = target_w_;
    h = target_h_;
    std::vector<uint8_t> buffer(size_t(w) * size_t(h) * 4);
    GLint previous_fbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previous_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, buffer.data());
    glBindFramebuffer(GL_FRAMEBUFFER, GLuint(previous_fbo));
    // glReadPixels returns rows bottom-to-top; flip to a top-row-first image.
    rgba.resize(buffer.size());
    const size_t stride = size_t(w) * 4;
    for (int row = 0; row < h; ++row)
        std::memcpy(rgba.data() + size_t(row) * stride,
                    buffer.data() + size_t(h - 1 - row) * stride, stride);
    return true;
}
} // namespace video
