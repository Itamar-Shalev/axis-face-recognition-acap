// Host integration fixture. The Python test starts real local HTTP/TLS servers.
#include "event_dispatch.hpp"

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
