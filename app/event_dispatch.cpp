#include "event_dispatch.hpp"
#include "event_dispatch_rules.hpp"

#include "third_party/json.hpp"

#include <curl/curl.h>
#ifndef FACE_LAB_NO_AXEVENT
#include <axsdk/axevent.h>
#include <glib.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <iomanip>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>
#include <unistd.h>

namespace face_lab {
namespace {

using Clock = std::chrono::steady_clock;
constexpr std::size_t kMaxPayload = 16 * 1024;
constexpr std::size_t kMaxResponse = 64 * 1024;
constexpr auto kQueueMaxAge = std::chrono::seconds(60);
constexpr auto kDeclarationWait = std::chrono::seconds(10);

std::string utc_now() {
    const auto now = std::chrono::system_clock::now();
    const auto seconds = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    gmtime_r(&seconds, &tm);
    std::ostringstream text;
    text << std::put_time(&tm, "%Y-%m-%dT%H:%M:%SZ");
    return text.str();
}

bool has_control(const std::string& value) {
    return std::any_of(value.begin(), value.end(), [](unsigned char c) {
        return c < 0x20 || c == 0x7f;
    });
}

CURLcode initialize_curl() {
    static std::once_flag once;
    static CURLcode result = CURLE_FAILED_INIT;
    std::call_once(once, [] { result = curl_global_init(CURL_GLOBAL_DEFAULT); });
    // libcurl is process-wide. Do not clean it up while another component may
    // still be using it; the process releases its global resources on exit.
    return result;
}

bool valid_url(const std::string& value, bool* https, std::string& error, bool* loopback = nullptr) {
    if (value.empty() || value.size() > 2048 || has_control(value)) {
        error = "Webhook URL must contain 1–2048 characters without control characters.";
        return false;
    }
    CURLU* url = curl_url();
    if (!url) {
        error = "Could not initialize the URL parser.";
        return false;
    }
    char* scheme = nullptr;
    char* host = nullptr;
    char* fragment = nullptr;
    const bool parsed = curl_url_set(url, CURLUPART_URL, value.c_str(), CURLU_DISALLOW_USER) == CURLUE_OK;
    const bool got_scheme = parsed && curl_url_get(url, CURLUPART_SCHEME, &scheme, 0) == CURLUE_OK;
    const bool got_host = parsed && curl_url_get(url, CURLUPART_HOST, &host, 0) == CURLUE_OK;
    const bool got_fragment = parsed && curl_url_get(url, CURLUPART_FRAGMENT, &fragment, 0) == CURLUE_OK;
    const std::string protocol = got_scheme ? scheme : "";
    const bool secure = protocol == "https";
    const bool valid = parsed && got_host && host[0] != '\0' &&
                       (secure || protocol == "http") && !got_fragment;
    if (loopback) *loopback = got_host && (std::string(host) == "127.0.0.1" || std::string(host) == "[::1]");
    curl_free(fragment);
    curl_free(host);
    curl_free(scheme);
    curl_url_cleanup(url);
    if (!valid) {
        error = "Use an HTTP or HTTPS webhook URL without embedded credentials or a fragment.";
        return false;
    }
    if (https) *https = secure;
    return true;
}

bool same_webhook(const EventConfig& a, const EventConfig& b) {
    return a.webhook_enabled == b.webhook_enabled && a.webhook_url == b.webhook_url &&
           a.webhook_token == b.webhook_token && a.webhook_timeout_ms == b.webhook_timeout_ms &&
           a.https_ca_bundle == b.https_ca_bundle && a.webhook_retries == b.webhook_retries &&
           a.webhook_mirrors == b.webhook_mirrors;
}

bool serialize_event(const RecognitionEvent& event, bool redact, std::string& body, std::string& error) {
    if (event.id.empty() || event.id.size() > 128 || has_control(event.id) ||
        !std::all_of(event.id.begin(), event.id.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        })) {
        error = "Event ID is missing or invalid.";
        return false;
    }
    if ((event.type != "recognized" && event.type != "unknown" && event.type != "test" &&
         event.type != "count" && event.type != "fault" && event.type != "recovered") ||
        event.quality < 0 || event.quality > 100 || event.face_count < 0 || event.face_count > 4096 ||
        !routing::clean(event.zone_id, 128) || event.group_ids.size() > 64 ||
        !std::all_of(event.group_ids.begin(), event.group_ids.end(), [](const auto& id) {
            return routing::clean(id, 128);
        }) ||
        (event.channel != "all" && event.channel != "axis" && event.channel != "webhook") ||
        event.timestamp.empty() || event.timestamp.size() > 64 || has_control(event.timestamp) ||
        event.person_id.size() > 128 || event.person_name.size() > 256 ||
        event.capture_id.size() > 128 || has_control(event.person_id) ||
        has_control(event.person_name) || has_control(event.capture_id) ||
        !std::isfinite(event.detection_score) || event.detection_score < 0 || event.detection_score > 1 ||
        !std::isfinite(event.similarity) || event.similarity < -1 || event.similarity > 1 ||
        (event.type == "recognized" && (!event.known || event.person_name.empty())) ||
        (event.type != "recognized" && event.known)) {
        error = "Event metadata or model scores are invalid.";
        return false;
    }
    try {
        const nlohmann::json payload = {
            {"schema_version", 1}, {"application", "face_recognition"},
            {"event_id", event.id}, {"type", event.type}, {"timestamp", event.timestamp},
            {"known", event.known},
            {"identity_redacted", redact},
            {"person_id", event.known && !redact ? event.person_id : ""},
            {"person_name", event.known && !redact ? event.person_name : ""},
            {"group_ids", event.known && !redact ? event.group_ids : std::vector<std::string>{}},
            {"capture_id", redact ? "" : event.capture_id},
            {"zone_id", event.zone_id}, {"quality", event.quality}, {"face_count", event.face_count},
            {"detection_score", event.detection_score}, {"similarity", event.similarity},
            {"score_semantics", {{"detection_score", "model_confidence"},
                                  {"similarity", "cosine_similarity"},
                                  {"calibrated_probability", false}}}
        };
        body = payload.dump();
    } catch (const std::exception&) {
        error = "Event metadata must be valid UTF-8.";
        return false;
    }
    if (body.size() > kMaxPayload) {
        error = "Event payload exceeds the size limit.";
        return false;
    }
    return true;
}

}  // namespace

class EventDispatcher::Impl {
public:
    struct Job {
        RecognitionEvent event;
        std::string body;
        Clock::time_point enqueued = Clock::now();
        std::uint64_t generation = 0;
    };

    ~Impl() { stop(); }

    bool configure(const EventConfig& config, std::string& error) {
        error.clear();
        if (config.max_queue < 1 || config.max_queue > 1000 ||
            config.webhook_timeout_ms < 500 || config.webhook_timeout_ms > 10000) {
            error = "Event queue must be 1–1000 entries and webhook timeout 500–10000 ms.";
            return false;
        }
        if (config.webhook_token.size() > 2048 ||
            !std::all_of(config.webhook_token.begin(), config.webhook_token.end(), [](unsigned char c) {
                return c >= 0x21 && c <= 0x7e;
            }) || config.https_ca_bundle.size() > 4096 || has_control(config.https_ca_bundle)) {
            error = "Webhook credential or certificate bundle setting is invalid.";
            return false;
        }
        if (initialize_curl() != CURLE_OK && config.webhook_enabled) {
            error = "libcurl initialization failed.";
            return false;
        }
        if ((config.webhook_enabled || !config.webhook_url.empty()) &&
            !valid_url(config.webhook_url, nullptr, error)) return false;

        if (config.webhook_retries < 0 || config.webhook_retries > 3 ||
            !valid_event_setting("webhook_mirrors", config.webhook_mirrors) ||
            config.rules.size() > 16 || !std::all_of(config.rules.begin(), config.rules.end(), routing::valid_rule)) {
            error = "Invalid event rule, mirror address or retry limit.";
            return false;
        }
        for (const auto& url : config.webhook_mirrors) {
            bool https = false;
            if (!valid_url(url, &https, error) || !https || url == config.webhook_url) {
                error = "Use distinct HTTPS mirror URLs without credentials, query strings or fragments.";
                return false;
            }
        }
        std::vector<std::pair<std::string, Job>> cancelled;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const bool reroute = config.rules != config_.rules || config.redact_identity != config_.redact_identity;
            if (config.rules != config_.rules) cooldowns_ = {};
            if (reroute || !same_webhook(config, config_)) {
                ++webhook_generation_;
                while (!webhook_queue_.empty()) {
                    cancelled.emplace_back("webhook", std::move(webhook_queue_.front()));
                    webhook_queue_.pop_front();
                }
            }
            if (reroute || !config.axis_events) {
                while (!axis_queue_.empty()) {
                    cancelled.emplace_back("axis", std::move(axis_queue_.front()));
                    axis_queue_.pop_front();
                }
            }
            while (webhook_queue_.size() > config.max_queue) {
                cancelled.emplace_back("webhook", std::move(webhook_queue_.back()));
                webhook_queue_.pop_back();
            }
            while (axis_queue_.size() > config.max_queue) {
                cancelled.emplace_back("axis", std::move(axis_queue_.back()));
                axis_queue_.pop_back();
            }
            config_ = config;
            snapshot_.axis.enabled = config.axis_events;
            snapshot_.webhook.enabled = config.webhook_enabled;
            snapshot_.webhook.ready = running_ && config.webhook_enabled && curl_available_;
        }
        webhook_cv_.notify_all();
        native_cv_.notify_all();
        for (const auto& item : cancelled)
            complete(item.second.event.id, item.first, "dropped", "Cancelled after an event configuration change.");
        return true;
    }

    bool start(std::string& error) {
        error.clear();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (running_) return true;
            curl_available_ = initialize_curl() == CURLE_OK;
            stopping_.store(false);
            running_ = true;
            snapshot_.axis.enabled = config_.axis_events;
            snapshot_.webhook.enabled = config_.webhook_enabled;
            snapshot_.webhook.ready = config_.webhook_enabled && curl_available_;
            snapshot_.axis.ready = false;
            snapshot_.axis.in_flight = false;
            snapshot_.webhook.in_flight = false;
        }
        try {
            webhook_thread_ = std::thread([this] { webhook_loop(); });
#ifndef FACE_LAB_NO_AXEVENT
            native_thread_ = std::thread([this] { native_loop(); });
#else
            std::lock_guard<std::mutex> lock(mutex_);
            snapshot_.axis.last_error = "AXIS Event API is unavailable in this host build.";
#endif
        } catch (const std::exception&) {
            stop();
            error = "Could not start event delivery workers.";
            return false;
        }
        return true;
    }

    void stop() {
        std::deque<Job> native_cancelled;
        std::deque<Job> webhook_cancelled;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!running_ && !webhook_thread_.joinable() && !native_thread_.joinable()) return;
            running_ = false;
            stopping_.store(true);
            ++webhook_generation_;
            native_cancelled.swap(axis_queue_);
            webhook_cancelled.swap(webhook_queue_);
        }
        webhook_cv_.notify_all();
        native_cv_.notify_all();
        if (webhook_thread_.joinable()) webhook_thread_.join();
        if (native_thread_.joinable()) native_thread_.join();
        for (const auto& job : native_cancelled)
            complete(job.event.id, "axis", "dropped", "Dispatcher stopped before delivery.");
        for (const auto& job : webhook_cancelled)
            complete(job.event.id, "webhook", "dropped", "Dispatcher stopped before delivery.");
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot_.axis.ready = false;
        snapshot_.webhook.ready = false;
        snapshot_.axis.in_flight = false;
        snapshot_.webhook.in_flight = false;
    }

    void set_callback(DeliveryCallback callback) {
        std::lock_guard<std::mutex> lock(mutex_);
        callback_ = std::move(callback);
    }

    bool emit(const RecognitionEvent& event) {
        std::string body;
        std::string validation;
        std::tm utc{};
        std::istringstream timestamp(event.timestamp);
        timestamp >> std::get_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
        // C++ libraries differ on whether get_time sets tm_wday. Compute it
        // explicitly in UTC and fail closed on invalid schedule timestamps.
        const bool timed = !timestamp.fail() && timestamp.peek() == EOF && timegm(&utc) != -1;
        bool accepted = false;
        std::vector<EventDelivery> rejected;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const bool valid = serialize_event(event, config_.redact_identity, body, validation);
            RecognitionEvent outgoing = event;
            if (config_.redact_identity || !event.known) {
                outgoing.person_id.clear();
                outgoing.person_name.clear();
                outgoing.group_ids.clear();
            }
            if (config_.redact_identity) outgoing.capture_id.clear();
            const auto now = Clock::now();
            const auto add = [&](const char* channel, bool enabled, std::deque<Job>& queue,
                                 EventChannelSnapshot& stats, bool available, std::size_t channel_index) {
                if (!enabled) return;
                std::string message;
                std::string status = "failed";
                std::array<bool, 16> matched{};
                bool allowed = event.type == "test" ||
                    (config_.rules.empty() && (event.type == "recognized" || event.type == "unknown"));
                if (valid && timed && event.type != "test") {
                    for (std::size_t i = 0; i < config_.rules.size(); ++i) {
                        const auto& rule = config_.rules[i];
                        if (now >= cooldowns_[channel_index][i] &&
                            routing::matches(rule, event, channel, utc.tm_wday, utc.tm_hour * 60 + utc.tm_min))
                            matched[i] = allowed = true;
                    }
                }
                if (!valid) message = validation;
                else if (!timed) message = "Event timestamp must be a UTC time.";
                else if (!running_ || stopping_.load()) message = "Event dispatcher is not running.";
                else if (!allowed) status = "filtered";
                else if (!available) message = "Delivery channel is unavailable in this build.";
                else if (queue.size() >= config_.max_queue) {
                    message = "Event queue is full; this event was not queued.";
                    status = "dropped";
                } else {
                    queue.push_back({outgoing, body, now, webhook_generation_.load()});
                    for (std::size_t i = 0; i < config_.rules.size(); ++i) {
                        if (matched[i]) cooldowns_[channel_index][i] =
                            now + std::chrono::seconds(config_.rules[i].cooldown_seconds);
                    }
                    ++stats.queued;
                    accepted = true;
                    return;
                }
                rejected.push_back({event.id, channel, status, "", message, 0});
            };
#ifndef FACE_LAB_NO_AXEVENT
            constexpr bool native_available = true;
#else
            constexpr bool native_available = false;
#endif
            add("axis", config_.axis_events && event.channel != "webhook", axis_queue_, snapshot_.axis, native_available, 0);
            add("webhook", config_.webhook_enabled && event.channel != "axis", webhook_queue_, snapshot_.webhook, curl_available_, 1);
        }
        native_cv_.notify_one();
        webhook_cv_.notify_one();
        for (const auto& item : rejected)
            complete(item.event_id, item.channel, item.status, item.error);
        return accepted;
    }

    void set_presence(bool present) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            snapshot_.face_present = present;
        }
        native_cv_.notify_one();
    }

    EventSnapshot snapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto result = snapshot_;
        result.axis.pending = axis_queue_.size();
        result.webhook.pending = webhook_queue_.size();
        return result;
    }

private:
    void complete(const std::string& id, const std::string& channel, const std::string& status,
                  const std::string& error, long http_status = 0) {
        EventDelivery result{id, channel, status, utc_now(), error, http_status};
        DeliveryCallback callback;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto& stats = channel == "axis" ? snapshot_.axis : snapshot_.webhook;
            if (status == "filtered") ++stats.filtered;
            else {
                if (status == "sent") ++stats.sent;
                else if (status == "dropped") ++stats.dropped;
                else ++stats.failed;
                stats.last_event_id = id;
                stats.last_error = error;
                stats.last_http_status = http_status;
                stats.last_delivery_at = result.timestamp;
            }
            callback = callback_;
        }
        if (callback) {
            try { callback(result); } catch (...) { /* Callers must not terminate a worker. */ }
        }
    }

    struct Transfer {
        Impl* owner;
        std::uint64_t generation;
        std::size_t response_bytes = 0;
        bool response_too_large = false;
    };

    static std::size_t discard_response(char*, std::size_t size, std::size_t count, void* opaque) {
        auto* transfer = static_cast<Transfer*>(opaque);
        if (size != 0 && count > kMaxResponse / size) {
            transfer->response_too_large = true;
            return 0;
        }
        const std::size_t bytes = size * count;
        if (bytes > kMaxResponse - transfer->response_bytes) {
            transfer->response_too_large = true;
            return 0;
        }
        transfer->response_bytes += bytes;
        return bytes;
    }

    static int transfer_progress(void* opaque, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
        const auto* transfer = static_cast<Transfer*>(opaque);
        return transfer->owner->stopping_.load() ||
               transfer->owner->webhook_generation_.load() != transfer->generation ? 1 : 0;
    }

    struct Attempt {
        std::string error;
        long status = 0;
        bool transient = false;
        curl_off_t retry_after = 0;
    };

    Attempt post_once(const Job& job, const EventConfig& config, const std::string& url, bool primary) {
        CURL* curl = curl_easy_init();
        if (!curl) {
            return {"Could not initialize an HTTP transfer."};
        }
        bool secure = false;
        std::string error;
        bool loopback = false;
        if (!valid_url(url, &secure, error, &loopback)) {
            curl_easy_cleanup(curl);
            return {error};
        }
        // Avoid sending a saved secret over plain HTTP, including settings
        // migrated from 0.3.0. An invalid destination must not stop inference.
        if (primary && !config.webhook_token.empty() && !secure && !loopback) {
            curl_easy_cleanup(curl);
            return {"Sending a bearer token to a remote receiver requires HTTPS."};
        }
        std::string trust_bundle;
        if (secure) {
            if (!config.https_ca_bundle.empty() && access(config.https_ca_bundle.c_str(), R_OK) == 0)
                trust_bundle = config.https_ca_bundle;
            else if (access("/etc/ssl/certs/ca-certificates.crt", R_OK) == 0)
                trust_bundle = "/etc/ssl/certs/ca-certificates.crt";
            else {
                curl_easy_cleanup(curl);
                return {"HTTPS trust bundle is unavailable. TLS verification is required."};
            }
        }
        curl_slist* headers = nullptr;
        bool headers_ok = true;
        const auto add_header = [&](const std::string& header) {
            if (!headers_ok) return;
            curl_slist* next = curl_slist_append(headers, header.c_str());
            if (!next) headers_ok = false;
            else headers = next;
        };
        add_header("Content-Type: application/json");
        add_header("Accept: application/json");
        add_header("Expect:");
        add_header("Idempotency-Key: " + job.event.id);
        if (primary && !config.webhook_token.empty()) add_header("Authorization: Bearer " + config.webhook_token);
        Transfer transfer{this, job.generation, 0, false};
        CURLcode options = CURLE_OK;
        const auto set = [&](CURLoption option, auto value) {
            if (options == CURLE_OK) options = curl_easy_setopt(curl, option, value);
        };
        set(CURLOPT_URL, url.c_str());
        set(CURLOPT_PROTOCOLS_STR, "http,https");
        set(CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
        set(CURLOPT_FOLLOWLOCATION, 0L);
        set(CURLOPT_MAXREDIRS, 0L);
        set(CURLOPT_DISALLOW_USERNAME_IN_URL, 1L);
        set(CURLOPT_PROXY, "");  // Explicit app settings, not ambient proxy variables.
        set(CURLOPT_NOSIGNAL, 1L);
        set(CURLOPT_VERBOSE, 0L);
        set(CURLOPT_USERAGENT, "FaceRecognitionLab/0.4.0");
        set(CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(std::min(config.webhook_timeout_ms, 1500)));
        set(CURLOPT_TIMEOUT_MS, static_cast<long>(config.webhook_timeout_ms));
        set(CURLOPT_SSL_VERIFYPEER, 1L);
        set(CURLOPT_SSL_VERIFYHOST, 2L);
        set(CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2));
        if (secure) set(CURLOPT_CAINFO, trust_bundle.c_str());
        set(CURLOPT_HTTPHEADER, headers);
        set(CURLOPT_POSTFIELDS, job.body.c_str());
        set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(job.body.size()));
        set(CURLOPT_WRITEFUNCTION, &discard_response);
        set(CURLOPT_WRITEDATA, &transfer);
        set(CURLOPT_NOPROGRESS, 0L);
        set(CURLOPT_XFERINFOFUNCTION, &transfer_progress);
        set(CURLOPT_XFERINFODATA, &transfer);

        const CURLcode result = headers_ok && options == CURLE_OK ? curl_easy_perform(curl) : CURLE_FAILED_INIT;
        long http_status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_status);
        curl_off_t retry_after = 0;
        curl_easy_getinfo(curl, CURLINFO_RETRY_AFTER, &retry_after);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        if (result == CURLE_OK && http_status >= 200 && http_status < 300) {
            return {"", http_status};
        } else {
            // Never use CURLOPT_ERRORBUFFER, response bodies, or the URL in
            // diagnostics: all may contain credentials or receiver secrets.
            if (result == CURLE_ABORTED_BY_CALLBACK)
                error = "Transfer cancelled after stop or configuration change; receiver delivery is unknown.";
            else if (transfer.response_too_large)
                error = "Webhook response exceeded 64 KiB; receiver delivery is unknown.";
            else if (!headers_ok || options != CURLE_OK)
                error = "Could not apply secure HTTP transfer options.";
            else if (result != CURLE_OK)
                error = std::string("HTTP transport failed: ") + curl_easy_strerror(result);
            else if (http_status >= 300 && http_status < 400)
                error = "HTTP " + std::to_string(http_status) + "; webhook redirects are not followed.";
            else
                error = "Webhook receiver returned HTTP " + std::to_string(http_status) + ".";
            const bool transient = result == CURLE_COULDNT_CONNECT || result == CURLE_COULDNT_RESOLVE_HOST ||
                result == CURLE_OPERATION_TIMEDOUT || result == CURLE_SEND_ERROR || result == CURLE_RECV_ERROR ||
                (result == CURLE_OK && (http_status == 408 || http_status == 429 || http_status == 500 ||
                 http_status == 502 || http_status == 503 || http_status == 504));
            return {error, http_status, transient, retry_after};
        }
    }

    void post_webhook(const Job& job, const EventConfig& config) {
        const auto cancelled = [&] { return stopping_.load() || job.generation != webhook_generation_.load(); };
        const auto expiry = job.enqueued + kQueueMaxAge;
        const auto targets = 1 + config.webhook_mirrors.size();
        std::size_t succeeded = 0;
        Attempt primary, failure;
        for (std::size_t index = 0; index < targets && !cancelled() && Clock::now() < expiry; ++index) {
            const auto& url = index == 0 ? config.webhook_url : config.webhook_mirrors[index - 1];
            Attempt result = post_once(job, config, url, index == 0);
            for (int n = 0; result.transient && n < config.webhook_retries && !cancelled(); ++n) {
                if (result.retry_after > kQueueMaxAge.count()) break;
                const auto delay = std::max(std::chrono::milliseconds(250 << n),
                    std::chrono::milliseconds(1000 * std::max<curl_off_t>(0, result.retry_after)));
                if (Clock::now() + delay >= expiry) break;
                {
                    std::unique_lock<std::mutex> lock(mutex_);
                    if (webhook_cv_.wait_for(lock, delay, cancelled) || Clock::now() >= expiry) break;
                    ++snapshot_.webhook.retries;
                }
                result = post_once(job, config, url, index == 0);
            }
            if (index == 0) primary = result;
            if (result.error.empty()) ++succeeded;
            else if (failure.error.empty()) {
                failure = result;
                if (index) failure.error = "Mirror " + std::to_string(index) + ". " + failure.error;
            }
        }
        if (succeeded == targets) complete(job.event.id, "webhook", "sent", "", primary.status);
        else {
            if (failure.error.empty())
                failure.error = cancelled() ? "Delivery cancelled after configuration change or stop."
                                            : "Delivery expired before all destinations responded.";
            if (targets > 1) failure.error = std::to_string(succeeded) + "/" + std::to_string(targets) +
                " destinations acknowledged. " + failure.error;
            complete(job.event.id, "webhook", "failed", failure.error, failure.status);
        }
    }

    void webhook_loop() {
        while (!stopping_.load()) {
            Job job;
            EventConfig config;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                webhook_cv_.wait(lock, [this] { return stopping_.load() || !webhook_queue_.empty(); });
                if (stopping_.load()) break;
                job = std::move(webhook_queue_.front());
                webhook_queue_.pop_front();
                config = config_;
                snapshot_.webhook.in_flight = true;
            }
            try {
                if (job.generation != webhook_generation_.load() || !config.webhook_enabled)
                    complete(job.event.id, "webhook", "dropped", "Cancelled after an event configuration change.");
                else if (Clock::now() - job.enqueued > kQueueMaxAge)
                    complete(job.event.id, "webhook", "dropped", "Event expired in the delivery queue after 60 seconds.");
                else post_webhook(job, config);
            } catch (const std::exception&) {
                complete(job.event.id, "webhook", "failed", "Unexpected HTTP delivery worker error.");
            }
            std::lock_guard<std::mutex> lock(mutex_);
            snapshot_.webhook.in_flight = false;
        }
    }

#ifndef FACE_LAB_NO_AXEVENT
    enum NativeIndex : std::size_t { Presence, Recognized, Unknown, Details, Count, Fault, Recovered, NativeCount };
    static NativeIndex trigger(const RecognitionEvent& event) {
        if (event.type == "count") return Count;
        if (event.type == "fault") return Fault;
        if (event.type == "recovered") return Recovered;
        return event.known ? Recognized : Unknown;
    }
    struct NativeSlot {
        Impl* owner = nullptr;
        std::size_t index = 0;
        guint declaration = 0;
        bool ready = false;
        bool failed = false;
    };

    static void declaration_complete(guint declaration, gpointer opaque) {
        auto* slot = static_cast<NativeSlot*>(opaque);
        auto* owner = slot->owner;
        {
            std::lock_guard<std::mutex> lock(owner->mutex_);
            slot->declaration = declaration;
            slot->ready = true;
            slot->failed = false;
            owner->snapshot_.axis.ready = std::all_of(owner->native_.begin(), owner->native_.end(),
                                                      [](const NativeSlot& s) { return s.ready; });
            if (owner->snapshot_.axis.ready) owner->snapshot_.axis.last_error.clear();
        }
        owner->native_cv_.notify_one();
    }

    static std::string axis_error(const char* action, const GError* error) {
        return std::string("AXIS event ") + action + " failed" +
               (error ? " (code " + std::to_string(error->code) + ")." : ".");
    }

    bool declare_native(std::size_t index, std::string& failure) {
        static constexpr const char* topics[] = {"FacePresent", "Recognized", "Unknown", "Recognition",
                                                 "FaceCount", "AnalysisFault", "AnalysisRecovered"};
        static constexpr const char* names[] = {"Face present", "Recognized person", "Unknown person", "Recognition details",
                                               "Face count changed", "Analysis fault", "Analysis recovered"};
        auto* set = ax_event_key_value_set_new();
        if (!set) { failure = "AXIS event declaration allocation failed."; return false; }
        GError* error = nullptr;
        bool good = true;
        const auto add = [&](const char* key, const char* ns, const void* value, AXEventValueType type) {
            if (good) good = ax_event_key_value_set_add_key_value(set, key, ns, value, type, &error);
        };
        add("topic0", "tnsaxis", "CameraApplicationPlatform", AX_VALUE_TYPE_STRING);
        add("topic1", "tnsaxis", "FaceRecognitionLab", AX_VALUE_TYPE_STRING);
        add("topic2", "tnsaxis", topics[index], AX_VALUE_TYPE_STRING);
        if (good) good = ax_event_key_value_set_add_nice_names(set, "topic1", "tnsaxis", "Application", "Face Recognition Lab", &error);
        if (good) good = ax_event_key_value_set_add_nice_names(set, "topic2", "tnsaxis", "Event", names[index], &error);
        if (index == Details) {
            const char* strings[] = {"event_id", "type", "timestamp", "person_id", "person_name", "capture_id",
                                     "zone_id", "group_ids"};
            for (const char* key : strings) {
                add(key, nullptr, nullptr, AX_VALUE_TYPE_STRING);
                if (good) good = ax_event_key_value_set_mark_as_data(set, key, nullptr, &error);
            }
            for (const char* key : {"face_count", "quality"}) {
                add(key, nullptr, nullptr, AX_VALUE_TYPE_INT);
                if (good) good = ax_event_key_value_set_mark_as_data(set, key, nullptr, &error);
            }
            add("known", nullptr, nullptr, AX_VALUE_TYPE_BOOL);
            if (good) good = ax_event_key_value_set_mark_as_data(set, "known", nullptr, &error);
            for (const char* key : {"detection_score", "similarity"}) {
                add(key, nullptr, nullptr, AX_VALUE_TYPE_DOUBLE);
                if (good) good = ax_event_key_value_set_mark_as_data(set, key, nullptr, &error);
            }
        } else {
            gboolean initial = FALSE;
            add("active", nullptr, index == Presence ? &initial : nullptr, AX_VALUE_TYPE_BOOL);
            if (good) good = ax_event_key_value_set_mark_as_data(set, "active", nullptr, &error);
        }
        guint declaration = 0;
        if (good) good = ax_event_handler_declare(handler_, set, index != Presence, &declaration,
                                                 &declaration_complete, &native_[index], &error);
        if (!good) failure = axis_error("declaration", error);
        ax_event_key_value_set_free(set);
        g_clear_error(&error);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            native_[index].declaration = declaration;
            native_[index].failed = !good;
        }
        return good;
    }

    bool send_set(std::size_t index, AXEventKeyValueSet* set, const std::string& timestamp, std::string& error_text) {
        guint declaration = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!native_[index].ready) { error_text = "AXIS event declaration is not ready."; return false; }
            declaration = native_[index].declaration;
        }
        GDateTime* timestamp_value = timestamp.empty() ? nullptr : g_date_time_new_from_iso8601(timestamp.c_str(), nullptr);
        AXEvent* event = ax_event_new2(set, timestamp_value);
        if (timestamp_value) g_date_time_unref(timestamp_value);
        if (!event) { error_text = "AXIS event allocation failed."; return false; }
        GError* error = nullptr;
        const bool sent = ax_event_handler_send_event(handler_, declaration, event, &error);
        if (!sent) error_text = axis_error("send", error);
        g_clear_error(&error);
        ax_event_free(event);
        return sent;
    }

    bool send_boolean(std::size_t index, bool value, const std::string& timestamp, std::string& error_text) {
        auto* set = ax_event_key_value_set_new();
        if (!set) { error_text = "AXIS event allocation failed."; return false; }
        gboolean active = value;
        GError* error = nullptr;
        const bool added = ax_event_key_value_set_add_key_value(set, "active", nullptr, &active, AX_VALUE_TYPE_BOOL, &error);
        bool sent = false;
        if (added) sent = send_set(index, set, timestamp, error_text);
        else error_text = axis_error("payload", error);
        g_clear_error(&error);
        ax_event_key_value_set_free(set);
        return sent;
    }

    bool send_details(const RecognitionEvent& event, std::string& error_text) {
        auto* set = ax_event_key_value_set_new();
        if (!set) { error_text = "AXIS event allocation failed."; return false; }
        GError* error = nullptr;
        bool good = true;
        const auto add = [&](const char* key, const void* value, AXEventValueType type) {
            if (good) good = ax_event_key_value_set_add_key_value(set, key, nullptr, value, type, &error);
        };
        add("event_id", event.id.c_str(), AX_VALUE_TYPE_STRING);
        add("type", event.type.c_str(), AX_VALUE_TYPE_STRING);
        add("timestamp", event.timestamp.c_str(), AX_VALUE_TYPE_STRING);
        add("person_id", event.known ? event.person_id.c_str() : "", AX_VALUE_TYPE_STRING);
        add("person_name", event.known ? event.person_name.c_str() : "", AX_VALUE_TYPE_STRING);
        add("capture_id", event.capture_id.c_str(), AX_VALUE_TYPE_STRING);
        const auto groups = nlohmann::json(event.group_ids).dump();
        add("group_ids", groups.c_str(), AX_VALUE_TYPE_STRING);
        add("zone_id", event.zone_id.c_str(), AX_VALUE_TYPE_STRING);
        add("quality", &event.quality, AX_VALUE_TYPE_INT);
        add("face_count", &event.face_count, AX_VALUE_TYPE_INT);
        gboolean known = event.known;
        add("known", &known, AX_VALUE_TYPE_BOOL);
        add("detection_score", &event.detection_score, AX_VALUE_TYPE_DOUBLE);
        add("similarity", &event.similarity, AX_VALUE_TYPE_DOUBLE);
        bool sent = false;
        if (good) sent = send_set(Details, set, event.timestamp, error_text);
        else error_text = axis_error("payload", error);
        g_clear_error(&error);
        ax_event_key_value_set_free(set);
        return sent;
    }

    void update_presence(bool force_false = false) {
        bool desired = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!native_[Presence].ready) return;
            desired = !force_false && config_.axis_events && snapshot_.face_present;
        }
        if (presence_initialized_ && desired == presence_value_) return;
        // A broken event service should not be hammered on every video frame.
        if (!force_false && Clock::now() < presence_retry_) return;
        std::string error;
        const bool sent = send_boolean(Presence, desired, "", error);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (sent) ++snapshot_.presence_sent;
            else { ++snapshot_.presence_failed; snapshot_.axis.last_error = error; }
        }
        if (sent) { presence_initialized_ = true; presence_value_ = desired; }
        else presence_retry_ = Clock::now() + std::chrono::seconds(1);
    }

    bool native_job_ready(const Job& job) const {
        if (!native_[Details].ready) return false;
        if (job.event.type == "test") return true;
        return native_[trigger(job.event)].ready;
    }

    bool native_job_failed(const Job& job) const {
        if (native_[Details].failed) return true;
        return job.event.type != "test" && native_[trigger(job.event)].failed;
    }

    void process_native_jobs() {
        for (int count = 0; count < 8 && !stopping_.load(); ++count) {
            Job job;
            bool enabled = false;
            bool ready = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (axis_queue_.empty()) return;
                ready = native_job_ready(axis_queue_.front());
                if (!ready && !native_job_failed(axis_queue_.front()) &&
                    Clock::now() - axis_queue_.front().enqueued < kDeclarationWait) return;
                job = std::move(axis_queue_.front());
                axis_queue_.pop_front();
                enabled = config_.axis_events;
                snapshot_.axis.in_flight = true;
            }
            if (!enabled) complete(job.event.id, "axis", "dropped", "AXIS event output was disabled.");
            else if (!ready) complete(job.event.id, "axis", "failed", "AXIS event declarations are not ready; no complete event was sent.");
            else if (Clock::now() - job.enqueued > kQueueMaxAge)
                complete(job.event.id, "axis", "dropped", "Event expired in the delivery queue after 60 seconds.");
            else {
                std::string error;
                bool sent = true;
                if (job.event.type != "test")
                    sent = send_boolean(trigger(job.event), true, job.event.timestamp, error);
                // A rich metadata event feeds MQTT subscribers; it deliberately
                // has multiple data keys and is not the boolean Rules trigger.
                const bool details_sent = send_details(job.event, error);
                if (sent && details_sent) complete(job.event.id, "axis", "sent", "");
                else complete(job.event.id, "axis", "failed", error + " One native event may have been accepted.");
            }
            std::lock_guard<std::mutex> lock(mutex_);
            snapshot_.axis.in_flight = false;
        }
    }

    void native_loop() {
        const auto declaration_started = Clock::now();
        presence_initialized_ = false;
        presence_value_ = false;
        presence_retry_ = {};
        handler_ = ax_event_handler_new();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            for (std::size_t index = 0; index < native_.size(); ++index)
                native_[index] = NativeSlot{this, index, 0, false, handler_ == nullptr};
            if (!handler_) snapshot_.axis.last_error = "Could not initialize AXIS Event Service.";
        }
        if (handler_) {
            for (std::size_t index = 0; index < native_.size(); ++index) {
                std::string error;
                if (!declare_native(index, error)) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    snapshot_.axis.last_error = error;
                }
            }
        }
        // AXEvent completion callbacks are driven by GLib's default context.
        // Keep this independent of the HTTP worker and the video pipeline.
        while (!stopping_.load()) {
            for (int count = 0; count < 32 && g_main_context_pending(nullptr); ++count)
                g_main_context_iteration(nullptr, FALSE);
            if (Clock::now() - declaration_started >= kDeclarationWait) {
                std::lock_guard<std::mutex> lock(mutex_);
                for (auto& slot : native_) {
                    if (!slot.ready && !slot.failed) {
                        slot.failed = true;
                        snapshot_.axis.last_error = "AXIS event registration timed out; restart the application to retry.";
                    }
                }
            }
            if (handler_) update_presence();
            process_native_jobs();
            std::unique_lock<std::mutex> lock(mutex_);
            native_cv_.wait_for(lock, std::chrono::milliseconds(50));
        }
        if (handler_) {
            update_presence(true);
            // free() undeclares all events and cancels pending callbacks.
            ax_event_handler_free(handler_);
            handler_ = nullptr;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot_.axis.ready = false;
        snapshot_.axis.in_flight = false;
    }

    AXEventHandler* handler_ = nullptr;
    std::array<NativeSlot, NativeCount> native_{};
    bool presence_initialized_ = false;
    bool presence_value_ = false;
    Clock::time_point presence_retry_{};
#endif

    mutable std::mutex mutex_;
    std::condition_variable webhook_cv_;
    std::condition_variable native_cv_;
    std::thread webhook_thread_;
    std::thread native_thread_;
    std::deque<Job> webhook_queue_;
    std::deque<Job> axis_queue_;
    // One deadline per channel and rule, independent of gallery size.
    std::array<std::array<Clock::time_point, 16>, 2> cooldowns_{};
    EventConfig config_;
    EventSnapshot snapshot_;
    DeliveryCallback callback_;
    bool running_ = false;
    bool curl_available_ = false;
    std::atomic<bool> stopping_{false};
    std::atomic<std::uint64_t> webhook_generation_{0};
};

EventDispatcher::EventDispatcher() : impl_(std::make_unique<Impl>()) {}
EventDispatcher::~EventDispatcher() = default;
bool EventDispatcher::configure(const EventConfig& config, std::string& error) { return impl_->configure(config, error); }
bool EventDispatcher::start(std::string& error) { return impl_->start(error); }
void EventDispatcher::stop() { impl_->stop(); }
void EventDispatcher::set_delivery_callback(DeliveryCallback callback) { impl_->set_callback(std::move(callback)); }
bool EventDispatcher::emit(const RecognitionEvent& event) { return impl_->emit(event); }
void EventDispatcher::set_presence(bool present) { impl_->set_presence(present); }
EventSnapshot EventDispatcher::snapshot() const { return impl_->snapshot(); }

}  // namespace face_lab
