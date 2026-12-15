// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once
#include "lab_runtime.hpp"
#include <opencv2/core.hpp>

namespace face_lab {
std::string jpeg_bytes(const cv::Mat& bgr, int quality = 80);
FaceSample measure_face(const cv::Mat& source, const cv::Mat& row,
    const facelab::NormalizedBox& box, const Json& settings, bool make_thumbnail = true);
}  // namespace face_lab
