// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "../app/detection_utils.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>

namespace {
void require(bool condition, const char* description) {
    if (!condition) {
        std::cerr << "FAIL: " << description << '\n';
        std::exit(1);
    }
}
bool close(float actual, float expected) {
    return std::abs(actual - expected) < 0.00001F;
}
void rejects(std::initializer_list<std::string> args) {
    try {
        (void)facelab::parse_args(args);
        require(false, "invalid arguments must be rejected");
    } catch (const std::invalid_argument&) {
    }
}
}

int main() {
    using namespace facelab;
    const auto defaults = parse_args({});
    require(defaults.fps == 15.0 && close(defaults.score, 0.8F), "analysis target and detection defaults");
    const auto config = parse_args({"custom.onnx", "--fps", "5", "--score", "0.9",
                                   "--nms", "0.4", "--top-k", "250", "--gallery", "data.yml",
                                   "--recognition-model", "sface.onnx", "--match-threshold", "0.6"});
    require(config.model == "custom.onnx" && config.top_k == 250 && config.fps == 5.0,
            "detector settings parse correctly");
    require(config.gallery == "data.yml" && config.recognition_model == "sface.onnx" &&
                close(config.match_threshold, 0.6F), "recognizer settings parse correctly");
    require(parse_args({"--help"}).help, "help needs no hardware or model file");
    require(!parse_args({"--no-recognition"}).recognition, "detection-only diagnostics");
    rejects({"--fps", "0"});
    rejects({"--fps", "16"});
    rejects({"--fps", "nan"});
    rejects({"--score", "inf"});
    rejects({"--score", "0.09"});
    rejects({"--nms", "1.01"});
    rejects({"--top-k", "2.5"});
    rejects({"--top-k", "5001"});
    rejects({"--max-faces", "0"});
    rejects({"--max-faces", "21"});
    rejects({"--max-faces", "2.2"});
    rejects({"--fps", "3fps"});
    rejects({"--fps"});
    rejects({"--typo", "1"});
    rejects({"first.onnx", "second.onnx"});
    rejects({"--match-threshold", "-0.1"});

    NormalizedBox box{};
    require(normalize_box(64, 36, 128, 72, 640, 360, box), "visible rectangle accepted");
    require(close(box.left, 0.1F) && close(box.top, 0.1F) &&
                close(box.right, 0.3F) && close(box.bottom, 0.3F), "pixel coordinates normalize");
    require(normalize_box(-20, -30, 100, 90, 640, 360, box), "partial rectangle clips");
    require(box.left == 0.0F && box.top == 0.0F && close(box.right, 0.125F) &&
                close(box.bottom, 1.0F / 6.0F), "negative coordinates clipped");
    require(normalize_box(600, 330, 200, 100, 640, 360, box), "far edge clips");
    require(box.right == 1.0F && box.bottom == 1.0F, "far edge limited to frame");
    require(!normalize_box(-20, 10, 10, 20, 640, 360, box), "off-left face rejected");
    require(!normalize_box(640, 0, 20, 20, 640, 360, box), "off-right face rejected");
    require(!normalize_box(0, 0, 0, 20, 640, 360, box), "empty face rejected");
    require(!normalize_box(0, 0, -20, 20, 640, 360, box), "negative dimensions rejected");
    require(!normalize_box(0, 0, 20, 20, 0, 360, box), "invalid frame rejected");
    require(!normalize_box(std::numeric_limits<float>::quiet_NaN(), 0, 20, 20, 640, 360, box),
            "NaN coordinates rejected");
    require(!normalize_box(0, 0, std::numeric_limits<float>::infinity(), 20, 640, 360, box),
            "infinite dimensions rejected");
    require(normalize_box(0, 0, std::numeric_limits<float>::max(),
                          std::numeric_limits<float>::max(), 640, 360, box),
            "large finite dimensions cannot overflow coordinate arithmetic");
    require(box.right == 1.0F && box.bottom == 1.0F, "large rectangle clamps safely");
    std::cout << "PASS: argument validation and bounding-box geometry\n";
}
