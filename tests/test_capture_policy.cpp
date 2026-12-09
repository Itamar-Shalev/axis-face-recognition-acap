// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "capture_policy.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
int checks = 0;
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
    ++checks;
}
std::vector<float> unit(std::size_t index = 0) {
    std::vector<float> value(128, 0); value.at(index) = 1; return value;
}
}

int main() {
    using namespace face_lab;
    const CaptureQualityLimits limits;
    CaptureMeasurements clean{.97, 140, 160, 45, 100};
    require(capture_quality_passes(clean, limits), "Clear faces should qualify");
    for (int field = 0; field < 5; ++field) {
        auto value = clean;
        switch (field) {
            case 0: value.detection = .89; break;
            case 1: value.width = 99; break;
            case 2: value.height = 99; break;
            case 3: value.eyes = 31; break;
            case 4: value.sharpness = 59; break;
        }
        require(!capture_quality_passes(value, limits), "Every capture quality gate is required");
    }
    for (const auto invalid : {std::numeric_limits<double>::quiet_NaN(),
            std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()}) {
        for (int field = 0; field < 5; ++field) {
            auto value = clean;
            switch (field) {
                case 0: value.detection = invalid; break;
                case 1: value.width = invalid; break;
                case 2: value.height = invalid; break;
                case 3: value.eyes = invalid; break;
                case 4: value.sharpness = invalid; break;
            }
            require(!capture_quality_passes(value, limits), "Nonfinite measurements must never pass");
        }
    }
    auto low = clean; low.sharpness = 65;
    require(capture_quality_rank(clean) > capture_quality_rank(low), "Sharper qualified crop wins the window");
    auto oversized = clean; oversized.width = oversized.height = oversized.eyes = oversized.sharpness = 1e12;
    require(capture_quality_rank(oversized) <= 1, "Rank stays bounded for extreme measurements");

    CaptureWindow window;
    auto decision = window.observe(.5, 100, 3);
    require(decision.replace_best && !decision.ready, "First qualified observation starts a window");
    decision = window.observe(.8, 200, 3);
    require(decision.replace_best && !decision.ready, "Second better frame replaces candidate");
    decision = window.observe(.6, 300, 3);
    require(!decision.replace_best && decision.ready, "Third frame commits the prior best, not latest");
    window.reset();
    window.observe(.8, 100, 3);
    decision = window.observe(.5, 3200, 3);
    require(decision.replace_best && !decision.ready, "Long gaps restart the candidate window");
    decision = window.observe(.5, 50, 3);
    require(decision.replace_best && !decision.ready, "Clock rollback restarts the candidate window");
    decision = window.observe(std::numeric_limits<double>::quiet_NaN(), 100, 3);
    require(!decision.ready, "Invalid quality cannot commit a candidate");
    decision = window.observe(.5, 200, 3);
    require(decision.replace_best && !decision.ready, "Invalid quality clears the preceding streak");
    require(!window.observe(.5, 300, 0).ready, "Zero confirmation frames is invalid");
    require(!window.observe(.5, 400, 11).ready, "Confirmation windows remain bounded");

    CaptureDuplicates duplicates;
    duplicates.remember("p1", "c1", unit(), 1000);
    require(duplicates.find("p1", unit(1), 2000, 30) == "c1", "Registered identity deduplicates across pose changes");
    require(duplicates.find("p2", unit(), 2000, 30).empty(), "Two registered IDs never merge based on vectors");
    require(duplicates.find("", unit(), 2000, 30) == "c1", "Same unknown vector survives track ID churn");
    require(duplicates.find("", unit(1), 2000, 30).empty(), "Distinct unknown faces are retained");
    require(duplicates.find("p1", unit(), 31000, 30).empty(), "A new capture can be saved after duplicate interval");
    require(duplicates.find("p1", unit(), 2000, 0).empty(), "Zero duplicate interval disables suppression");
    require(duplicates.find("p1", unit(), 500, 30).empty(), "Negative ages never suppress new captures");
    auto moderate = unit(); moderate[0] = .8F; moderate[1] = .6F;
    require(duplicates.find("", moderate, 2000, 30).empty(), "Recognition-level similarity alone is insufficient for unknown dedup");
    duplicates.forget("c1");
    require(duplicates.find("p1", unit(), 2000, 30).empty(), "Deleting a capture invalidates dedup references");
    for (int i = 0; i < 300; ++i)
        duplicates.remember("p" + std::to_string(i), "c" + std::to_string(i), unit(), 1000 + i);
    require(duplicates.size() == CaptureDuplicates::Capacity, "Duplicate cache memory is bounded");
    require(duplicates.find("p0", unit(), 2000, 30).empty(), "Oldest cache entries are evicted first");
    require(duplicates.find("p299", unit(), 2000, 30) == "c299", "Newest duplicate entry remains available");
    std::cout << checks << " capture policy checks passed\n";
}
