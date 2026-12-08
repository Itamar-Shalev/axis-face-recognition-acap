#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace face_lab {

struct EventConfig {
    bool axis_events = true;
    bool webhook_enabled = false;
    std::string webhook_url;
    std::string webhook_token;
    int webhook_timeout_ms = 3000;
    std::size_t max_queue = 100;
    // Packaged public trust bundle. HTTPS always verifies both chain and host.
    std::string https_ca_bundle = "certs/ca-certificates.crt";
};

// A decision made by the recognition pipeline, after its quality, temporal and
// cooldown gates. Scores are raw model scores, never calibrated probabilities.
struct RecognitionEvent {
    std::string id;
    std::string type;  // "recognized", "unknown", or "test"
    std::string channel = "all";  // "all", "axis", or "webhook"
    std::string timestamp;  // UTC ISO 8601, supplied by the caller.
    std::string person_id;
    std::string person_name;
    std::string capture_id;
    double detection_score = 0.0;
    double similarity = 0.0;
    bool known = false;
};

struct EventDelivery {
    std::string event_id;
    std::string channel;  // "axis" or "webhook". MQTT is camera-managed.
    std::string status;   // "sent", "failed", or "dropped"; never merely queued.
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
