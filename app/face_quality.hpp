// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once
#include "lab_runtime.hpp"
#include <opencv2/core.hpp>

namespace face_lab {
std::string jpeg_bytes(const cv::Mat& bgr, int quality = 80);
// A deferred capture retains a shallow crop view until publish_frame. Its
// source must be ref-counted and remain immutable through that call.
FaceSample measure_face(const cv::Mat& source, const cv::Mat& row,
    const facelab::NormalizedBox& box, const Json& settings, bool make_thumbnail = true,
    bool defer_jpeg = false);
}  // namespace face_lab
