// SPDX-License-Identifier: MIT
// Camera-independent policy shared by the on-camera pipeline and host tests.
#pragma once
#include "detection_utils.hpp"
#include "third_party/json.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace face_lab::edge {

struct Mode {
    unsigned width, height;
    bool nv12;
    unsigned pixels() const { return width * height; }
    std::string name() const { return std::to_string(width) + "x" + std::to_string(height); }
    bool operator==(const Mode& b) const {
        return width == b.width && height == b.height && nv12 == b.nv12;
    }
};

inline bool bounded_mode(const Mode& mode) {
    const auto longest = std::max(mode.width, mode.height);
    const auto shortest = std::min(mode.width, mode.height);
    return longest <= 3840 && shortest <= 2160 && shortest >= 180 && longest <= 4 * shortest &&
           (!mode.nv12 || ((mode.width | mode.height) & 1U) == 0);
}

// Never manufacture a high resolution if VDO cannot advertise one. Explicit
// requests may fall back to a smaller frame, never silently increase its cost.
inline std::vector<Mode> candidates(std::vector<Mode> modes, const std::string& request) {
    unsigned cap = 3840 * 2160;
    if (request == "2560x1440") cap = 2560 * 1440;
    if (request == "1920x1080") cap = 1920 * 1080;
    if (request == "1280x720") cap = 1280 * 720;
    modes.erase(std::remove_if(modes.begin(), modes.end(), [cap](const Mode& m) {
        return !bounded_mode(m) || m.pixels() > cap;
    }), modes.end());
    std::sort(modes.begin(), modes.end(), [&request](const Mode& a, const Mode& b) {
        if ((a.name() == request) != (b.name() == request)) return a.name() == request;
        if (a.pixels() != b.pixels()) return a.pixels() > b.pixels();
        if (a.width != b.width) return a.width > b.width;
        // NV12 takes half the bandwidth/queue memory of RGB24.
        return a.nv12 && !b.nv12;
    });
    modes.erase(std::unique(modes.begin(), modes.end()), modes.end());
    return modes;
}

inline std::vector<std::string> names(const std::vector<Mode>& modes) {
    std::vector<std::string> out;
    for (const auto& mode : modes)
        if (out.empty() || out.back() != mode.name()) out.push_back(mode.name());
    return out;
}

// Use elapsed time over a window (including CPU recognition, JPEG, and
// publication) and dropped input frames. The user setting is always a ceiling.
// Profiles reserve different headroom. No guessed percentage of DLPU use.
class RateControl {
public:
    int configure(const std::string& profile, int requested) {
        const auto cap = std::clamp(requested, 1, profile == "eco" ? 5 : 30);
        if (profile != profile_ || ceiling_ != cap) {
            profile_ = profile;
            ceiling_ = cap;
            recovering_ = false;
            target_ = profile == "custom" ? cap : std::min(cap, profile == "performance" ? 10 : 5);
            reset_window();
        }
        return target_;
    }
    void observe(double processing_ms, std::uint64_t drops) {
        if (profile_ == "custom" || !std::isfinite(processing_ms) || processing_ms <= 0) return;
        total_ms_ += std::min(5000.0, processing_ms);
        drops_ += drops;
        // A burst of expensive faces must not leave an otherwise idle camera
        // at a low rate for tens of seconds. In balanced/performance modes
        // re-evaluate roughly once per second, with at least two samples.
        const bool fast = profile_ == "balanced" || profile_ == "performance";
        if (++frames_ < (fast ? std::max(2, target_) : std::clamp(target_ * 2, 4, 30))) return;
        const double duty = profile_ == "eco" ? .55 : profile_ == "performance" ? .96 :
                            profile_ == "quality" ? .82 : .75;
        const auto rate = std::floor(duty * 1000 * frames_ / std::max(1., total_ms_));
        const auto budget = std::clamp(static_cast<int>(rate), 1, ceiling_);
        const bool overloaded = drops_ > static_cast<unsigned>(frames_) / 10;
        if (overloaded || budget < target_) {
            target_ = overloaded ? std::max(1, std::min(budget, target_ - 1)) : budget;
            recovering_ = fast;
        } else if (!drops_) {
            // Require a clean window after backoff. Then approach the budget
            // in bounded steps, slowing near the measured sustainable rate.
            if (!recovering_ && budget > target_) {
                const int step = profile_ == "performance" ? 5 : fast ? 3 : 1;
                target_ += std::min(step, (budget - target_ + 1) / 2);
            }
            recovering_ = false;
        }
        reset_window();
    }
private:
    void reset_window() { total_ms_ = 0; drops_ = 0; frames_ = 0; }
    std::string profile_;
    int ceiling_ = 0, target_ = 1, frames_ = 0;
    bool recovering_ = false;
    double total_ms_ = 0;
    std::uint64_t drops_ = 0;
};

struct ZoneDecision {
    bool allow = true;
    int min_size = 0;
    std::string name;
};

// Inclusion uses the centre. Exclusion wins on any overlap, before recognition,
// storage or events. It is an analytics exclusion, not an image privacy mask.
inline ZoneDecision zone_for(const facelab::NormalizedBox& b, const nlohmann::json& zones) {
    ZoneDecision out;
    const auto cx = (b.left + b.right) * .5, cy = (b.top + b.bottom) * .5;
    bool included = false, has_includes = false;
    for (const auto& z : zones) {
        const auto x = z.at("x").get<double>(), y = z.at("y").get<double>();
        const auto end_x = x + z.at("w").get<double>(), end_y = y + z.at("h").get<double>();
        if (z.at("mode") == "exclude") {
            if (b.left < end_x && b.top < end_y && b.right > x && b.bottom > y) return {false, 0, {}};
        } else {
            has_includes = true;
            if (cx < x || cx > end_x || cy < y || cy > end_y) continue;
            if (!included) out.name = z.at("name").get<std::string>();
            included = true;
            out.min_size = std::max(out.min_size, z.value("min_face_pixels", 0));
        }
    }
    out.allow = !has_includes || included;
    return out;
}

struct Region { int x, y, width, height; };

// 20% overlap between adjacent tiles. One extra pass per processed frame,
// rotated over four quadrants, in addition to an uninterrupted full-frame pass.
inline Region tile(int width, int height, unsigned index) {
    const auto w = (width * 3 + 4) / 5, h = (height * 3 + 4) / 5;
    return {index & 1U ? width - w : 0, index & 2U ? height - h : 0, w, h};
}

using FaceRow = std::array<float, 15>;

// The 640 x 360 detector resize of UHD uses the centre 2 x 2 pixels of
// every 6 x 6 block. Only that geometry is valid for the sparse path.
// Tiling, motion, an active preview or CPU detection need the general image.
inline bool sparse_source(Mode mode, bool dlpu_active, bool tiles, bool motion, bool preview) {
    return mode == Mode{3840,2160,true} && dlpu_active && !tiles && !motion && !preview;
}

// Return a chroma-aligned source window containing both the face JPEG and
// the complete SFace alignment. Minimise work without changing either scale.
// The 112 x 112 aligned image extends well beyond YuNet's face rectangle.
// Bound its source footprint using the inverse least-squares similarity scale
// for OpenCV's five target landmarks. Every output corner is <92 pixels from
// their centroid. Add a margin for rounding and bilinear neighbours. Unusual
// or degenerate landmark arrangements fall back to full-frame conversion.
inline Region face_window(const FaceRow& p, int width, int height) {
    constexpr double target[5][2] = {
        {38.2946,51.6963}, {73.5318,51.5014}, {56.0252,71.7366},
        {41.5493,92.3655}, {70.7299,92.2041}
    };
    const Region full{0, 0, width, height};
    double cx = 0, cy = 0;
    for (int i = 4; i < 14; i += 2) {
        if (!(p[i] >= 0 && p[i] < width && p[i+1] >= 0 && p[i+1] < height)) return full;
        cx += p[i]; cy += p[i+1];
    }
    cx /= 5; cy /= 5;
    double spread = 0, dot = 0, cross = 0;
    for (int j = 0; j < 5; ++j) {
        const double x = p[4+j*2] - cx, y = p[5+j*2] - cy;
        spread += x*x + y*y;
        dot += x*target[j][0] + y*target[j][1];
        cross += x*target[j][1] - y*target[j][0];
    }
    const double norm = std::hypot(dot, cross);
    if (norm < 1 || !std::isfinite(norm) || !(p[2] > 0 && p[3] > 0) ||
        !std::isfinite(p[0]) || !std::isfinite(p[1])) return full;
    const double radius = 96.0 * spread / norm + 4;
    const auto lower = [](double value, int end) {
        return static_cast<int>(std::clamp(value, 0., double(end))) & ~1;
    };
    const auto upper = [](double value, int end) {
        return (static_cast<int>(std::ceil(std::clamp(value, 0., double(end)))) + 1) & ~1;
    };
    const int left = lower(std::min(cx-radius, double(p[0])-2), width);
    const int top = lower(std::min(cy-radius, double(p[1])-2), height);
    const int right = upper(std::max(cx+radius, double(p[0])+p[2]+2), width);
    const int bottom = upper(std::max(cy+radius, double(p[1])+p[3]+2), height);
    return {left, top, right-left, bottom-top};
}

// Both YuNet paths enter here: the DLPU decoder already returns region pixels,
// while CPU YuNet returns coordinates in its downscaled input. Translate all
// five landmarks along with the box. Reject tile-edge truncation before NMS.
inline bool map_row(FaceRow& p, const Region& region, int input_w, int input_h,
                    int source_w, int source_h, facelab::NormalizedBox& box) {
    if (input_w <= 0 || input_h <= 0) return false;
    const float sx = static_cast<float>(region.width) / input_w;
    const float sy = static_cast<float>(region.height) / input_h;
    p[2] *= sx; p[3] *= sy;
    for (int i = 0; i < 14; i += 2) {
        if (i == 2) continue;
        p[i] = p[i] * sx + region.x;
        p[i + 1] = p[i + 1] * sy + region.y;
    }
    for (const auto value : p) if (!std::isfinite(value)) return false;
    if (std::abs(p[0]) > source_w * 2 || std::abs(p[1]) > source_h * 2 ||
        p[2] > source_w * 2 || p[3] > source_h * 2 || p[14] < 0 || p[14] > 1) return false;
    if ((region.x > 0 && p[0] <= region.x) || (region.y > 0 && p[1] <= region.y) ||
        (region.x + region.width < source_w && p[0] + p[2] >= region.x + region.width) ||
        (region.y + region.height < source_h && p[1] + p[3] >= region.y + region.height)) return false;
    return facelab::normalize_box(p[0], p[1], p[2], p[3], source_w, source_h, box);
}

inline float area(const facelab::NormalizedBox& b) {
    return (b.right - b.left) * (b.bottom - b.top);
}

inline float iou(const facelab::NormalizedBox& a, const facelab::NormalizedBox& b) {
    const float w = std::max(0.F, std::min(a.right, b.right) - std::max(a.left, b.left));
    const float h = std::max(0.F, std::min(a.bottom, b.bottom) - std::max(a.top, b.top));
    return w * h / std::max(1e-12F, area(a) + area(b) - w * h);
}

inline double quality(const FaceRow& p, double face_size, double eyes, double sharpness,
                      double brightness, double contrast, bool ir) {
    const auto unit = [](double x) { return std::clamp(x, 0., 1.); };
    const auto midpoint = .5 * (p[4] + p[6]);
    const auto offset = std::abs(p[8] - midpoint) / std::max(1., eyes);
    const auto roll = std::abs(p[7] - p[5]) / std::max(1., eyes);
    const auto exposure = std::min(unit((brightness - (ir ? 6 : 18)) / (ir ? 42 : 58)),
                                   unit((245. - brightness) / 55.));
    // A heuristic for ranking different samples, not a match probability.
    return std::round(20 * unit((p[14] - .5) * 2) + 15 * unit(face_size / 180) +
                      10 * unit(eyes / 64) + 15 * unit(sharpness / 160) +
                      10 * exposure + 10 * unit(contrast / (ir ? 28. : 38.)) +
                      10 * unit(1 - offset * 2) + 10 * unit(1 - roll * 2));
}

} // namespace face_lab::edge
