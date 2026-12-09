// SPDX-License-Identifier: MIT
#include "face_quality.hpp"
#include "photo_enrollment.hpp"
#include "jpeg_bounds.hpp"
#include <opencv2/imgcodecs.hpp>
#include <algorithm>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
int checks = 0;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); ++checks; }
bool reason(const face_lab::FaceSample& sample, const std::string& text) {
    return std::find(sample.quality_reasons.begin(), sample.quality_reasons.end(), text) != sample.quality_reasons.end();
}
}
int main() {
    try {
        const face_lab::Json settings{{"detection_threshold", .8}, {"min_face_pixels", 80}, {"min_eye_distance", 24}, {"min_blur", 35}};
        cv::Mat clear(320, 320, CV_8UC3);
        for (int y = 0; y < clear.rows; ++y) for (int x = 0; x < clear.cols; ++x)
            clear.at<cv::Vec3b>(y,x) = cv::Vec3b((x / 4 + y / 4) % 2 ? 230 : 25, (x * 19 + y * 31) % 256, (x * 7 + y * 5) % 256);
        cv::Mat row = (cv::Mat_<float>(1,15) << 50,40,200,240,100,110,200,110,150,160,115,210,185,210,.97F);
        facelab::NormalizedBox box{};
        check(facelab::normalize_box(50,40,200,240,320,320,box), "Box normalization");
        const auto sharp = face_lab::measure_face(clear, row, box, settings);
        check(sharp.quality_reasons.empty(), "Clear complete frontal synthetic measurement should pass");
        check(sharp.blur > 35 && !sharp.thumbnail.empty() && sharp.thumbnail.size() <= 32768, "Bounded clear thumbnail");
        const auto decoded = cv::imdecode(std::vector<unsigned char>(sharp.thumbnail.begin(), sharp.thumbnail.end()), cv::IMREAD_COLOR);
        check(!decoded.empty() && decoded.cols <= 320 && decoded.rows <= 320, "Stored thumbnail must decode");
        const cv::Mat blurred(320,320,CV_8UC3,cv::Scalar(128,128,128));
        const auto soft = face_lab::measure_face(blurred,row,box,settings);
        check(reason(soft,"image_blurred") && soft.thumbnail.empty(), "Blurred crops must not be encoded");
        auto changed = row.clone(); changed.at<float>(0,8) = 215;
        const auto side = face_lab::measure_face(clear,changed,box,settings);
        check(reason(side,"face_not_frontal") && side.thumbnail.empty(), "Strong side view rejected before encoding");
        changed = row.clone(); changed.at<float>(0,0) = -5;
        check(reason(face_lab::measure_face(clear,changed,box,settings),"face_clipped"), "Clipped face rejected");
        changed = row.clone(); changed.at<float>(0,2) = std::numeric_limits<float>::infinity();
        check(reason(face_lab::measure_face(clear,changed,box,settings),"invalid_crop"), "Nonfinite model row rejected");
        check(reason(face_lab::measure_face(clear,cv::Mat(),box,settings),"invalid_crop"), "Missing model row rejected");
        check(reason(face_lab::measure_face(cv::Mat(),row,box,settings),"invalid_crop"), "Missing image rejected");
        changed = row.clone(); changed.at<float>(0,14) = .6F;
        check(reason(face_lab::measure_face(clear,changed,box,settings),"low_detection_score"), "Detection score enforced");
        const auto bytes = face_lab::jpeg_bytes(clear,90);
        const auto dimensions = face_lab::bounded_jpeg_dimensions(bytes);
        check(dimensions.width == 320 && dimensions.height == 320, "Real OpenCV JPEG header interoperates");
        bool rejected = false;
        try { face_lab::enroll_uploaded_photo("not an image",settings,"missing.onnx","missing.onnx"); }
        catch (const std::invalid_argument&) { rejected = true; }
        check(rejected, "Bad photo rejected before model loading");
        std::cout << checks << " native face quality / JPEG checks passed\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
