// Host integration fixture. The Python test starts real local HTTP/TLS servers.
#include "event_dispatch.hpp"
#include "event_dispatch_rules.hpp"

#include <chrono>
#include <iostream>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace face_lab;
using namespace std::chrono_literals;

static void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

static RecognitionEvent make_event(const std::string& id) {
    RecognitionEvent event;
    event.id = id;
    event.type = "recognized";
    event.timestamp = "2026-12-09T10:00:00Z";
    event.person_id = "person-1";
    event.person_name = "Test Person";
    event.capture_id = "capture-1";
    event.detection_score = 0.98;
    event.similarity = 0.73;
    event.known = true;
    return event;
}

class Collector {
public:
    void append(const EventDelivery& result) {
        std::lock_guard<std::mutex> guard(mutex_);
        results_.push_back(result);
    }
    EventDelivery await(const std::string& id) {
        for (int attempt = 0; attempt < 800; ++attempt) {
            {
                std::lock_guard<std::mutex> guard(mutex_);
                for (const auto& result : results_) if (result.event_id == id) return result;
            }
            std::this_thread::sleep_for(5ms);
        }
        throw std::runtime_error("Delivery callback timed out.");
    }
private:
    std::mutex mutex_;
    std::vector<EventDelivery> results_;
};

static void test_http(const std::string& base) {
    // Destroy dispatcher before the callback's collector on an early exception.
    Collector results;
    EventDispatcher dispatcher;
    EventConfig config;
    config.axis_events = false;
    config.webhook_enabled = true;
    config.webhook_url = base + "/ok";
    config.webhook_token = "Secret-Bearer-For-Test-Only";
    config.webhook_timeout_ms = 500;
    config.max_queue = 3;
    std::string error;
    EventConfig invalid = config;
    invalid.webhook_url = "file:///etc/passwd";
    check(!dispatcher.configure(invalid, error), "File URL was accepted.");
    invalid = config; invalid.webhook_url = "https://user:password@example.invalid/path";
    check(!dispatcher.configure(invalid, error), "URL credentials were accepted.");
    invalid = config; invalid.webhook_token = "token\r\nX-Injected: yes";
    check(!dispatcher.configure(invalid, error), "Header injection was accepted.");
    invalid = config; invalid.webhook_url = "https://example.invalid/path#fragment";
    check(!dispatcher.configure(invalid, error), "URL fragment was accepted.");
    invalid = config; invalid.max_queue = 1001;
    check(!dispatcher.configure(invalid, error), "Queue bound was not enforced.");
    invalid = config; invalid.webhook_timeout_ms = 0;
    check(!dispatcher.configure(invalid, error), "Unlimited timeout was accepted.");
    check(dispatcher.configure(config, error), "Valid configuration was rejected.");
    dispatcher.set_delivery_callback([&](const EventDelivery& result) { results.append(result); });
    check(dispatcher.start(error), "Dispatcher did not start.");
    check(dispatcher.emit(make_event("event-ok")), "Valid event was rejected.");
    auto result = results.await("event-ok");
    check(result.status == "sent" && result.http_status == 204, "HTTP 204 was not acknowledged.");
    check(result.error.empty(), "Successful transfer retained an error.");

    for (const auto& path : {"error", "redirect", "oversize", "slow"}) {
        config.webhook_url = base + "/" + path;
        check(dispatcher.configure(config, error), "Endpoint configuration failed.");
        const std::string id = std::string("event-") + path;
        check(dispatcher.emit(make_event(id)), "Event was not accepted into the queue.");
        result = results.await(id);
        check(result.status == "failed", "Failed endpoint was marked sent.");
        check(result.error.find("Secret") == std::string::npos, "Error leaked a credential.");
        check(result.error.find("secret-private") == std::string::npos, "Error leaked receiver content.");
        check(result.error.find("http://") == std::string::npos, "Error leaked an endpoint URL.");
        if (std::string(path) == "error") check(result.http_status == 503, "HTTP 503 was not reported.");
        if (std::string(path) == "redirect") check(result.http_status == 302, "Redirect was followed.");
    }
    auto invalid_event = make_event("bad-infinity");
    invalid_event.similarity = std::numeric_limits<double>::infinity();
    check(!dispatcher.emit(invalid_event), "Nonfinite score was accepted.");
    check(results.await("bad-infinity").status == "failed", "Invalid event failure was not reported.");
    auto axis_only = make_event("axis-only"); axis_only.channel = "axis";
    check(!dispatcher.emit(axis_only), "AXIS-only event was routed to webhook.");
    check(dispatcher.snapshot().axis.queued == 0, "Disabled AXIS channel was queued.");

    config.webhook_url = base + "/slow";
    config.webhook_timeout_ms = 2000;
    check(dispatcher.configure(config, error), "Slow endpoint configuration failed.");
    check(dispatcher.emit(make_event("queue-0")), "First queued event was rejected.");
    for (int i = 0; i < 100 && !dispatcher.snapshot().webhook.in_flight; ++i)
        std::this_thread::sleep_for(2ms);
    check(dispatcher.snapshot().webhook.in_flight, "Worker did not start the request.");
    check(dispatcher.emit(make_event("queue-1")), "Queue entry 1 was rejected.");
    check(dispatcher.emit(make_event("queue-2")), "Queue entry 2 was rejected.");
    check(dispatcher.emit(make_event("queue-3")), "Queue entry 3 was rejected.");
    check(!dispatcher.emit(make_event("queue-overflow")), "Overflow was accepted.");
    check(results.await("queue-overflow").status == "dropped", "Overflow was not counted as dropped.");
    check(dispatcher.snapshot().webhook.pending <= 3, "Queue limit was exceeded.");
    config.webhook_url = base + "/ok";
    check(dispatcher.configure(config, error), "Reconfiguration failed.");
    for (const char* id : {"queue-1", "queue-2", "queue-3"})
        check(results.await(id).status == "dropped", "Old-destination queue entry was not cancelled.");
    check(results.await("queue-0").status == "failed", "In-flight cancellation was not reported.");
    check(dispatcher.emit(make_event("after-config")), "New-destination event was rejected.");
    check(results.await("after-config").status == "sent", "New-destination delivery failed.");
    dispatcher.stop();
    const auto stats = dispatcher.snapshot();
    check(!stats.webhook.ready && !stats.webhook.in_flight && stats.webhook.pending == 0,
          "Stop left a pending or ready state.");
    check(stats.webhook.sent == 2, "Incorrect acknowledged count.");
    check(stats.webhook.failed == 6, "Incorrect failure count.");
    check(stats.webhook.dropped == 4, "Incorrect dropped count.");
    std::cout << "HTTP and queue integration checks passed.\n";
}

static void test_rules(const std::string& base) {
    using Json = nlohmann::json;
    const auto defaults = event_settings_defaults();
    for (auto it = defaults.begin(); it != defaults.end(); ++it)
        check(valid_event_setting(it.key(), it.value()), "A routing default is invalid.");
    check(!valid_event_setting("webhook_timeout_ms", 500.25), "Fractional timeout was accepted.");
    check(!valid_event_setting("webhook_retries", 4), "Retry limit was ignored.");
    check(!valid_event_setting("webhook_mirrors", Json::array({"http://example.invalid/"})), "Plain HTTP mirror.");
    check(!valid_event_setting("webhook_mirrors", Json::array({"https://user@a.example"})), "Embedded credentials.");
    check(!valid_event_setting("webhook_mirrors", Json::array({"https://a.example/?token=private"})), "Secret in URL.");
    Json rule{{"type", "recognized"}, {"channel", "webhook"}, {"min_quality", 55},
        {"group_id", "group-a"}, {"person_id", "person-1"}, {"zone_id", "entry"}, {"min_faces", 1},
        {"min_similarity", .65}, {"cooldown_seconds", 30}, {"weekdays", 8}, // Wednesday
        {"start_minute", 600}, {"end_minute", 660}};
    auto invalid = rule;
    invalid["person"] = "typo";
    check(!valid_event_setting("event_rules", Json::array({invalid})), "Unknown condition ignored.");
    invalid = rule;
    invalid["weekdays"] = 4294967297ULL;
    check(!valid_event_setting("event_rules", Json::array({invalid})), "Mask integer overflow.");
    invalid = rule;
    invalid["type"] = "unknown";
    check(!valid_event_setting("event_rules", Json::array({invalid})), "Unknown rule accepted a person.");
    Json settings = defaults;
    settings["event_rules"] = Json::array({rule, rule});
    settings["event_redact_identity"] = true;
    settings["webhook_retries"] = 2;
    check(valid_event_setting("event_rules", settings["event_rules"]), "Rejected valid rules.");
    check(event_rule_enabled(settings, "recognized") && !event_rule_enabled(settings, "fault"), "Rule query failed.");
    EventConfig config;
    apply_event_settings(config, settings);
    config.axis_events = false;
    config.webhook_enabled = true;
    config.webhook_url = base + "/transient";
    Collector results;
    EventDispatcher dispatcher;
    dispatcher.set_delivery_callback([&](const auto& result) { results.append(result); });
    std::string error;
    check(dispatcher.configure(config, error) && dispatcher.start(error), "Cannot start rules test.");
    RecognitionEvent e = make_event("retry");
    e.quality = 55; e.face_count = 1; e.zone_id = "entry"; e.group_ids = {"group-a"};
    EventRule overnight = config.rules.front();
    overnight.start_minute = 1320; overnight.end_minute = 120;
    check(routing::matches(overnight, e, "webhook", 3, 1320), "Overnight start.");
    check(routing::matches(overnight, e, "webhook", 4, 119), "Overnight last minute.");
    check(!routing::matches(overnight, e, "webhook", 4, 120), "Overnight end was inclusive.");
    check(!routing::matches(overnight, e, "webhook", 3, 119), "Wrong day for overnight.");
    const auto filtered = [&](RecognitionEvent rejected, const std::string& id) {
        rejected.id = id;
        check(!dispatcher.emit(rejected), "Rule should have suppressed event.");
        check(results.await(id).status == "filtered", "Suppressed event classified as an error.");
    };
    auto low = e; low.quality = 54; filtered(low, "low");
    auto outside = e; outside.timestamp = "2026-12-09T11:00:00Z"; filtered(outside, "outside");
    auto group = e; group.group_ids.clear(); filtered(group, "group");
    auto zone = e; zone.zone_id = "side"; filtered(zone, "zone");
    auto person = e; person.person_id = "person-2"; filtered(person, "person");
    auto score = e; score.similarity = .64; filtered(score, "score");
    check(dispatcher.emit(e), "Valid event suppressed.");
    check(results.await(e.id).status == "sent", "Recovery after HTTP 503 failed.");
    filtered(e, "cooldown");
    // An unrelated reconfiguration must not reset rule cooldown.
    config.webhook_url = base + "/denied";
    check(dispatcher.configure(config, error), "Change URL failed.");
    filtered(e, "cooldown2");
    e = {}; e.id = "forbidden"; e.type = "test"; e.timestamp = "2026-12-09T10:05:00Z";
    check(dispatcher.emit(e), "Manual test should bypass routing.");
    check(results.await(e.id).http_status == 403, "Receiver rejection was hidden.");
    auto stats = dispatcher.snapshot().webhook;
    check(stats.filtered == 8 && stats.sent == 1 && stats.failed == 1 &&
        stats.retries == 1 && stats.queued == 2, "Unexpected dispatch statistics.");
    config.webhook_token = "fixture";
    config.webhook_url = "http://example.invalid/events";
    check(dispatcher.configure(config, error), "Old setting should still load.");
    e.id = "insecure"; check(dispatcher.emit(e), "Could not test insecure endpoint.");
    check(results.await(e.id).error.find("requires HTTPS") != std::string::npos, "Bearer allowed over HTTP.");
    dispatcher.stop();
}

static void test_tls(const std::string& url, const std::string& ca_path) {
    Collector results;
    EventDispatcher dispatcher;
    EventConfig config;
    config.axis_events = false;
    config.webhook_enabled = true;
    config.webhook_url = url;
    std::string error;
    dispatcher.set_delivery_callback([&](const EventDelivery& result) { results.append(result); });
    check(dispatcher.configure(config, error), "TLS configuration failed.");
    check(dispatcher.start(error), "Dispatcher did not start.");
    const auto run = [&](const char* id) {
        RecognitionEvent event;
        event.id = id; event.type = "test"; event.timestamp = "2026-12-09T10:00:00Z";
        check(dispatcher.emit(event), "TLS event was rejected.");
        return results.await(id);
    };
    check(run("untrusted").status == "failed", "Untrusted certificate was accepted.");
    config.https_ca_bundle = ca_path;
    check(dispatcher.configure(config, error), "CA configuration failed.");
    const auto trusted = run("trusted");
    check(trusted.status == "sent" && trusted.http_status == 204, "Trusted certificate was not accepted.");
    config.webhook_token = "primary-only";
    config.webhook_mirrors = {url + "mirror"};
    check(dispatcher.configure(config, error), "Mirror configuration failed.");
    check(run("mirrored").status == "sent", "Mirror delivery not acknowledged.");
    config.webhook_mirrors = {url + "denied"};
    check(dispatcher.configure(config, error), "Second mirror configuration failed.");
    const auto partial = run("partial");
    check(partial.status == "failed" && partial.error.find("1/2") != std::string::npos,
          "Partial mirror delivery counted as success.");
    config.webhook_mirrors.clear();
    const auto index = config.webhook_url.find("localhost");
    check(index != std::string::npos, "Localhost URL is required for the hostname test.");
    config.webhook_url.replace(index, 9, "127.0.0.1");
    check(dispatcher.configure(config, error), "Hostname-mismatch configuration failed.");
    check(run("wrong-host").status == "failed", "Certificate hostname mismatch was accepted.");
    dispatcher.stop();
    std::cout << "TLS trust and hostname integration checks passed.\n";
}

int main(int argc, char** argv) {
    try {
        check(argc >= 3, "Usage: test_event_dispatch http URL | tls URL CA_FILE");
        if (std::string(argv[1]) == "http") test_http(argv[2]);
        else if (std::string(argv[1]) == "rules") test_rules(argv[2]);
        else {
            check(std::string(argv[1]) == "tls" && argc == 4, "Unknown fixture mode.");
            test_tls(argv[2], argv[3]);
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
