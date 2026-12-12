// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include "third_party/json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

// A deliberately small, versioned contract for the exact pinned YuNet graph.
// Larod supplies the packed byte buffers in port order. Graph tensor indices
// are provenance only: they are NOT the indices of Larod output ports.
namespace face_lab::yunet {

inline constexpr const char* kSourceSha256 = "8f2383e4dd3cfbb4553ea8718107fc0423210dc964f9f4280604804ed2552fa4";
inline constexpr int kWidth = 640;
inline constexpr int kHeight = 384;
inline constexpr std::size_t kInputBytes = 1u * kHeight * kWidth * 3u;
enum class ElementType { Int8, UInt8 };

struct Tensor {
    std::size_t port = 0;
    std::size_t tensor_index = 0;
    std::string name;
    std::string semantic;
    std::vector<std::size_t> shape;
    ElementType type = ElementType::Int8;
    double scale = 1;
    int zero_point = 0;
    std::size_t bytes = 0;
};

struct Contract {
    std::string model_sha256;
    std::string source_sha256;
    Tensor input;
    std::vector<Tensor> outputs;  // Ordered by runtime output port.
    bool synthetic = false;
    unsigned calibration_count = 0;
    // These describe evidence; host conversion never sets either to true.
    bool device_load_verified = false;
    bool accuracy_verified = false;
};

struct Transform {
    int source_width = 0;
    int source_height = 0;
    int resized_width = 0;
    int resized_height = 0;
};

struct ByteView { const std::uint8_t* data = nullptr; std::size_t size = 0; };
using Face = std::array<float, 15>;  // x, y, w, h, five x/y landmarks, score.

namespace detail {
[[noreturn]] inline void invalid(const std::string& message) {
    throw std::invalid_argument("YuNet model contract: " + message);
}
inline std::uint64_t integer(const nlohmann::json& v, std::uint64_t low, std::uint64_t high) {
    if (!v.is_number_integer() || (v.is_number_integer() && !v.is_number_unsigned() && v.get<std::int64_t>() < 0))
        invalid("expected a non-negative integer");
    const auto n = v.get<std::uint64_t>();
    if (n < low || n > high) invalid("integer outside supported bounds");
    return n;
}
inline std::string text(const nlohmann::json& v) {
    if (!v.is_string()) invalid("expected a string");
    const auto s = v.get<std::string>();
    if (s.empty() || s.size() > 256 || std::any_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c > 126; }))
        invalid("invalid string");
    return s;
}
inline std::string hash(const nlohmann::json& v) {
    const auto s = text(v);
    if (s.size() != 64 || !std::all_of(s.begin(), s.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
        invalid("expected a lowercase SHA-256 hash");
    return s;
}
inline double finite(const nlohmann::json& v, double low, double high) {
    if (!v.is_number()) invalid("expected a finite number");
    const auto n = v.get<double>();
    if (!std::isfinite(n) || n < low || n > high) invalid("number outside supported bounds");
    return n;
}
inline bool boolean(const nlohmann::json& v) {
    if (!v.is_boolean()) invalid("expected a boolean");
    return v.get<bool>();
}
inline Tensor tensor(const nlohmann::json& j, std::size_t ports) {
    if (!j.is_object()) invalid("tensor must be an object");
    Tensor t;
    t.port = integer(j.at("port"), 0, ports - 1);
    t.tensor_index = integer(j.at("tensor_index"), 0, 65535);
    t.name = text(j.at("name"));
    const auto type = text(j.at("dtype"));
    if (type != "int8" && type != "uint8") invalid("only int8/uint8 tensors are supported");
    t.type = type == "int8" ? ElementType::Int8 : ElementType::UInt8;
    t.scale = finite(j.at("scale"), 1e-12, 1024);
    const auto& zero = j.at("zero_point");
    if (!zero.is_number_integer()) invalid("zero_point must be an integer");
    const double z = finite(zero, t.type == ElementType::Int8 ? -128 : 0, t.type == ElementType::Int8 ? 127 : 255);
    t.zero_point = static_cast<int>(z);
    const auto& shape = j.at("shape");
    if (!shape.is_array() || shape.size() < 3 || shape.size() > 4) invalid("unsupported tensor rank");
    t.bytes = 1;
    for (const auto& d : shape) {
        const auto n = integer(d, 1, kInputBytes);
        if (t.bytes > kInputBytes / n) invalid("tensor is too large");
        t.bytes *= n;
        t.shape.push_back(n);
    }
    return t;
}
inline int stride(const std::string& semantic) {
    for (const auto s : {8, 16, 32}) {
        for (const auto* head : {"cls", "obj", "bbox", "kps"})
            if (semantic == std::string(head) + "_" + std::to_string(s)) return s;
    }
    invalid("unknown output semantic");
}
inline int channels(const std::string& semantic) {
    return semantic.compare(0, 5, "bbox_") == 0 ? 4 : semantic.compare(0, 4, "kps_") == 0 ? 10 : 1;
}
inline void valid_transform(const Transform& t) {
    if (t.source_width <= 0 || t.source_height <= 0 || t.source_width > 65535 || t.source_height > 65535 ||
        t.resized_width <= 0 || t.resized_height <= 0 || t.resized_width > kWidth || t.resized_height > kHeight)
        invalid("invalid image transform");
}
inline int quantized(double value, const Tensor& t) {
    const int low = t.type == ElementType::Int8 ? -128 : 0;
    const int high = t.type == ElementType::Int8 ? 127 : 255;
    const double q = std::clamp(value / t.scale + t.zero_point, static_cast<double>(low), static_cast<double>(high));
    const double f = std::floor(q);
    const double fraction = q - f;
    // Same round-to-even rule as numpy.rint, independent of the process fenv.
    const int result = static_cast<int>(f) + (fraction > .5 || (fraction == .5 && static_cast<int>(f) % 2 != 0) ? 1 : 0);
    return std::clamp(result, low, high);
}
inline float dequantize(const Tensor& t, const ByteView& b, std::size_t offset) {
    const int raw = t.type == ElementType::Int8 && b.data[offset] >= 128 ? int(b.data[offset]) - 256 : int(b.data[offset]);
    return static_cast<float>((raw - t.zero_point) * t.scale);
}
inline double integer_iou(const Face& a, const Face& b) {
    // OpenCV FaceDetectorYN uses Rect2i, including truncation toward zero.
    const int ax = static_cast<int>(a[0]), ay = static_cast<int>(a[1]);
    const int aw = static_cast<int>(a[2]), ah = static_cast<int>(a[3]);
    const int bx = static_cast<int>(b[0]), by = static_cast<int>(b[1]);
    const int bw = static_cast<int>(b[2]), bh = static_cast<int>(b[3]);
    const auto width = std::max(0, std::min(ax + aw, bx + bw) - std::max(ax, bx));
    const auto height = std::max(0, std::min(ay + ah, by + bh) - std::max(ay, by));
    const double intersection = double(width) * height;
    const double total = double(aw) * ah + double(bw) * bh - intersection;
    return total > 0 ? intersection / total : 0;
}
}  // namespace detail

// The caller must independently hash the exact model bytes before loading.
// Explicit smoke allowance is for diagnostic tests only, never normal startup.
inline Contract parse_contract(const nlohmann::json& j, bool allow_synthetic = false) {
    try {
        if (!j.is_object() || detail::integer(j.at("schema_version"), 1, 1) != 1 ||
            detail::text(j.at("kind")) != "yunet" || detail::text(j.at("backend")) != "a9-dlpu-tflite")
            detail::invalid("unsupported model or backend");
        Contract c;
        c.model_sha256 = detail::hash(j.at("model_sha256"));
        c.source_sha256 = detail::hash(j.at("source_sha256"));
        if (c.source_sha256 != kSourceSha256) detail::invalid("source is not the approved YuNet model");
        const auto& prep = j.at("preprocessing");
        if (detail::text(prep.at("layout")) != "NHWC" || detail::text(prep.at("color_order")) != "BGR" ||
            detail::text(prep.at("resize")) != "fit_top_left" || detail::text(prep.at("interpolation")) != "linear" ||
            detail::text(prep.at("normalization")) != "none" || detail::integer(prep.at("pad_value"), 0, 0) != 0)
            detail::invalid("unsupported preprocessing");
        const auto& calibration = j.at("calibration");
        const auto kind = detail::text(calibration.at("kind"));
        c.synthetic = kind == "synthetic_smoke";
        if (kind != "representative_images" && !c.synthetic) detail::invalid("unknown calibration kind");
        c.calibration_count = static_cast<unsigned>(detail::integer(calibration.at("count"), 1, 10000));
        if (c.synthetic && !allow_synthetic) detail::invalid("synthetic calibration is diagnostic-only");
        if (!c.synthetic && c.calibration_count < 100) detail::invalid("at least 100 real calibration images are required");
        const auto& validation = j.at("validation");
        if (!detail::boolean(validation.at("host_int8_inference_verified")) ||
            !detail::boolean(validation.at("constant_shape_rewrite_exact"))) detail::invalid("host checks have not passed");
        (void)detail::finite(validation.at("float_translation_max_relative_error"), 0, 5e-4);
        c.device_load_verified = detail::boolean(validation.at("device_load_verified"));
        c.accuracy_verified = detail::boolean(validation.at("accuracy_verified"));
        c.input = detail::tensor(j.at("input"), 1);
        if (c.input.shape != std::vector<std::size_t>{1, kHeight, kWidth, 3}) detail::invalid("expected fixed 640 x 384 NHWC input");
        const auto& outputs = j.at("outputs");
        if (!outputs.is_array() || outputs.size() != 12) detail::invalid("exactly 12 output heads are required");
        c.outputs.resize(12);
        std::array<bool, 12> seen{};
        std::vector<std::string> semantics;
        std::vector<std::size_t> indices{c.input.tensor_index};
        std::vector<std::string> names{c.input.name};
        for (const auto& value : outputs) {
            auto t = detail::tensor(value, 12);
            t.semantic = detail::text(value.at("semantic"));
            const int stride = detail::stride(t.semantic);
            const int channels = detail::channels(t.semantic);
            if (t.shape != std::vector<std::size_t>{1, std::size_t((kHeight / stride) * (kWidth / stride)), std::size_t(channels)})
                detail::invalid("output shape does not match semantic");
            if (seen[t.port] || std::find(semantics.begin(), semantics.end(), t.semantic) != semantics.end() ||
                std::find(indices.begin(), indices.end(), t.tensor_index) != indices.end() ||
                std::find(names.begin(), names.end(), t.name) != names.end()) detail::invalid("duplicate tensor binding");
            seen[t.port] = true;
            semantics.push_back(t.semantic);
            indices.push_back(t.tensor_index);
            names.push_back(t.name);
            c.outputs[t.port] = std::move(t);
        }
        return c;
    } catch (const nlohmann::json::exception& e) {
        detail::invalid(std::string("malformed JSON: ") + e.what());
    }
}

inline Transform make_transform(int source_width, int source_height) {
    Transform t{source_width, source_height, 1, 1};
    detail::valid_transform(t);
    const double scale = std::min(double(kWidth) / source_width, double(kHeight) / source_height);
    t.resized_width = std::clamp(static_cast<int>(std::floor(source_width * scale + .5)), 1, kWidth);
    t.resized_height = std::clamp(static_cast<int>(std::floor(source_height * scale + .5)), 1, kHeight);
    return t;
}

inline void quantize_bgr(const Contract& c, const std::uint8_t* resized, std::size_t bytes,
                         const Transform& t, std::vector<std::uint8_t>& destination) {
    detail::valid_transform(t);
    const auto expected = std::size_t(t.resized_width) * t.resized_height * 3;
    if (!resized || bytes != expected || c.input.bytes != kInputBytes) detail::invalid("invalid packed BGR input");
    // Input is uint8, so only 256 values need division/rounding. Avoid doing
    // that scalar floating-point work on all 737280 bytes of every frame.
    std::array<std::uint8_t, 256> lookup{};
    for (std::size_t value = 0; value < lookup.size(); ++value)
        lookup[value] = static_cast<std::uint8_t>(detail::quantized(value, c.input));
    destination.assign(kInputBytes, lookup[0]);  // Padding is real zero, not int8 zero.
    const auto row_bytes = std::size_t(t.resized_width) * 3;
    for (int y = 0; y < t.resized_height; ++y)
        for (std::size_t x = 0; x < row_bytes; ++x)
            destination[std::size_t(y) * kWidth * 3 + x] =
                lookup[resized[std::size_t(y) * row_bytes + x]];
}

// Decode and NMS in detector coordinates, then map x and y independently using
// the actual rounded resize dimensions. SFace receives original-image points.
inline std::vector<Face> decode(const Contract& c, const std::vector<ByteView>& buffers,
                                const Transform& t, float score_threshold, float nms_threshold, int top_k) {
    detail::valid_transform(t);
    if (c.outputs.size() != 12 || buffers.size() != 12 || !std::isfinite(score_threshold) ||
        !std::isfinite(nms_threshold) || score_threshold <= 0 || score_threshold > 1 ||
        nms_threshold < 0 || nms_threshold > 1 || top_k < 1 || top_k > 5000)
        detail::invalid("invalid decoder parameters");
    for (std::size_t p = 0; p < buffers.size(); ++p)
        if (!buffers[p].data || buffers[p].size != c.outputs[p].bytes) detail::invalid("output byte count does not match contract");
    const auto head = [&](const std::string& semantic) -> const Tensor& {
        const auto it = std::find_if(c.outputs.begin(), c.outputs.end(), [&](const Tensor& v) { return v.semantic == semantic; });
        if (it == c.outputs.end()) detail::invalid("missing output head");
        return *it;
    };
    std::vector<Face> candidates;
    candidates.reserve(128);
    for (const int stride : {8, 16, 32}) {
        const auto suffix = "_" + std::to_string(stride);
        const auto& cls = head("cls" + suffix);
        const auto& obj = head("obj" + suffix);
        const auto& box = head("bbox" + suffix);
        const auto& kps = head("kps" + suffix);
        const int columns = kWidth / stride;
        const int rows = kHeight / stride;
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                const auto index = std::size_t(row) * columns + column;
                const float cls_score = std::clamp(detail::dequantize(cls, buffers[cls.port], index), 0.f, 1.f);
                const float obj_score = std::clamp(detail::dequantize(obj, buffers[obj.port], index), 0.f, 1.f);
                const float score = std::sqrt(cls_score * obj_score);
                if (score < score_threshold) continue;
                const float dx = detail::dequantize(box, buffers[box.port], index * 4);
                const float dy = detail::dequantize(box, buffers[box.port], index * 4 + 1);
                const float log_width = detail::dequantize(box, buffers[box.port], index * 4 + 2);
                const float log_height = detail::dequantize(box, buffers[box.port], index * 4 + 3);
                if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(log_width) || !std::isfinite(log_height) ||
                    log_width < -20 || log_height < -20 || log_width > 20 || log_height > 20) continue;
                const float cx = (column + dx) * stride, cy = (row + dy) * stride;
                const float width = std::exp(log_width) * stride, height = std::exp(log_height) * stride;
                if (cx < 0 || cy < 0 || cx >= t.resized_width || cy >= t.resized_height || width < 1 || height < 1 ||
                    width > kWidth * 4 || height > kHeight * 4) continue;
                Face face{};
                face[0] = cx - width / 2; face[1] = cy - height / 2;
                face[2] = width; face[3] = height; face[14] = score;
                bool visible_landmarks = true;
                for (std::size_t point = 0; point < 5; ++point) {
                    const float x = (detail::dequantize(kps, buffers[kps.port], index * 10 + point * 2) + column) * stride;
                    const float y = (detail::dequantize(kps, buffers[kps.port], index * 10 + point * 2 + 1) + row) * stride;
                    if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || y < 0 || x >= t.resized_width || y >= t.resized_height)
                        visible_landmarks = false;
                    face[4 + point * 2] = x; face[5 + point * 2] = y;
                }
                if (visible_landmarks) candidates.push_back(face);
            }
        }
    }
    std::vector<Face> kept;
    if (candidates.size() <= 1) kept = std::move(candidates);
    else {
        // Match OpenCV NMSBoxes' stable descending order and strict threshold.
        candidates.erase(std::remove_if(candidates.begin(), candidates.end(), [&](const Face& f) { return f[14] <= score_threshold; }), candidates.end());
        std::stable_sort(candidates.begin(), candidates.end(), [](const Face& a, const Face& b) { return a[14] > b[14]; });
        if (candidates.size() > std::size_t(top_k)) candidates.resize(top_k);
        for (const auto& candidate : candidates) {
            bool keep = true;
            for (const auto& previous : kept) {
                if (detail::integer_iou(candidate, previous) > nms_threshold) { keep = false; break; }
            }
            if (keep) kept.push_back(candidate);
        }
    }
    const float sx = float(t.source_width) / t.resized_width;
    const float sy = float(t.source_height) / t.resized_height;
    for (auto& face : kept) {
        for (std::size_t column = 0; column < 14; ++column) face[column] *= column % 2 == 0 ? sx : sy;
    }
    return kept;
}

}  // namespace face_lab::yunet
