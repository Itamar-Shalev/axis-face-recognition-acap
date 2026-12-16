// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
// Pure host tests. Synthetic vectors and JPEG marker bytes contain no biometrics.
#include "lab_runtime.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <sys/stat.h>
#include <unistd.h>

namespace {
namespace fs = std::filesystem;
using face_lab::FaceSample;
using face_lab::HttpRequest;
using face_lab::HttpResponse;
using face_lab::Json;
using face_lab::LabRuntime;
constexpr const char* kModelHash = "0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79";
const std::string kJpeg = std::string("\xff\xd8", 2) + "synthetic-test-reference" + std::string("\xff\xd9", 2);
int checks = 0;

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
    ++checks;
}

struct Fixture {
    fs::path directory;
    face_lab::EventDispatcher events;
    std::unique_ptr<LabRuntime> runtime;

    explicit Fixture(const Json* gallery = nullptr) {
        char location[] = "/tmp/facelab-runtime-XXXXXX";
        const auto made = mkdtemp(location);
        if (!made) throw std::runtime_error("Cannot create runtime test directory");
        directory = made;
        if (gallery) {
            std::ofstream output(directory / "gallery.json");
            output << gallery->dump();
        }
        std::string error;
        if (!events.start(error)) throw std::runtime_error(error);
        runtime = std::make_unique<LabRuntime>(directory.string(), events);
        // These tests exercise storage and profile transactions. Capture
        // policy stability/duplicates have separate deterministic coverage.
        const auto response = runtime->handle({"POST", "settings", {},
            Json{{"capture_confirm_frames", 1}, {"capture_duplicate_seconds", 0}}.dump()});
        if (response.status != 200) throw std::runtime_error(response.body);
    }
    ~Fixture() {
        events.stop();
        runtime.reset();
        std::error_code ignored;
        fs::remove_all(directory, ignored);
    }
    void reopen() {
        runtime.reset();
        std::string error;
        events.start(error);
        runtime = std::make_unique<LabRuntime>(directory.string(), events);
        events.configure(runtime->event_config(), error);
    }
};

HttpResponse request(Fixture& fixture, const std::string& method, const std::string& op,
                     const Json& body = Json::object(),
                     std::map<std::string, std::string> query = {}) {
    query["op"] = op;
    return fixture.runtime->handle({method, op, std::move(query), method == "POST" ? body.dump() : ""});
}

Json json_response(const HttpResponse& response, int expected = 200) {
    require(response.status == expected,
            "Expected status " + std::to_string(expected) + ", got " +
            std::to_string(response.status) + ": " + response.body);
    return Json::parse(response.body);
}

Json state(Fixture& fixture) { return json_response(request(fixture, "GET", "state")); }
Json post(Fixture& fixture, const std::string& operation, const Json& body, int expected = 200) {
    return json_response(request(fixture, "POST", operation, body), expected);
}

std::vector<float> unit(std::size_t index = 0) {
    std::vector<float> embedding(128, 0);
    embedding.at(index) = 1;
    return embedding;
}

FaceSample sample(std::size_t index = 0, float x = .1F, float y = .1F) {
    FaceSample result;
    result.box = {x, y, x + .08F, y + .12F};
    result.detection_score = .98;
    result.face_width = 120;
    result.face_height = 120;
    result.eye_distance = 40;
    result.blur = 120;
    result.focus_score = 90;
    result.embedding = unit(index);
    result.thumbnail = kJpeg;
    return result;
}

std::vector<face_lab::VisibleFace> publish(Fixture& fixture, std::vector<FaceSample> samples) {
    return fixture.runtime->publish_frame(std::move(samples), kJpeg, 1280, 720, 12);
}

std::string capture(Fixture& fixture, FaceSample face = sample()) {
    publish(fixture, {face});
    publish(fixture, {std::move(face)});
    const auto current = state(fixture);
    require(!current.at("captures").empty(), "A face capture must be stored");
    return current.at("captures").front().at("id").get<std::string>();
}

std::string enroll(Fixture& fixture, const std::string& capture_id, const std::string& name) {
    return post(fixture, "enroll", {{"capture_ids", Json::array({capture_id})}, {"name", name}})
        .at("person_id").get<std::string>();
}

Json legacy_gallery(const std::string& name = "Legacy") {
    return {{"schema_version", 1}, {"model_sha256", kModelHash}, {"embedding_dimension", 128},
            {"people", Json::array({{{"name", name}, {"templates", Json::array({unit()})}}})}};
}

std::string file_contents(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void test_enrollment_backup_and_delete() {
    Fixture fixture;
    const auto first = capture(fixture);
    const auto person = enroll(fixture, first, "Itamar");
    const auto second = capture(fixture, sample(0, .6F, .6F));
    post(fixture, "enroll", {{"capture_ids", Json::array({second})}, {"person_id", person}});
    auto current = state(fixture);
    require(current.at("people").size() == 1 && current.at("people")[0].at("templates") == 2,
            "Adding captures to an existing person must append templates");
    require(!current.at("people")[0].contains("reference_images") &&
            !current.at("captures")[0].contains("embedding"), "State must not expose private vectors");
    auto portrait = request(fixture, "GET", "portrait", {}, {{"id", person}});
    require(portrait.status == 200 && portrait.body == kJpeg, "Portrait must preserve the enrolled crop");
    post(fixture, "captures_clear", Json::object());
    require(state(fixture).at("captures").empty(), "Capture history must clear");
    portrait = request(fixture, "GET", "portrait", {}, {{"id", person}});
    require(portrait.status == 200 && portrait.body == kJpeg, "Clearing history must retain enrolled portraits");

    const auto exported_response = request(fixture, "GET", "gallery_export");
    const auto backup = json_response(exported_response);
    require(exported_response.headers.count("Content-Disposition") == 1, "Gallery export must download as an attachment");
    require(backup.at("format") == "face-recognition-lab-backup" && backup.at("images").size() == 2,
            "Backup must include template data and every private reference image");
    Fixture imported;
    post(imported, "gallery_import", {{"gallery", backup}});
    const auto imported_backup = json_response(request(imported, "GET", "gallery_export"));
    require(imported_backup.at("gallery").at("people")[0].at("templates") ==
            backup.at("gallery").at("people")[0].at("templates"), "Imported vectors must be unchanged");
    const auto old_ref = backup.at("gallery").at("people")[0].at("reference_images")[0].get<std::string>();
    const auto new_ref = imported_backup.at("gallery").at("people")[0].at("reference_images")[0].get<std::string>();
    require(old_ref != new_ref, "Import must allocate new portrait IDs before committing");
    require(backup.at("images").at(old_ref) == imported_backup.at("images").at(new_ref),
            "Import must preserve portrait bytes");
    require(request(imported, "GET", "portrait", {}, {{"id", person}}).body == kJpeg,
            "An imported person must have a readable portrait");
    imported.reopen();
    require(state(imported).at("people")[0].at("id") == person, "Person IDs must survive restart");
    require(request(imported, "GET", "portrait", {}, {{"id", person}}).body == kJpeg,
            "Imported portrait must survive restart");

    auto malformed = backup;
    malformed["images"].erase(old_ref);
    post(imported, "gallery_import", {{"gallery", malformed}}, 400);
    require(state(imported).at("people").size() == 1, "Rejected imports must retain the active gallery");
    malformed = backup;
    malformed["images"][old_ref] = "not base64";
    post(imported, "gallery_import", {{"gallery", malformed}}, 400);
    malformed = backup;
    malformed["gallery"]["people"][0]["id"] = "../../private";
    post(imported, "gallery_import", {{"gallery", malformed}}, 400);
    malformed = backup;
    malformed["gallery"]["people"][0]["created_at"] = std::string(65, 'x');
    post(imported, "gallery_import", {{"gallery", malformed}}, 400);
    malformed = backup;
    malformed["gallery"]["people"][0]["created_at"] = "2026-12-09T00:00:00Z\nforged";
    post(imported, "gallery_import", {{"gallery", malformed}}, 400);
    malformed = backup;
    malformed["gallery"]["schema_version"] = 1.5;
    post(imported, "gallery_import", {{"gallery", malformed}}, 400);
    malformed = backup;
    malformed["gallery"]["embedding_dimension"] = 128.5;
    post(imported, "gallery_import", {{"gallery", malformed}}, 400);
    malformed = backup;
    malformed["version"] = 1.5;
    post(imported, "gallery_import", {{"gallery", malformed}}, 400);
    require(request(imported, "GET", "portrait", {}, {{"id", person}}).body == kJpeg,
            "Invalid import data must not remove current portraits");

    post(imported, "person_update", {{"id", person}, {"name", "איתי"}});
    require(state(imported).at("people")[0].at("name") == "איתי", "Rename must preserve valid Hebrew names");
    post(imported, "person_update", {{"id", person}, {"name", "Unknown"}}, 400);
    post(imported, "person_update", {{"id", person}, {"name", "bad\nname"}}, 400);
    post(imported, "person_delete", {{"id", person}});
    require(state(imported).at("people").empty(), "Deleting a person must remove templates");
    require(fs::is_empty(imported.directory / "people"), "Deleting a person must remove its reference images");
    require(request(imported, "GET", "portrait", {}, {{"id", person}}).status == 404,
            "Deleted portraits must no longer be accessible");
}

void test_fifo_and_retention_independence() {
    Fixture fixture;
    post(fixture, "settings", {{"max_captures", 50}, {"retention_days", 1}});
    const auto oldest = capture(fixture);
    const auto person = enroll(fixture, oldest, "Retained person");
    std::vector<FaceSample> samples;
    // Many non-overlapping synthetic tracks stress the FIFO in one host frame.
    for (int i = 0; i < 60; ++i)
        samples.push_back(sample(0, .01F + (i % 10) * .095F, .01F + (i / 10) * .16F));
    publish(fixture, samples);
    publish(fixture, std::move(samples));
    auto current = state(fixture);
    require(current.at("status").at("captures_count") == 50, "Capture count must be bounded by FIFO");
    require(request(fixture, "GET", "capture", {}, {{"id", oldest}}).status == 404,
            "The oldest history capture must expire under FIFO");
    require(request(fixture, "GET", "portrait", {}, {{"id", person}}).body == kJpeg,
            "FIFO must never delete enrolled portraits");
    const auto expired = current.at("captures")[0].at("id").get<std::string>();
    auto metadata = Json::parse(file_contents(fixture.directory / "captures" / (expired + ".json")));
    metadata["created_ms"] = 0;
    { std::ofstream output(fixture.directory / "captures" / (expired + ".json")); output << metadata.dump(); }
    fixture.reopen();
    require(state(fixture).at("status").at("captures_count") == 49, "Retention must prune expired captures after restart");
    require(request(fixture, "GET", "portrait", {}, {{"id", person}}).body == kJpeg,
            "Time retention must preserve enrolled portraits");
}

void test_legacy_migration_and_temporal_quality() {
    const auto legacy = legacy_gallery();
    Fixture fixture(&legacy);
    auto current = state(fixture);
    require(current.at("people").size() == 1 && current.at("people")[0].at("templates") == 1,
            "v0.1 galleries must load without GUI-specific fields");
    const auto id = current.at("people")[0].at("id").get<std::string>();
    require(id.size() == 33 && id.front() == 'p', "Migration must assign a persistent person ID");
    require(current.at("people")[0].at("portrait_url") == "", "Legacy galleries need not contain portraits");
    fixture.reopen();
    require(state(fixture).at("people")[0].at("id") == id, "Migrated IDs must remain stable across restarts");

    auto visible = publish(fixture, {sample()});
    require(visible[0].state == "pending", "Recognition requires consecutive confirmation frames");
    require(state(fixture).at("events").empty(), "Pending recognition must not emit an event");
    visible = publish(fixture, {sample()});
    require(visible[0].state == "recognized" && visible[0].name == "Legacy", "Confirmed match must expose its registered name");
    current = state(fixture);
    require(current.at("events").size() == 1 && current.at("events")[0].at("type") == "recognized",
            "Stable recognition must create one event");
    require(current.at("events")[0].at("delivery").at("axis").at("status") == "sent",
            "Synchronous event delivery callback must safely re-enter the runtime");
    publish(fixture, {sample()});
    require(state(fixture).at("events").size() == 1, "Cooldown must suppress duplicate events");

    auto blurred = sample();
    blurred.blur = 0;
    visible = publish(fixture, {blurred});
    require(visible[0].state == "low_quality", "Blurred faces must be low quality rather than unknown");
    require(state(fixture).at("events").size() == 1, "Poor quality must not emit false unknown events");
    visible = publish(fixture, {sample()});
    require(visible[0].state == "pending", "Low quality must reset the confirmation streak");
    publish(fixture, {});
    visible = publish(fixture, {sample()});
    require(visible[0].state == "pending", "A missed frame must reset confirmation");
    auto weak_detection = sample();
    weak_detection.detection_score = .7;
    visible = publish(fixture, {weak_detection});
    require(visible[0].state == "low_quality", "The current detection threshold must be enforced by runtime");
    auto invalid_vector = sample();
    invalid_vector.embedding[0] = std::numeric_limits<float>::quiet_NaN();
    visible = publish(fixture, {invalid_vector});
    require(visible[0].state == "low_quality", "Invalid embeddings must fail closed");
    visible = publish(fixture, {sample(1, .7F, .7F)});
    require(visible[0].state == "pending", "Unmatched faces also require temporal confirmation");
    visible = publish(fixture, {sample(1, .7F, .7F)});
    require(visible[0].state == "unknown", "Clear consistently unmatched faces must become unknown");
    current = state(fixture);
    require(current.at("events").size() == 2 && current.at("events")[0].at("type") == "unknown",
            "Only confirmed unknowns may create unknown events");
    fixture.runtime->flush();
    fixture.reopen();
    require(state(fixture).at("events").size() == 2, "Flushed event history must survive restart");
    post(fixture, "events_clear", Json::object());
    fixture.reopen();
    require(state(fixture).at("events").empty(), "Cleared events must stay cleared after restart");
}

void test_settings_atomicity_and_private_data() {
    Fixture fixture;
    const auto before = state(fixture).at("settings");
    post(fixture, "settings", {{"match_threshold", .6}, {"retention_days", -1}}, 400);
    require(state(fixture).at("settings") == before, "An invalid patch must not partially change settings");
    const std::string secret = "DO_NOT_LEAK_SECRET_FIXTURE";
    const auto saved = post(fixture, "settings", {{"match_threshold", .6}, {"webhook_enabled", true},
        {"webhook_url", "https://receiver.example/events"}, {"webhook_token", secret}});
    require(saved.dump().find(secret) == std::string::npos && !saved.at("settings").contains("webhook_token"),
            "Save responses must not disclose the integration token");
    require(saved.at("settings").at("webhook_token_set") == true, "UI must know that a token exists");
    require(state(fixture).dump().find(secret) == std::string::npos, "State must not disclose the integration token");
    const auto configured = fixture.runtime->settings();
    post(fixture, "settings", {{"webhook_url", "invalid endpoint"}}, 400);
    require(fixture.runtime->settings() == configured, "Dispatcher validation failure must preserve settings");
    fixture.reopen();
    require(fixture.runtime->event_config().webhook_token == secret, "Private token must survive restart");
    struct stat permissions{};
    require(stat((fixture.directory / "settings.json").c_str(), &permissions) == 0 &&
            (permissions.st_mode & 0777) == 0600, "Private settings must have mode 0600");
    require(stat(fixture.directory.c_str(), &permissions) == 0 && (permissions.st_mode & 0777) == 0700,
            "Private application directory must have mode 0700");

    // Force commit failure after dispatcher configure; both layers must roll back.
    fs::remove(fixture.directory / "settings.json");
    fs::create_directory(fixture.directory / "settings.json");
    post(fixture, "settings", {{"match_threshold", .7}, {"webhook_enabled", false}}, 500);
    require(fixture.runtime->settings() == configured, "Disk failure must retain prior settings in memory");
    require(fixture.events.snapshot().webhook.enabled, "Disk failure must restore prior dispatcher configuration");
}

void test_performance_settings_and_measurements() {
    Fixture fixture;
    auto configured = fixture.runtime->settings();
    require(configured.at("analysis_fps") == 15 && configured.at("cpu_threads") == 4 &&
            configured.at("detector_width") == 640 && configured.at("max_identity_faces") == 5,
            "New installs must use the bounded performance defaults");
    // An old private settings file must merge into new defaults without losing
    // the user's recognition thresholds or requiring gallery migration.
    {
        std::ofstream saved(fixture.directory / "settings.json");
        saved << Json{{"match_threshold", .61}, {"retention_days", 42}}.dump();
    }
    fixture.reopen();
    configured = fixture.runtime->settings();
    require(configured.at("match_threshold") == .61 && configured.at("retention_days") == 42 &&
            configured.at("analysis_fps") == 15 && configured.at("cpu_threads") == 4,
            "Pre-performance settings must load with new defaults and preserve existing values");

    for (const auto& bad : std::vector<Json>{
        {{"analysis_fps", 0}}, {{"analysis_fps", 31}}, {{"analysis_fps", 2.5}}, {{"analysis_fps", "15"}},
        {{"cpu_threads", 0}}, {{"cpu_threads", 5}}, {{"cpu_threads", 1.5}},
        {{"detector_width", 400}}, {{"detector_width", 639}}, {{"detector_width", 480.5}},
        {{"max_identity_faces", 0}}, {{"max_identity_faces", 21}}, {{"max_identity_faces", 1.5}}}) {
        auto patch = bad;
        patch["match_threshold"] = .72;
        post(fixture, "settings", patch, 400);
        require(fixture.runtime->settings() == configured, "An invalid performance field must reject the entire settings patch");
    }
    post(fixture, "settings", {{"analysis_fps", 1}, {"cpu_threads", 1}, {"detector_width", 320}, {"max_identity_faces", 1}});
    require(fixture.runtime->settings().at("analysis_fps") == 1 &&
            fixture.runtime->settings().at("detector_width") == 320, "Lower supported bounds must be live immediately");
    post(fixture, "settings", {{"analysis_fps", 15}, {"cpu_threads", 4}, {"detector_width", 480}, {"max_identity_faces", 20}});
    fixture.reopen();
    configured = fixture.runtime->settings();
    require(configured.at("analysis_fps") == 15 && configured.at("cpu_threads") == 4 &&
            configured.at("detector_width") == 480 && configured.at("max_identity_faces") == 20,
            "Performance settings must survive an application restart");

    face_lab::PerformanceSample measurement;
    measurement.requested_fps = 15;
    measurement.cpu_threads = 2;
    measurement.detector_width = 480;
    measurement.detector_ms = 75.5;
    measurement.recognition_ms = 120.25;
    measurement.preview_ms = 3.25;
    measurement.total_ms = 205.0;
    measurement.skipped_capture_frames = 19;
    publish(fixture, {});
    fixture.runtime->record_performance(measurement);
    const auto current = state(fixture);
    const auto measured = current.at("status").at("performance");
    require(current.at("camera").at("cpu_threads_available").get<unsigned>() >= 1 &&
            current.at("camera").at("cpu_threads_available").get<unsigned>() <= 4,
            "Available CPU threads must expose the hardware-aware safety bound");
    require(measured.at("requested_fps") == 15 && measured.at("cpu_threads") == 2 && measured.at("detector_width") == 480,
            "Status must report actual selected workers and input size independently from requested settings");
    require(measured.at("detector_ms") == 75.5 && measured.at("recognition_ms") == 120.25 &&
            measured.at("preview_ms") == 3.25 && measured.at("total_ms") == 205.0 &&
            current.at("status").at("inference_ms") == 205.0,
            "Stage measurements and total processing time must reach the GUI without invented throughput");
    require(measured.at("skipped_capture_frames") == 19 && measured.at("dlpu_active") == false,
            "CPU status must report frame replacement count and explicitly inactive DLPU");
    post(fixture, "settings", {{"analysis_fps", 10}, {"cpu_threads", 1}});
    require(state(fixture).at("status").at("performance") == measured,
            "Saving settings cannot fabricate a new completed measurement");
}

void test_preview_on_demand() {
    Fixture f;
    post(f, "settings", Json::object(), 400);
    auto issue = [&](const std::string& seq) {
        return request(f, "GET", "frame", {}, {{"seq", seq}});
    };
    auto& runtime = *f.runtime;
    face_lab::PerformanceSample metrics;
    metrics.sparse_nv12 = true; metrics.source_ms = 3; metrics.capture_copy_ms = 2;
    runtime.publish_frame({}, "", 3840, 2160, 10, &metrics);
    auto status = state(f).at("status");
    require(status.at("preview").is_null() && !runtime.preview_requested(), "Polling state should not start the JPEG encoder");
    const auto perf = status.at("performance");
    require(perf.at("sparse_nv12") && !perf.at("preview_encoded") && perf.at("source_ms") == 3 &&
            perf.at("capture_copy_ms") == 2, "Source and parallel copy are reported separately");
    require(issue("2").status == 404 && !runtime.preview_requested(), "Future frame requests must not start encoding");
    require(issue("1").status == 404 && runtime.preview_requested(), "A cold frame request must activate the encoder");
    runtime.publish_frame({sample()}, kJpeg, 3840, 2160, 10);
    require(!runtime.preview_requested(), "Immediate re-encoding must be rate limited");
    runtime.publish_frame({}, "", 3840, 2160, 10);
    const auto live = state(f);
    const auto preview = live.at("status").at("preview");
    require(live.at("status").at("frame_seq") == 3 && preview.at("frame_seq") == 2 &&
            live.at("faces").empty() && preview.at("faces").size() == 1, "The encoded sequence must own its overlay");
    require(issue("2").body == kJpeg && issue("3").status == 404, "Never substitute a nearby frame");
    post(f, "settings", {{"capture_min_focus", 70}});
    require(state(f).at("status").at("preview").is_null() && issue("2").status == 404, "Settings changes clear old overlays");
    runtime.publish_frame({sample()}, kJpeg, 3840, 2160, 10);
    runtime.reload_gallery();
    require(issue("4").status == 404, "Clearing identities must also invalidate cached previews");
    runtime.set_running(false);
    require(!runtime.preview_requested() && issue("4").status == 404 && !runtime.preview_requested(), "Stopping must expire the lease");
    f.reopen();
    require(f.runtime->settings().at("capture_min_focus") == 70, "Focus threshold must survive restart");
}

void test_bad_ids_files_and_frame_sequences() {
    Fixture fixture;
    auto response = request(fixture, "GET", "capture", {}, {{"id", "../../settings.json"}});
    json_response(response, 400);
    json_response(request(fixture, "GET", "portrait", {}, {{"id", "../gallery.json"}}), 400);
    post(fixture, "enroll", {{"name", "Person"}, {"capture_ids", Json::array({"../../settings.json"})}}, 400);
    const auto id = capture(fixture);
    post(fixture, "enroll", {{"name", "Person"}, {"capture_ids", Json::array({id, id})}}, 400);
    post(fixture, "person_delete", {{"id", "../../gallery.json"}}, 404);
    post(fixture, "capture_delete", {{"id", "../../settings.json"}}, 404);

    const auto external = fixture.directory / "external-secret.txt";
    { std::ofstream output(external); output << "SENSITIVE_EXTERNAL_CONTENT"; }
    const auto image = fixture.directory / "captures" / (id + ".jpg");
    fs::remove(image);
    fs::create_symlink(external, image);
    response = request(fixture, "GET", "capture", {}, {{"id", id}});
    json_response(response, 500);
    require(response.body.find("SENSITIVE_EXTERNAL_CONTENT") == std::string::npos,
            "Capture reads must not follow symlinks to unrelated files");
    post(fixture, "capture_delete", {{"id", id}});
    require(file_contents(external) == "SENSITIVE_EXTERNAL_CONTENT", "Deleting a capture must not remove a symlink target");
    auto current = state(fixture);
    require(current.at("faces").empty() || current.at("faces")[0].at("capture_id") == "",
            "Deleting a live capture must clear stale face capture IDs");

    for (int frame = 0; frame < 4; ++frame) publish(fixture, {});
    current = state(fixture);
    const auto sequence = current.at("status").at("frame_seq").get<unsigned long long>();
    require(request(fixture, "GET", "frame", {}, {{"seq", std::to_string(sequence)}}).body == kJpeg,
            "Current frame sequence must return matching JPEG bytes");
    json_response(request(fixture, "GET", "frame", {}, {{"seq", std::to_string(sequence - 3)}}), 404);
    for (const std::string invalid : {"-1", "a", "18446744073709551616", ""})
        json_response(request(fixture, "GET", "frame", {}, {{"seq", invalid}}), 400);
    fixture.runtime->set_running(false);
    require(!state(fixture).at("status").at("running").get<bool>() && !fixture.events.snapshot().face_present,
            "Stopping must clear live status and presence");
}

void test_failed_enrollment_commit_leaves_no_orphan_portraits() {
    Fixture fixture;
    const auto id = capture(fixture);
    fs::remove(fixture.directory / "gallery.json");
    fs::create_directory(fixture.directory / "gallery.json");
    post(fixture, "enroll", {{"name", "Person"}, {"capture_ids", Json::array({id})}}, 500);
    require(state(fixture).at("people").empty(), "Failed enrollment commit must retain the old gallery");
    require(fs::is_empty(fixture.directory / "people"), "Failed enrollment must clean uncommitted portraits");
}

std::string base64(const std::string& input) {
    const char* alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < input.size(); i += 3) {
        const auto a = static_cast<unsigned char>(input[i]);
        const auto b = i + 1 < input.size() ? static_cast<unsigned char>(input[i + 1]) : 0U;
        const auto c = i + 2 < input.size() ? static_cast<unsigned char>(input[i + 2]) : 0U;
        out += alphabet[a >> 2]; out += alphabet[((a & 3U) << 4) | (b >> 4)];
        out += i + 1 < input.size() ? alphabet[((b & 15U) << 2) | (c >> 6)] : '=';
        out += i + 2 < input.size() ? alphabet[c & 63U] : '=';
    }
    return out;
}

void test_profile_upload_groups_and_roundtrip() {
    auto legacy = legacy_gallery("Itamar");
    legacy["people"][0]["templates"] = Json::array({unit(0), unit(1), unit(2)});
    Fixture fixture(&legacy);
    auto person = state(fixture).at("people")[0];
    const auto id = person.at("id").get<std::string>();
    require(person.at("references").size() == 3 && person.at("group_ids").empty(), "Legacy templates need editable reference IDs without fake images or groups");
    for (const auto& ref : person.at("references"))
        require(ref.at("has_image") == false && ref.at("image_url") == "" && ref.at("primary") == false,
                "Legacy reference cards must state that an image is unavailable");
    const auto legacy_ref = person.at("references")[0].at("id").get<std::string>();
    fixture.reopen();
    require(state(fixture).at("people")[0].at("references")[0].at("id") == legacy_ref,
            "Migrated reference identifiers must survive restart");

    const auto employees = post(fixture, "group_save", {{"name", "Employees"}}).at("group_id").get<std::string>();
    const auto authorized = post(fixture, "group_save", {{"name", "Authorized"}}).at("group_id").get<std::string>();
    post(fixture, "group_save", {{"name", "employees"}}, 400);
    post(fixture, "group_save", {{"name", " Bad name"}}, 400);
    post(fixture, "group_save", {{"name", "Bad\nname"}}, 400);
    post(fixture, "group_save", {{"id", "not-an-id"}, {"name", "Missing"}}, 404);
    post(fixture, "person_update", {{"id", id}, {"group_ids", Json::array({employees, authorized})}});
    auto current = state(fixture);
    require(current.at("groups").size() == 2 && current.at("groups")[0].at("member_count") == 1 &&
            current.at("groups")[1].at("member_count") == 1, "A person may belong to multiple groups with accurate counts");
    const auto before_invalid = current.at("people");
    post(fixture, "person_update", {{"id", id}, {"name", "Should not commit"}, {"group_ids", Json::array({employees, employees})}}, 400);
    post(fixture, "person_update", {{"id", id}, {"group_ids", Json::array({"g00000000000000000000000000000000"})}}, 400);
    require(state(fixture).at("people") == before_invalid, "Invalid group edits must not partly rename a person");
    post(fixture, "group_save", {{"id", employees}, {"name", "Staff"}});
    require(state(fixture).at("groups")[0].at("name") == "Staff", "Group rename must retain membership");
    post(fixture, "person_reference_primary", {{"person_id", id}, {"reference_id", legacy_ref}}, 400);

    const auto upload_body = Json{{"person_id", id}, {"image_base64", base64(kJpeg)}};
    post(fixture, "person_upload", upload_body, 503);
    int calls = 0;
    fixture.runtime->set_upload_processor([&](const std::string& bytes, const Json& options) {
        ++calls;
        require(bytes == kJpeg && options.contains("min_blur"), "Upload processor must receive decoded bytes and a settings snapshot");
        require(fixture.runtime->settings() == options, "Upload inference must run outside the state mutex");
        return sample(3);
    });
    const auto uploaded = post(fixture, "person_upload", upload_body);
    const auto first_photo = uploaded.at("reference_id").get<std::string>();
    person = uploaded.at("people")[0];
    require(calls == 1 && person.at("templates") == 4 && person.at("references").size() == 4,
            "Uploading a photo must add a real reference while preserving legacy templates");
    require(person.at("references")[3].at("has_image") == true && person.at("references")[3].at("primary") == true,
            "The uploaded image becomes the visible primary portrait");
    require(person.at("group_ids").size() == 2 && !person.contains("embedding") && !person.contains("reference_images"),
            "Upload responses must preserve membership and omit private vectors");
    require(request(fixture, "GET", "reference", {}, {{"id", first_photo}}).body == kJpeg &&
            request(fixture, "GET", "portrait", {}, {{"id", id}}).body == kJpeg,
            "Both profile and individual reference images must be readable");

    const std::string second_jpeg = std::string("\xff\xd8", 2) + "second-synthetic-portrait" + std::string("\xff\xd9", 2);
    fixture.runtime->set_upload_processor([&](const std::string&, const Json&) {
        auto value = sample(4); value.thumbnail = second_jpeg; return value;
    });
    const auto second_photo = post(fixture, "person_upload", upload_body).at("reference_id").get<std::string>();
    require(request(fixture, "GET", "portrait", {}, {{"id", id}}).body == second_jpeg,
            "A later upload must select its new portrait without replacing older templates");
    post(fixture, "person_reference_primary", {{"person_id", id}, {"reference_id", first_photo}});
    require(request(fixture, "GET", "portrait", {}, {{"id", id}}).body == kJpeg,
            "Selecting a different primary photo must update the profile image");
    post(fixture, "person_reference_delete", {{"person_id", id}, {"reference_id", legacy_ref}});
    auto exported = json_response(request(fixture, "GET", "gallery_export"));
    require(exported.at("gallery").at("people")[0].at("templates")[0] == Json(unit(1)),
            "Removing a legacy reference must remove the corresponding embedding, not a neighboring photo");
    require(exported.at("images").size() == 2 && exported.at("gallery").at("groups").size() == 2,
            "Backup must include every portrait and named group");
    const auto before_ref_count = state(fixture).at("people")[0].at("templates");
    const auto backup_first_image = exported.at("gallery").at("people")[0].at("primary_reference_id").get<std::string>();
    require(backup_first_image == first_photo, "Backup records the explicit primary selection");
    Fixture restored;
    post(restored, "gallery_import", {{"gallery", exported}});
    current = state(restored);
    require(current.at("groups")[0].at("member_count") == 1 && current.at("people")[0].at("group_ids").size() == 2,
            "Restoring a backup must preserve group names and memberships");
    require(current.at("people")[0].at("primary_reference_id") != first_photo &&
            request(restored, "GET", "portrait", {}, {{"id", id}}).body == kJpeg,
            "Import must remap primary references while preserving the selected photograph");
    restored.reopen();
    current = state(restored);
    require(current.at("people")[0].at("templates") == before_ref_count && current.at("groups")[0].at("name") == "Staff",
            "Uploaded references, group edits and photo selection must survive restart");
    post(restored, "group_delete", {{"id", employees}});
    current = state(restored);
    require(current.at("groups").size() == 1 && current.at("people")[0].at("group_ids") == Json::array({authorized}),
            "Deleting a group removes only that membership");
    require(current.at("people")[0].at("templates") == before_ref_count &&
            request(restored, "GET", "portrait", {}, {{"id", id}}).body == kJpeg,
            "Deleting a group must preserve people, templates and photos");

    post(fixture, "person_reference_delete", {{"person_id", id}, {"reference_id", first_photo}});
    require(request(fixture, "GET", "reference", {}, {{"id", first_photo}}).status == 404 &&
            !fs::exists(fixture.directory / "people" / (first_photo + ".jpg")),
            "Deleting a reference must retire its private photo endpoint and file");
    require(request(fixture, "GET", "portrait", {}, {{"id", id}}).body == second_jpeg,
            "Removing the selected primary reference chooses a remaining photographed reference");
    for (;;) {
        person = state(fixture).at("people")[0];
        if (person.at("templates") == 1) break;
        post(fixture, "person_reference_delete", {{"person_id", id}, {"reference_id", person.at("references")[0].at("id")}});
    }
    post(fixture, "person_reference_delete", {{"person_id", id}, {"reference_id", second_photo}}, 422);
    require(state(fixture).at("people")[0].at("templates") == 1, "The final reference is protected from accidental removal");
}

void test_profile_rejections_and_transactionality() {
    const auto legacy = legacy_gallery("Private person");
    Fixture fixture(&legacy);
    const auto id = state(fixture).at("people")[0].at("id").get<std::string>();
    const auto body = Json{{"person_id", id}, {"image_base64", base64(kJpeg)}};
    const auto before = state(fixture).at("people");
    unsigned calls = 0;
    fixture.runtime->set_upload_processor([&](const std::string&, const Json&) { ++calls; return sample(); });
    post(fixture, "person_upload", {{"person_id", id}, {"image_base64", "not-base64"}}, 400);
    post(fixture, "person_upload", {{"person_id", id}, {"image_base64", base64("not a JPEG")}}, 400);
    post(fixture, "person_upload", {{"person_id", id}, {"image_base64", base64(std::string(2 * 1024 * 1024 + 1, 'x'))}}, 400);
    post(fixture, "person_upload", {{"person_id", "../../private"}, {"image_base64", base64(kJpeg)}}, 404);
    require(calls == 0, "Bad upload requests must be rejected before image inference");
    for (const auto& reason : {"no_face", "multiple_faces", "image_blurred", "face_clipped", "invalid_landmarks"}) {
        fixture.runtime->set_upload_processor([&](const std::string&, const Json&) {
            auto value = sample(); value.quality_reasons.push_back(reason); return value;
        });
        const auto failure = post(fixture, "person_upload", body, 422);
        require(failure.at("error") == "photo_quality", "Quality failures must use the actionable photo error");
    }
    for (int variant = 0; variant < 7; ++variant) {
        fixture.runtime->set_upload_processor([&](const std::string&, const Json&) {
            auto value = sample();
            if (variant == 0) value.blur = std::numeric_limits<double>::quiet_NaN();
            if (variant == 1) value.detection_score = .85;
            if (variant == 2) value.eye_distance = 20;
            if (variant == 3) value.face_height = 50;
            if (variant == 4) value.embedding.clear();
            if (variant == 5) value.thumbnail = "invalid JPEG";
            if (variant == 6) value.focus_score = 20;
            return value;
        });
        post(fixture, "person_upload", body, 422);
    }
    fixture.runtime->set_upload_processor([](const std::string&, const Json&) -> FaceSample { throw std::invalid_argument("not an image"); });
    post(fixture, "person_upload", body, 422);
    require(state(fixture).at("people") == before && fs::is_empty(fixture.directory / "people"),
            "Rejected uploads must not change people or leave any persisted photographs");

    fixture.runtime->set_upload_processor([&](const std::string&, const Json&) {
        post(fixture, "person_update", {{"id", id}, {"name", "Edited during upload"}});
        return sample();
    });
    const auto changed = post(fixture, "person_upload", body, 409);
    require(changed.at("error") == "gallery_changed" && state(fixture).at("people")[0].at("templates") == 1,
            "An upload cannot overwrite a gallery changed while inference runs");
    fixture.runtime->set_upload_processor([&](const std::string&, const Json&) {
        post(fixture, "settings", {{"min_blur", 100}});
        return sample();
    });
    require(post(fixture, "person_upload", body, 409).at("error") == "settings_changed",
            "Uploads must not commit decisions made under outdated quality settings");
    fixture.runtime->set_upload_processor([](const std::string&, const Json&) { return sample(); });
    fs::remove(fixture.directory / "gallery.json");
    fs::create_directory(fixture.directory / "gallery.json");
    post(fixture, "person_upload", body, 500);
    require(state(fixture).at("people")[0].at("templates") == 1 && fs::is_empty(fixture.directory / "people"),
            "A failed profile commit must retain the old gallery and remove its staged photo");
}

void test_legacy_reference_suffix_migration() {
    auto gallery = legacy_gallery("Older GUI person");
    auto& person = gallery["people"][0];
    person["templates"] = Json::array({unit(0), unit(1), unit(2)});
    const std::string photo = "r12345678901234567890123456789012";
    person["reference_images"] = Json::array({photo});
    Fixture fixture(&gallery);
    { std::ofstream output(fixture.directory / "people" / (photo + ".jpg"), std::ios::binary); output << kJpeg; }
    auto current = state(fixture).at("people")[0];
    require(current.at("references")[0].at("has_image") == false &&
            current.at("references")[1].at("has_image") == false &&
            current.at("references")[2].at("has_image") == true,
            "Older GUI portraits must map to their corresponding suffix templates");
    post(fixture, "person_reference_delete", {{"person_id", current.at("id")}, {"reference_id", photo}});
    auto backup = json_response(request(fixture, "GET", "gallery_export"));
    require(backup.at("gallery").at("people")[0].at("templates") == Json::array({unit(0), unit(1)}),
            "Deleting an older photo reference removes the mapped biometric template only");
    require(backup.at("images").empty(), "Migrated deleted references must not leave orphan images");
    const auto preserved = state(fixture).at("people");
    auto invalid_backup = backup;
    invalid_backup["gallery"]["people"][0]["references"].erase(0);
    post(fixture, "gallery_import", {{"gallery", invalid_backup}}, 400);
    invalid_backup = backup;
    invalid_backup["gallery"]["people"][0]["references"][1]["id"] = invalid_backup["gallery"]["people"][0]["references"][0]["id"];
    post(fixture, "gallery_import", {{"gallery", invalid_backup}}, 400);
    invalid_backup = backup;
    invalid_backup["gallery"]["people"][0]["group_ids"] = Json::array({"g12345678901234567890123456789012"});
    post(fixture, "gallery_import", {{"gallery", invalid_backup}}, 400);
    invalid_backup = backup;
    for (int i = 0; i < 51; ++i) {
        const auto digits = std::to_string(i);
        invalid_backup["gallery"]["groups"].push_back({{"id", "g" + std::string(32 - digits.size(), '0') + digits},
            {"name", "Group " + digits}});
    }
    post(fixture, "gallery_import", {{"gallery", invalid_backup}}, 400);
    require(state(fixture).at("people") == preserved, "Invalid profile metadata imports must not change the active gallery");
    backup["gallery"]["people"][0]["references"][0]["image_id"] = "../../secret";
    post(fixture, "gallery_import", {{"gallery", backup}}, 400);
}

void test_acceleration_status_and_settings() {
    Fixture fixture;
    auto current = state(fixture);
    require(current.at("settings").at("detector_backend") == "auto", "Upgraded settings default to automatic backend selection");
    require(current.at("status").at("performance").at("dlpu_active") == false, "Configuration alone never claims DLPU activity");
    for (const auto& invalid : Json::array({"gpu", "armnn-cpu-tflite", 1, nullptr, true}))
        post(fixture, "settings", {{"detector_backend", invalid}}, 400);
    post(fixture, "settings", {{"detector_backend", "dlpu"}});
    fixture.reopen();
    require(state(fixture).at("settings").at("detector_backend") == "dlpu", "Backend choice survives restart");
    const auto before = json_response(request(fixture, "GET", "gallery_export"));
    face_lab::AccelerationStatus acceleration;
    acceleration.requested_backend = "dlpu";
    acceleration.state = "loading";
    acceleration.detector_backend = "none";
    acceleration.available = true;
    fixture.runtime->record_acceleration(acceleration);
    publish(fixture, {}); // preview remains available while analysis is paused
    current = state(fixture);
    require(current.at("status").at("running") == false && current.at("status").at("fps") == 0,
            "Required-mode loading cannot be counted as analyzed frames");
    require(current.at("status").at("acceleration").at("state") == "loading", "Compilation state visible through API");
    acceleration.state = "ready";
    acceleration.detector_backend = "a9-dlpu-tflite";
    acceleration.load_ms = 1234;
    acceleration.inference_ms = 12.5;
    fixture.runtime->record_acceleration(acceleration);
    current = state(fixture);
    require(current.at("status").at("performance").at("dlpu_active") == true,
            "A completed DLPU inference is explicitly reported");
    require(current.at("camera").at("backend") == "DLPU + CPU" &&
            current.at("status").at("acceleration").at("recognition_backend") == "opencv-cpu",
            "Detector acceleration never relabels CPU SFace");
    acceleration.state = "fallback"; acceleration.detector_backend = "opencv-cpu";
    acceleration.error = "fixture hardware failure"; acceleration.inference_ms = 0;
    fixture.runtime->record_acceleration(acceleration);
    current = state(fixture);
    require(current.at("status").at("performance").at("dlpu_active") == false &&
            current.at("status").at("acceleration").at("error") == "fixture hardware failure",
            "Fallback reports the actual processor and reason");
    const auto after = json_response(request(fixture, "GET", "gallery_export"));
    require(after.at("gallery") == before.at("gallery") && after.at("images") == before.at("images"),
            "Changing detector status/settings preserves gallery and references");
}

void test_frame_backend_measurement_association() {
    Fixture fixture;
    face_lab::PerformanceSample cpu;
    cpu.detector_backend = "opencv-cpu";
    cpu.detector_ms = 160; cpu.recognition_ms = 80; cpu.total_ms = 245;
    face_lab::AccelerationStatus acceleration;
    acceleration.state = "cpu";
    fixture.runtime->publish_frame({}, kJpeg + "cpu", 1280, 720, cpu.total_ms, &cpu, &acceleration);
    auto current = state(fixture);
    const auto first = current.at("status").at("frame_seq").get<std::uint64_t>();
    require(first == 1 && current.at("status").at("performance").at("frame_seq") == first,
            "A published CPU frame and its performance sample must share one sequence");
    require(current.at("status").at("performance").at("detector_backend") == "opencv-cpu" &&
            current.at("status").at("performance").at("detector_ms") == 160 &&
            current.at("status").at("inference_ms") == 245,
            "A frame must retain the timings and backend that produced it");

    // Compilation/status changes may arrive before another analyzed frame.
    // Preserve the old measurement tag so the client can reject that mismatch.
    acceleration.state = "loading"; acceleration.detector_backend = "none";
    fixture.runtime->record_acceleration(acceleration);
    current = state(fixture);
    require(current.at("status").at("frame_seq") == first &&
            current.at("status").at("performance").at("frame_seq") == first &&
            current.at("status").at("performance").at("detector_backend") == "opencv-cpu" &&
            current.at("status").at("acceleration").at("detector_backend") == "none",
            "Preparing an accelerator cannot relabel an existing CPU frame");
    acceleration.state = "ready"; acceleration.detector_backend = "a9-dlpu-tflite";
    acceleration.inference_ms = 7.25;
    fixture.runtime->record_acceleration(acceleration);
    current = state(fixture);
    require(current.at("status").at("performance").at("detector_backend") !=
            current.at("status").at("acceleration").at("detector_backend") &&
            current.at("status").at("performance").at("detector_ms") == 160,
            "A pre-frame ready notification must leave an identifiable backend transition");

    face_lab::PerformanceSample dlpu = cpu;
    dlpu.detector_backend = "a9-dlpu-tflite";
    dlpu.detector_ms = 12.5; dlpu.total_ms = 97.5;
    fixture.runtime->publish_frame({}, kJpeg + "dlpu", 1280, 720, dlpu.total_ms, &dlpu, &acceleration);
    current = state(fixture);
    const auto second = current.at("status").at("frame_seq").get<std::uint64_t>();
    require(second == first + 1 && current.at("status").at("performance").at("frame_seq") == second &&
            current.at("status").at("performance").at("detector_backend") == "a9-dlpu-tflite" &&
            current.at("status").at("acceleration").at("detector_backend") == "a9-dlpu-tflite",
            "DLPU publication must associate the new frame, backend and measurements together");
    require(current.at("status").at("performance").at("detector_ms") == 12.5 &&
            current.at("status").at("inference_ms") == 97.5 &&
            current.at("status").at("acceleration").at("inference_ms") == 7.25,
            "Detector, full-frame and device-job latency must remain distinct");
    const auto preview = request(fixture, "GET", "frame", {}, {{"seq", std::to_string(second)}});
    require(preview.status == 200 && preview.body == kJpeg + "dlpu",
            "The measured sequence must address the corresponding published image");
    dlpu.total_ms = 99.5;
    fixture.runtime->record_performance(dlpu); // overlay/commit time for this frame
    current = state(fixture);
    require(current.at("status").at("frame_seq") == second &&
            current.at("status").at("performance").at("frame_seq") == second &&
            current.at("status").at("performance").at("total_ms") == 99.5,
            "Updating post-frame overhead must retain the measured frame association");
    publish(fixture, {}); // legacy caller without a new performance sample
    current = state(fixture);
    require(current.at("status").at("frame_seq") == second + 1 &&
            current.at("status").at("performance").at("frame_seq") == second,
            "A frame without new measurements cannot silently inherit a fresh timing tag");

    // Poll while a publisher alternates CPU and DLPU frames. A split update
    // would allow a snapshot to pair one frame's times with another backend.
    Fixture concurrent;
    std::atomic<bool> start{false}, done{false};
    std::exception_ptr publisher_error, reader_error;
    std::thread publisher([&] {
        while (!start.load()) std::this_thread::yield();
        try {
            for (unsigned sequence = 1; sequence <= 128; ++sequence) {
                face_lab::PerformanceSample performance;
                face_lab::AccelerationStatus backend;
                const bool accelerated = sequence % 2 == 0;
                performance.detector_backend = accelerated ? "a9-dlpu-tflite" : "opencv-cpu";
                performance.detector_ms = sequence + 10; performance.total_ms = sequence + 100;
                backend.detector_backend = performance.detector_backend;
                backend.state = accelerated ? "ready" : "cpu";
                concurrent.runtime->publish_frame({}, kJpeg, 1280, 720, performance.total_ms, &performance, &backend);
                std::this_thread::yield();
            }
        } catch (...) { publisher_error = std::current_exception(); }
        done.store(true);
    });
    bool associated = true;
    std::size_t observed = 0;
    start.store(true);
    try {
        bool complete;
        do {
            complete = done.load();
            const auto response = request(concurrent, "GET", "state");
            if (response.status != 200) { associated = false; break; }
            const auto snapshot = Json::parse(response.body);
            const auto& status = snapshot.at("status");
            const auto sequence = status.at("frame_seq").get<std::uint64_t>();
            if (sequence) {
                ++observed;
                const auto backend = sequence % 2 == 0 ? "a9-dlpu-tflite" : "opencv-cpu";
                const auto& performance = status.at("performance");
                associated = associated && performance.at("frame_seq") == sequence &&
                    performance.at("detector_backend") == backend &&
                    status.at("acceleration").at("detector_backend") == backend &&
                    performance.at("detector_ms") == sequence + 10 &&
                    performance.at("total_ms") == sequence + 100 &&
                    status.at("inference_ms") == sequence + 100;
            }
            std::this_thread::yield();
        } while (!complete);
    } catch (...) { reader_error = std::current_exception(); }
    publisher.join();
    if (publisher_error) std::rethrow_exception(publisher_error);
    if (reader_error) std::rethrow_exception(reader_error);
    require(observed > 0 && associated,
            "Concurrent snapshots must never mix a frame sequence, backend or timing sample");
}
void test_v4_profiles_and_merging() {
    Fixture fixture;
    post(fixture, "group_save", {{"name", "Invalid"}, {"color", "#12345Z"}}, 400);
    const auto group = post(fixture, "group_save", {{"name", "Staff"}, {"color", "#0284C7"}}).at("group_id");
    fixture.runtime->set_upload_processor([](const std::string&, const Json&) {
        auto clear = sample(3);
        clear.thumbnail = std::string("\xff\xd8", 2) + std::string(128 * 1024, 'y') + std::string("\xff\xd9", 2);
        return clear;
    });
    const Json upload{{"name", "Synthetic"}, {"image_base64", base64(kJpeg)}, {"group_ids", Json::array({group})},
                      {"valid_from", "2000-02-29"}, {"valid_until", "2099-01-01"}, {"notes", "דוגמה"}};
    const auto created = post(fixture, "person_upload", upload);
    const auto id = created.at("person_id").get<std::string>();
    require(created.at("people")[0].at("active") && created.at("groups")[0].at("color") == "#0284C7",
            "New photo enrollment must honor group color and current validity");
    require(request(fixture, "GET", "portrait", {}, {{"id", id}}).body.size() > 128 * 1024,
            "High resolution crops must survive private storage");
    auto duplicate = upload;
    duplicate["name"] = "Duplicate";
    const auto conflict = post(fixture, "person_upload", duplicate, 409);
    require(conflict.at("person_id") == id && conflict.at("error") == "possible_duplicate" &&
            state(fixture).at("people").size() == 1, "Duplicate warning must not mutate profiles");
    duplicate["allow_duplicate"] = true;
    const auto other = post(fixture, "person_upload", duplicate).at("person_id");
    post(fixture, "person_delete", {{"id", other}});
    post(fixture, "person_update", {{"id", id}, {"valid_until", "2001-02-29"}}, 400);
    post(fixture, "person_update", {{"id", id}, {"valid_until", "1998-01-01"}}, 400);
    post(fixture, "person_update", {{"id", id}, {"notes", std::string(1025, 'x')}}, 400);
    post(fixture, "person_update", {{"id", id}, {"enabled", "false"}}, 400);
    const auto before = state(fixture).at("people");
    post(fixture, "person_update", {{"id", id}, {"enabled", false}});
    publish(fixture, {sample(3)});
    require(publish(fixture, {sample(3)})[0].state == "unknown", "Disabled people must not match");
    post(fixture, "person_update", {{"id", id}, {"enabled", true}, {"valid_until", "2001-01-01"}});
    publish(fixture, {sample(3)});
    require(!state(fixture).at("people")[0].at("active").get<bool>() &&
            publish(fixture, {sample(3)})[0].state == "unknown", "Expired people must not match");
    post(fixture, "person_update", {{"id", id}, {"valid_until", "2099-01-01"}});
    fixture.reopen();
    require(state(fixture).at("people") == before, "Profile metadata must survive a restart");
    const auto backup = json_response(request(fixture, "GET", "gallery_export"));
    auto import = Json{{"gallery", backup}, {"mode", "merge"}, {"dry_run", true}};
    Fixture destination;
    const auto local = post(destination, "group_save", {{"name", "staff"}}).at("group_id");
    const auto preview = post(destination, "gallery_import", import);
    require(preview.at("added") == 1 && preview.at("skipped") == 0 && state(destination).at("people").empty() &&
            fs::is_empty(destination.directory / "people"), "Import previews must not write images or profiles");
    import["dry_run"] = false;
    const auto merged = post(destination, "gallery_import", import);
    require(merged.at("groups").size() == 1 && merged.at("people")[0].at("group_ids")[0] == local &&
            merged.at("people")[0].at("notes") == "דוגמה", "Merge must resolve group names and retain metadata");
    const auto repeated = post(destination, "gallery_import", import);
    require(repeated.at("skipped") == 1 && repeated.at("total") == 1 &&
            repeated.at("people") == merged.at("people"), "Merging twice must not create duplicate profiles");
    import["mode"] = "append";
    post(destination, "gallery_import", import, 400);
}

void test_v4_history_and_privacy() {
    Fixture fixture;
    const auto id = enroll(fixture, capture(fixture), "Synthetic");
    const auto group = post(fixture, "group_save", {{"name", "Employees"}}).at("group_id").get<std::string>();
    post(fixture, "person_update", {{"id", id}, {"group_ids", Json::array({group})}});
    const Json zone{{"name", "Desk"}, {"mode", "include"}, {"x", 0}, {"y", 0}, {"w", .6}, {"h", .8}};
    post(fixture, "settings", {{"analysis_fps", 30}, {"zones", Json::array({zone})},
        {"capture_resolution", "3840x2160"}, {"min_quality_score", 72}});
    auto face = sample();
    face.quality_score = 71;
    require(publish(fixture, {face})[0].state == "low_quality", "Configured quality gate must run before identity");
    face.quality_score = 81;
    face.crop_width = 460; face.crop_height = 580;
    require(publish(fixture, {sample(1, .8F, .8F)}).empty(), "Runtime must reject observations outside the active zone");
    const auto saved = capture(fixture, face);
    auto current = state(fixture);
    const auto& event = current.at("events").front();
    require(event.at("group_ids") == Json::array({group}) && event.at("zone_id") == "Desk" &&
            event.at("quality") == 81 && event.at("face_count") == 1, "Rule inputs must agree with the recognized face");
    const auto day = current.at("captures").front().at("timestamp").get<std::string>().substr(0, 10);
    auto filters = std::map<std::string, std::string>{{"q", "sYnThEtic"}, {"group_id", group}, {"person_id", id},
        {"zone", "Desk"}, {"from", day}, {"to", day}, {"min_quality", "81"}, {"min_similarity", "0.8"},
        {"state", "recognized"}, {"limit", "1"}, {"review", "unreviewed"}};
    auto history = [&] { return json_response(request(fixture, "GET", "history", {}, filters)); };
    const auto results = history();
    require(results.at("total") == 1 && results.at("captures")[0].at("id") == saved &&
            results.at("captures")[0].at("quality").at("crop_width") == 460 &&
            results.dump().find("embedding") == std::string::npos, "History must filter saved metadata without vectors");
    filters["min_quality"] = "82";
    require(history().at("total") == 0, "Minimum quality filter must apply to the selected frame");
    filters["min_quality"] = "80";
    post(fixture, "capture_review", {{"id", saved}, {"review", "wrong"}});
    fixture.reopen();
    require(history().at("total") == 0, "Reviewed items must no longer appear as unreviewed after restart");
    filters["review"] = "wrong";
    require(history().at("total") == 1, "A false match review must survive restart");
    post(fixture, "capture_review", {{"id", saved}, {"review", "invalid"}}, 400);
    for (const auto& bad : std::vector<std::map<std::string, std::string>>{
            {{"min_quality", "-1"}}, {{"limit", "251"}}, {{"offset", "0.2"}}, {{"min_similarity", "NaN"}},
            {{"from", "2025-02-29"}}, {{"group_id", "untrusted"}}})
        json_response(request(fixture, "GET", "history", {}, bad), 400);
    filters = {{"limit", "1"}, {"offset", "1"}};
    require(history().at("total") == 2 && history().at("captures").size() == 1 &&
            history().at("captures").front().at("state") == "unknown", "Pages are newest first with full result count");
    post(fixture, "settings", {{"save_events", false}, {"save_captures", false}});
    current = state(fixture);
    const auto sent = fixture.events.snapshot().axis.sent;
    publish(fixture, {face});
    require(publish(fixture, {face})[0].state == "recognized", "Nonrecording mode still allows live recognition");
    auto stranger = face;
    stranger.embedding = unit(5);
    publish(fixture, {stranger});
    require(publish(fixture, {stranger})[0].state == "unknown" &&
            fixture.events.snapshot().axis.sent == sent + 2, "No-save mode keeps both configured live events active");
    fixture.reopen();
    const auto after = state(fixture);
    require(current.at("captures") == after.at("captures") && current.at("events") == after.at("events"),
            "Nonrecording mode must preserve existing data without saving additional observations");
}

void test_v4_gallery_limits_and_upload_quality() {
    Fixture fixture;
    post(fixture, "settings", {{"min_quality_score", 75}});
    const Json upload{{"name", "Low score"}, {"image_base64", base64(kJpeg)}};
    for (double score : {74., 101., std::numeric_limits<double>::quiet_NaN()}) {
        fixture.runtime->set_upload_processor([score](const std::string&, const Json&) {
            auto value = sample(); value.quality_score = score; return value;
        });
        require(post(fixture, "person_upload", upload, 422).at("error") == "photo_quality",
                "Photo enrollment must independently enforce quality limits");
    }
    require(state(fixture).at("people").empty(), "An invalid first photograph must not create an empty profile");

    // Sparse files exercise combined base64 backup size without allocating a
    // 64 MiB transport body or producing any actual portrait data.
    auto gallery = legacy_gallery();
    gallery["people"].clear();
    for (int i = 0; i < 10; ++i) {
        Json refs = Json::array(), templates = Json::array();
        for (int j = 0; j < 20; ++j) {
            auto number = std::to_string(20 * i + j);
            auto id = "r" + std::string(32 - number.size(), '0') + number;
            refs.push_back(id);
            templates.push_back(unit());
            std::ofstream image(fixture.directory / "people" / (id + ".jpg"), std::ios::binary);
            image.seekp(256 * 1024 - 1);
            image.put('x');
        }
        gallery["people"].push_back({{"name", "Profile " + std::to_string(i)}, {"templates", templates},
                                     {"reference_images", refs}});
    }
    { std::ofstream file(fixture.directory / "gallery.json"); file << gallery.dump(); }
    fixture.reopen();
    const auto current = state(fixture).at("people");
    const auto result = post(fixture, "person_update", {{"id", current[0].at("id")}, {"notes", "Extra"}}, 400);
    require(result.at("message").get<std::string>().find("backup limit") != std::string::npos &&
            state(fixture).at("people") == current, "Oversized base64 backups must not be committed");
}

void test_v4_full_synthetic_gallery() {
    auto gallery = legacy_gallery();
    gallery["people"].clear();
    for (int i = 0; i < 1000; ++i) {
        auto reference = unit(i == 999 ? 0 : 1);
        gallery["people"].push_back({{"name", "Synthetic " + std::to_string(i)},
                                     {"templates", Json::array({reference, reference})}});
    }
    Fixture fixture(&gallery);
    post(fixture, "settings", {{"save_captures", false}, {"save_events", false}});
    const auto start = std::chrono::steady_clock::now();
    constexpr int iterations = 64;
    for (int i = 0; i < iterations; ++i) {
        const auto result = publish(fixture, {sample()});
        if (i) require(result[0].name == "Synthetic 999", "Last profile must be reachable at both gallery limits");
    }
    const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start);
    std::cout << "Synthetic 1,000 people / 2,000 templates, host runtime only: "
              << elapsed.count() / iterations << " ms per frame (one vector, no inference, no storage)\n";
    require(state(fixture).at("people").size() == 1000, "The gallery can list 1,000 profiles");
}

void test_v4_temporal_guards_and_health() {
    auto gallery = legacy_gallery();
    gallery["people"].push_back({{"name", "Similar"}, {"templates", Json::array({unit()})}});
    Fixture ambiguous(&gallery);
    post(ambiguous, "settings", {{"match_margin", 0}});
    for (int i = 0; i < 4; ++i)
        require(publish(ambiguous, {sample()})[0].state == "ambiguous", "Equal matches must remain ambiguous");
    auto snapshot = state(ambiguous);
    require(snapshot.at("captures").empty() && snapshot.at("events").empty() && snapshot.at("faces")[0].at("name") == "",
            "Ambiguity must suppress names, captures and identity events");
    Fixture fixture;
    publish(fixture, {sample()});
    require(publish(fixture, {sample(1)})[0].state == "pending", "A different face in the same box must restart voting");
    face_lab::PerformanceSample perf;
    perf.motion_paused = true;
    perf.capture_request = "3840x2160";
    perf.capture_resolutions = {"3840x2160", "1920x1080"};
    require(fixture.runtime->publish_frame({sample(1)}, kJpeg, 3840, 2160, 7, &perf).empty(),
            "A pan must discard pending observations");
    snapshot = state(fixture);
    require(snapshot.at("camera").at("width") == 3840 &&
            snapshot.at("status").at("performance").at("capture_resolutions").size() == 2,
            "Actual source and capabilities must be exposed separately");
    require(publish(fixture, {sample(1)})[0].state == "pending", "Voting must restart after motion");
    post(fixture, "events_clear", Json::object());
    const auto rules = Json::array({{{"type", "fault"}, {"channel", "axis"}},
        {{"type", "recovered"}, {"channel", "axis"}}, {{"type", "count"}, {"channel", "axis"}}});
    post(fixture, "settings", {{"event_rules", rules}});
    fixture.runtime->set_error("Synthetic fault");
    fixture.runtime->set_error("Repeated fault");
    fixture.runtime->set_error("");
    snapshot = state(fixture);
    require(snapshot.at("events").size() == 2 && snapshot.at("events")[0].at("type") == "recovered" &&
            snapshot.at("events")[1].at("type") == "fault", "Emit only fault and recovery transitions");
    publish(fixture, {sample()});
    require(state(fixture).at("events").size() == 2, "Count changes must be debounced");
    publish(fixture, {sample()});
    snapshot = state(fixture);
    require(snapshot.at("events").front().at("type") == "count" && snapshot.at("events").front().at("face_count") == 1,
            "A persistent count change must emit a count event");
}
}  // namespace

int main() {
    try {
        test_enrollment_backup_and_delete();
        test_fifo_and_retention_independence();
        test_legacy_migration_and_temporal_quality();
        test_settings_atomicity_and_private_data();
        test_performance_settings_and_measurements();
        test_preview_on_demand();
        test_bad_ids_files_and_frame_sequences();
        test_failed_enrollment_commit_leaves_no_orphan_portraits();
        test_profile_upload_groups_and_roundtrip();
        test_profile_rejections_and_transactionality();
        test_legacy_reference_suffix_migration();
        test_acceleration_status_and_settings();
        test_frame_backend_measurement_association();
        test_v4_profiles_and_merging();
        test_v4_history_and_privacy();
        test_v4_temporal_guards_and_health();
        test_v4_gallery_limits_and_upload_quality();
        test_v4_full_synthetic_gallery();
        std::cout << "Passed " << checks << " runtime integration checks\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
