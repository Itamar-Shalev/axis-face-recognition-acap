// SPDX-License-Identifier: MIT
#pragma once
#include "acceleration_status.hpp"
#include "dlpu_process.hpp"
#include "yunet_tensor_decoder.hpp"
#include <opencv2/core.hpp>
#include <optional>

namespace face_lab {
// Only for the exact UHD NV12 and 640 x 360 active detector geometry.
class UhdNv12 {
public:
    const cv::Mat& detector_input(const cv::Mat& raw);
    // Only pixels inside the supplied even-aligned window are valid on return.
    static void convert_window(const cv::Mat& raw, const cv::Rect& rect, cv::Mat& bgr);
private:
    cv::Mat packed_, bgr_, input_;
};

// Detection only. SFace and the private gallery format remain unchanged.
class DlpuDetector {
public:
    explicit DlpuDetector(std::string model_directory = "model",
                          std::string worker_executable = "/proc/self/exe");
    void update(const std::string& mode);
    // true: completed DLPU detection, including a valid empty result.
    // false: caller chooses CPU fallback or pauses analysis in required mode.
    bool detect(const cv::Mat& bgr, float score, float nms, int top_k, cv::Mat& faces);
    bool cpu_allowed() const { return status_.requested_backend != "dlpu"; }
    const AccelerationStatus& status() const { return status_; }
private:
    void fail(const std::string& reason);
    void load_contract();
    void validate_device(const nlohmann::json& metadata);
    std::string directory_, executable_, selected_;
    std::optional<yunet::Contract> contract_;
    AccelerationStatus status_;
    DlpuProcess worker_;
    bool compiled_ = false;
    cv::Mat resized_;
    std::vector<std::uint8_t> input_;
};
} // namespace face_lab
