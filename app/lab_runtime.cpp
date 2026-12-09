// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "lab_runtime.hpp"
#include "identity_decision.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <ctime>
#include <deque>
#include <fcntl.h>
#include <filesystem>
#include <iomanip>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

namespace face_lab {
namespace {
namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
constexpr std::uint64_t MiB = 1024U * 1024U;
constexpr const char* ModelHash = "0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79";
constexpr std::size_t Dimension = 128, MaxPeople = 100, MaxTemplates = 500;
constexpr std::size_t MaxJpeg = 32768;

class RequestError : public std::runtime_error {
public:
    RequestError(int status, std::string code, const std::string& message)
        : std::runtime_error(message), status(status), code(std::move(code)) {}
    int status;
    std::string code;
};
[[noreturn]] void invalid(const std::string& message) {
    throw RequestError(400, "invalid_request", message);
}
std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}
std::string iso_time(std::int64_t ms = now_ms()) {
    const std::time_t t = static_cast<std::time_t>(ms / 1000);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char output[32]{};
    std::strftime(output, sizeof(output), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return output;
}
std::string new_id(char prefix) {
    static std::atomic<std::uint64_t> sequence{0};
    static const std::uint64_t random_seed = [] {
        std::random_device source;
        return (static_cast<std::uint64_t>(source()) << 32U) ^ source();
    }();
    std::ostringstream out;
    out << prefix << std::hex << std::setfill('0') << std::setw(16)
        << (random_seed ^ static_cast<std::uint64_t>(now_ms()))
        << std::setw(16) << ++sequence;
    return out.str();
}
bool valid_id(const std::string& value, char prefix = 0) {
    return value.size() == 33 && (!prefix || value[0] == prefix) &&
        std::all_of(value.begin() + 1, value.end(), [](unsigned char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
}
std::string text_field(const Json& object, const char* field, std::size_t limit = 256) {
    if (!object.contains(field) || !object.at(field).is_string())
        invalid(std::string(field) + " must be text.");
    const auto value = object.at(field).get<std::string>();
    if (value.size() > limit || value.find('\0') != std::string::npos)
        invalid(std::string(field) + " is too long or contains invalid characters.");
    return value;
}
std::string name_field(const Json& object) {
    const auto name = text_field(object, "name", 96);
    if (name.empty() || name.front() == ' ' || name.back() == ' ')
        invalid("Use a nonempty name without leading or trailing spaces.");
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : static_cast<char>(c);
    });
    if (lower == "unknown") invalid("Unknown is reserved for unmatched faces.");
    // nlohmann checks UTF-8 on serialization. Reject controls and bidi format
    // marks as well, so names cannot forge logs or reorder interface labels.
    for (std::size_t i = 0; i < name.size();) {
        auto c = static_cast<unsigned char>(name[i++]);
        std::uint32_t code = c;
        int count = 0;
        if (c >= 0xc2 && c <= 0xdf) { code = c & 31U; count = 1; }
        else if (c >= 0xe0 && c <= 0xef) { code = c & 15U; count = 2; }
        else if (c >= 0xf0 && c <= 0xf4) { code = c & 7U; count = 3; }
        else if (c >= 0x80) invalid("Name is not valid UTF-8.");
        const auto minimum = count == 1 ? 0x80U : count == 2 ? 0x800U : count == 3 ? 0x10000U : 0U;
        for (int n = 0; n < count; ++n) {
            if (i == name.size()) invalid("Name is not valid UTF-8.");
            const auto next = static_cast<unsigned char>(name[i++]);
            if ((next & 0xc0U) != 0x80U) invalid("Name is not valid UTF-8.");
            code = (code << 6U) | (next & 63U);
        }
        if (code < minimum || code > 0x10ffffU || (code >= 0xd800 && code <= 0xdfff) ||
            code < 0x20 || (code >= 0x7f && code <= 0x9f) ||
            (code >= 0x200b && code <= 0x200f) || (code >= 0x2028 && code <= 0x202e) ||
            (code >= 0x2060 && code <= 0x206f) || code == 0xfeff)
            invalid("Names cannot contain control or formatting characters.");
    }
    return name;
}
void private_directory(const fs::path& path) {
    fs::create_directories(path);
    if (!fs::is_directory(path)) throw std::runtime_error("Private data directory is unavailable");
    if (chmod(path.c_str(), 0700) != 0) throw std::runtime_error("Cannot protect private data directory");
}
std::string read_file(const fs::path& path, std::size_t limit) {
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) throw std::runtime_error("Private file cannot be opened");
    struct stat info{};
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        static_cast<std::uint64_t>(info.st_size) > limit) {
        close(fd); throw std::runtime_error("Private file has invalid size or type");
    }
    std::string value(static_cast<std::size_t>(info.st_size), '\0');
    std::size_t offset = 0;
    while (offset < value.size()) {
        const auto n = read(fd, value.data() + offset, value.size() - offset);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); throw std::runtime_error("Private file read failed"); }
        offset += static_cast<std::size_t>(n);
    }
    close(fd);
    return value;
}
void atomic_file(const fs::path& path, const std::string& value) {
    const auto temporary = path.parent_path() / (".tmp-" + new_id('f'));
    int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) throw std::runtime_error("Cannot create private data file");
    try {
        std::size_t offset = 0;
        while (offset < value.size()) {
            const auto n = write(fd, value.data() + offset, value.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("Private data write failed (check free storage)");
            offset += static_cast<std::size_t>(n);
        }
        if (fsync(fd) != 0) throw std::runtime_error("Cannot synchronize private data");
        close(fd); fd = -1;
        if (rename(temporary.c_str(), path.c_str()) != 0)
            throw std::runtime_error("Cannot commit private data");
        const int parent = open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (parent >= 0) { fsync(parent); close(parent); }
    } catch (...) {
        if (fd >= 0) close(fd);
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw;
    }
}
void remove_file(const fs::path& path) {
    std::error_code ignored;
    fs::remove(path, ignored);
}
std::string encode64(const std::string& input) {
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    output.reserve((input.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < input.size(); i += 3) {
        const auto a = static_cast<unsigned char>(input[i]);
        const auto b = i + 1 < input.size() ? static_cast<unsigned char>(input[i + 1]) : 0U;
        const auto c = i + 2 < input.size() ? static_cast<unsigned char>(input[i + 2]) : 0U;
        output += alphabet[a >> 2U];
        output += alphabet[((a & 3U) << 4U) | (b >> 4U)];
        output += i + 1 < input.size() ? alphabet[((b & 15U) << 2U) | (c >> 6U)] : '=';
        output += i + 2 < input.size() ? alphabet[c & 63U] : '=';
    }
    return output;
}
std::string decode64(const std::string& input) {
    if (input.empty() || input.size() > (MaxJpeg + 2) / 3 * 4 || input.size() % 4 != 0)
        invalid("A backup reference image exceeds the supported size.");
    const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    for (std::size_t i = 0; i < input.size(); i += 4) {
        std::array<unsigned, 4> v{};
        unsigned pad = 0;
        for (std::size_t j = 0; j < 4; ++j) {
            if (input[i + j] == '=') {
                if (i + 4 != input.size() || j < 2) invalid("Invalid backup image encoding.");
                ++pad;
            } else {
                const auto pos = alphabet.find(input[i + j]);
                if (pos == std::string::npos || pad) invalid("Invalid backup image encoding.");
                v[j] = static_cast<unsigned>(pos);
            }
        }
        output += static_cast<char>((v[0] << 2U) | (v[1] >> 4U));
        if (pad < 2) output += static_cast<char>((v[1] << 4U) | (v[2] >> 2U));
        if (!pad) output += static_cast<char>((v[2] << 6U) | v[3]);
    }
    if (output.size() > MaxJpeg || output.size() < 4 ||
        static_cast<unsigned char>(output[0]) != 0xff || static_cast<unsigned char>(output[1]) != 0xd8 ||
        static_cast<unsigned char>(output[output.size() - 2]) != 0xff ||
        static_cast<unsigned char>(output.back()) != 0xd9)
        invalid("Backup portraits must contain bounded JPEG images.");
    return output;
}
Json defaults() {
    return {{"analysis_fps", 15}, {"cpu_threads", 4}, {"detector_width", 640}, {"max_identity_faces", 5},
        {"detection_threshold", .8}, {"match_threshold", .5}, {"match_margin", .05},
        {"min_face_pixels", 80}, {"min_eye_distance", 24}, {"min_blur", 35},
        {"confirm_frames", 2}, {"event_cooldown_seconds", 10}, {"capture_interval_seconds", 5},
        {"retention_days", 90}, {"max_captures", 2000}, {"max_storage_mb", 128},
        {"webhook_enabled", false}, {"webhook_url", ""}, {"webhook_token", ""},
        {"axis_events_enabled", true}};
}
Json validated_settings(Json previous, const Json& patch) {
    if (!patch.is_object()) invalid("Settings must be an object.");
    const std::map<std::string, std::pair<double, double>> bounds{
        {"analysis_fps", {1, 15}}, {"cpu_threads", {1, 4}}, {"detector_width", {320, 640}},
        {"max_identity_faces", {1, 20}},
        {"detection_threshold", {.5, .99}}, {"match_threshold", {.1, .99}}, {"match_margin", {0, .5}},
        {"min_face_pixels", {40, 400}}, {"min_eye_distance", {8, 160}}, {"min_blur", {0, 1000}},
        {"confirm_frames", {1, 10}}, {"event_cooldown_seconds", {1, 3600}},
        {"capture_interval_seconds", {2, 3600}}, {"retention_days", {1, 90}},
        {"max_captures", {50, 10000}}, {"max_storage_mb", {16, 1024}}};
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        const auto found = bounds.find(it.key());
        if (found != bounds.end()) {
            if (!it.value().is_number()) invalid(it.key() + " must be numeric.");
            const double value = it.value().get<double>();
            const bool fractional = it.key() == "detection_threshold" || it.key() == "match_threshold" || it.key() == "match_margin";
            if (!std::isfinite(value) || value < found->second.first || value > found->second.second ||
                (!fractional && std::floor(value) != value))
                invalid(it.key() + " is outside the supported range.");
            if (it.key() == "detector_width" && value != 320 && value != 480 && value != 640)
                invalid("detector_width must be 320, 480 or 640.");
            previous[it.key()] = fractional ? Json(value) : Json(static_cast<int>(value));
        } else if (it.key() == "webhook_enabled" || it.key() == "axis_events_enabled") {
            if (!it.value().is_boolean()) invalid(it.key() + " must be true or false.");
            previous[it.key()] = it.value();
        } else if (it.key() == "webhook_url" || it.key() == "webhook_token") {
            const auto value = text_field(patch, it.key().c_str(), it.key() == "webhook_url" ? 2048 : 512);
            if (std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; }))
                invalid("Webhook fields cannot contain control characters.");
            previous[it.key()] = value;
        } else invalid("Unsupported setting: " + it.key());
    }
    return previous;
}
EventConfig to_event_config(const Json& settings) {
    EventConfig config;
    config.axis_events = settings.at("axis_events_enabled");
    config.webhook_enabled = settings.at("webhook_enabled");
    config.webhook_url = settings.at("webhook_url");
    config.webhook_token = settings.at("webhook_token");
    return config;
}
Json public_settings(Json settings) {
    settings["webhook_token_set"] = !settings.at("webhook_token").get<std::string>().empty();
    settings.erase("webhook_token");
    return settings;
}
Json empty_gallery() {
    return {{"schema_version", 1}, {"model_sha256", ModelHash}, {"embedding_dimension", Dimension},
        {"people", Json::array()}};
}
bool valid_embedding(const std::vector<float>& values) {
    if (values.size() != Dimension) return false;
    double norm = 0;
    for (const auto value : values) {
        if (!std::isfinite(value) || std::abs(value) > 1.0001F) return false;
        norm += static_cast<double>(value) * value;
    }
    return std::abs(std::sqrt(norm) - 1.0) <= .001;
}
Json validated_gallery(const Json& input) {
    if (!input.is_object() || !input.contains("schema_version") || !input.at("schema_version").is_number_integer() || input.at("schema_version") != 1 ||
        input.value("model_sha256", "") != ModelHash || !input.contains("embedding_dimension") ||
        !input.at("embedding_dimension").is_number_integer() || input.at("embedding_dimension") != Dimension ||
        !input.contains("people") || !input.at("people").is_array() || input.at("people").size() > MaxPeople)
        invalid("This is not a compatible SFace enrollment gallery (schema 1, dimension 128).");
    Json output = empty_gallery();
    std::set<std::string> names, ids, references;
    std::size_t count = 0;
    for (const auto& person : input.at("people")) {
        if (!person.is_object()) invalid("Each registered person must be an object.");
        const auto name = name_field(person);
        const auto id = person.value("id", new_id('p'));
        if (!valid_id(id, 'p') || !ids.insert(id).second || !names.insert(name).second)
            invalid("Names and person identifiers must be unique.");
        if (!person.contains("templates") || !person.at("templates").is_array() ||
            person.at("templates").empty() || person.at("templates").size() > 20)
            invalid("Each person needs 1 to 20 reference templates.");
        Json templates = Json::array();
        for (const auto& reference : person.at("templates")) {
            if (!reference.is_array() || reference.size() != Dimension ||
                std::any_of(reference.begin(), reference.end(), [](const Json& v) { return !v.is_number(); }))
                invalid("Reference template dimensions are invalid.");
            const auto values = reference.get<std::vector<float>>();
            if (!valid_embedding(values)) invalid("Reference templates must contain finite unit vectors.");
            templates.push_back(values);
        }
        count += templates.size();
        if (count > MaxTemplates) invalid("The gallery supports at most 500 reference templates.");
        Json images = person.value("reference_images", Json::array());
        if (!images.is_array() || images.size() > templates.size()) invalid("Invalid reference image list.");
        for (const auto& ref : images) {
            if (!ref.is_string() || !valid_id(ref.get<std::string>(), 'r') ||
                !references.insert(ref.get<std::string>()).second) invalid("Invalid reference image identifier.");
        }
        const auto created = person.contains("created_at") ? text_field(person, "created_at", 64) : iso_time();
        if (std::any_of(created.begin(), created.end(), [](unsigned char c) { return c < 32 || c == 127; }))
            invalid("Reference timestamps cannot contain controls.");
        output["people"].push_back({{"id", id}, {"name", name}, {"templates", templates},
            {"reference_images", images}, {"created_at", created}});
    }
    return output;
}
Json box_json(const facelab::NormalizedBox& b) {
    return {{"x", b.left}, {"y", b.top}, {"w", b.right - b.left}, {"h", b.bottom - b.top}};
}
double overlap(const facelab::NormalizedBox& a, const facelab::NormalizedBox& b) {
    const double intersection = std::max(0.F, std::min(a.right, b.right) - std::max(a.left, b.left)) *
        std::max(0.F, std::min(a.bottom, b.bottom) - std::max(a.top, b.top));
    const double total = (a.right - a.left) * (a.bottom - a.top) + (b.right - b.left) * (b.bottom - b.top) - intersection;
    return total > 0 ? intersection / total : 0;
}
HttpResponse json_response(const Json& value, int status = 200) {
    return {status, "application/json; charset=utf-8", value.dump(), {}};
}
Json event_json(const RecognitionEvent& e) {
    return {{"id", e.id}, {"type", e.type}, {"timestamp", e.timestamp}, {"person_id", e.person_id},
        {"person_name", e.person_name}, {"capture_id", e.capture_id}, {"detection_score", e.detection_score},
        {"similarity", e.similarity}, {"delivery", Json::object()}};
}
Json channel_json(const EventChannelSnapshot& c) {
    return {{"enabled", c.enabled}, {"ready", c.ready}, {"queued", c.queued}, {"sent", c.sent},
        {"delivered", c.sent}, {"failed", c.failed}, {"dropped", c.dropped}, {"pending", c.pending},
        {"last_http", c.last_http_status}, {"error", c.last_error}, {"last_delivery_at", c.last_delivery_at}};
}
}  // namespace

class LabRuntime::Impl {
public:
    struct Capture { Json metadata; std::vector<float> embedding; std::uint64_t bytes = 0; };
    struct Track {
        std::string id, candidate, capture_id;
        facelab::NormalizedBox box{};
        Clock::time_point last_seen{}, last_capture{}, last_event{};
        unsigned streak = 0;
    };
    struct Frame { std::uint64_t seq; std::string jpeg; };
    struct PersonVectors { std::string id, name; std::vector<std::vector<float>> templates; };

    explicit Impl(fs::path directory, EventDispatcher& dispatcher) : root(std::move(directory)), events(dispatcher) {
        private_directory(root);
        private_directory(root / "captures");
        private_directory(root / "people");
        config = defaults();
        if (fs::exists(root / "settings.json")) config = validated_settings(config, Json::parse(read_file(root / "settings.json", 65536)));
        load_gallery();
        load_captures();
        if (fs::exists(root / "events.json")) {
            try {
                auto saved = Json::parse(read_file(root / "events.json", 4 * MiB));
                if (saved.is_array() && saved.size() <= 500) event_history = std::move(saved);
            } catch (const std::exception&) { syslog(LOG_WARNING, "Ignoring invalid event history"); }
        }
        events.set_delivery_callback([this](const EventDelivery& delivery) {
            std::lock_guard<std::mutex> lock(mutex);
            for (auto& entry : event_history) {
                if (entry.value("id", "") == delivery.event_id) {
                    entry["delivery"][delivery.channel] = {{"status", delivery.status}, {"timestamp", delivery.timestamp},
                        {"error", delivery.error}, {"http_status", delivery.http_status}};
                    events_dirty = true;
                    break;
                }
            }
        });
    }
    ~Impl() { events.set_delivery_callback({}); }

    void load_gallery() {
        Json replacement = empty_gallery();
        if (fs::exists(root / "gallery.json")) replacement = validated_gallery(Json::parse(read_file(root / "gallery.json", 16 * MiB)));
        gallery = std::move(replacement);
        rebuild_vectors();
        tracks.clear();
        // Save assigned IDs for galleries imported from the v0.1 Python tool.
        atomic_file(root / "gallery.json", gallery.dump());
        prune_people_files();
    }
    void rebuild_vectors() {
        vectors.clear();
        for (const auto& person : gallery.at("people"))
            vectors.push_back({person.at("id"), person.at("name"), person.at("templates").get<std::vector<std::vector<float>>>()});
    }
    void prune_people_files() {
        std::set<std::string> used;
        for (const auto& person : gallery.at("people"))
            for (const auto& ref : person.at("reference_images")) used.insert(ref.get<std::string>() + ".jpg");
        try {
            for (const auto& entry : fs::directory_iterator(root / "people")) {
                if (entry.is_regular_file() && !used.count(entry.path().filename().string())) remove_file(entry.path());
            }
        } catch (const std::exception&) {
            // A committed gallery must remain valid even if orphan cleanup
            // encounters a transient filesystem error. Retry at next startup.
            syslog(LOG_WARNING, "Deferred cleanup of unused reference portraits");
        }
    }
    void load_captures() {
        std::set<std::string> retained;
        for (const auto& entry : fs::directory_iterator(root / "captures")) {
            if (entry.path().extension() != ".json" || !valid_id(entry.path().stem().string(), 'c')) continue;
            try {
                auto item = Json::parse(read_file(entry.path(), 65536));
                const auto id = entry.path().stem().string();
                const auto image_path = root / "captures" / (id + ".jpg");
                if (item.at("id") != id || !item.at("created_ms").is_number_integer() || !fs::is_regular_file(image_path))
                    throw std::runtime_error("Invalid capture");
                auto embedding = item.value("embedding", std::vector<float>{});
                if (!embedding.empty() && !valid_embedding(embedding)) throw std::runtime_error("Invalid capture embedding");
                const auto bytes = fs::file_size(image_path) + fs::file_size(entry.path());
                if (fs::file_size(image_path) > MaxJpeg) throw std::runtime_error("Invalid capture image");
                item.erase("embedding");
                captures.push_back({std::move(item), std::move(embedding), bytes});
                retained.insert(id);
                storage_bytes += bytes;
            } catch (const std::exception&) { remove_file(entry.path()); }
        }
        std::sort(captures.begin(), captures.end(), [](const Capture& a, const Capture& b) {
            return a.metadata.at("created_ms").get<std::int64_t>() < b.metadata.at("created_ms").get<std::int64_t>();
        });
        for (const auto& entry : fs::directory_iterator(root / "captures")) {
            if (entry.is_regular_file() && !retained.count(entry.path().stem().string())) remove_file(entry.path());
        }
        prune();
    }
    void erase_capture(std::deque<Capture>::iterator it) {
        const auto id = it->metadata.at("id").get<std::string>();
        remove_file(root / "captures" / (id + ".json"));
        remove_file(root / "captures" / (id + ".jpg"));
        storage_bytes -= it->bytes;
        captures.erase(it);
        for (auto& track : tracks) if (track.capture_id == id) track.capture_id.clear();
        for (auto& face : faces) if (face.value("capture_id", "") == id) face["capture_id"] = "";
    }
    void prune(std::uint64_t incoming = 0) {
        const auto oldest = now_ms() - config.at("retention_days").get<std::int64_t>() * 86400000LL;
        const auto limit = config.at("max_storage_mb").get<std::uint64_t>() * MiB;
        const auto count = config.at("max_captures").get<std::size_t>();
        while (!captures.empty() && (captures.front().metadata.at("created_ms").get<std::int64_t>() < oldest ||
               captures.size() + (incoming ? 1 : 0) > count || storage_bytes + incoming > limit)) erase_capture(captures.begin());
    }
    void ensure_space(std::uint64_t needed) {
        std::error_code error;
        auto available = fs::space(root, error).available;
        if (error) throw std::runtime_error("Cannot read free private storage");
        while (available < 32 * MiB + needed && !captures.empty()) {
            erase_capture(captures.begin());
            available = fs::space(root, error).available;
            if (error) break;
        }
        if (error || available < 32 * MiB + needed) throw std::runtime_error("Storage is nearly full; capture saving paused");
    }
    Json public_people() const {
        Json output = Json::array();
        for (const auto& p : gallery.at("people")) {
            output.push_back({{"id", p.at("id")}, {"name", p.at("name")}, {"templates", p.at("templates").size()},
                {"portrait_url", p.at("reference_images").empty() ? "" : "api.cgi?op=portrait&id=" + p.at("id").get<std::string>()},
                {"created_at", p.at("created_at")}});
        }
        return output;
    }
    Json snapshot() {
        prune();
        Json history = Json::array();
        for (auto it = captures.rbegin(); it != captures.rend() && history.size() < 100; ++it) history.push_back(it->metadata);
        Json recent_events = Json::array();
        for (auto it = event_history.rbegin(); it != event_history.rend() && recent_events.size() < 100; ++it) recent_events.push_back(*it);
        const auto integrations = events.snapshot();
        const auto age = std::chrono::duration<double>(Clock::now() - last_frame_time).count();
        return {{"ok", true}, {"version", "0.2.3"}, {"camera", {{"width", width}, {"height", height}, {"backend", "CPU"},
                {"cpu_threads_available", cpu_threads_available()}}},
            {"status", {{"running", running && frame_seq > 0 && age < 5}, {"gallery_people", gallery.at("people").size()},
                {"fps", fps}, {"inference_ms", inference_ms}, {"frame_seq", frame_seq}, {"frame_at", frame_at},
                {"frame_age_seconds", frame_seq ? age : -1.0}, {"uptime_s", std::chrono::duration<double>(Clock::now() - started).count()},
                {"storage_bytes", storage_bytes}, {"storage_limit_bytes", config.at("max_storage_mb").get<std::uint64_t>() * MiB},
                {"captures_count", captures.size()}, {"error", error}, {"storage_error", storage_error},
                {"performance", {{"requested_fps", performance.requested_fps}, {"cpu_threads", performance.cpu_threads},
                    {"detector_width", performance.detector_width}, {"detector_ms", performance.detector_ms},
                    {"recognition_ms", performance.recognition_ms}, {"preview_ms", performance.preview_ms},
                    {"total_ms", performance.total_ms}, {"skipped_capture_frames", performance.skipped_capture_frames},
                    {"dlpu_active", false}}}}},
            {"faces", age < 5 ? faces : Json::array()}, {"captures", history}, {"people", public_people()},
            {"events", recent_events}, {"settings", public_settings(config)},
            {"integrations", {{"axis", channel_json(integrations.axis)}, {"webhook", channel_json(integrations.webhook)},
                {"mqtt", {{"mode", "camera"}, {"status", integrations.mqtt_status}, {"topic_filter", integrations.mqtt_topic_filter},
                    {"setup_url", "/camera/index.html"}}}}}};
    }
    void save_gallery(Json replacement) {
        const auto serialized = replacement.dump();
        if (serialized.size() > 16 * MiB) invalid("The enrollment gallery exceeds its storage limit.");
        atomic_file(root / "gallery.json", serialized);
        gallery = std::move(replacement);
        rebuild_vectors();
        tracks.clear();
        faces = Json::array();
        prune_people_files();
    }
    void save_events_if_due(bool force = false) {
        if (!events_dirty || (!force && Clock::now() - last_event_save < std::chrono::seconds(10))) return;
        atomic_file(root / "events.json", event_history.dump());
        events_dirty = false;
        last_event_save = Clock::now();
    }

    fs::path root;
    EventDispatcher& events;
    mutable std::mutex mutex;
    Json config, gallery, faces = Json::array(), event_history = Json::array();
    std::vector<PersonVectors> vectors;
    std::deque<Capture> captures;
    std::vector<Track> tracks;
    std::deque<Frame> frames;
    Clock::time_point started = Clock::now(), last_frame_time = Clock::now(), last_event_save = Clock::now();
    std::uint64_t frame_seq = 0, storage_bytes = 0;
    std::string frame_at, error, storage_error;
    int width = 1280, height = 720;
    double fps = 0, inference_ms = 0;
    PerformanceSample performance;
    bool running = true, events_dirty = false;
};

LabRuntime::LabRuntime(const std::string& directory, EventDispatcher& events)
    : impl_(std::make_unique<Impl>(directory, events)) {}
LabRuntime::~LabRuntime() {
    // Join worker callbacks before the state they reference is destroyed.
    impl_->events.stop();
    try { flush(); } catch (const std::exception&) { syslog(LOG_WARNING, "Final event history flush failed"); }
}
Json LabRuntime::settings() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->config;
}
EventConfig LabRuntime::event_config() const { return to_event_config(settings()); }
void LabRuntime::record_performance(const PerformanceSample& performance) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->performance = performance;
    impl_->inference_ms = performance.total_ms;
}
void LabRuntime::set_error(const std::string& error) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->error = error;
}
void LabRuntime::set_running(bool running) {
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->running = running;
        if (!running) { impl_->faces = Json::array(); impl_->tracks.clear(); }
    }
    if (!running) impl_->events.set_presence(false);
}
void LabRuntime::reload_gallery() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    // Revoked or invalid data must never leave the old identity table active.
    impl_->gallery = empty_gallery();
    impl_->vectors.clear();
    impl_->tracks.clear();
    impl_->faces = Json::array();
    impl_->load_gallery();
}
void LabRuntime::flush() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->save_events_if_due(true);
}

std::vector<VisibleFace> LabRuntime::publish_frame(std::vector<FaceSample> samples,
    std::string jpeg, int width, int height, double inference_ms) {
    auto& r = *impl_;
    std::vector<RecognitionEvent> emissions;
    std::vector<VisibleFace> visible;
    const auto now = Clock::now();
    const auto wall_now = now_ms();
    {
        std::lock_guard<std::mutex> lock(r.mutex);
        r.width = width; r.height = height;
        if (r.frame_seq) {
            const auto dt = std::chrono::duration<double>(now - r.last_frame_time).count();
            if (dt > 0) r.fps = r.fps == 0 ? 1.0 / dt : .8 * r.fps + .2 / dt;
        }
        r.last_frame_time = now;
        r.frame_at = iso_time(wall_now);
        r.inference_ms = inference_ms;
        r.frames.push_back({++r.frame_seq, std::move(jpeg)});
        while (r.frames.size() > 3) r.frames.pop_front();
        r.faces = Json::array();
        r.prune();
        std::set<std::string> matched;
        for (auto& sample : samples) {
            auto track = r.tracks.end();
            double best_iou = .20;
            for (auto it = r.tracks.begin(); it != r.tracks.end(); ++it) {
                if (matched.count(it->id) || now - it->last_seen > std::chrono::seconds(3)) continue;
                const auto iou = overlap(it->box, sample.box);
                if (iou > best_iou) { best_iou = iou; track = it; }
            }
            if (track == r.tracks.end()) {
                Impl::Track created;
                created.id = new_id('t');
                created.last_capture = now - std::chrono::hours(24);
                created.last_event = now - std::chrono::hours(24);
                r.tracks.push_back(std::move(created));
                track = r.tracks.end() - 1;
            }
            matched.insert(track->id);
            track->box = sample.box;
            track->last_seen = now;
            // Also check the newest settings here if an admin changed them
            // while the preceding frame was being evaluated.
            auto reason = [&](const std::string& text) {
                if (std::find(sample.quality_reasons.begin(), sample.quality_reasons.end(), text) == sample.quality_reasons.end())
                    sample.quality_reasons.push_back(text);
            };
            if (!std::isfinite(sample.detection_score) || sample.detection_score < r.config.at("detection_threshold").get<double>()) reason("low_detection_score");
            if (std::min(sample.face_width, sample.face_height) < r.config.at("min_face_pixels").get<int>()) reason("face_too_small");
            if (sample.eye_distance < r.config.at("min_eye_distance").get<int>()) reason("eyes_too_close");
            if (sample.blur < r.config.at("min_blur").get<int>()) reason("image_blurred");
            const bool embedding_ok = valid_embedding(sample.embedding);
            if (!embedding_ok && sample.quality_reasons.empty()) reason("not_evaluated");
            const bool eligible = embedding_ok && sample.quality_reasons.empty();
            facelab::RecognitionResult result;
            std::string person_id;
            if (eligible) {
                std::vector<facelab::TemplateScore> scores;
                for (const auto& person : r.vectors) {
                    for (const auto& reference : person.templates) {
                        double score = 0;
                        for (std::size_t k = 0; k < Dimension; ++k) score += static_cast<double>(sample.embedding[k]) * reference[k];
                        scores.push_back({person.name, static_cast<float>(std::clamp(score, -1.0, 1.0))});
                    }
                }
                result = facelab::select_identity(scores, r.config.at("match_threshold"), r.config.at("match_margin"));
                if (result.known) {
                    for (const auto& person : r.vectors) if (person.name == result.name) { person_id = person.id; break; }
                }
                const auto candidate = result.known ? person_id : "unknown";
                track->streak = track->candidate == candidate ? std::min(track->streak + 1, 1000000U) : 1;
                track->candidate = candidate;
            } else { track->streak = 0; track->candidate.clear(); }
            const bool stable = eligible && track->streak >= r.config.at("confirm_frames").get<unsigned>();
            const auto state = !eligible ? "low_quality" : !stable ? "pending" : result.known ? "recognized" : "unknown";
            const auto display_name = stable && result.known ? result.name : "";
            Json quality{{"face_width", sample.face_width}, {"face_height", sample.face_height},
                {"eye_distance", sample.eye_distance}, {"blur", sample.blur}, {"reasons", sample.quality_reasons}};
            if (!sample.thumbnail.empty() && sample.thumbnail.size() <= MaxJpeg &&
                now - track->last_capture >= std::chrono::seconds(r.config.at("capture_interval_seconds").get<int>())) {
                track->last_capture = now;
                const auto id = new_id('c');
                Json metadata{{"id", id}, {"timestamp", iso_time(wall_now)}, {"created_ms", wall_now}, {"track_id", track->id},
                    {"state", state}, {"name", display_name}, {"person_id", stable ? person_id : ""},
                    {"detection_score", sample.detection_score}, {"similarity", result.score}, {"quality", quality},
                    {"eligible", eligible}, {"thumbnail_url", "api.cgi?op=capture&id=" + id}};
                auto stored = metadata;
                stored["embedding"] = eligible ? sample.embedding : std::vector<float>{};
                const auto serialized = stored.dump();
                const auto bytes = serialized.size() + sample.thumbnail.size();
                try {
                    r.prune(bytes);
                    r.ensure_space(bytes);
                    atomic_file(r.root / "captures" / (id + ".jpg"), sample.thumbnail);
                    atomic_file(r.root / "captures" / (id + ".json"), serialized);
                    r.captures.push_back({std::move(metadata), eligible ? sample.embedding : std::vector<float>{}, bytes});
                    r.storage_bytes += bytes;
                    track->capture_id = id;
                    r.storage_error.clear();
                } catch (const std::exception&) {
                    remove_file(r.root / "captures" / (id + ".jpg"));
                    remove_file(r.root / "captures" / (id + ".json"));
                    r.storage_error = "Capture saving paused: check free storage and the app data directory.";
                    syslog(LOG_WARNING, "Cannot save bounded capture; inference continues");
                }
            }
            r.faces.push_back({{"track_id", track->id}, {"bbox", box_json(sample.box)}, {"detection_score", sample.detection_score},
                {"similarity", result.score}, {"name", display_name}, {"person_id", stable ? person_id : ""},
                {"state", state}, {"quality", quality}, {"capture_id", track->capture_id}, {"eligible", eligible}});
            visible.push_back({sample.box, state, display_name, result.score});
            if (stable && now - track->last_event >= std::chrono::seconds(r.config.at("event_cooldown_seconds").get<int>())) {
                RecognitionEvent event;
                event.id = new_id('e'); event.type = result.known ? "recognized" : "unknown";
                event.timestamp = iso_time(wall_now); event.person_id = person_id;
                event.person_name = result.known ? result.name : "";
                event.capture_id = track->capture_id; event.detection_score = sample.detection_score;
                event.similarity = result.score; event.known = result.known;
                r.event_history.push_back(event_json(event));
                while (r.event_history.size() > 500) r.event_history.erase(r.event_history.begin());
                r.events_dirty = true;
                emissions.push_back(std::move(event));
                track->last_event = now;
            }
        }
        for (auto& track : r.tracks) if (!matched.count(track.id)) { track.streak = 0; track.candidate.clear(); }
        r.tracks.erase(std::remove_if(r.tracks.begin(), r.tracks.end(), [&](const auto& t) {
            return now - t.last_seen > std::chrono::seconds(3);
        }), r.tracks.end());
        try { r.save_events_if_due(); }
        catch (const std::exception&) { r.storage_error = "Event history could not be saved; check free storage."; }
    }
    // Dispatcher callbacks can re-enter the runtime; never call it under mutex.
    r.events.set_presence(!samples.empty());
    for (const auto& event : emissions) r.events.emit(event);
    return visible;
}

HttpResponse LabRuntime::handle(const HttpRequest& request) {
    auto& r = *impl_;
    try {
        std::unique_lock<std::mutex> lock(r.mutex);
        const auto id_query = [&]() {
            const auto it = request.query.find("id");
            if (it == request.query.end() || !valid_id(it->second)) invalid("A valid identifier is required.");
            return it->second;
        };
        if (request.method == "GET") {
            if (request.op == "state") return json_response(r.snapshot());
            if (request.op == "frame") {
                const auto it = request.query.find("seq");
                if (it == request.query.end() || it->second.empty() || it->second.size() > 20 ||
                    !std::all_of(it->second.begin(), it->second.end(), [](unsigned char c) { return c >= '0' && c <= '9'; }))
                    invalid("A valid frame sequence is required.");
                const auto seq = std::stoull(it->second);
                for (const auto& frame : r.frames) if (frame.seq == seq) return {200, "image/jpeg", frame.jpeg, {}};
                throw RequestError(404, "frame_expired", "This frame has expired. Request the current state.");
            }
            if (request.op == "capture") {
                r.prune();
                const auto id = id_query();
                for (const auto& capture : r.captures) {
                    if (capture.metadata.at("id") == id) return {200, "image/jpeg", read_file(r.root / "captures" / (id + ".jpg"), MaxJpeg), {}};
                }
                throw RequestError(404, "capture_expired", "This capture has expired or was deleted.");
            }
            if (request.op == "portrait") {
                const auto id = id_query();
                for (const auto& person : r.gallery.at("people")) {
                    if (person.at("id") == id && !person.at("reference_images").empty())
                        return {200, "image/jpeg", read_file(r.root / "people" / (person.at("reference_images").front().get<std::string>() + ".jpg"), MaxJpeg), {}};
                }
                throw RequestError(404, "portrait_missing", "This person has no stored reference portrait.");
            }
            if (request.op == "gallery_export") {
                Json images = Json::object();
                for (const auto& person : r.gallery.at("people")) {
                    for (const auto& ref : person.at("reference_images")) {
                        const auto id = ref.get<std::string>();
                        images[id] = encode64(read_file(r.root / "people" / (id + ".jpg"), MaxJpeg));
                    }
                }
                auto response = json_response({{"format", "face-recognition-lab-backup"}, {"version", 1},
                    {"exported_at", iso_time()}, {"gallery", r.gallery}, {"images", images}});
                response.headers["Content-Disposition"] = "attachment; filename=face-lab-private-backup.json";
                return response;
            }
            throw RequestError(404, "unknown_operation", "Unknown operation.");
        }
        if (request.method != "POST") throw RequestError(405, "method_not_allowed", "Use GET or POST.");
        const auto body = Json::parse(request.body);
        if (!body.is_object()) invalid("The request must contain a JSON object.");
        if (request.op == "settings") {
            const auto old = r.config;
            const auto replacement = validated_settings(old, body);
            // Destination validation and callbacks happen without the state lock.
            lock.unlock();
            std::string error;
            if (!r.events.configure(to_event_config(replacement), error)) invalid(error);
            try { atomic_file(r.root / "settings.json", replacement.dump()); }
            catch (...) { std::string ignored; r.events.configure(to_event_config(old), ignored); throw; }
            lock.lock();
            r.config = replacement;
            r.tracks.clear(); r.faces = Json::array();
            r.prune();
            return json_response({{"ok", true}, {"settings", public_settings(r.config)}});
        }
        if (request.op == "enroll") {
            if (!body.contains("capture_ids") || !body.at("capture_ids").is_array() ||
                body.at("capture_ids").empty() || body.at("capture_ids").size() > 20)
                invalid("Select 1 to 20 clear face captures.");
            r.prune();
            Json replacement = r.gallery;
            auto& people = replacement["people"];
            std::string person_id;
            if (body.contains("person_id") && !body.at("person_id").is_null()) person_id = text_field(body, "person_id", 40);
            auto person = people.end();
            if (!person_id.empty()) {
                person = std::find_if(people.begin(), people.end(), [&](const auto& p) { return p.at("id") == person_id; });
                if (person == people.end()) throw RequestError(404, "person_missing", "This person no longer exists.");
            } else {
                const auto name = name_field(body);
                if (people.size() >= MaxPeople) invalid("The gallery is limited to 100 people.");
                for (const auto& p : people) if (p.at("name") == name) invalid("That name already exists. Add references to the existing person.");
                person_id = new_id('p');
                people.push_back({{"id", person_id}, {"name", name}, {"templates", Json::array()},
                    {"reference_images", Json::array()}, {"created_at", iso_time()}});
                person = people.end() - 1;
            }
            if (person->at("templates").size() + body.at("capture_ids").size() > 20) invalid("A person can have at most 20 reference templates.");
            std::set<std::string> selected;
            std::vector<std::pair<std::string, std::string>> images;
            for (const auto& value : body.at("capture_ids")) {
                if (!value.is_string()) invalid("Capture identifiers must be text.");
                const auto id = value.get<std::string>();
                if (!valid_id(id, 'c') || !selected.insert(id).second) invalid("Capture identifiers must be valid and unique.");
                const auto capture = std::find_if(r.captures.begin(), r.captures.end(), [&](const auto& c) { return c.metadata.at("id") == id; });
                if (capture == r.captures.end()) throw RequestError(409, "capture_expired", "A selected capture has expired. Select a current capture.");
                if (!capture->metadata.value("eligible", false) || !valid_embedding(capture->embedding))
                    throw RequestError(422, "capture_quality", "A selected face was too small, blurred, clipped, or not evaluated. Select a clear capture.");
                const auto reference_id = new_id('r');
                images.emplace_back(reference_id, read_file(r.root / "captures" / (id + ".jpg"), MaxJpeg));
                (*person)["templates"].push_back(capture->embedding);
                (*person)["reference_images"].push_back(reference_id);
            }
            replacement = validated_gallery(replacement);
            std::uint64_t bytes = 0;
            for (const auto& image : images) bytes += image.second.size();
            r.ensure_space(bytes + replacement.dump().size());
            try {
                for (const auto& image : images) atomic_file(r.root / "people" / (image.first + ".jpg"), image.second);
                r.save_gallery(std::move(replacement));
            } catch (...) {
                for (const auto& image : images) remove_file(r.root / "people" / (image.first + ".jpg"));
                throw;
            }
            return json_response({{"ok", true}, {"person_id", person_id}, {"people", r.public_people()}});
        }
        if (request.op == "person_update" || request.op == "person_delete") {
            const auto id = text_field(body, "id", 40);
            Json replacement = r.gallery;
            auto& people = replacement["people"];
            auto person = std::find_if(people.begin(), people.end(), [&](const auto& p) { return p.at("id") == id; });
            if (person == people.end()) throw RequestError(404, "person_missing", "This person no longer exists.");
            if (request.op == "person_update") {
                const auto name = name_field(body);
                for (const auto& p : people) if (p.at("id") != id && p.at("name") == name) invalid("That name is already registered.");
                (*person)["name"] = name;
            } else people.erase(person);
            r.save_gallery(std::move(replacement));
            return json_response({{"ok", true}, {"people", r.public_people()}});
        }
        if (request.op == "capture_delete") {
            const auto id = text_field(body, "id", 40);
            const auto capture = std::find_if(r.captures.begin(), r.captures.end(), [&](const auto& c) { return c.metadata.at("id") == id; });
            if (capture == r.captures.end()) throw RequestError(404, "capture_missing", "This capture has already expired or been deleted.");
            r.erase_capture(capture);
            return json_response({{"ok", true}});
        }
        if (request.op == "captures_clear") {
            while (!r.captures.empty()) r.erase_capture(r.captures.begin());
            for (auto& track : r.tracks) track.capture_id.clear();
            return json_response({{"ok", true}});
        }
        if (request.op == "events_clear") {
            atomic_file(r.root / "events.json", "[]");
            r.event_history = Json::array(); r.events_dirty = false;
            return json_response({{"ok", true}});
        }
        if (request.op == "integration_test") {
            const auto channel = text_field(body, "channel", 16);
            if (channel != "axis" && channel != "webhook") invalid("Choose axis or webhook for the test.");
            if ((channel == "axis" && !r.config.at("axis_events_enabled").get<bool>()) ||
                (channel == "webhook" && !r.config.at("webhook_enabled").get<bool>()))
                invalid("Enable and save this integration before testing it.");
            RecognitionEvent event;
            event.id = new_id('e'); event.type = "test"; event.timestamp = iso_time(); event.channel = channel;
            r.event_history.push_back(event_json(event)); r.events_dirty = true;
            while (r.event_history.size() > 500) r.event_history.erase(r.event_history.begin());
            lock.unlock();
            const bool accepted = r.events.emit(event);
            return json_response({{"ok", accepted}, {"event_id", event.id},
                {"message", accepted ? "Test queued. Check its delivery result in Events." : "The event channel did not accept this test."}}, accepted ? 202 : 503);
        }
        if (request.op == "gallery_import") {
            if (!body.contains("gallery") || !body.at("gallery").is_object()) invalid("Select a gallery backup JSON file.");
            auto source = body.at("gallery");
            Json images = Json::object();
            if (source.contains("format")) {
                if (source.at("format") != "face-recognition-lab-backup" || !source.contains("version") ||
                    !source.at("version").is_number_integer() || source.at("version") != 1 ||
                    !source.contains("images") || !source.at("images").is_object() || source.at("images").size() > MaxTemplates)
                    invalid("Unsupported gallery backup format.");
                images = source.at("images");
                source = source.at("gallery");
            }
            auto replacement = validated_gallery(source);
            std::vector<std::pair<std::string, std::string>> decoded;
            std::uint64_t bytes = 0;
            std::set<std::string> used;
            // Always assign fresh reference IDs so an interrupted import can
            // never overwrite portraits belonging to the active gallery.
            for (auto& person : replacement["people"]) {
                for (auto& ref : person["reference_images"]) {
                    const auto old_id = ref.get<std::string>();
                    if (!images.contains(old_id) || !images.at(old_id).is_string()) invalid("The backup is missing an enrolled reference image.");
                    auto image = decode64(images.at(old_id).get<std::string>());
                    const auto id = new_id('r');
                    ref = id; used.insert(old_id); bytes += image.size();
                    decoded.emplace_back(id, std::move(image));
                }
            }
            if (used.size() != images.size()) invalid("The backup contains unreferenced images.");
            r.ensure_space(bytes + replacement.dump().size());
            try {
                for (const auto& image : decoded) atomic_file(r.root / "people" / (image.first + ".jpg"), image.second);
                r.save_gallery(std::move(replacement));
            } catch (...) {
                for (const auto& image : decoded) remove_file(r.root / "people" / (image.first + ".jpg"));
                throw;
            }
            return json_response({{"ok", true}, {"people", r.public_people()}});
        }
        throw RequestError(404, "unknown_operation", "Unknown operation.");
    } catch (const RequestError& e) {
        return json_response({{"ok", false}, {"error", e.code}, {"message", e.what()}}, e.status);
    } catch (const Json::exception&) {
        return json_response({{"ok", false}, {"error", "invalid_json"}, {"message", "The JSON data or a field type is invalid."}}, 400);
    } catch (const std::out_of_range&) {
        return json_response({{"ok", false}, {"error", "invalid_value"}, {"message", "A value is outside the supported range."}}, 400);
    } catch (const std::exception& e) {
        syslog(LOG_ERR, "Application data operation failed: %s", e.what());
        return json_response({{"ok", false}, {"error", "storage_error"},
            {"message", "The operation could not be completed. Check storage and the application log."}}, 500);
    }
}
}  // namespace face_lab
