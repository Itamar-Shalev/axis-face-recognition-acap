// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
// Synthetic vectors and marker bytes: no face images or personal data.
#include "lab_runtime.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using face_lab::Json;
int checks = 0;
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
    ++checks;
}
std::string jpeg(const std::string& label = "clear") {
    return std::string("\xff\xd8", 2) + label + std::string("\xff\xd9", 2);
}
std::vector<float> unit(std::size_t index = 0) {
    std::vector<float> value(128, 0); value.at(index) = 1; return value;
}
face_lab::FaceSample sample(std::size_t index = 0, float x = .1F) {
    face_lab::FaceSample value;
    value.box = {x, .1F, x + .15F, .4F};
    value.detection_score = .97;
    value.face_width = 140; value.face_height = 160;
    value.eye_distance = 45; value.blur = 100;
    value.embedding = unit(index); value.thumbnail = jpeg();
    return value;
}
struct Fixture {
    fs::path directory;
    face_lab::EventDispatcher events;
    std::unique_ptr<face_lab::LabRuntime> runtime;
    explicit Fixture(const Json& legacy_settings = Json::object(), bool old_poor_capture = false) {
        char path[] = "/tmp/facelab-capture-XXXXXX";
        const auto made = mkdtemp(path);
        if (!made) throw std::runtime_error("Cannot create fixture");
        directory = made;
        if (!legacy_settings.empty()) { std::ofstream file(directory / "settings.json"); file << legacy_settings.dump(); }
        if (old_poor_capture) {
            fs::create_directory(directory / "captures");
            const std::string id = "c00000000000000000000000000000001";
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            Json metadata{{"id", id}, {"created_ms", now}, {"timestamp", "2026-12-10T00:00:00Z"},
                {"state", "low_quality"}, {"eligible", false}, {"embedding", Json::array()},
                {"quality", {{"reasons", Json::array({"image_blurred"})}}}};
            { std::ofstream file(directory / "captures" / (id + ".json")); file << metadata.dump(); }
            { std::ofstream file(directory / "captures" / (id + ".jpg"), std::ios::binary); file << jpeg("legacy-poor"); }
        }
        std::string error;
        if (!events.start(error)) throw std::runtime_error(error);
        runtime = std::make_unique<face_lab::LabRuntime>(directory.string(), events);
    }
    ~Fixture() {
        events.stop(); runtime.reset();
        std::error_code ignored; fs::remove_all(directory, ignored);
    }
    face_lab::HttpResponse request(const std::string& method, const std::string& op,
        const Json& body = Json::object(), std::map<std::string, std::string> query = {}) {
        query["op"] = op;
        return runtime->handle({method, op, std::move(query), method == "POST" ? body.dump() : ""});
    }
    Json state() { return Json::parse(request("GET", "state").body); }
    void publish(const std::vector<face_lab::FaceSample>& values, int count = 1) {
        for (int i = 0; i < count; ++i) runtime->publish_frame(values, jpeg("frame"), 1280, 720, 10);
    }
};

void test_reject_quality_and_keep_old_history() {
    Fixture fixture(Json::object(), true);
    for (int field = 0; field < 8; ++field) {
        auto value = sample();
        switch (field) {
            case 0: value.detection_score = .85; break;
            case 1: value.face_width = 90; break;
            case 2: value.eye_distance = 28; break;
            case 3: value.blur = 40; break;
            case 4: value.quality_reasons.push_back("face_clipped"); break;
            case 5: value.embedding.clear(); break;
            case 6: value.blur = std::numeric_limits<double>::quiet_NaN(); break;
            case 7: value.eye_distance = std::numeric_limits<double>::infinity(); break;
        }
        fixture.publish({value}, 6);
        auto state = fixture.state();
        require(state.at("captures").size() == 1, "Poor observations must not add captures");
        require(state.at("captures")[0].at("state") == "low_quality", "Upgrade must retain existing poor history until normal retention/explicit deletion");
        require(state.at("faces")[0].at("capture_id") == "", "Rejected observations must not expose a prior capture ID");
    }
    require(fixture.state().at("status").at("capture_policy").at("quality_rejected") == 48,
        "Rejected observation count explains capture filtering");
}

void test_best_frame_and_deduplication() {
    Fixture fixture;
    auto initial = sample();
    initial.thumbnail = jpeg("first-pending"); fixture.publish({initial});
    require(fixture.state().at("captures").empty(), "A single face must not be captured");
    auto acceptable = sample(); acceptable.blur = 70; acceptable.thumbnail = jpeg("acceptable");
    fixture.publish({acceptable});
    auto best = sample(); best.blur = 180; best.face_width = 200; best.thumbnail = jpeg("best");
    fixture.publish({best});
    require(fixture.state().at("captures").empty(), "Capture waits for the quality observation window");
    auto last = sample(); last.blur = 80; last.thumbnail = jpeg("last"); fixture.publish({last});
    auto state = fixture.state();
    require(state.at("captures").size() == 1, "A stable clear face is captured once");
    const auto first = state.at("captures")[0];
    require(first.at("eligible") == true && first.at("state") == "unknown", "Unregistered clear faces remain registerable");
    require(first.at("quality").at("blur") == 180 && first.at("quality").at("face_width") == 200,
        "Saved measurements belong to the best candidate");
    const auto id = first.at("id").get<std::string>();
    require(fixture.request("GET", "capture", {}, {{"id", id}}).body == jpeg("best"),
        "Saved JPEG belongs to the same best candidate");
    fixture.publish({sample()}, 12);
    require(fixture.state().at("captures").size() == 1, "Repeated frames on one track do not spam storage");
    fixture.publish({});
    fixture.publish({sample(0, .65F)}, 4);
    state = fixture.state();
    require(state.at("captures").size() == 1, "Similar unknown face is deduplicated after a track changes");
    require(state.at("faces")[0].at("capture_id") == id, "Duplicate track refers to the compatible saved capture");
    require(state.at("status").at("capture_policy").at("duplicates_suppressed") == 1,
        "Duplicate suppression is visible in the policy counters");

    // The next distinct unknown face enters the exact same detector box.
    fixture.publish({sample(1, .65F)});
    require(fixture.state().at("faces")[0].at("capture_id") == "", "A new unknown vector cannot inherit the prior person's capture");
    fixture.publish({sample(1, .65F)}, 3);
    require(fixture.state().at("captures").size() == 2, "A distinct unknown face at the same position is retained");
}

void test_two_faces_and_interrupted_streak() {
    Fixture fixture;
    fixture.publish({sample(0, .1F), sample(1, .6F)}, 4);
    require(fixture.state().at("captures").size() == 2, "Two simultaneous distinct faces both get captures");
    Fixture interrupted;
    interrupted.publish({sample()}, 3);
    auto blurred = sample(); blurred.blur = 10; interrupted.publish({blurred});
    interrupted.publish({sample()}, 3);
    require(interrupted.state().at("captures").empty(), "A poor frame breaks the consecutive quality window");
    interrupted.publish({sample()});
    require(interrupted.state().at("captures").size() == 1, "A fresh complete quality window saves a capture");
}

void test_legacy_settings_and_input_bounds() {
    Fixture fixture({{"detection_threshold", .5}, {"min_blur", 0}, {"capture_interval_seconds", 2}});
    auto settings = fixture.runtime->settings();
    require(settings.at("detection_threshold") == .5 && settings.at("capture_interval_seconds") == 2,
        "Upgrade retains previous user settings");
    require(settings.at("capture_min_detection_score") == .9 && settings.at("capture_min_sharpness") == 60 &&
        settings.at("capture_duplicate_seconds") == 30, "Existing settings gain quality and dedup defaults");
    auto weak = sample(); weak.detection_score = .86;
    fixture.publish({weak}, 8);
    require(fixture.state().at("captures").empty(), "Old permissive recognition settings do not weaken new capture defaults");
    for (const auto& patch : {Json{{"capture_min_detection_score", 1.1}},
            Json{{"capture_min_sharpness", -1}}, Json{{"capture_confirm_frames", 0}},
            Json{{"capture_confirm_frames", 1.5}}, Json{{"capture_duplicate_seconds", 3601}}})
        require(fixture.request("POST", "settings", patch).status == 400, "Invalid capture settings are rejected");
    require(fixture.request("POST", "settings", {{"capture_duplicate_seconds", 0}, {"capture_confirm_frames", 1}}).status == 200,
        "Explicit dedup opt-out and minimal window are supported");
}
}

int main() {
    test_reject_quality_and_keep_old_history();
    test_best_frame_and_deduplication();
    test_two_faces_and_interrupted_streak();
    test_legacy_settings_and_input_bounds();
    std::cout << checks << " capture runtime checks passed\n";
}
