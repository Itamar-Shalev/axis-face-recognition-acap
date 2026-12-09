// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace facelab {

struct Config {
    std::string model = "model/face_detection_yunet_2023mar.onnx";
    std::string recognition_model = "model/face_recognition_sface_2021dec.onnx";
    std::string gallery = "localdata/gallery.json";
    double fps = 15.0;
    float score = 0.8F;
    float nms = 0.3F;
    float match_threshold = 0.5F;
    int top_k = 500;
    int max_faces = 5;
    bool recognition = true;
    bool help = false;
};

inline double number(const std::string& value, const std::string& option) {
    std::size_t consumed = 0;
    double parsed;
    try {
        parsed = std::stod(value, &consumed);
    } catch (const std::exception&) {
        throw std::invalid_argument(option + " requires a finite number");
    }
    if (consumed != value.size() || !std::isfinite(parsed)) {
        throw std::invalid_argument(option + " requires a finite number");
    }
    return parsed;
}

inline Config parse_args(const std::vector<std::string>& args) {
    Config config;
    bool model_seen = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        const auto& option = args[i];
        if (option == "--help" || option == "-h") {
            config.help = true;
            continue;
        }
        if (option == "--no-recognition") {
            config.recognition = false;
            continue;
        }
        if (option.empty()) {
            throw std::invalid_argument("Empty command-line argument");
        }
        if (option[0] != '-') {
            if (model_seen) {
                throw std::invalid_argument("Only one detector model path is accepted");
            }
            config.model = option;
            model_seen = true;
            continue;
        }
        if (option != "--fps" && option != "--score" && option != "--nms" &&
            option != "--top-k" && option != "--recognition-model" &&
            option != "--gallery" && option != "--match-threshold" && option != "--max-faces") {
            throw std::invalid_argument("Unknown option: " + option);
        }
        if (++i == args.size() || args[i].empty()) {
            throw std::invalid_argument("Missing value for " + option);
        }
        const auto& value = args[i];
        if (option == "--recognition-model") {
            config.recognition_model = value;
        } else if (option == "--gallery") {
            config.gallery = value;
        } else {
            const double parsed = number(value, option);
            if (option == "--fps") {
                if (parsed < 1.0 || parsed > 15.0)
                    throw std::invalid_argument("--fps must be between 1 and 15");
                config.fps = parsed;
            } else if (option == "--top-k") {
                if (parsed < 1.0 || parsed > 5000.0 || std::floor(parsed) != parsed)
                    throw std::invalid_argument("--top-k must be an integer between 1 and 5000");
                config.top_k = static_cast<int>(parsed);
            } else if (option == "--max-faces") {
                if (parsed < 1.0 || parsed > 20.0 || std::floor(parsed) != parsed)
                    throw std::invalid_argument("--max-faces must be an integer between 1 and 20");
                config.max_faces = static_cast<int>(parsed);
            } else if (option == "--match-threshold") {
                if (parsed < 0.0 || parsed > 1.0)
                    throw std::invalid_argument("--match-threshold must be between 0 and 1");
                config.match_threshold = static_cast<float>(parsed);
            } else {
                if (parsed < 0.1 || parsed > 1.0)
                    throw std::invalid_argument(option + " must be between 0.1 and 1");
                if (option == "--score") config.score = static_cast<float>(parsed);
                if (option == "--nms") config.nms = static_cast<float>(parsed);
            }
        }
    }
    return config;
}

struct NormalizedBox {
    float left;
    float top;
    float right;
    float bottom;
};

// Clip the detector's pixel rectangle to the actual VDO frame before normalizing.
// Reject non-finite, empty and entirely out-of-view rectangles.
inline bool normalize_box(float x, float y, float width, float height,
                          int frame_width, int frame_height, NormalizedBox& box) {
    if (frame_width <= 0 || frame_height <= 0 || !std::isfinite(x) ||
        !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height) ||
        width <= 0.0F || height <= 0.0F) {
        return false;
    }
    const auto clip = [](double value, double limit) {
        return std::max(0.0, std::min(value, limit));
    };
    const double left = clip(x, frame_width);
    const double top = clip(y, frame_height);
    const double right = clip(static_cast<double>(x) + width, frame_width);
    const double bottom = clip(static_cast<double>(y) + height, frame_height);
    if (left >= right || top >= bottom) return false;
    box = {static_cast<float>(left / frame_width),
           static_cast<float>(top / frame_height),
           static_cast<float>(right / frame_width),
           static_cast<float>(bottom / frame_height)};
    return true;
}

} // namespace facelab
