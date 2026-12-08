// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
// Test-only EventDispatcher. It performs no network I/O and no AXIS API calls.
// Synchronous delivery callbacks deliberately exercise runtime lock re-entry.
#include "event_dispatch.hpp"

#include <mutex>
#include <utility>
#include <vector>

namespace face_lab {
class EventDispatcher::Impl {
public:
    mutable std::mutex mutex;
    EventConfig config;
    EventSnapshot state;
    DeliveryCallback callback;
    bool active = false;
};

EventDispatcher::EventDispatcher() : impl_(std::make_unique<Impl>()) {}
EventDispatcher::~EventDispatcher() { stop(); }

bool EventDispatcher::configure(const EventConfig& config, std::string& error) {
    error.clear();
    if (config.webhook_enabled && config.webhook_url.rfind("https://", 0) != 0 &&
        config.webhook_url.rfind("http://", 0) != 0) {
        error = "Webhook URL must use HTTP or HTTPS.";
        return false;
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->config = config;
    impl_->state.axis.enabled = config.axis_events;
    impl_->state.axis.ready = config.axis_events && impl_->active;
    impl_->state.webhook.enabled = config.webhook_enabled;
    impl_->state.webhook.ready = config.webhook_enabled && impl_->active;
    return true;
}

bool EventDispatcher::start(std::string& error) {
    error.clear();
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->active = true;
    impl_->state.axis.enabled = impl_->config.axis_events;
    impl_->state.axis.ready = impl_->config.axis_events;
    impl_->state.webhook.enabled = impl_->config.webhook_enabled;
    impl_->state.webhook.ready = impl_->config.webhook_enabled;
    return true;
}

void EventDispatcher::stop() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->active = false;
    impl_->state.axis.ready = false;
    impl_->state.webhook.ready = false;
}

void EventDispatcher::set_delivery_callback(DeliveryCallback callback) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->callback = std::move(callback);
}

bool EventDispatcher::emit(const RecognitionEvent& event) {
    std::vector<EventDelivery> deliveries;
    DeliveryCallback callback;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (!impl_->active) return false;
        auto deliver = [&](const std::string& name, EventChannelSnapshot& channel) {
            if (!channel.enabled || (event.channel != "all" && event.channel != name)) return;
            ++channel.queued;
            ++channel.sent;
            channel.last_event_id = event.id;
            channel.last_delivery_at = event.timestamp;
            channel.last_http_status = name == "webhook" ? 200 : 0;
            deliveries.push_back({event.id, name, "sent", event.timestamp, "", channel.last_http_status});
        };
        deliver("axis", impl_->state.axis);
        deliver("webhook", impl_->state.webhook);
        callback = impl_->callback;
    }
    if (callback) for (const auto& delivery : deliveries) callback(delivery);
    return !deliveries.empty();
}

void EventDispatcher::set_presence(bool present) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->state.face_present != present) ++impl_->state.presence_sent;
    impl_->state.face_present = present;
}

EventSnapshot EventDispatcher::snapshot() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->state;
}
}  // namespace face_lab
