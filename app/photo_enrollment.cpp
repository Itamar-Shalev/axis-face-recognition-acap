// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "photo_enrollment.hpp"
#include "face_quality.hpp"
#include "jpeg_bounds.hpp"
#include "recognition.hpp"

#include <opencv2/dnn.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace face_lab {
FaceSample enroll_uploaded_photo(const std::string& jpeg, const Json& settings,
    const std::string& detector_model, const std::string& recognition_model) {
    const auto dimensions = bounded_jpeg_dimensions(jpeg);
    const cv::Mat encoded(1, static_cast<int>(jpeg.size()), CV_8UC1,
        const_cast<char*>(jpeg.data()));
    cv::Mat source;
    try { source = cv::imdecode(encoded, cv::IMREAD_COLOR | cv::IMREAD_IGNORE_ORIENTATION); }
    catch (const cv::Exception&) {
        throw std::invalid_argument("The image could not be read. Choose a different photo.");
    }
    if (source.empty() || source.type() != CV_8UC3 || source.cols != dimensions.width || source.rows != dimensions.height)
        throw std::invalid_argument("The image could not be read. Choose a different photo.");

    const double factor = std::min(1.0, 640.0 / std::max(source.cols, source.rows));
    const cv::Size size(std::max(32, static_cast<int>(std::round(source.cols * factor))),
                        std::max(32, static_cast<int>(std::round(source.rows * factor))));
    cv::Mat resized;
    cv::resize(source, resized, size, 0, 0, cv::INTER_AREA);
    // Count faces before applying the stricter capture score: a second face
    // must not be silently ignored merely because it is weaker than the first.
    const auto detector = cv::FaceDetectorYN::create(detector_model, "", size, .8F, .3F, 500,
        cv::dnn::DNN_BACKEND_OPENCV, cv::dnn::DNN_TARGET_CPU);
    if (detector.empty()) throw std::runtime_error("Photo detector is unavailable");
    cv::Mat detected;
    detector->detect(resized, detected);
    FaceSample rejected;
    if (detected.empty()) { rejected.quality_reasons = {"no_face_detected"}; return rejected; }
    if (detected.type() != CV_32FC1 || detected.cols != 15)
        throw std::runtime_error("Unexpected photo detector output");
    if (detected.rows != 1) { rejected.quality_reasons = {"multiple_faces_detected"}; return rejected; }
    cv::Mat row = detected.row(0).clone();
    if (!cv::checkRange(row, true, nullptr)) { rejected.quality_reasons = {"invalid_landmarks"}; return rejected; }
    auto* p = row.ptr<float>();
    const float sx = static_cast<float>(source.cols) / size.width, sy = static_cast<float>(source.rows) / size.height;
    p[0] *= sx; p[2] *= sx; p[1] *= sy; p[3] *= sy;
    for (int point = 4; point < 14; point += 2) { p[point] *= sx; p[point + 1] *= sy; }
    facelab::NormalizedBox box{};
    if (!facelab::normalize_box(p[0], p[1], p[2], p[3], source.cols, source.rows, box)) {
        rejected.quality_reasons = {"invalid_crop"}; return rejected;
    }
    auto quality_settings = settings;
    quality_settings["detection_threshold"] = std::max(settings.at("detection_threshold").get<double>(), settings.value("capture_min_detection_score", .90));
    quality_settings["min_face_pixels"] = std::max(settings.at("min_face_pixels").get<int>(), settings.value("capture_min_face_pixels", 100));
    quality_settings["min_eye_distance"] = std::max(settings.at("min_eye_distance").get<int>(), settings.value("capture_min_eye_distance", 32));
    quality_settings["min_blur"] = std::max(settings.at("min_blur").get<int>(), settings.value("capture_min_sharpness", 60));
    auto sample = measure_face(source, row, box, quality_settings);
    if (!sample.quality_reasons.empty()) return sample;
    facelab::FaceGallery recognizer(recognition_model, "");
    sample.embedding = recognizer.extract(source, row);
    if (sample.embedding.empty()) sample.quality_reasons.push_back("alignment_failed");
    return sample;
}
}  // namespace face_lab
