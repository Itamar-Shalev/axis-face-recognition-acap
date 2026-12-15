// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "face_quality.hpp"
#include "face_geometry.hpp"
#include "edge_pipeline.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace face_lab {
std::string jpeg_bytes(const cv::Mat& bgr, int quality) {
    std::vector<unsigned char> output;
    if (!cv::imencode(".jpg", bgr, output, {cv::IMWRITE_JPEG_QUALITY, quality}))
        throw std::runtime_error("JPEG encoding failed");
    return std::string(reinterpret_cast<const char*>(output.data()), output.size());
}

FaceSample measure_face(const cv::Mat& source, const cv::Mat& row,
                       const facelab::NormalizedBox& box, const Json& settings, bool make_thumbnail) {
    FaceSample sample;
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
    cv::resize(gray, normalized, cv::Size(128, 128), 0, 0, cv::INTER_AREA);
    cv::Laplacian(normalized, laplacian, CV_64F);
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

    // Crop from the original camera frame. Never enlarge a small face or
    // replace a failed oversized encode with a full-frame image. If a detailed
    // crop exceeds the per-file budget, first reduce quality then dimensions.
    const auto max_bytes = settings.contains("crop_max_edge") ? 256U * 1024U : 32768U;
    int edge_limit = std::clamp(settings.value("crop_max_edge", 320), 160, 1280);
    const int q = std::clamp(settings.value("crop_jpeg_quality", 88), 55, 95);
    cv::Mat thumbnail;
    for (;;) {
        const double factor = std::min(1.0, static_cast<double>(edge_limit) / std::max(crop.width, crop.height));
        if (factor >= 1.0) thumbnail = source(crop);
        else cv::resize(source(crop), thumbnail,
            cv::Size(std::max(1, static_cast<int>(crop.width * factor)), std::max(1, static_cast<int>(crop.height * factor))),
            0, 0, cv::INTER_AREA);
        for (int quality = q; ; quality = std::max(55, quality - 20)) {
            auto image = jpeg_bytes(thumbnail, quality);
            if (image.size() <= max_bytes) {
                sample.thumbnail = std::move(image);
                sample.crop_width = thumbnail.cols;
                sample.crop_height = thumbnail.rows;
                return sample;
            }
            if (quality == 55) break;
        }
        edge_limit = std::max(thumbnail.cols, thumbnail.rows) / 2;
        if (edge_limit < 96) break;
    }
    return sample;
}
}  // namespace face_lab
