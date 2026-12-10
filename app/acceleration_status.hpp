// SPDX-License-Identifier: MIT
#pragma once
#include <string>

namespace face_lab {
struct AccelerationStatus {
    std::string requested_backend = "auto";
    std::string state = "cpu";
    std::string detector_backend = "opencv-cpu";
    std::string recognition_backend = "opencv-cpu";
    std::string model_name;
    std::string model_sha256;
    std::string model_calibration;
    std::string error;
    bool available = false;
    double load_ms = 0;
    double inference_ms = 0;
    bool active() const { return state == "ready" && detector_backend == "a9-dlpu-tflite"; }
};
} // namespace face_lab
