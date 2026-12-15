#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace face_lab {

// Rules are an allowlist. Overlapping matches yield one delivery per channel.
// Time windows and weekday bits use UTC (bit 0 = Sunday). Equal endpoints mean
// the full day. An overnight window belongs to the day on which it starts.
struct EventRule {
    bool enabled = true;
    std::string type = "identity";  // recognized or unknown
    std::string channel = "all";
    std::string person_id, group_id, zone_id;
    int min_quality = 0;
    double min_similarity = 0;
    int min_faces = 0;
    int weekdays = 127;
    int start_minute = 0, end_minute = 0;
    int cooldown_seconds = 0;

    auto fields() const {
        return std::tie(enabled, type, channel, person_id, group_id, zone_id,
                        min_quality, min_similarity, min_faces, weekdays,
                        start_minute, end_minute, cooldown_seconds);
    }
    bool operator==(const EventRule& other) const { return fields() == other.fields(); }
};

struct EventConfig {
    bool axis_events = true;
    bool webhook_enabled = false;
    std::string webhook_url;
    std::string webhook_token;
    int webhook_timeout_ms = 3000;
    std::size_t max_queue = 100;
    // Packaged public trust bundle. HTTPS always verifies both chain and host.
    std::string https_ca_bundle = "certs/ca-certificates.crt";
    int webhook_retries = 0;
    // Additional HTTPS destinations never receive the main endpoint's token.
    std::vector<std::string> webhook_mirrors;
    bool redact_identity = false;
    std::vector<EventRule> rules;
};

// A decision made by the recognition pipeline, after its quality, temporal and
// cooldown gates. Scores are raw model scores, never calibrated probabilities.
struct RecognitionEvent {
    std::string id;
    std::string type;  // recognized, unknown, count, fault, recovered, test
    std::string channel = "all";  // "all", "axis", or "webhook"
    std::string timestamp;  // UTC ISO 8601, supplied by the caller.
    std::string person_id;
    std::string person_name;
    std::string capture_id;
    double detection_score = 0.0;
    double similarity = 0.0;
    bool known = false;
    std::vector<std::string> group_ids;
    int quality = 0;
    int face_count = 0;
    std::string zone_id;
};

struct EventDelivery {
    std::string event_id;
    std::string channel;  // "axis" or "webhook". MQTT is camera-managed.
    std::string status;   // sent, failed, dropped or filtered
    std::string timestamp;
    std::string error;    // Sanitized; no endpoint, token, name, or server body.
    long http_status = 0;
};

struct EventChannelSnapshot {
    bool enabled = false;
    bool ready = false;
    std::uint64_t queued = 0;
    std::uint64_t sent = 0;
    std::uint64_t failed = 0;
    std::uint64_t dropped = 0;
    std::uint64_t filtered = 0;
    std::uint64_t retries = 0;
    std::size_t pending = 0;
    bool in_flight = false;
    std::string last_event_id;
    std::string last_error;
    std::string last_delivery_at;
    long last_http_status = 0;
};

struct EventSnapshot {
    EventChannelSnapshot axis;
    EventChannelSnapshot webhook;
    bool face_present = false;
    std::uint64_t presence_sent = 0;
    std::uint64_t presence_failed = 0;
    // The app observes acceptance by AXIS Event Service, not broker delivery.
    std::string mqtt_status = "camera_managed_unverified";
    std::string mqtt_topic_filter = "axis:CameraApplicationPlatform/FaceRecognitionLab//.";
};

class EventDispatcher {
public:
    using DeliveryCallback = std::function<void(const EventDelivery&)>;

    EventDispatcher();
    ~EventDispatcher();
    EventDispatcher(const EventDispatcher&) = delete;
    EventDispatcher& operator=(const EventDispatcher&) = delete;

    // Invalid configuration leaves the previous configuration intact. Changes
    // cancel pending work for the old destination; an in-flight request may
    // already have reached that destination. Callbacks run outside our locks.
    bool configure(const EventConfig& config, std::string& error);
    bool start(std::string& error);
    void stop();
    void set_delivery_callback(DeliveryCallback callback);

    // Never waits for network I/O. True means at least one channel accepted the
    // event into its bounded queue. A completion callback reports actual sends.
    bool emit(const RecognitionEvent& event);
    // Stateful presence is coalesced and sent independently from webhook I/O.
    void set_presence(bool present);
    EventSnapshot snapshot() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace face_lab
