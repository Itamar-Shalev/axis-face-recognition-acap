// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "face_quality.hpp"
#include "capture_policy.hpp"
#include "face_geometry.hpp"
#include "edge_pipeline.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace face_lab {
namespace {
// Use the existing 128-square luminance image. Restrict the estimate to the
// inner face so sharp hair, background or the crop border cannot dominate it.
constexpr int FaceSide = 128;
constexpr int Inset = FaceSide / 8;
constexpr int Core = FaceSide - 2 * Inset;
constexpr int Count = Core * Core;

template<std::size_t N>
double percentile(const std::array<std::uint16_t, N>& histogram, int percent) {
    int remaining = (Count * percent + 99) / 100;
    for (std::size_t i = 0; i < histogram.size(); ++i) {
        remaining -= histogram[i];
        if (remaining <= 0) return static_cast<double>(i);
    }
    return 0;
}

// Median absolute diagonal detail rejects isolated edges. For independent
// Gaussian noise the four-pixel difference has MAD = 2 * 0.67449 * sigma.
double noise_estimate(const cv::Mat& gray) {
    std::array<std::uint16_t, 511> detail{};
    for (int y = Inset; y < Inset + Core; ++y) {
        const auto* a = gray.ptr<uchar>(y);
        const auto* b = gray.ptr<uchar>(y + 1);
        for (int x = Inset; x < Inset + Core; ++x)
            ++detail[std::abs(a[x] + b[x+1] - a[x+1] - b[x])];
    }
    return percentile(detail, 50) / 1.349;
}

struct Gradients {
    double x, y;
    std::array<double, 4> power;
};

// Bounded histograms keep isolated highlights from driving the score and
// avoid sorting or retaining the image. Sobel on 8-bit input peaks at 1020.
Gradients robust_gradients(const cv::Mat& gray, int kernel) {
    cv::Mat smooth, dx, dy;
    cv::GaussianBlur(gray, smooth, {kernel, kernel}, 0);
    cv::Sobel(smooth, dx, CV_16S, 1, 0);
    cv::Sobel(smooth, dy, CV_16S, 0, 1);
    std::array<std::uint16_t, 1021> horizontal{}, vertical{};
    std::int64_t xx = 0, yy = 0, xy = 0;
    for (int y = Inset; y < Inset + Core; ++y) {
        const auto* gx = dx.ptr<short>(y);
        const auto* gy = dy.ptr<short>(y);
        for (int x = Inset; x < Inset + Core; ++x) {
            ++horizontal[std::abs(gx[x])];
            ++vertical[std::abs(gy[x])];
            xx += gx[x] * gx[x];
            yy += gy[x] * gy[x];
            xy += gx[x] * gy[x];
        }
    }
    // Gradient power along the two axes and both diagonals. A diagonal is
    // (gx +/- gy) / sqrt(2), so no additional convolution is necessary.
    constexpr double scale = 1. / (64. * Count);
    return {percentile(horizontal, 97) / 8., percentile(vertical, 97) / 8.,
            {xx * scale, yy * scale, (.5 * (xx + yy) + xy) * scale, (.5 * (xx + yy) - xy) * scale}};
}

double capture_focus(const cv::Mat& gray, int source_side, bool ir) {
    // Enlarging small faces correlates adjacent noise samples and masks some
    // of their diagonal detail. Compensate before estimating edge strength.
    const double noise = noise_estimate(gray) * std::max(1., double(FaceSide) / source_side);
    const auto fine = robust_gradients(gray, 3);
    const auto broad = robust_gradients(gray, 9);
    const auto signal = [](double edge, double floor) {
        return std::sqrt(std::max(0., edge * edge - floor * floor));
    };
    const auto combine = [](double a, double b) {
        const auto weak = std::min(a, b);
        return std::min(1.2 * weak, .75 * weak + .25 * std::max(a, b));
    };
    // Noise contributes much more to the fine gradient. Subtract approximate
    // noise power separately at each scale. A broad (blurred) edge retains
    // similar slopes at both scales. Motion can obscure just one direction.
    const double x = signal(fine.x, .60 * noise), y = signal(fine.y, .60 * noise);
    double ratio = combine(x / std::max(1., signal(broad.x, .17 * noise)),
                           y / std::max(1., signal(broad.y, .17 * noise)));
    const double detail = combine(x, y);
    // Demand distributed detail, too. A few sharp horizontal contours can
    // survive a sideways smear even when the rest of the face has lost focus.
    double weakest = 255;
    for (std::size_t i = 0; i < fine.power.size(); ++i) {
        const double f = std::max(0., fine.power[i] - .24 * .24 * noise * noise);
        const double b = std::max(1., broad.power[i] - .07 * .07 * noise * noise);
        weakest = std::min(weakest, std::sqrt(f));
        ratio = std::min(ratio, std::sqrt(f / b));
    }
    // Independent floors prevent contrast or sensor grain alone from earning
    // a high score. These heuristic scales are in 8-bit luminance units.
    const double exposure_scale = ir ? .8 : 1.;
    const double strength = std::min((detail / exposure_scale - 3.) / 6.5,
                                     (weakest / exposure_scale - 1.2) / 2.7);
    const double acutance = (ratio - 1.10) / .31;
    const double separation = (detail / std::max(1., noise) - .60) / .63;
    return std::round(100 * std::clamp(std::min({strength, acutance, separation}), 0., 1.));
}

void encode_crop(FaceSample& sample, const cv::Mat& original, int edge_limit,
                 int q, std::size_t max_bytes) {
    // Crop from the original camera frame. Never enlarge a small face or
    // replace a failed oversized encode with a full-frame image. If a detailed
    // crop exceeds the per-file budget, first reduce quality then dimensions.
    cv::Mat thumbnail;
    for (;;) {
        const double factor = std::min(1.0, static_cast<double>(edge_limit) / std::max(original.cols, original.rows));
        if (factor >= 1.0) thumbnail = original;
        else cv::resize(original, thumbnail,
            cv::Size(std::max(1, static_cast<int>(original.cols * factor)), std::max(1, static_cast<int>(original.rows * factor))),
            0, 0, cv::INTER_AREA);
        for (int quality = q; ; quality = std::max(55, quality - 20)) {
            auto image = jpeg_bytes(thumbnail, quality);
            if (image.size() <= max_bytes) {
                sample.thumbnail = std::move(image);
                sample.crop_width = thumbnail.cols;
                sample.crop_height = thumbnail.rows;
                return;
            }
            if (quality == 55) break;
        }
        edge_limit = std::max(thumbnail.cols, thumbnail.rows) / 2;
        if (edge_limit < 96) break;
    }
}
}  // namespace

std::string jpeg_bytes(const cv::Mat& bgr, int quality) {
    std::vector<unsigned char> output;
    if (!cv::imencode(".jpg", bgr, output, {cv::IMWRITE_JPEG_QUALITY, quality}))
        throw std::runtime_error("JPEG encoding failed");
    return std::string(reinterpret_cast<const char*>(output.data()), output.size());
}

FaceSample measure_face(const cv::Mat& source, const cv::Mat& row,
                       const facelab::NormalizedBox& box, const Json& settings,
                       bool make_thumbnail, bool defer_jpeg) {
    FaceSample sample;
    sample.focus_score = -1;  // Unmeasured, e.g. when saving is disabled.
    sample.box = box;
    if (source.empty() || source.type() != CV_8UC3 || row.rows != 1 || row.cols != 15 ||
        row.type() != CV_32FC1 || !cv::checkRange(row, true, nullptr)) {
        sample.quality_reasons.push_back("invalid_crop");
        return sample;
    }
    const auto* p = row.ptr<float>();
    sample.detection_score = p[14];
    sample.face_width = (box.right - box.left) * source.cols;
    sample.face_height = (box.bottom - box.top) * source.rows;
    sample.eye_distance = std::hypot(p[4] - p[6], p[5] - p[7]);
    if (p[2] <= 0 || p[3] <= 0 || std::abs(p[0]) > source.cols * 2.0 ||
        std::abs(p[1]) > source.rows * 2.0 || p[2] > source.cols * 2.0 || p[3] > source.rows * 2.0) {
        sample.quality_reasons.push_back("invalid_crop");
        return sample;
    }
    const cv::Rect bounds(0, 0, source.cols, source.rows);
    const int crop_left = static_cast<int>(std::floor(p[0]));
    const int crop_top = static_cast<int>(std::floor(p[1]));
    const auto crop = cv::Rect(crop_left, crop_top,
        static_cast<int>(std::ceil(p[0] + p[2])) - crop_left,
        static_cast<int>(std::ceil(p[1] + p[3])) - crop_top) & bounds;
    if (crop.width < 2 || crop.height < 2) {
        sample.quality_reasons.push_back("invalid_crop");
        return sample;
    }
    cv::Mat gray, normalized, laplacian;
    cv::cvtColor(source(crop), gray, cv::COLOR_BGR2GRAY);
    cv::resize(gray, normalized, cv::Size(FaceSide, FaceSide), 0, 0, cv::INTER_AREA);
    // The 3x3 cross stencil is integral and fits in signed 16 bits.
    cv::Laplacian(normalized, laplacian, CV_16S);
    cv::Scalar mean, deviation;
    cv::meanStdDev(laplacian, mean, deviation);
    sample.blur = deviation[0] * deviation[0];
    cv::meanStdDev(normalized, mean, deviation);
    sample.brightness = mean[0];
    sample.contrast = deviation[0];
    if (sample.detection_score < settings.at("detection_threshold").get<double>())
        sample.quality_reasons.push_back("low_detection_score");
    if (std::min(sample.face_width, sample.face_height) < settings.at("min_face_pixels").get<int>())
        sample.quality_reasons.push_back("face_too_small");
    if (sample.eye_distance < settings.at("min_eye_distance").get<int>())
        sample.quality_reasons.push_back("eyes_too_close");
    if (sample.blur < settings.at("min_blur").get<int>())
        sample.quality_reasons.push_back("image_blurred");
    if (p[0] < 0 || p[1] < 0 || p[0] + p[2] > source.cols || p[1] + p[3] > source.rows)
        sample.quality_reasons.push_back("face_clipped");
    for (int point = 4; point < 14; point += 2) {
        if (p[point] < 0 || p[point] >= source.cols || p[point + 1] < 0 || p[point + 1] >= source.rows) {
            sample.quality_reasons.push_back("landmarks_clipped");
            break;
        }
    }
    std::array<float, 15> geometry{};
    std::copy_n(p, 15, geometry.begin());
    for (const auto& reason : face_geometry_reasons(geometry)) sample.quality_reasons.push_back(reason);
    const auto lighting = settings.value("lighting_mode", "auto");
    // Auto relaxes exposure bounds in low light. It does not claim to read
    // the physical IR-cut filter position or change camera-wide settings.
    const bool ir = lighting == "ir" || (lighting == "auto" && sample.brightness < 62);
    if (sample.brightness < (ir ? 8 : 22)) sample.quality_reasons.push_back("underexposed");
    if (sample.brightness > 245) sample.quality_reasons.push_back("overexposed");
    if (sample.contrast < (ir ? 6 : 10)) sample.quality_reasons.push_back("low_contrast");
    sample.quality_score = edge::quality(geometry, std::min(sample.face_width, sample.face_height),
        sample.eye_distance, sample.blur, sample.brightness, sample.contrast, ir);
    if (sample.quality_score < settings.value("min_quality_score", 0))
        sample.quality_reasons.push_back("low_quality_score");
    if (!make_thumbnail || !sample.quality_reasons.empty()) return sample;

    // These gates only control capture, never the live embedding or events.
    // Skip JPEG encoding when the runtime would already discard the image.
    const CaptureQualityLimits limits{settings.value("capture_min_detection_score", .90),
        settings.value("capture_min_face_pixels", 100.), settings.value("capture_min_eye_distance", 32.),
        settings.value("capture_min_sharpness", 60.), settings.value("capture_min_focus", 55.)};
    sample.focus_score = capture_focus(normalized, std::min(crop.width, crop.height), ir);
    if (!capture_quality_passes({sample.detection_score, sample.face_width, sample.face_height,
            sample.eye_distance, sample.blur, sample.focus_score}, limits)) return sample;

    const auto max_bytes = settings.contains("crop_max_edge") ? 256U * 1024U : 32768U;
    const int limit = std::clamp(settings.value("crop_max_edge", 320), 160, 1280);
    const int quality = std::clamp(settings.value("crop_jpeg_quality", 88), 55, 95);
    if (defer_jpeg) {
        // Capture only OpenCV's shared view and scalar settings. The runtime
        // evaluates at most one encoder per new best and never stores a view.
        sample.encode_crop = [original = source(crop), limit, quality, max_bytes](FaceSample& out) {
            encode_crop(out, original, limit, quality, max_bytes);
        };
    } else {
        encode_crop(sample, source(crop), limit, quality, max_bytes);
    }
    return sample;
}
}  // namespace face_lab
