// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include "detection_utils.hpp"
#include "event_dispatch.hpp"
#include "http_api.hpp"
#include "performance_utils.hpp"
#include "acceleration_status.hpp"
#include "third_party/json.hpp"

#include <memory>
#include <functional>
#include <string>
#include <vector>

namespace face_lab {
using Json = nlohmann::json;

// One frame's measurements. Embeddings stay private to the runtime. JPEGs are
// bounded face crops, never full-frame recordings. Coordinates are normalized.
struct FaceSample {
    facelab::NormalizedBox box{};
    double detection_score = 0;
    double face_width = 0, face_height = 0, eye_distance = 0, blur = 0;
    std::vector<std::string> quality_reasons;
    std::vector<float> embedding;
    std::string thumbnail;
    double quality_score = -1, brightness = 0, contrast = 0;
    std::string zone;
    int crop_width = 0, crop_height = 0;
    double focus_score = 0;
    // Owned by a single analysis pass. Never retained in a track or history.
    std::function<void(FaceSample&)> encode_crop;
};

struct VisibleFace {
    facelab::NormalizedBox box{};
    std::string state;
    std::string name;
    double similarity = 0;
};

// Owns private application data, recognition decisions, track confirmations and
// the HTTP-facing snapshot. Inference and networking never run under its lock.
// All client paths are generated IDs; no request supplies a filesystem path.
class LabRuntime {
public:
    using UploadProcessor = std::function<FaceSample(const std::string&, const Json&)>;
    explicit LabRuntime(const std::string& data_directory, EventDispatcher& events);
    ~LabRuntime();
    LabRuntime(const LabRuntime&) = delete;
    LabRuntime& operator=(const LabRuntime&) = delete;

    Json settings() const;
    EventConfig event_config() const;
    // The processor decodes, detects and embeds one uploaded JPEG. It runs
    // outside the runtime lock, and must never persist the original image.
    void set_upload_processor(UploadProcessor processor);
    HttpResponse handle(const HttpRequest& request);
    std::vector<VisibleFace> publish_frame(std::vector<FaceSample> samples,
        std::string jpeg, int width, int height, double inference_ms,
        const PerformanceSample* performance = nullptr, const AccelerationStatus* acceleration = nullptr);
    bool preview_requested() const;
    void record_performance(const PerformanceSample& performance);
    void record_acceleration(const AccelerationStatus& acceleration);
    void set_error(const std::string& error);
    void set_running(bool running);
    void reload_gallery();
    void flush();

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace face_lab
