// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include "event_dispatch_rules.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>
#include <string>

namespace face_lab {
// Always populate new keys before merging the older on-device settings file.
inline void add_v4_defaults(nlohmann::json& settings) {
    settings.update({{"capture_resolution", "auto"}, {"crop_max_edge", 640},
        {"crop_jpeg_quality", 90}, {"performance_profile", "balanced"},
        {"lighting_mode", "auto"}, {"tiling", false}, {"pause_on_motion", false},
        {"camera_overlay", true}, {"min_quality_score", 0}, {"capture_min_focus", 55}, {"save_captures", true},
        {"save_events", true}, {"zones", nlohmann::json::array()}});
    settings.update(event_settings_defaults());
}

namespace settings_detail {
inline bool in_range(const nlohmann::json& value, int lo, int hi) {
    return value.is_number_integer() && value.get<double>() >= lo && value.get<double>() <= hi;
}
inline void validate_zones(const nlohmann::json& zones) {
    if (!zones.is_array() || zones.size() > 16)
        throw std::invalid_argument("Use up to 16 zones.");
    std::set<std::string> names;
    for (const auto& area : zones) {
        if (!area.is_object() || !area.contains("name") || !area["name"].is_string() ||
            !area.contains("mode") || (area["mode"] != "include" && area["mode"] != "exclude"))
            throw std::invalid_argument("Each zone needs a name and an include or exclude mode.");
        const auto name = area["name"].get<std::string>();
        if (name.size() > 48 || name.find_first_not_of(' ') == std::string::npos ||
            std::any_of(name.begin(), name.end(), [](unsigned char c){ return c < 32 || c == 127; }) ||
            !names.insert(name).second)
            throw std::invalid_argument("Zone names must be unique and 1 to 48 UTF-8 bytes long.");
        for (const auto* k : {"x", "y", "w", "h"}) {
            if (!area.contains(k) || !area[k].is_number() || !std::isfinite(area[k].get<double>()) ||
                area[k] < 0 || area[k] > 1)
                throw std::invalid_argument("Zone coordinates must be numbers between 0 and 1.");
        }
        if (area["w"] == 0 || area["h"] == 0 ||
            area["x"].get<double>() + area["w"].get<double>() > 1.0000001 ||
            area["y"].get<double>() + area["h"].get<double>() > 1.0000001)
            throw std::invalid_argument("Draw a non-empty zone inside the image.");
        if (area.contains("min_face_pixels") && !in_range(area["min_face_pixels"], 0, 2048))
            throw std::invalid_argument("Zone minimum face size must be 0 to 2048 pixels.");
        if (area.size() != (area.contains("min_face_pixels") ? 7U : 6U))
            throw std::invalid_argument("Unsupported zone property.");
    }
}
} // namespace settings_detail

inline bool apply_v4_setting(nlohmann::json& previous, const nlohmann::json& patch, const std::string& key) {
    const auto& v = patch.at(key);
    bool valid = false;
    if (key == "capture_resolution")
        valid = v == "auto" || v == "3840x2160" || v == "2560x1440" || v == "1920x1080" || v == "1280x720";
    else if (key == "performance_profile")
        valid = v == "eco" || v == "balanced" || v == "performance" || v == "quality" || v == "custom";
    else if (key == "lighting_mode") valid = v == "auto" || v == "day" || v == "ir";
    else if (key == "crop_max_edge") valid = settings_detail::in_range(v, 160, 1280);
    else if (key == "crop_jpeg_quality") valid = settings_detail::in_range(v, 55, 95);
    else if (key == "min_quality_score" || key == "capture_min_focus") valid = settings_detail::in_range(v, 0, 100);
    else if (key == "save_captures" || key == "save_events" || key == "pause_on_motion" ||
             key == "tiling" || key == "camera_overlay") valid = v.is_boolean();
    else if (key == "zones") {
        settings_detail::validate_zones(v);
        valid = true;
    } else if (event_settings_defaults().contains(key)) valid = valid_event_setting(key, v);
    else return false;
    if (!valid) throw std::invalid_argument("Invalid setting: " + key);
    previous[key] = v;
    return true;
}
} // namespace face_lab
