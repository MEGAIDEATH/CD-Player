// UHD Player - GPU colour conversion, scaling and HDR10 tone mapping.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "media/engine.hpp"
#include <GL/glcorearb.h>
#include <cstdint>
#include <memory>
#include <vector>

struct SwsContext;

namespace video
{
struct Tuning
{
    float hdr_peak = 1000.f;   // nits assumed when the stream gives none
    float sdr_white = 203.f;   // HDR nits shown as SDR white; lower is brighter
    float saturation = 1.f;
    int scaling = 1;           // 0 bilinear, 1 bicubic (Catmull-Rom)
};

// Converts decoded frames into an RGBA texture of the size it will be shown at.
class VideoOut
{
  public:
    VideoOut() = default;
    ~VideoOut();
    VideoOut(const VideoOut &) = delete;
    VideoOut &operator=(const VideoOut &) = delete;

    bool init();
    // Uploads `frame` when it differs from the last one and renders it into a
    // texture of width x height. Returns the texture (0 if nothing to show).
    GLuint render(const std::shared_ptr<media::VideoFrame> &frame, int width, int height, const Tuning &);
    void clear();

    // Reads the last rendered frame (post tone-map, RGBA8, top row first) into
    // `rgba`. Returns false if nothing has been rendered yet.
    bool capture(std::vector<uint8_t> &rgba, int &w, int &h) const;

    // The displayed rectangle (letter/pillar-boxed) inside a box of the given
    // size, from the frame's display aspect.
    static void fit(float aspect, float box_w, float box_h, float &x, float &y, float &w, float &h);
    bool hdr() const { return hdr_; }

  private:
    bool upload(const AVFrame *);
    GLuint program_ = 0, vao_ = 0, fbo_ = 0, target_ = 0;
    GLuint planes_[3] = {};
    int plane_w_[3] = {}, plane_h_[3] = {};
    int plane_format_ = -1;
    int target_w_ = 0, target_h_ = 0;
    const media::VideoFrame *uploaded_ = nullptr;
    std::shared_ptr<media::VideoFrame> keep_;
    bool hdr_ = false;
    int bits_ = 8;
    // Uniform state of the uploaded frame.
    int matrix_ = 709, range_full_ = 0, transfer_ = 1, primaries_ = 709;
    float peak_ = 1000.f;
    SwsContext *sws_ = nullptr;
    struct AVFrame *converted_ = nullptr;
    // Last tuning, to skip identical redraws.
    Tuning last_tuning_{};
};
} // namespace video
