// SPDX-License-Identifier: MIT
#include "v4_settings.hpp"
#include <cassert>
#include <iostream>

int main() {
    using J = nlohmann::json;
    J values = {{"analysis_fps", 12}};
    face_lab::add_v4_defaults(values);
    assert(values.at("capture_resolution") == "auto" && values.at("analysis_fps") == 12);
    assert(values.at("camera_overlay") == true && values.at("zones").empty());
    unsigned count = 0;
    auto check = [&](const std::string& key, const J& v, bool accept) {
        const auto old = values;
        bool ok = false;
        try { ok = face_lab::apply_v4_setting(values, {{key, v}}, key); }
        catch (const std::invalid_argument&) {}
        assert(ok == accept);
        assert(ok ? values.at(key) == v : values == old);
        ++count;
    };
    const J defaults = values;
    for (const auto& entry : defaults.items()) {
        if (entry.key() != "analysis_fps") check(entry.key(), entry.value(), true);
    }
    check("capture_resolution", "3840x2160", true);
    check("capture_resolution", "8K", false);
    for (int value : {0, 55, 100}) check("capture_min_focus", value, true);
    for (const J& value : J::array({-1, 101, 30.5, true, "55"})) check("capture_min_focus", value, false);
    check("crop_max_edge", 1280, true);
    check("crop_max_edge", 1281, false);
    check("crop_jpeg_quality", 96, false);
    check("save_captures", 0, false);
    check("performance_profile", "performance", true);
    check("performance_profile", "turbo", false);
    check("lighting_mode", "ir", true);
    check("min_quality_score", 42.5, false);
    check("event_rules", J::array({{{"type", "unknown"}, {"channel", "axis"}}}), true);
    check("event_rules", J::array({{{"type", "unknown"}, {"channel", "invalid"}}}), false);
    check("webhook_mirrors", J::array({"http://example.com/"}), false);
    check("webhook_retries", 4, false);
    check("overlay_secret", "ignored", false);
    J z{{"name","כניסה"},{"mode","include"},{"x",0.2},{"y",0.4},{"w",0.8},{"h",0.6}};
    check("zones", J::array({z}), true);
    check("zones", J::array({z,z}), false);
    for (const auto& pair : J::object_t{{"name"," "},{"w",0.81},{"h",0},{"mode","ignore"},
             {"min_face_pixels",-1},{"x",nullptr},{"y","left"},{"other",0}}) {
        auto invalid = z;
        invalid[pair.first] = pair.second;
        check("zones", J::array({invalid}), false);
    }
    J list = J::array();
    for (int i = 0; i < 17; ++i) { z["name"] = std::to_string(i); list.push_back(z); }
    check("zones", list, false);
    list.erase(list.begin());
    check("zones", list, true);
    std::cout << count << " settings checks passed\n";
}
