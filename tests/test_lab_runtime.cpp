// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
// Pure host tests. Synthetic vectors and JPEG marker bytes contain no biometrics.
#include "lab_runtime.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string>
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
    result.face_width = 102;
    result.face_height = 86;
    result.eye_distance = 40;
    result.blur = 120;
    result.embedding = unit(index);
    result.thumbnail = kJpeg;
    return result;
}

std::vector<face_lab::VisibleFace> publish(Fixture& fixture, std::vector<FaceSample> samples) {
    return fixture.runtime->publish_frame(std::move(samples), kJpeg, 1280, 720, 12);
}

std::string capture(Fixture& fixture, FaceSample face = sample()) {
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
        {{"analysis_fps", 0}}, {{"analysis_fps", 16}}, {{"analysis_fps", 2.5}}, {{"analysis_fps", "15"}},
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
}  // namespace

int main() {
    try {
        test_enrollment_backup_and_delete();
        test_fifo_and_retention_independence();
        test_legacy_migration_and_temporal_quality();
        test_settings_atomicity_and_private_data();
        test_performance_settings_and_measurements();
        test_bad_ids_files_and_frame_sequences();
        test_failed_enrollment_commit_leaves_no_orphan_portraits();
        std::cout << "Passed " << checks << " runtime integration checks\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
