// SPDX-License-Identifier: MIT
#include "face_quality.hpp"
#include "photo_enrollment.hpp"
#include "jpeg_bounds.hpp"
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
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

// Synthetic curved edges and flat areas, with no stored portraits.
cv::Mat chart() {
    cv::Mat image(320, 320, CV_8UC1, cv::Scalar(145));
    for (int x : {100, 200}) {
        cv::ellipse(image, {x,110}, {24,10}, 0, 0,360, 220, -1, cv::LINE_AA);
        cv::circle(image, {x,110}, 9, 33, -1, cv::LINE_AA);
        cv::circle(image, {x-3,107}, 2, 205, -1, cv::LINE_AA);
        cv::ellipse(image, {x,110}, {24,10}, 0, 160,380, 36, 3, cv::LINE_AA);
        cv::ellipse(image, {x,113}, {27,28}, 0, 215,325, 55, 5, cv::LINE_AA);
    }
    cv::ellipse(image, {150,167}, {16,8}, 0, 0,180, 75, 3, cv::LINE_AA);
    cv::ellipse(image, {150,197}, {41,14}, 0, 24,156, 64, 5, cv::LINE_AA);
    return image;
}

cv::Mat noisy_gray(const cv::Mat& image, double sigma) {
    cv::Mat output, noise(image.size(), CV_16S);
    cv::RNG rng(20261217);
    rng.fill(noise, cv::RNG::NORMAL, 0, sigma);
    cv::add(image, noise, output, cv::noArray(), CV_8U);
    return output;
}

void check_focus(const cv::Mat& row, const facelab::NormalizedBox& box, face_lab::Json settings) {
    const auto target = chart();
    const auto measure = [&](const cv::Mat& gray, bool defer = false) {
        cv::Mat bgr;
        cv::cvtColor(gray, bgr, cv::COLOR_GRAY2BGR);
        return face_lab::measure_face(bgr, row, box, settings, true, defer);
    };
    const auto focused = measure(target);
    check(focused.focus_score >= 55 && focused.focus_score <= 100 && !focused.thumbnail.empty(),
          "A clear structured crop passes default focus checks");
    const auto dim = measure(target * .4);
    check(dim.focus_score >= 55 && !dim.thumbnail.empty(), "Clear low-light detail can still qualify");
    const auto low_grain = measure(noisy_gray(target, 6));
    check(low_grain.focus_score >= 55 && !low_grain.thumbnail.empty(), "Some grain is allowed with resolved edges");
    auto delayed = measure(target, true);
    check(delayed.thumbnail.empty() && delayed.encode_crop && delayed.crop_width == 0 && delayed.crop_height == 0,
          "Deferred analysis holds a crop without performing JPEG work");
    settings["crop_max_edge"] = 160;
    settings["crop_jpeg_quality"] = 55;
    delayed.encode_crop(delayed);
    check(delayed.thumbnail == focused.thumbnail && delayed.crop_width == 200 && delayed.crop_height == 240,
          "A deferred nonzero-origin crop retains its original storage and encoding settings");
    settings["capture_min_focus"] = 55;
    cv::Mat soft;
    cv::GaussianBlur(target, soft, {0,0}, 6);
    const auto noisy = noisy_gray(soft, 12);
    const auto low_detail = measure(noisy, true);
    check(low_detail.blur > 100 && low_detail.quality_reasons.empty() && low_detail.quality_score >= 80,
          "Noisy blur would pass the original variance and identity gates");
    check(low_detail.focus_score >= 0 && low_detail.focus_score < 55 && !low_detail.encode_crop &&
          low_detail.thumbnail.empty(), "Sensor noise on soft edges cannot earn a stored JPEG");
    check(measure(noisy).thumbnail.empty(), "Eager upload encoding uses the same focus gate");
    const auto dim_noise = measure(noisy_gray(soft * .4, 20));
    check(dim_noise.blur > 100 && dim_noise.focus_score >= 0 && dim_noise.focus_score < 55 &&
          dim_noise.thumbnail.empty(), "IR exposure allowance cannot bypass noisy blur rejection");
    for (const auto size : {cv::Size(23,1), cv::Size(1,29), cv::Size(21,21)}) {
        cv::Mat smear;
        if (size.width == size.height) {
            const cv::Mat kernel = cv::Mat::eye(size, CV_32F) / size.width;
            cv::filter2D(target, smear, -1, kernel);
        } else {
            cv::blur(target, smear, size);
        }
        const auto moving = measure(noisy_gray(smear, 7));
        check(moving.blur >= 60 && moving.quality_reasons.empty(), "Motion fixture clears legacy gates");
        check(moving.focus_score >= 0 && moving.focus_score < 55 && moving.thumbnail.empty(),
              "Directional motion blur rejected independently of sensor noise");
    }
    settings["capture_min_focus"] = 0;
    const auto permissive = measure(noisy);
    check(!permissive.thumbnail.empty() && permissive.focus_score == low_detail.focus_score &&
          permissive.quality_score == low_detail.quality_score, "Disabling focus does not change recognition quality");
    settings["capture_min_face_pixels"] = 250;
    check(!measure(target, true).encode_crop, "Capture-only size gate also skips JPEG work");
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
        check_focus(row, box, settings);
        const auto sharp = face_lab::measure_face(clear, row, box, settings);
        check(sharp.quality_reasons.empty(), "Clear complete frontal synthetic measurement should pass");
        check(sharp.blur > 35 && !sharp.thumbnail.empty() && sharp.thumbnail.size() <= 32768, "Bounded clear thumbnail");
        const auto decoded = cv::imdecode(std::vector<unsigned char>(sharp.thumbnail.begin(), sharp.thumbnail.end()), cv::IMREAD_COLOR);
        check(!decoded.empty() && decoded.cols <= 320 && decoded.rows <= 320, "Stored thumbnail must decode");
        auto v4 = settings;
        v4.update({{"crop_max_edge",1280},{"crop_jpeg_quality",90},{"lighting_mode","auto"},{"min_quality_score",0}});
        cv::Mat sensor(2160,3840,CV_8UC3,cv::Scalar(0,0,0));
        cv::Mat detail = sensor(cv::Rect(2400,520,1280,1280));
        cv::resize(clear, detail, detail.size(), 0, 0, cv::INTER_NEAREST);
        cv::Mat high = row.clone();
        for (int i = 0; i < 14; ++i)
            high.at<float>(0,i) = row.at<float>(0,i) * 4 + ((i == 2 || i == 3) ? 0 : (i % 2 ? 520 : 2400));
        facelab::NormalizedBox high_box{};
        check(facelab::normalize_box(2600,680,800,960,3840,2160,high_box), "4K box");
        const auto full = face_lab::measure_face(sensor, high, high_box, v4);
        check(full.quality_reasons.empty() && full.crop_width == 800 && full.crop_height == 960 &&
            full.thumbnail.size() <= 256 * 1024, "4K uses the original crop, even beyond the detector canvas");
        const auto high_jpeg = cv::imdecode(std::vector<unsigned char>(full.thumbnail.begin(), full.thumbnail.end()), cv::IMREAD_COLOR);
        check(high_jpeg.cols == 800 && high_jpeg.rows == 960 && cv::mean(high_jpeg)[0] > 50, "4K crop origin and encoded dimensions");
        check(full.quality_score > 0 && full.quality_score <= 100 && full.contrast > 0 && full.brightness > 0,
            "Quality score and lighting diagnostics");
        const auto no_save = face_lab::measure_face(sensor, high, high_box, v4, false, true);
        check(no_save.thumbnail.empty() && !no_save.encode_crop && no_save.focus_score == -1,
              "No JPEG, retained ROI or extra focus pass in no-save mode");
        v4["crop_max_edge"] = 480;
        const auto limited = face_lab::measure_face(sensor, high, high_box, v4);
        check(limited.crop_width == 400 && limited.crop_height == 480, "Crop limit preserves the aspect ratio");
        auto deferred = face_lab::measure_face(sensor, high, high_box, v4, true, true);
        check(deferred.thumbnail.empty() && deferred.encode_crop, "Defer even when a 4K crop requires a resize");
        deferred.encode_crop(deferred);
        check(deferred.thumbnail == limited.thumbnail && deferred.crop_width == 400 && deferred.crop_height == 480,
              "Deferred resize is byte-identical to eager JPEG encoding");
        const auto small = face_lab::measure_face(clear, row, box, v4);
        check(small.crop_width == 200 && small.crop_height == 240, "Small faces must never be enlarged");
        v4["min_quality_score"] = 100;
        check(reason(face_lab::measure_face(clear, row, box, v4), "low_quality_score"), "Quality floor");
        const cv::Mat dark(320,320,CV_8UC3,cv::Scalar(2,2,2));
        check(reason(face_lab::measure_face(dark, row, box, v4), "underexposed"), "Reject near-black faces");
        const cv::Mat saturated(320,320,CV_8UC3,cv::Scalar(250,250,250));
        check(reason(face_lab::measure_face(saturated, row, box, v4), "overexposed"), "Reject blown highlights");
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
