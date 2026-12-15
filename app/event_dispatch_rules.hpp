// SPDX-License-Identifier: MIT
#pragma once

#include "event_dispatch.hpp"
#include "third_party/json.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace face_lab {

inline nlohmann::json event_settings_defaults() {
    return {{"event_rules", nlohmann::json::array()}, {"webhook_retries", 0},
            {"webhook_timeout_ms", 3000}, {"webhook_mirrors", nlohmann::json::array()},
            {"event_redact_identity", false}};
}

inline bool event_rule_enabled(const nlohmann::json& settings, const std::string& type) {
    const auto rules = settings.find("event_rules");
    return rules != settings.end() && std::any_of(rules->begin(), rules->end(), [&](const auto& r) {
        return r.value("enabled", true) && r.value("type", "identity") == type;
    });
}

namespace routing {

inline bool clean(const std::string& text, std::size_t limit) {
    return text.size() <= limit && std::none_of(text.begin(), text.end(),
        [](unsigned char c) { return c < 32 || c == 127; });
}

inline bool valid_rule(const EventRule& r) {
    const bool identity = r.type == "identity" || r.type == "recognized" || r.type == "unknown";
    const bool match = r.type == "recognized";
    return (identity || r.type == "count" || r.type == "fault" || r.type == "recovered") &&
           (r.channel == "all" || r.channel == "axis" || r.channel == "webhook") &&
           clean(r.person_id, 128) && clean(r.group_id, 128) && clean(r.zone_id, 128) &&
           (match || (r.person_id.empty() && r.group_id.empty() && r.min_similarity == 0)) &&
           (identity || (r.zone_id.empty() && r.min_quality == 0)) &&
           (identity || r.type == "count" || r.min_faces == 0) &&
           r.min_quality >= 0 && r.min_quality <= 100 &&
           std::isfinite(r.min_similarity) && r.min_similarity >= 0 && r.min_similarity <= 1 &&
           r.min_faces >= 0 && r.min_faces <= 100 &&
           r.weekdays >= 1 && r.weekdays <= 127 &&
           r.start_minute >= 0 && r.start_minute < 1440 && r.end_minute >= 0 && r.end_minute < 1440 &&
           r.cooldown_seconds >= 0 && r.cooldown_seconds <= 86400;
}

inline bool integer(const nlohmann::json& value, int lo, int hi) {
    return value.is_number_integer() && value >= lo && value <= hi;
}

// Reject unknown keys to prevent misspelled conditions from silently allowing
// exports outside the intended scope. Check bounds before narrowing to int.
inline bool parse_rule(const nlohmann::json& value, EventRule& r) {
    if (!value.is_object() || !value.contains("type") || !value.contains("channel")) return false;
    for (auto it = value.begin(); it != value.end(); ++it) {
        const auto& key = it.key();
        const auto& v = it.value();
        if (key == "enabled" && v.is_boolean()) r.enabled = v;
        else if (key == "type" && v.is_string()) r.type = v;
        else if (key == "channel" && v.is_string()) r.channel = v;
        else if (key == "person_id" && v.is_string()) r.person_id = v;
        else if (key == "group_id" && v.is_string()) r.group_id = v;
        else if (key == "zone_id" && v.is_string()) r.zone_id = v;
        else if (key == "min_quality" && integer(v, 0, 100)) r.min_quality = v;
        else if (key == "min_similarity" && v.is_number()) r.min_similarity = v;
        else if (key == "min_faces" && integer(v, 0, 100)) r.min_faces = v;
        else if (key == "weekdays" && integer(v, 1, 127)) r.weekdays = v;
        else if (key == "start_minute" && integer(v, 0, 1439)) r.start_minute = v;
        else if (key == "end_minute" && integer(v, 0, 1439)) r.end_minute = v;
        else if (key == "cooldown_seconds" && integer(v, 0, 86400)) r.cooldown_seconds = v;
        else return false;
    }
    return valid_rule(r);
}

inline bool matches(const EventRule& r, const RecognitionEvent& e, const std::string& channel,
                    int weekday, int minute) {
    if (!r.enabled || (r.channel != "all" && r.channel != channel) ||
        (r.type != e.type && !(r.type == "identity" && (e.type == "recognized" || e.type == "unknown"))) ||
        (!r.person_id.empty() && e.person_id != r.person_id) ||
        (!r.group_id.empty() && std::find(e.group_ids.begin(), e.group_ids.end(), r.group_id) == e.group_ids.end()) ||
        (!r.zone_id.empty() && e.zone_id != r.zone_id) || e.quality < r.min_quality ||
        (r.min_similarity > 0 && e.similarity < r.min_similarity) || e.face_count < r.min_faces)
        return false;
    if (r.start_minute < r.end_minute) {
        if (minute < r.start_minute || minute >= r.end_minute) return false;
    } else if (r.start_minute > r.end_minute) {
        if (minute < r.end_minute) weekday = (weekday + 6) % 7;
        else if (minute < r.start_minute) return false;
    }
    return (r.weekdays & (1 << weekday)) != 0;
}

}  // namespace routing

inline bool valid_event_setting(const std::string& key, const nlohmann::json& value) {
    if (key == "event_redact_identity") return value.is_boolean();
    if (key == "webhook_retries") return routing::integer(value, 0, 3);
    if (key == "webhook_timeout_ms") return routing::integer(value, 500, 10000);
    if (key == "webhook_mirrors") {
        if (!value.is_array() || value.size() > 2) return false;
        for (const auto& url : value) {
            if (!url.is_string()) return false;
            const auto& text = url.get_ref<const std::string&>();
            if (!routing::clean(text, 2048) || text.size() <= 8 || text.rfind("https://", 0) != 0 ||
                text.find_first_of("@?# ") != std::string::npos) return false;
        }
        return value.size() < 2 || value[0] != value[1];
    }
    if (key != "event_rules" || !value.is_array() || value.size() > 16 || value.dump().size() > 16384)
        return false;
    for (const auto& rule : value) {
        EventRule parsed;
        if (!routing::parse_rule(rule, parsed)) return false;
    }
    return true;
}

inline void apply_event_settings(EventConfig& config, const nlohmann::json& settings) {
    config.webhook_retries = settings.value("webhook_retries", 0);
    config.webhook_timeout_ms = settings.value("webhook_timeout_ms", 3000);
    config.redact_identity = settings.value("event_redact_identity", false);
    config.webhook_mirrors = settings.value("webhook_mirrors", std::vector<std::string>{});
    config.rules.clear();
    if (!settings.contains("event_rules")) return;
    for (const auto& rule : settings.at("event_rules")) {
        EventRule parsed;
        if (!routing::parse_rule(rule, parsed)) throw std::invalid_argument("Invalid event rule.");
        config.rules.push_back(std::move(parsed));
    }
}

}  // namespace face_lab
