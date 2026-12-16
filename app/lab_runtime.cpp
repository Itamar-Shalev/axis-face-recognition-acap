// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "lab_runtime.hpp"
#include "identity_decision.hpp"
#include "capture_policy.hpp"
#include "v4_settings.hpp"
#include "event_dispatch_rules.hpp"
#include "edge_pipeline.hpp"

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
#include <fstream>
#include <iomanip>
#include <map>
#include <mutex>
#include <optional>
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
constexpr std::size_t Dimension = 128, MaxPeople = 1000, MaxTemplates = 2000, MaxGroups = 50;
constexpr std::size_t MaxJpeg = 256 * 1024;
// Reserve 1 MiB for the import envelope and per-image keys in the 64 MiB
// transport limit. Every gallery committed here must remain restorable.
constexpr std::size_t MaxBackupPayload = 63 * MiB;
constexpr std::size_t MaxUploadJpeg = 2 * MiB;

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
std::string name_field(const Json& object, bool reserve_unknown = true) {
    const auto name = text_field(object, "name", 96);
    if (name.empty() || name.front() == ' ' || name.back() == ' ')
        invalid("Use a nonempty name without leading or trailing spaces.");
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : static_cast<char>(c);
    });
    if (reserve_unknown && lower == "unknown") invalid("Unknown is reserved for unmatched faces.");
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
std::string decode64(const std::string& input, std::size_t limit = MaxJpeg) {
    if (input.empty() || input.size() > (limit + 2) / 3 * 4 || input.size() % 4 != 0)
        invalid("The reference image is empty or exceeds the supported size.");
    const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    for (std::size_t i = 0; i < input.size(); i += 4) {
        std::array<unsigned, 4> v{};
        unsigned pad = 0;
        for (std::size_t j = 0; j < 4; ++j) {
            if (input[i + j] == '=') {
                if (i + 4 != input.size() || j < 2) invalid("Invalid image encoding.");
                ++pad;
            } else {
                const auto pos = alphabet.find(input[i + j]);
                if (pos == std::string::npos || pad) invalid("Invalid image encoding.");
                v[j] = static_cast<unsigned>(pos);
            }
        }
        if ((pad == 1 && (v[2] & 3U)) || (pad == 2 && (v[1] & 15U)))
            invalid("Invalid image encoding padding.");
        output += static_cast<char>((v[0] << 2U) | (v[1] >> 4U));
        if (pad < 2) output += static_cast<char>((v[1] << 4U) | (v[2] >> 2U));
        if (!pad) output += static_cast<char>((v[2] << 6U) | v[3]);
    }
    if (output.size() > limit || output.size() < 4 ||
        static_cast<unsigned char>(output[0]) != 0xff || static_cast<unsigned char>(output[1]) != 0xd8 ||
        static_cast<unsigned char>(output[output.size() - 2]) != 0xff ||
        static_cast<unsigned char>(output.back()) != 0xd9)
        invalid("Reference images must contain bounded JPEG images.");
    return output;
}
Json defaults() {
    Json result{{"analysis_fps", 15}, {"cpu_threads", 4}, {"detector_width", 640}, {"max_identity_faces", 5},
        {"detector_backend", "auto"},
        {"detection_threshold", .8}, {"match_threshold", .5}, {"match_margin", .05},
        {"min_face_pixels", 80}, {"min_eye_distance", 24}, {"min_blur", 35},
        {"confirm_frames", 2}, {"event_cooldown_seconds", 10}, {"capture_interval_seconds", 5},
        {"capture_min_detection_score", .90}, {"capture_min_face_pixels", 100},
        {"capture_min_eye_distance", 32}, {"capture_min_sharpness", 60},
        {"capture_confirm_frames", 3}, {"capture_duplicate_seconds", 30},
        {"retention_days", 90}, {"max_captures", 2000}, {"max_storage_mb", 128},
        {"webhook_enabled", false}, {"webhook_url", ""}, {"webhook_token", ""},
        {"axis_events_enabled", true}};
    add_v4_defaults(result);
    return result;
}
Json validated_settings(Json previous, const Json& patch) {
    if (!patch.is_object()) invalid("Settings must be an object.");
    const std::map<std::string, std::pair<double, double>> bounds{
        {"analysis_fps", {1, 30}}, {"cpu_threads", {1, 4}}, {"detector_width", {320, 640}},
        {"max_identity_faces", {1, 20}},
        {"detection_threshold", {.5, .99}}, {"match_threshold", {.1, .99}}, {"match_margin", {0, .5}},
        {"min_face_pixels", {40, 400}}, {"min_eye_distance", {8, 160}}, {"min_blur", {0, 1000}},
        {"confirm_frames", {1, 10}}, {"event_cooldown_seconds", {1, 3600}},
        {"capture_interval_seconds", {2, 3600}}, {"retention_days", {1, 90}},
        {"capture_min_detection_score", {.5, .99}}, {"capture_min_face_pixels", {40, 400}},
        {"capture_min_eye_distance", {8, 160}}, {"capture_min_sharpness", {0, 1000}},
        {"capture_confirm_frames", {1, 10}}, {"capture_duplicate_seconds", {0, 3600}},
        {"max_captures", {50, 10000}}, {"max_storage_mb", {16, 1024}}};
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        const auto found = bounds.find(it.key());
        if (found != bounds.end()) {
            if (!it.value().is_number()) invalid(it.key() + " must be numeric.");
            const double value = it.value().get<double>();
            const bool fractional = it.key() == "detection_threshold" || it.key() == "match_threshold" ||
                it.key() == "match_margin" || it.key() == "capture_min_detection_score";
            if (!std::isfinite(value) || value < found->second.first || value > found->second.second ||
                (!fractional && std::floor(value) != value))
                invalid(it.key() + " is outside the supported range.");
            if (it.key() == "detector_width" && value != 320 && value != 480 && value != 640)
                invalid("detector_width must be 320, 480 or 640.");
            previous[it.key()] = fractional ? Json(value) : Json(static_cast<int>(value));
        } else if (it.key() == "detector_backend") {
            if (!it.value().is_string() ||
                (it.value() != "cpu" && it.value() != "auto" && it.value() != "dlpu"))
                invalid("Detector backend must be cpu, auto or dlpu.");
            previous[it.key()] = it.value();
        } else if (it.key() == "webhook_enabled" || it.key() == "axis_events_enabled") {
            if (!it.value().is_boolean()) invalid(it.key() + " must be true or false.");
            previous[it.key()] = it.value();
        } else if (it.key() == "webhook_url" || it.key() == "webhook_token") {
            const auto value = text_field(patch, it.key().c_str(), it.key() == "webhook_url" ? 2048 : 512);
            if (std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32 || c == 127; }))
                invalid("Webhook fields cannot contain control characters.");
            previous[it.key()] = value;
        } else {
            try {
                if (!apply_v4_setting(previous, patch, it.key())) invalid("Unsupported setting: " + it.key());
            } catch (const std::invalid_argument& error) { invalid(error.what()); }
        }
    }
    if (previous.dump().size() > 65536) invalid("Settings exceed the storage limit.");
    return previous;
}
EventConfig to_event_config(const Json& settings) {
    EventConfig config;
    config.axis_events = settings.at("axis_events_enabled");
    config.webhook_enabled = settings.at("webhook_enabled");
    config.webhook_url = settings.at("webhook_url");
    config.webhook_token = settings.at("webhook_token");
    apply_event_settings(config, settings);
    return config;
}
Json public_settings(Json settings) {
    settings["webhook_token_set"] = !settings.at("webhook_token").get<std::string>().empty();
    settings.erase("webhook_token");
    return settings;
}
Json empty_gallery() {
    return {{"schema_version", 1}, {"model_sha256", ModelHash}, {"embedding_dimension", Dimension},
        {"people", Json::array()}, {"groups", Json::array()}};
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
std::string ascii_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : static_cast<char>(c);
    });
    return value;
}
// ISO dates compare lexicographically after validating zero padding and
// calendar bounds. Validity windows and history filters are UTC, inclusive.
std::string utc_date(const std::string& value) {
    if (value.empty()) return {};
    if (value.size() != 10 || value[4] != '-' || value[7] != '-') invalid("Dates must use YYYY-MM-DD.");
    for (std::size_t i = 0; i < value.size(); ++i)
        if (i != 4 && i != 7 && (value[i] < '0' || value[i] > '9')) invalid("Dates must use YYYY-MM-DD.");
    const int year = std::stoi(value.substr(0, 4)), month = std::stoi(value.substr(5, 2)), day = std::stoi(value.substr(8));
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    const int days[] = {0, 31, leap ? 29 : 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year < 1 || month < 1 || month > 12 || day < 1 || day > days[month]) invalid("Choose a valid calendar date.");
    return value;
}
bool active_on(bool enabled, const std::string& from, const std::string& until, const std::string& today) {
    return enabled && (from.empty() || from <= today) && (until.empty() || today <= until);
}
void patch_profile(Json& person, const Json& body) {
    for (const auto* field : {"enabled", "valid_from", "valid_until", "notes", "group_ids"})
        if (body.contains(field)) person[field] = body.at(field);
}
Json new_person(const Json& body, const Json& people, const std::string& id) {
    const auto name = name_field(body);
    if (people.size() >= MaxPeople) invalid("The gallery is limited to 1000 people.");
    for (const auto& p : people) if (ascii_lower(p.at("name")) == ascii_lower(name))
        invalid("That name already exists. Add references to the existing person.");
    Json person{{"id", id}, {"name", name}, {"templates", Json::array()},
        {"reference_images", Json::array()}, {"references", Json::array()}, {"primary_reference_id", ""},
        {"group_ids", Json::array()}, {"created_at", iso_time()}};
    patch_profile(person, body);
    return person;
}
std::string color_field(const Json& group) {
    if (!group.contains("color")) return "#3985ff";
    auto color = text_field(group, "color", 7);
    if (color.size() != 7 || color[0] != '#' || color.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos)
        invalid("Group color must use #RRGGBB.");
    return color;
}
std::string created_field(const Json& object) {
    const auto created = object.contains("created_at") ? text_field(object, "created_at", 64) : iso_time();
    if (std::any_of(created.begin(), created.end(), [](unsigned char c) { return c < 32 || c == 127; }))
        invalid("Reference timestamps cannot contain controls.");
    return created;
}
Json validated_group_ids(const Json& value, const std::set<std::string>& allowed) {
    if (!value.is_array() || value.size() > MaxGroups) invalid("Invalid group membership list.");
    std::set<std::string> selected;
    Json output = Json::array();
    for (const auto& entry : value) {
        if (!entry.is_string()) invalid("Group identifiers must be text.");
        const auto id = entry.get<std::string>();
        if (!valid_id(id, 'g') || !allowed.count(id) || !selected.insert(id).second)
            invalid("Select existing groups without duplicates.");
        output.push_back(id);
    }
    return output;
}
// Reference metadata is aligned with templates. In 0.2.0–0.2.3, the images
// array represented a suffix: legacy embeddings were imported first, then GUI
// references appended an embedding and a JPEG together. Keep that relationship
// when assigning stable identifiers to old, photograph-free references.
Json validated_gallery(const Json& input) {
    if (!input.is_object() || !input.contains("schema_version") || !input.at("schema_version").is_number_integer() || input.at("schema_version") != 1 ||
        input.value("model_sha256", "") != ModelHash || !input.contains("embedding_dimension") ||
        !input.at("embedding_dimension").is_number_integer() || input.at("embedding_dimension") != Dimension ||
        !input.contains("people") || !input.at("people").is_array() || input.at("people").size() > MaxPeople)
        invalid("This is not a compatible SFace enrollment gallery (schema 1, dimension 128).");
    Json output = empty_gallery();
    const auto groups = input.value("groups", Json::array());
    if (!groups.is_array() || groups.size() > MaxGroups) invalid("The gallery supports at most 50 groups.");
    std::set<std::string> group_ids, group_names;
    for (const auto& group : groups) {
        if (!group.is_object()) invalid("Each group must be an object.");
        const auto id = text_field(group, "id", 40);
        const auto name = name_field(group, false);
        if (!valid_id(id, 'g') || !group_ids.insert(id).second || !group_names.insert(ascii_lower(name)).second)
            invalid("Group names and identifiers must be unique.");
        output["groups"].push_back({{"id", id}, {"name", name}, {"color", color_field(group)}, {"created_at", created_field(group)}});
    }
    std::set<std::string> names, ids, reference_ids, image_ids;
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
        if (count > MaxTemplates) invalid("The gallery supports at most 2000 reference templates.");
        auto images = person.value("reference_images", Json::array());
        if (!images.is_array() || images.size() > templates.size()) invalid("Invalid reference image list.");
        Json refs = Json::array();
        if (person.contains("references")) {
            refs = person.at("references");
            if (!refs.is_array() || refs.size() != templates.size()) invalid("Reference metadata must match the template list.");
        } else {
            for (std::size_t i = 0; i < templates.size(); ++i) {
                const auto offset = templates.size() - images.size();
                const auto image = i < offset ? std::string() : images.at(i - offset).get<std::string>();
                refs.push_back({{"id", image.empty() ? new_id('r') : image}, {"image_id", image}});
            }
        }
        Json normalized_refs = Json::array(), normalized_images = Json::array();
        std::string first_photo;
        std::set<std::string> photographed_refs;
        for (const auto& ref : refs) {
            if (!ref.is_object()) invalid("Reference metadata must be an object.");
            const auto ref_id = text_field(ref, "id", 40);
            const auto image_id = text_field(ref, "image_id", 40);
            if (!valid_id(ref_id, 'r') || !reference_ids.insert(ref_id).second)
                invalid("Reference identifiers must be valid and unique.");
            if (!image_id.empty()) {
                if (!valid_id(image_id, 'r') || !image_ids.insert(image_id).second)
                    invalid("Reference image identifiers must be valid and unique.");
                normalized_images.push_back(image_id);
                photographed_refs.insert(ref_id);
                if (first_photo.empty()) first_photo = ref_id;
            }
            normalized_refs.push_back({{"id", ref_id}, {"image_id", image_id}});
        }
        if (person.contains("reference_images") && images != normalized_images)
            invalid("Reference image metadata is inconsistent.");
        auto primary = person.contains("primary_reference_id") ? text_field(person, "primary_reference_id", 40) : first_photo;
        if (primary.empty()) primary = first_photo;
        if (!primary.empty() && !photographed_refs.count(primary))
            invalid("The primary reference must have a stored image.");
        const auto from = utc_date(person.value("valid_from", ""));
        const auto until = utc_date(person.value("valid_until", ""));
        if (!until.empty() && until < from) invalid("The end date must be on or after the start date.");
        const auto notes = person.contains("notes") ? text_field(person, "notes", 1024) : std::string{};
        if (person.contains("enabled") && !person.at("enabled").is_boolean()) invalid("Enabled must be true or false.");
        output["people"].push_back({{"id", id}, {"name", name}, {"templates", std::move(templates)},
            {"valid_from", from}, {"valid_until", until}, {"enabled", person.value("enabled", true)}, {"notes", notes},
            {"reference_images", normalized_images}, {"references", normalized_refs}, {"primary_reference_id", primary},
            {"group_ids", validated_group_ids(person.value("group_ids", Json::array()), group_ids)},
            {"created_at", created_field(person)}});
    }
    return output;
}
void append_reference(Json& person, const std::vector<float>& embedding, const std::string& reference_id) {
    person["templates"].push_back(embedding);
    person["reference_images"].push_back(reference_id);
    person["references"].push_back({{"id", reference_id}, {"image_id", reference_id}});
    if (person.value("primary_reference_id", "").empty()) person["primary_reference_id"] = reference_id;
}
double dot(const std::vector<float>& a, const std::vector<float>& b) {
    double score = 0;
    for (std::size_t k = 0; k < Dimension; ++k) score += static_cast<double>(a[k]) * b[k];
    return std::clamp(score, -1., 1.);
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
        {"similarity", e.similarity}, {"group_ids", e.group_ids}, {"zone_id", e.zone_id},
        {"quality", e.quality}, {"face_count", e.face_count}, {"delivery", Json::object()}};
}
Json channel_json(const EventChannelSnapshot& c) {
    return {{"enabled", c.enabled}, {"ready", c.ready}, {"queued", c.queued}, {"sent", c.sent},
        {"delivered", c.sent}, {"failed", c.failed}, {"dropped", c.dropped}, {"pending", c.pending},
        {"filtered", c.filtered}, {"retries", c.retries},
        {"last_http", c.last_http_status}, {"error", c.last_error}, {"last_delivery_at", c.last_delivery_at}};
}
}  // namespace

class LabRuntime::Impl {
public:
    struct Capture { Json metadata; std::vector<float> embedding; std::uint64_t bytes = 0; };
    struct PendingCapture {
        FaceSample sample;
        Json quality;
        std::int64_t created_ms = 0;
        std::string person_id, name;
        double similarity = 0;
    };
    struct Track {
        std::string id, candidate, capture_id, zone;
        std::vector<float> last_embedding;
        facelab::NormalizedBox box{};
        Clock::time_point last_seen{}, last_capture{}, last_event{};
        unsigned streak = 0;
        CaptureWindow capture_window;
        std::optional<PendingCapture> best_capture;
    };
    struct Frame {
        std::uint64_t seq;
        std::string jpeg, timestamp;
        Clock::time_point at;
        Json faces;
    };
    static constexpr auto preview_lease = std::chrono::seconds(3);
    static constexpr auto preview_interval = std::chrono::milliseconds(125);
    void expire_previews(Clock::time_point now) {
        while (!frames.empty() && now - frames.front().at >= preview_lease) frames.pop_front();
    }
    struct PersonVectors {
        std::string id, name, valid_from, valid_until;
        bool enabled;
        std::vector<std::string> groups;
        std::vector<std::vector<float>> templates;
        explicit PersonVectors(const Json& p)
            : id(p.at("id")), name(p.at("name")), valid_from(p.at("valid_from")), valid_until(p.at("valid_until")),
              enabled(p.at("enabled")), groups(p.at("group_ids").get<std::vector<std::string>>()),
              templates(p.at("templates").get<std::vector<std::vector<float>>>()) {}
    };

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
        ++gallery_revision;
        rebuild_vectors();
        tracks.clear();
        // Save assigned IDs for galleries imported from the v0.1 Python tool.
        atomic_file(root / "gallery.json", gallery.dump());
        prune_people_files();
    }
    void rebuild_vectors() {
        vectors.clear();
        for (const auto& person : gallery.at("people"))
            vectors.emplace_back(person);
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
            const auto lhs = a.metadata.at("created_ms").get<std::int64_t>();
            const auto rhs = b.metadata.at("created_ms").get<std::int64_t>();
            if (lhs != rhs) return lhs < rhs;
            // Simultaneous captures share a timestamp. new_id appends the
            // zero-padded monotonic counter after the randomized prefix.
            const auto& x = a.metadata.at("id").get_ref<const std::string&>();
            const auto& y = b.metadata.at("id").get_ref<const std::string&>();
            const auto order = x.compare(17, 16, y, 17, 16);
            return order == 0 ? x < y : order < 0;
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
        capture_duplicates.forget(id);
        for (auto& track : tracks) if (track.capture_id == id) track.capture_id.clear();
        const auto clear_id = [&](Json& list) {
            for (auto& face : list) if (face.value("capture_id", "") == id) face["capture_id"] = "";
        };
        clear_id(faces);
        for (auto& frame : frames) clear_id(frame.faces);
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
        const auto today = iso_time().substr(0, 10);
        for (const auto& p : gallery.at("people")) {
            Json references = Json::array();
            for (const auto& ref : p.at("references")) {
                const bool has_image = !ref.at("image_id").get<std::string>().empty();
                references.push_back({{"id", ref.at("id")}, {"has_image", has_image},
                    {"image_url", has_image ? "api.cgi?op=reference&id=" + ref.at("id").get<std::string>() : ""},
                    {"primary", ref.at("id") == p.at("primary_reference_id")}});
            }
            output.push_back({{"id", p.at("id")}, {"name", p.at("name")}, {"templates", p.at("templates").size()},
                {"portrait_url", p.at("primary_reference_id").get<std::string>().empty() ? "" : "api.cgi?op=reference&id=" + p.at("primary_reference_id").get<std::string>()},
                {"created_at", p.at("created_at")}, {"references", std::move(references)},
                {"enabled", p.at("enabled")}, {"notes", p.at("notes")}, {"valid_from", p.at("valid_from")},
                {"valid_until", p.at("valid_until")}, {"active", active_on(p.at("enabled"), p.at("valid_from"), p.at("valid_until"), today)},
                {"primary_reference_id", p.at("primary_reference_id")}, {"group_ids", p.at("group_ids")}});
        }
        return output;
    }
    Json public_groups() const {
        Json output = Json::array();
        std::map<std::string, std::size_t> members;
        for (const auto& p : vectors) for (const auto& id : p.groups) ++members[id];
        for (const auto& group : gallery.at("groups")) {
            const auto count = members[group.at("id").get<std::string>()];
            output.push_back({{"id", group.at("id")}, {"name", group.at("name")}, {"color", group.at("color")}, {"member_count", count}});
        }
        return output;
    }
    Json history(const std::map<std::string, std::string>& query) {
        prune();
        const auto get = [&](const char* key) {
            auto it = query.find(key);
            return it == query.end() ? std::string{} : it->second;
        };
        const auto number = [&](const char* key, double low, double high, double fallback, bool decimal = false) {
            const auto raw = get(key);
            if (raw.empty()) return fallback;
            const auto parsed = Json::parse(raw, nullptr, false);
            if (!parsed.is_number() || (!decimal && !parsed.is_number_integer())) invalid("Invalid history filter.");
            const auto value = parsed.get<double>();
            if (!std::isfinite(value) || value < low || value > high) invalid("History filter out of range.");
            return value;
        };
        const auto offset = static_cast<std::size_t>(number("offset", 0, 10000, 0));
        const auto limit = static_cast<std::size_t>(number("limit", 1, 250, 50));
        const auto min_similarity = number("min_similarity", 0, 1, -1, true);
        const auto min_quality = number("min_quality", 0, 100, 0);
        const auto person = get("person_id"), group = get("group_id"), state = get("state"), zone = get("zone");
        const auto term = ascii_lower(get("q")), review = get("review");
        const auto from = utc_date(get("from")), to = utc_date(get("to"));
        if ((!to.empty() && to < from) || (!person.empty() && !valid_id(person, 'p')) ||
            (!group.empty() && !valid_id(group, 'g')) ||
            (!state.empty() && state != "recognized" && state != "unknown" && state != "low_quality") ||
            (!review.empty() && review != "wrong" && review != "correct" && review != "unreviewed"))
            invalid("Invalid history filter.");
        Json page = Json::array();
        std::size_t total = 0;
        for (auto it = captures.rbegin(); it != captures.rend(); ++it) {
            const auto& item = it->metadata;
            if ((!state.empty() && item.value("state", "") != state) ||
                (!person.empty() && item.value("person_id", "") != person) ||
                (!zone.empty() && item.value("zone", "") != zone) ||
                (!review.empty() && item.value("review", "unreviewed") != review) ||
                (min_similarity > -1 && item.value("similarity", -1.) < min_similarity) ||
                (min_quality > 0 && (!item.contains("quality") || item.at("quality").value("score", 0.) < min_quality))) continue;
            if (!group.empty()) {
                if (!item.contains("group_ids")) continue;
                const auto& groups = item.at("group_ids");
                if (std::find(groups.begin(), groups.end(), group) == groups.end()) continue;
            }
            if (!from.empty() || !to.empty()) {
                const auto day = item.value("timestamp", "").substr(0, 10);
                if (day < from || (!to.empty() && day > to)) continue;
            }
            if (!term.empty() && ascii_lower(item.value("name", "") + " " + item.value("state", "") + " " +
                    item.value("zone", "") + " " + item.value("id", "") + " " + item.value("track_id", "")).find(term)
                    == std::string::npos) continue;
            if (total++ >= offset && page.size() < limit) page.push_back(item);
        }
        return {{"ok", true}, {"offset", offset}, {"limit", limit}, {"total", total}, {"captures", std::move(page)}};
    }

    // Process CPU time covers all application threads. 100% represents one
    // logical core. Kernels which restrict procfs leave RSS unavailable.
    void measure_process() {
        const auto now = Clock::now();
        const auto elapsed = std::chrono::duration<double>(now - last_measurement).count();
        if (elapsed < .5 && measured) return;
        std::timespec ts{};
        if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0) {
            const double seconds = ts.tv_sec + ts.tv_nsec * 1e-9;
            if (last_cpu_seconds >= 0 && elapsed > 0) process_cpu = std::max(0., (seconds - last_cpu_seconds) * 100 / elapsed);
            last_cpu_seconds = seconds;
        } else { process_cpu = nullptr; last_cpu_seconds = -1; }
        std::uint64_t virtual_pages = 0, resident_pages = 0;
        const auto page_size = sysconf(_SC_PAGESIZE);
        std::ifstream statm("/proc/self/statm");
        if (page_size > 0 && statm >> virtual_pages >> resident_pages) process_rss = resident_pages * page_size;
        else process_rss = nullptr;
        last_measurement = now;
        measured = true;
    }
    Json snapshot() {
        prune();
        measure_process();
        Json history = Json::array();
        for (auto it = captures.rbegin(); it != captures.rend() && history.size() < 100; ++it) history.push_back(it->metadata);
        Json recent_events = Json::array();
        for (auto it = event_history.rbegin(); it != event_history.rend() && recent_events.size() < 100; ++it) recent_events.push_back(*it);
        const auto integrations = events.snapshot();
        const auto now = Clock::now();
        const auto age = std::chrono::duration<double>(now - last_frame_time).count();
        expire_previews(now);
        Json preview = nullptr;
        if (running && !faulted && !frames.empty()) {
            const auto& f = frames.back();
            preview = {{"frame_seq", f.seq}, {"frame_at", f.timestamp}, {"faces", f.faces},
                       {"frame_age_seconds", std::chrono::duration<double>(now - f.at).count()}};
        }
        return {{"ok", true}, {"version", "0.4.1"}, {"camera", {{"width", width}, {"height", height},
                {"backend", acceleration.active() ? "DLPU + CPU" : acceleration.detector_backend == "none" ? "Waiting" : "CPU"},
                {"cpu_threads_available", cpu_threads_available()}}},
            {"status", {{"running", running && !faulted && frame_seq > 0 && age < 5 && acceleration.detector_backend != "none"}, {"gallery_people", gallery.at("people").size()},
                {"fps", !running || faulted || age >= 5 || acceleration.detector_backend == "none" ? 0 : fps},
                {"preview", std::move(preview)},
                {"inference_ms", acceleration.detector_backend == "none" ? 0 : inference_ms}, {"frame_seq", frame_seq}, {"frame_at", frame_at},
                {"frame_age_seconds", frame_seq ? age : -1.0}, {"uptime_s", std::chrono::duration<double>(Clock::now() - started).count()},
                {"process_cpu_percent", process_cpu}, {"process_rss_bytes", process_rss},
                {"storage_bytes", storage_bytes}, {"storage_limit_bytes", config.at("max_storage_mb").get<std::uint64_t>() * MiB},
                {"captures_count", captures.size()}, {"error", error}, {"storage_error", storage_error},
                {"capture_policy", {{"focus_rejected", capture_focus_rejected}, {"crop_encodes", crop_encodes},
                    {"quality_rejected", capture_quality_rejected}, {"collecting", capture_collecting},
                    {"duplicates_suppressed", capture_duplicates_suppressed}, {"saved", capture_saved}}},
                {"acceleration", {{"requested_backend", acceleration.requested_backend}, {"state", acceleration.state},
                    {"detector_backend", acceleration.detector_backend}, {"recognition_backend", acceleration.recognition_backend},
                    {"model_name", acceleration.model_name}, {"model_sha256", acceleration.model_sha256},
                    {"model_calibration", acceleration.model_calibration}, {"available", acceleration.available},
                    {"load_ms", acceleration.load_ms}, {"inference_ms", acceleration.inference_ms}, {"error", acceleration.error}}},
                {"performance", {{"requested_fps", performance.requested_fps}, {"cpu_threads", performance.cpu_threads},
                    {"detector_backend", performance.detector_backend}, {"frame_seq", performance_frame_seq},
                    {"detector_width", performance.detector_width}, {"detector_ms", performance.detector_ms},
                    {"recognition_ms", performance.recognition_ms}, {"preview_ms", performance.preview_ms},
                    {"total_ms", performance.total_ms}, {"skipped_capture_frames", performance.skipped_capture_frames},
                    {"capture_request", performance.capture_request}, {"capture_note", performance.capture_note},
                    {"capture_resolutions", performance.capture_resolutions}, {"performance_profile", performance.performance_profile},
                    {"target_fps", performance.target_fps}, {"tile_passes", performance.tile_passes},
                    {"excluded_faces", performance.excluded_faces}, {"motion_paused", performance.motion_paused},
                    {"preview_encoded", performance.preview_encoded}, {"sparse_nv12", performance.sparse_nv12},
                    {"source_ms", performance.source_ms}, {"capture_copy_ms", performance.capture_copy_ms},
                    {"preview_width", performance.preview_width}, {"preview_height", performance.preview_height},
                    {"dlpu_active", acceleration.active()}}}}},
            {"faces", age < 5 ? faces : Json::array()}, {"captures", history}, {"people", public_people()}, {"groups", public_groups()},
            {"events", recent_events}, {"settings", public_settings(config)},
            {"integrations", {{"axis", channel_json(integrations.axis)}, {"webhook", channel_json(integrations.webhook)},
                {"mqtt", {{"mode", "camera"}, {"status", integrations.mqtt_status}, {"topic_filter", integrations.mqtt_topic_filter},
                    {"setup_url", "/camera/index.html"}}}}}};
    }
    // Allow a deliberate override for close relatives or poor prior
    // references. A warning alone must never silently mutate the gallery.
    std::optional<HttpResponse> duplicate_warning(const std::string& id, const std::vector<float>& embedding,
                                                   const Json& body) const {
        if (body.value("allow_duplicate", false)) return std::nullopt;
        const PersonVectors* match = nullptr;
        double best = std::max(.65, config.at("match_threshold").get<double>());
        for (const auto& other : vectors) {
            if (other.id == id) continue;
            for (const auto& ref : other.templates) {
                const auto similarity = dot(embedding, ref);
                if (similarity >= best) { best = similarity; match = &other; }
            }
        }
        if (!match) return std::nullopt;
        return json_response({{"ok", false}, {"error", "possible_duplicate"}, {"person_id", match->id},
            {"person_name", match->name}, {"similarity", best},
            {"message", "A close match to " + match->name + " already exists. Confirm to add anyway."}}, 409);
    }
    void check_backup_limit(const Json& candidate, const std::vector<std::pair<std::string, std::string>>& additions,
                            std::size_t serialized_bytes = 0) const {
        std::map<std::string, std::size_t> sizes;
        for (const auto& pair : additions) sizes[pair.first] = pair.second.size();
        auto bytes = serialized_bytes ? serialized_bytes : candidate.dump().size();
        for (const auto& person : candidate.at("people")) {
            for (const auto& image : person.at("reference_images")) {
                const auto id = image.get<std::string>();
                const auto size = sizes.count(id) ? sizes.at(id) : fs::file_size(root / "people" / (id + ".jpg"));
                bytes += ((size + 2) / 3) * 4;
            }
        }
        if (bytes > MaxBackupPayload) invalid("The gallery would exceed the backup limit. Remove some reference photos first.");
    }
    void save_gallery(Json replacement) {
        replacement = validated_gallery(replacement);
        const auto serialized = replacement.dump();
        check_backup_limit(replacement, {}, serialized.size());
        if (serialized.size() > 16 * MiB) invalid("The enrollment gallery exceeds its storage limit.");
        std::vector<PersonVectors> replacement_vectors;
        for (const auto& person : replacement.at("people"))
            replacement_vectors.emplace_back(person);
        auto cleared_faces = Json::array();
        atomic_file(root / "gallery.json", serialized);
        gallery = std::move(replacement);
        ++gallery_revision;
        vectors = std::move(replacement_vectors);
        tracks.clear();
        capture_duplicates = CaptureDuplicates{};
        faces = std::move(cleared_faces);
        frames.clear();
        prune_people_files();
    }
    void remember_event(const RecognitionEvent& event) {
        if (!config.at("save_events").get<bool>()) return;
        event_history.push_back(event_json(event));
        while (event_history.size() > 500) event_history.erase(event_history.begin());
        events_dirty = true;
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
    std::mutex upload_mutex;
    UploadProcessor upload_processor;
    std::uint64_t gallery_revision = 0;
    Json config, gallery, faces = Json::array(), event_history = Json::array();
    std::vector<PersonVectors> vectors;
    std::deque<Capture> captures;
    std::vector<Track> tracks;
    CaptureDuplicates capture_duplicates;
    std::uint64_t capture_quality_rejected = 0, capture_collecting = 0;
    std::uint64_t capture_duplicates_suppressed = 0, capture_saved = 0;
    std::uint64_t capture_focus_rejected = 0, crop_encodes = 0;
    std::deque<Frame> frames;
    std::deque<Clock::time_point> frame_times;
    Clock::time_point preview_until{};
    Clock::time_point started = Clock::now(), last_frame_time = Clock::now(), last_event_save = Clock::now();
    std::uint64_t frame_seq = 0, storage_bytes = 0;
    std::string frame_at, error, storage_error;
    int width = 1280, height = 720;
    double fps = 0, inference_ms = 0;
    PerformanceSample performance;
    std::uint64_t performance_frame_seq = 0;
    AccelerationStatus acceleration;
    bool running = true, events_dirty = false;
    Clock::time_point last_measurement = Clock::now();
    double last_cpu_seconds = -1;
    Json process_cpu, process_rss;
    bool measured = false;
    int last_face_count = 0, pending_count = 0, count_observations = 0;
    bool faulted = false;

    std::optional<RecognitionEvent> transition_health() {
        const bool failed = !error.empty() ||
            (acceleration.detector_backend == "none" && !acceleration.error.empty());
        if (failed == faulted) return std::nullopt;
        faulted = failed;
        if (failed) { tracks.clear(); faces = Json::array(); frames.clear(); frame_times.clear(); fps = 0; }
        const std::string type = failed ? "fault" : "recovered";
        if (!event_rule_enabled(config, type)) return std::nullopt;
        RecognitionEvent event;
        event.id = new_id('e'); event.timestamp = iso_time(); event.type = type;
        remember_event(event);
        return event;
    }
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
void LabRuntime::set_upload_processor(UploadProcessor processor) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->upload_processor = std::move(processor);
}
bool LabRuntime::preview_requested() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    const auto now = Clock::now();
    impl_->expire_previews(now);
    return impl_->running && now < impl_->preview_until &&
        (impl_->frames.empty() || now - impl_->frames.back().at >= Impl::preview_interval);
}
void LabRuntime::record_performance(const PerformanceSample& performance) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->performance = performance;
    impl_->performance_frame_seq = impl_->frame_seq;
    impl_->inference_ms = performance.total_ms;
}
void LabRuntime::record_acceleration(const AccelerationStatus& acceleration) {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->acceleration = acceleration;
}
void LabRuntime::set_error(const std::string& error) {
    std::unique_lock<std::mutex> lock(impl_->mutex);
    impl_->error = error;
    const auto event = impl_->transition_health();
    lock.unlock();
    if (!error.empty()) impl_->events.set_presence(false);
    if (event) impl_->events.emit(*event);
}
void LabRuntime::set_running(bool running) {
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->running = running;
        if (!running) {
            impl_->faces = Json::array(); impl_->tracks.clear(); impl_->frames.clear();
            impl_->frame_times.clear(); impl_->fps = 0; impl_->preview_until = {};
        }
    }
    if (!running) impl_->events.set_presence(false);
}
void LabRuntime::reload_gallery() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    // Revoked or invalid data must never leave the old identity table active.
    ++impl_->gallery_revision;
    impl_->gallery = empty_gallery();
    impl_->vectors.clear();
    impl_->capture_duplicates = CaptureDuplicates{};
    impl_->tracks.clear();
    impl_->faces = Json::array();
    impl_->frames.clear();
    impl_->load_gallery();
}
void LabRuntime::flush() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->save_events_if_due(true);
}

std::vector<VisibleFace> LabRuntime::publish_frame(std::vector<FaceSample> samples,
    std::string jpeg, int width, int height, double inference_ms,
    const PerformanceSample* performance, const AccelerationStatus* acceleration) {
    auto& r = *impl_;
    std::vector<RecognitionEvent> emissions;
    std::vector<VisibleFace> visible;
    const auto now = Clock::now();
    const auto wall_now = now_ms();
    const auto steady_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    {
        std::lock_guard<std::mutex> lock(r.mutex);
        if (r.width != width || r.height != height) {
            r.frames.clear();
            r.frame_times.clear();
        }
        r.width = width; r.height = height;
        // Count processed intervals over elapsed time. Averaging reciprocals
        // of individual frame times overstates FPS during a burst or stall.
        r.frame_times.push_back(now);
        while (r.frame_times.size() > 96 || (r.frame_times.size() > 2 &&
               now - r.frame_times[1] >= std::chrono::seconds(2))) r.frame_times.pop_front();
        const auto elapsed = std::chrono::duration<double>(now - r.frame_times.front()).count();
        r.fps = elapsed > 0 ? (r.frame_times.size() - 1) / elapsed : 0;
        r.last_frame_time = now;
        r.frame_at = iso_time(wall_now);
        r.inference_ms = inference_ms;
        ++r.frame_seq;
        if (performance) { r.performance = *performance; r.performance_frame_seq = r.frame_seq; }
        if (acceleration) r.acceleration = *acceleration;
        if (auto health = r.transition_health()) emissions.push_back(std::move(*health));
        const auto today = r.frame_at.substr(0, 10);
        if (r.faulted || (performance && performance->motion_paused)) {
            r.tracks.clear();
            samples.clear();
        }
        // A zone can change while a frame is being evaluated. Recheck before
        // exposing any face, including via presence or a count rule.
        samples.erase(std::remove_if(samples.begin(), samples.end(), [&](FaceSample& sample) {
            const auto zone = edge::zone_for(sample.box, r.config.at("zones"));
            sample.zone = zone.name;
            return !zone.allow || zone.min_size > std::min(sample.face_width, sample.face_height);
        }), samples.end());
        r.expire_previews(now);
        r.faces = Json::array();
        r.prune();
        const CaptureQualityLimits capture_limits{
            r.config.at("capture_min_detection_score"), r.config.at("capture_min_face_pixels"),
            r.config.at("capture_min_eye_distance"), r.config.at("capture_min_sharpness"),
            r.config.at("capture_min_focus")};
        const bool saving = r.config.at("save_captures");
        const auto threshold = r.config.at("match_threshold").get<double>();
        const auto margin = r.config.at("match_margin").get<double>();
        std::set<std::string> matched;
        for (auto& sample : samples) {
            const bool embedding_ok = valid_embedding(sample.embedding);
            auto track = r.tracks.end();
            double best_association = .20;
            for (auto it = r.tracks.begin(); it != r.tracks.end(); ++it) {
                if (matched.count(it->id) || now - it->last_seen > std::chrono::seconds(3)) continue;
                if (it->zone != sample.zone) continue;
                const auto iou = overlap(it->box, sample.box);
                // Appearance breaks ties for crossing paths. A sudden change
                // in the same box must start its own confirmation window.
                double association = iou;
                if (embedding_ok && !it->last_embedding.empty()) {
                    if (iou < .05) continue;
                    const auto similarity = dot(sample.embedding, it->last_embedding);
                    if (similarity < .35) continue;
                    association = .6 * iou + .4 * similarity;
                }
                if (association > best_association) { best_association = association; track = it; }
            }
            if (track == r.tracks.end()) {
                // At most one bounded JPEG candidate per track; do not allow
                // detector noise to grow the pending-image working set.
                if (r.tracks.size() >= 128) {
                    const auto oldest = std::min_element(r.tracks.begin(), r.tracks.end(),
                        [](const auto& a, const auto& b) { return a.last_seen < b.last_seen; });
                    r.tracks.erase(oldest);
                }
                Impl::Track created;
                created.id = new_id('t'); created.zone = sample.zone;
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
            if (!std::isfinite(sample.detection_score) || sample.detection_score > 1 ||
                sample.detection_score < r.config.at("detection_threshold").get<double>()) reason("low_detection_score");
            if (!std::isfinite(sample.face_width) || !std::isfinite(sample.face_height) ||
                std::min(sample.face_width, sample.face_height) < r.config.at("min_face_pixels").get<int>()) reason("face_too_small");
            if (!std::isfinite(sample.eye_distance) || sample.eye_distance < r.config.at("min_eye_distance").get<int>()) reason("eyes_too_close");
            if (!std::isfinite(sample.blur) || sample.blur < r.config.at("min_blur").get<int>()) reason("image_blurred");
            const CaptureMeasurements measurements{sample.detection_score, sample.face_width,
                sample.face_height, sample.eye_distance, sample.blur, sample.focus_score};
            double quality_score = sample.quality_score == -1 ? 100 * capture_quality_rank(measurements) : sample.quality_score;
            if (!std::isfinite(quality_score) || quality_score < 0 || quality_score > 100) {
                quality_score = 0;
                reason("invalid_quality");
            }
            if (quality_score < r.config.at("min_quality_score").get<int>()) reason("low_quality_score");
            if (!embedding_ok && sample.quality_reasons.empty()) reason("not_evaluated");
            const bool eligible = embedding_ok && sample.quality_reasons.empty();
            facelab::RecognitionResult result;
            std::string person_id;
            std::vector<std::string> groups;
            if (eligible) {
                track->last_embedding = sample.embedding;
                facelab::IdentityRanking ranking;
                const Impl::PersonVectors* winner = nullptr;
                for (const auto& person : r.vectors) {
                    if (!active_on(person.enabled, person.valid_from, person.valid_until, today)) continue;
                    double best = -1.;
                    for (const auto& reference : person.templates) best = std::max(best, dot(sample.embedding, reference));
                    if (ranking.observe_person(person.name, static_cast<float>(best))) winner = &person;
                }
                result = ranking.decide(threshold, margin);
                if (result.known && winner) {
                    person_id = winner->id;
                    groups = winner->groups;
                }
            }
            if (eligible && !result.ambiguous) {
                const auto candidate = result.known ? person_id : "unknown";
                if (track->candidate != candidate) {
                    track->capture_id.clear();
                    track->capture_window.reset();
                    track->best_capture.reset();
                    track->last_capture = now - std::chrono::hours(24);
                }
                track->streak = track->candidate == candidate ? std::min(track->streak + 1, 1000000U) : 1;
                track->candidate = candidate;
            } else {
                track->streak = 0; track->candidate.clear(); track->capture_id.clear();
                track->capture_window.reset(); track->best_capture.reset();
            }
            // Require an extra consecutive vote near either decision boundary.
            // Every frame must independently clear the threshold and margin.
            auto required = r.config.at("confirm_frames").get<unsigned>();
            if (result.known && required > 1 && required < 10 && (result.score < threshold + .025 ||
                result.score - result.runner_up_score < margin + .02)) ++required;
            const bool stable = eligible && !result.ambiguous && track->streak >= required;
            const auto state = !eligible ? "low_quality" : result.ambiguous ? "ambiguous" :
                !stable ? "pending" : result.known ? "recognized" : "unknown";
            const auto display_name = stable && result.known ? result.name : "";
            Json quality{{"face_width", sample.face_width}, {"face_height", sample.face_height},
                {"eye_distance", sample.eye_distance}, {"blur", sample.blur}, {"reasons", sample.quality_reasons},
                {"score", std::lround(quality_score)}, {"brightness", sample.brightness}, {"contrast", sample.contrast},
                {"crop_width", sample.crop_width}, {"crop_height", sample.crop_height}};
            if (capture_focus_passes(sample.focus_score, 0))
                quality["focus"] = std::lround(sample.focus_score);
            if (saving && eligible && !capture_focus_passes(sample.focus_score, capture_limits.focus)) {
                ++r.capture_focus_rejected;
                quality["capture_reasons"] = Json::array({"low_focus"});
            }
            bool capture_eligible = saving && eligible && !result.ambiguous &&
                capture_quality_passes(measurements, capture_limits) &&
                (sample.encode_crop || (!sample.thumbnail.empty() && sample.thumbnail.size() <= MaxJpeg));
            if (eligible && person_id.empty()) {
                const auto consistent = [&](const std::vector<float>& reference) {
                    if (reference.size() != sample.embedding.size()) return false;
                    double cosine = 0;
                    for (std::size_t k = 0; k < reference.size(); ++k)
                        cosine += static_cast<double>(reference[k]) * sample.embedding[k];
                    return std::isfinite(cosine) && cosine >= CaptureDuplicates::ConservativeSimilarity;
                };
                if (track->best_capture && !consistent(track->best_capture->sample.embedding)) {
                    track->capture_window.reset(); track->best_capture.reset();
                }
                if (!track->capture_id.empty()) {
                    const auto previous = std::find_if(r.captures.rbegin(), r.captures.rend(),
                        [&](const auto& c) { return c.metadata.at("id") == track->capture_id; });
                    if (previous == r.captures.rend() || !consistent(previous->embedding)) {
                        track->capture_id.clear();
                        track->last_capture = now - std::chrono::hours(24);
                    }
                }
            }
            if (!capture_eligible || !stable) {
                track->capture_window.reset(); track->best_capture.reset();
                if (saving) {
                    if (!capture_eligible) ++r.capture_quality_rejected;
                    else ++r.capture_collecting;
                }
            } else if (now - track->last_capture >= std::chrono::seconds(r.config.at("capture_interval_seconds").get<int>())) {
                const auto decision = track->capture_window.observe(capture_selection_rank(measurements, quality_score),
                    steady_ms, r.config.at("capture_confirm_frames").get<unsigned>());
                if (decision.replace_best && sample.encode_crop) {
                    // Only compress a stable contender when it improves the
                    // current window. No full camera buffer survives this call.
                    ++r.crop_encodes;
                    try { sample.encode_crop(sample); }
                    catch (const std::exception&) { sample.thumbnail.clear(); }
                    sample.encode_crop = {};
                    capture_eligible = !sample.thumbnail.empty() && sample.thumbnail.size() <= MaxJpeg;
                    quality["crop_width"] = sample.crop_width;
                    quality["crop_height"] = sample.crop_height;
                }
                if (!capture_eligible) {
                    track->capture_window.reset();
                    track->best_capture.reset();
                    quality["capture_reasons"] = Json::array({"jpeg_failed"});
                    ++r.capture_quality_rejected;
                } else if (decision.replace_best) {
                    track->best_capture = Impl::PendingCapture{sample, quality, wall_now, person_id,
                        display_name, result.score};
                }
                if (!decision.ready && capture_eligible) ++r.capture_collecting;
                else if (track->best_capture) {
                    // All metadata and the template come from the selected
                    // candidate, rather than mixing it with the latest frame.
                    auto selected = std::move(*track->best_capture);
                    track->best_capture.reset(); track->capture_window.reset();
                    track->last_capture = now;
                    const auto duplicate = r.capture_duplicates.find(selected.person_id, selected.sample.embedding,
                        steady_ms, r.config.at("capture_duplicate_seconds").get<int>());
                    if (!duplicate.empty()) {
                        track->capture_id = duplicate;
                        ++r.capture_duplicates_suppressed;
                    } else {
                        const auto id = new_id('c');
                        Json metadata{{"id", id}, {"timestamp", iso_time(selected.created_ms)},
                            {"created_ms", selected.created_ms}, {"track_id", track->id},
                            {"state", selected.person_id.empty() ? "unknown" : "recognized"},
                            {"name", selected.name}, {"person_id", selected.person_id},
                            {"detection_score", selected.sample.detection_score}, {"similarity", selected.similarity},
                            {"quality", selected.quality}, {"eligible", true}, {"review", "unreviewed"},
                            {"group_ids", groups}, {"zone", selected.sample.zone},
                            {"thumbnail_url", "api.cgi?op=capture&id=" + id}};
                        auto stored = metadata;
                        stored["embedding"] = selected.sample.embedding;
                        const auto serialized = stored.dump();
                        const auto bytes = serialized.size() + selected.sample.thumbnail.size();
                        try {
                            r.prune(bytes);
                            r.ensure_space(bytes);
                            atomic_file(r.root / "captures" / (id + ".jpg"), selected.sample.thumbnail);
                            atomic_file(r.root / "captures" / (id + ".json"), serialized);
                            // Different tracks can finish their windows in a
                            // different order from their best-frame timestamps.
                            const auto position = std::upper_bound(r.captures.begin(), r.captures.end(), selected.created_ms,
                                [](std::int64_t time, const auto& capture) {
                                    return time < capture.metadata.at("created_ms").template get<std::int64_t>();
                                });
                            r.captures.insert(position, {std::move(metadata), selected.sample.embedding, bytes});
                            r.capture_duplicates.remember(selected.person_id, id, std::move(selected.sample.embedding), steady_ms);
                            r.storage_bytes += bytes;
                            track->capture_id = id;
                            ++r.capture_saved;
                            r.storage_error.clear();
                        } catch (const std::exception&) {
                            remove_file(r.root / "captures" / (id + ".jpg"));
                            remove_file(r.root / "captures" / (id + ".json"));
                            r.storage_error = "Capture saving paused: check free storage and the app data directory.";
                            syslog(LOG_WARNING, "Cannot save bounded capture; inference continues");
                        }
                    }
                }
            }
            r.faces.push_back({{"track_id", track->id}, {"bbox", box_json(sample.box)}, {"detection_score", sample.detection_score},
                {"similarity", result.score}, {"name", display_name}, {"person_id", stable ? person_id : ""},
                {"state", state}, {"quality", quality}, {"capture_id", stable ? track->capture_id : ""},
                {"zone", sample.zone}, {"runner_up_score", result.runner_up_score},
                {"confirmation_frames", track->streak}, {"required_frames", required},
                {"eligible", eligible}, {"capture_eligible", capture_eligible}});
            visible.push_back({sample.box, state, display_name, result.score});
            if (stable && now - track->last_event >= std::chrono::seconds(r.config.at("event_cooldown_seconds").get<int>())) {
                RecognitionEvent event;
                event.id = new_id('e'); event.type = result.known ? "recognized" : "unknown";
                event.timestamp = iso_time(wall_now); event.person_id = person_id;
                event.person_name = result.known ? result.name : "";
                event.capture_id = track->capture_id; event.detection_score = sample.detection_score;
                event.similarity = result.score; event.known = result.known;
                event.quality = static_cast<int>(std::lround(quality_score));
                event.group_ids = groups;
                event.zone_id = sample.zone;
                event.face_count = static_cast<int>(samples.size());
                r.remember_event(event);
                emissions.push_back(std::move(event));
                track->last_event = now;
            }
        }
        if (r.faulted || (performance && performance->motion_paused) || r.acceleration.detector_backend == "none") {
            r.count_observations = 0;
        } else if (event_rule_enabled(r.config, "count")) {
            const auto observed = static_cast<int>(samples.size());
            if (observed != r.pending_count) { r.pending_count = observed; r.count_observations = 0; }
            r.count_observations = std::min(10, r.count_observations + 1);
            if (r.pending_count != r.last_face_count && r.count_observations >= r.config.at("confirm_frames").get<int>()) {
                RecognitionEvent event;
                event.id = new_id('e'); event.timestamp = r.frame_at; event.type = "count";
                event.face_count = r.last_face_count = observed;
                r.remember_event(event);
                emissions.push_back(std::move(event));
            }
        }
        // Keep the boxes and timestamp from the exact frame encoded. State
        // polling and the native camera player alone cannot enable the encoder.
        if (!jpeg.empty() && r.running && !r.faulted) {
            r.frames.push_back({r.frame_seq, std::move(jpeg), r.frame_at, now, r.faces});
            while (r.frames.size() > 3) r.frames.pop_front();
        }
        for (auto& track : r.tracks) if (!matched.count(track.id)) {
            track.streak = 0; track.candidate.clear(); track.capture_id.clear();
            track.capture_window.reset(); track.best_capture.reset();
        }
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
            if (request.op == "state" || request.op == "history") {
                auto result = request.op == "state" ? r.snapshot() : r.history(request.query);
                lock.unlock();
                return json_response(result);
            }
            if (request.op == "frame") {
                const auto it = request.query.find("seq");
                if (it == request.query.end() || it->second.empty() || it->second.size() > 20 ||
                    !std::all_of(it->second.begin(), it->second.end(), [](unsigned char c) { return c >= '0' && c <= '9'; }))
                    invalid("A valid frame sequence is required.");
                const auto seq = std::stoull(it->second);
                const auto now = Clock::now();
                r.expire_previews(now);
                if (r.running && seq > 0 && seq <= r.frame_seq)
                    r.preview_until = now + Impl::preview_lease;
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
            if (request.op == "portrait" || request.op == "reference") {
                const auto id = id_query();
                for (const auto& person : r.gallery.at("people")) {
                    if (request.op == "portrait" && person.at("id") != id) continue;
                    for (const auto& ref : person.at("references")) {
                        const bool selected = ref.at("id") == (request.op == "reference" ? Json(id) : person.at("primary_reference_id"));
                        if (selected && !ref.at("image_id").get<std::string>().empty())
                            return {200, "image/jpeg", read_file(r.root / "people" / (ref.at("image_id").get<std::string>() + ".jpg"), MaxJpeg), {}};
                    }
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
        // Audit only successful administrative operations. The operation is
        // fixed by the matching branch below. Never log request data, user or
        // person identifiers, private paths, endpoint URLs or bearer tokens.
        const auto committed = [&](const Json& result) {
            syslog(LOG_NOTICE, "Face Lab %s %s", iso_time().c_str(), request.op.c_str());
            return json_response(result);
        };
        if (request.op == "settings") {
            if (body.empty()) invalid("No settings were supplied. Refresh the application and try again.");
            const auto old = r.config;
            const auto replacement = validated_settings(old, body);
            if (old.at("webhook_url") != replacement.at("webhook_url") &&
                !old.at("webhook_token").get<std::string>().empty() && !body.contains("webhook_token"))
                invalid("When changing destinations, re-enter the token or explicitly clear it.");
            // Destination validation and callbacks happen without the state lock.
            lock.unlock();
            std::string error;
            if (!r.events.configure(to_event_config(replacement), error)) invalid(error);
            try { atomic_file(r.root / "settings.json", replacement.dump()); }
            catch (...) { std::string ignored; r.events.configure(to_event_config(old), ignored); throw; }
            lock.lock();
            r.config = replacement;
            r.tracks.clear(); r.faces = Json::array(); r.frames.clear();
            r.pending_count = r.count_observations = r.last_face_count = 0;
            r.capture_duplicates = CaptureDuplicates{};
            r.prune();
            return committed({{"ok", true}, {"settings", public_settings(r.config)}});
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
                person_id = new_id('p');
                people.push_back(new_person(body, people, person_id));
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
                if (auto warning = r.duplicate_warning(person_id, capture->embedding, body)) return *warning;
                const auto reference_id = new_id('r');
                images.emplace_back(reference_id, read_file(r.root / "captures" / (id + ".jpg"), MaxJpeg));
                append_reference(*person, capture->embedding, reference_id);
            }
            replacement = validated_gallery(replacement);
            std::uint64_t bytes = 0;
            for (const auto& image : images) bytes += image.second.size();
            r.check_backup_limit(replacement, images);
            r.ensure_space(bytes + replacement.dump().size());
            try {
                for (const auto& image : images) atomic_file(r.root / "people" / (image.first + ".jpg"), image.second);
                r.save_gallery(std::move(replacement));
            } catch (...) {
                for (const auto& image : images) remove_file(r.root / "people" / (image.first + ".jpg"));
                throw;
            }
            return committed({{"ok", true}, {"person_id", person_id}, {"people", r.public_people()}, {"groups", r.public_groups()}});
        }
        if (request.op == "person_upload") {
            auto person_id = body.contains("person_id") ? text_field(body, "person_id", 40) : std::string{};
            const bool create = person_id.empty();
            Json new_profile;
            if (create) {
                person_id = new_id('p');
                new_profile = new_person(body, r.gallery.at("people"), person_id);
            } else {
                const auto existing = std::find_if(r.gallery.at("people").begin(), r.gallery.at("people").end(),
                    [&](const auto& p) { return p.at("id") == person_id; });
                if (existing == r.gallery.at("people").end()) throw RequestError(404, "person_missing", "This person no longer exists.");
                if (existing->at("templates").size() >= 20) invalid("A person can have at most 20 reference templates.");
            }
            if (!r.upload_processor) throw RequestError(503, "upload_unavailable", "Photo enrollment is unavailable while the recognition engine is starting. Try again shortly.");
            auto jpeg = decode64(text_field(body, "image_base64", (MaxUploadJpeg + 2) / 3 * 4), MaxUploadJpeg);
            const auto processor = r.upload_processor;
            const auto options = r.config;
            const auto revision = r.gallery_revision;
            std::unique_lock<std::mutex> processing(r.upload_mutex, std::try_to_lock);
            if (!processing.owns_lock()) throw RequestError(409, "upload_busy", "Another photo is being checked. Wait for it to finish before uploading again.");
            lock.unlock();
            FaceSample evaluated;
            try { evaluated = processor(jpeg, options); }
            catch (const std::invalid_argument&) {
                throw RequestError(422, "invalid_photo", "The image could not be read as a supported face photo. Choose a JPEG or PNG photo with one clear face.");
            }
            // Discard the original full photograph before any persistence step.
            jpeg.clear();
            lock.lock();
            if (revision != r.gallery_revision) throw RequestError(409, "gallery_changed", "The gallery changed while the photo was checked. Reopen this person and try again.");
            if (options != r.config) throw RequestError(409, "settings_changed", "Recognition settings changed while the photo was checked. Try the upload again.");
            const bool numeric = std::isfinite(evaluated.detection_score) && std::isfinite(evaluated.face_width) &&
                std::isfinite(evaluated.face_height) && std::isfinite(evaluated.eye_distance) && std::isfinite(evaluated.blur);
            const auto minimum_detection = std::max(options.at("detection_threshold").get<double>(), options.value("capture_min_detection_score", .90));
            const auto minimum_face = std::max(options.at("min_face_pixels").get<int>(), options.value("capture_min_face_pixels", 100));
            const auto minimum_eyes = std::max(options.at("min_eye_distance").get<int>(), options.value("capture_min_eye_distance", 32));
            const auto minimum_sharpness = std::max(options.at("min_blur").get<int>(), options.value("capture_min_sharpness", 60));
            const auto score = evaluated.quality_score == -1 ? 100 * capture_quality_rank({evaluated.detection_score,
                evaluated.face_width, evaluated.face_height, evaluated.eye_distance, evaluated.blur}) : evaluated.quality_score;
            if (evaluated.quality_reasons.empty() &&
                !capture_focus_passes(evaluated.focus_score, options.at("capture_min_focus")))
                evaluated.quality_reasons.push_back("low_focus");
            if (!numeric || !std::isfinite(score) || score > 100 || score < options.at("min_quality_score").get<int>() ||
                !evaluated.quality_reasons.empty() || !valid_embedding(evaluated.embedding) || evaluated.detection_score > 1 ||
                evaluated.detection_score < minimum_detection || std::min(evaluated.face_width, evaluated.face_height) < minimum_face ||
                evaluated.eye_distance < minimum_eyes || evaluated.blur < minimum_sharpness) {
                std::string message = "The face is not clear enough for a reference. Use a sharp, front-facing photo with both eyes visible.";
                const auto has_reason = [&](const char* reason) {
                    return std::find(evaluated.quality_reasons.begin(), evaluated.quality_reasons.end(), reason) != evaluated.quality_reasons.end();
                };
                if (has_reason("no_face") || has_reason("no_face_detected"))
                    message = "No clear face was detected. Choose a photo with one large, front-facing face.";
                else if (has_reason("multiple_faces") || has_reason("multiple_faces_detected"))
                    message = "More than one face was detected. Crop the photo to show only this person and upload it again.";
                else if (has_reason("face_not_frontal") || has_reason("invalid_landmarks"))
                    message = "Use a front-facing photo with both eyes, the nose and mouth clearly visible.";
                else if (has_reason("face_clipped") || has_reason("landmarks_clipped") || has_reason("invalid_crop"))
                    message = "The face is cut off. Choose a photo that includes the whole face with a little space around it.";
                else if (has_reason("face_too_small") || has_reason("eyes_too_close") ||
                    (numeric && (std::min(evaluated.face_width, evaluated.face_height) < minimum_face || evaluated.eye_distance < minimum_eyes)))
                    message = "The face is too small in this photo. Choose a closer photo with more detail between the eyes.";
                else if (has_reason("image_blurred") || has_reason("low_focus") || (numeric && evaluated.blur < minimum_sharpness))
                    message = "The face is blurred. Choose a sharper, well-lit photo without motion blur.";
                else if (has_reason("underexposed") || has_reason("overexposed") || has_reason("low_contrast"))
                    message = "Choose a photo with even lighting and more detail in the face.";
                else if (has_reason("low_detection_score") || (numeric && evaluated.detection_score < minimum_detection))
                    message = "The face detection is not confident enough. Choose a clear, front-facing photo with an unobstructed face.";
                return json_response({{"ok", false}, {"error", "photo_quality"}, {"message", message},
                    {"quality_reasons", evaluated.quality_reasons}}, 422);
            }
            if (evaluated.thumbnail.size() < 4 || evaluated.thumbnail.size() > MaxJpeg ||
                static_cast<unsigned char>(evaluated.thumbnail[0]) != 0xff || static_cast<unsigned char>(evaluated.thumbnail[1]) != 0xd8 ||
                static_cast<unsigned char>(evaluated.thumbnail[evaluated.thumbnail.size() - 2]) != 0xff ||
                static_cast<unsigned char>(evaluated.thumbnail.back()) != 0xd9)
                throw RequestError(422, "invalid_photo", "The reference portrait could not be created. Choose another clear photo.");
            if (auto warning = r.duplicate_warning(person_id, evaluated.embedding, body)) return *warning;
            Json replacement = r.gallery;
            auto& people = replacement["people"];
            if (create) people.push_back(std::move(new_profile));
            auto person = std::find_if(people.begin(), people.end(), [&](const auto& p) { return p.at("id") == person_id; });
            if (person == people.end()) throw RequestError(404, "person_missing", "This person no longer exists.");
            const auto reference_id = new_id('r');
            append_reference(*person, evaluated.embedding, reference_id);
            (*person)["primary_reference_id"] = reference_id;
            replacement = validated_gallery(replacement);
            r.check_backup_limit(replacement, {{reference_id, evaluated.thumbnail}});
            r.ensure_space(evaluated.thumbnail.size() + replacement.dump().size());
            try {
                atomic_file(r.root / "people" / (reference_id + ".jpg"), evaluated.thumbnail);
                r.save_gallery(std::move(replacement));
            } catch (...) {
                remove_file(r.root / "people" / (reference_id + ".jpg"));
                throw;
            }
            return committed({{"ok", true}, {"person_id", person_id}, {"reference_id", reference_id},
                {"people", r.public_people()}, {"groups", r.public_groups()}});
        }
        if (request.op == "person_update" || request.op == "person_delete") {
            const auto id = text_field(body, "id", 40);
            Json replacement = r.gallery;
            auto& people = replacement["people"];
            auto person = std::find_if(people.begin(), people.end(), [&](const auto& p) { return p.at("id") == id; });
            if (person == people.end()) throw RequestError(404, "person_missing", "This person no longer exists.");
            if (request.op == "person_update") {
                if (!body.contains("name") && !body.contains("group_ids") && !body.contains("enabled") &&
                    !body.contains("valid_from") && !body.contains("valid_until") && !body.contains("notes"))
                    invalid("Choose at least one profile field to update.");
                if (body.contains("name")) {
                    const auto name = name_field(body);
                    for (const auto& p : people) if (p.at("id") != id && p.at("name") == name) invalid("That name is already registered.");
                    (*person)["name"] = name;
                }
                patch_profile(*person, body);
            } else people.erase(person);
            r.save_gallery(std::move(replacement));
            return committed({{"ok", true}, {"people", r.public_people()}, {"groups", r.public_groups()}});
        }
        if (request.op == "person_reference_primary" || request.op == "person_reference_delete") {
            const auto person_id = text_field(body, "person_id", 40);
            const auto reference_id = text_field(body, "reference_id", 40);
            Json replacement = r.gallery;
            auto& people = replacement["people"];
            auto person = std::find_if(people.begin(), people.end(), [&](const auto& p) { return p.at("id") == person_id; });
            if (person == people.end()) throw RequestError(404, "person_missing", "This person no longer exists.");
            auto& refs = (*person)["references"];
            const auto ref = std::find_if(refs.begin(), refs.end(), [&](const auto& item) { return item.at("id") == reference_id; });
            if (ref == refs.end()) throw RequestError(404, "reference_missing", "This reference no longer exists.");
            if (request.op == "person_reference_primary") {
                if (ref->at("image_id").get<std::string>().empty()) invalid("This legacy reference has no photo. Upload a new photo first.");
                (*person)["primary_reference_id"] = reference_id;
            } else {
                if (refs.size() == 1) throw RequestError(422, "last_reference", "Keep at least one reference for this person. Delete the person to remove their final reference.");
                const auto index = static_cast<std::size_t>(std::distance(refs.begin(), ref));
                refs.erase(ref);
                (*person)["templates"].erase((*person)["templates"].begin() + static_cast<Json::difference_type>(index));
                Json images = Json::array();
                std::string first_photo;
                for (const auto& remaining : refs) {
                    if (remaining.at("image_id").get<std::string>().empty()) continue;
                    images.push_back(remaining.at("image_id"));
                    if (first_photo.empty()) first_photo = remaining.at("id").get<std::string>();
                }
                (*person)["reference_images"] = std::move(images);
                if (person->at("primary_reference_id") == reference_id) (*person)["primary_reference_id"] = first_photo;
            }
            r.save_gallery(std::move(replacement));
            return committed({{"ok", true}, {"people", r.public_people()}, {"groups", r.public_groups()}});
        }
        if (request.op == "group_save" || request.op == "group_delete") {
            Json replacement = r.gallery;
            auto& groups = replacement["groups"];
            std::string id;
            if (body.contains("id")) id = text_field(body, "id", 40);
            auto group = std::find_if(groups.begin(), groups.end(), [&](const auto& item) { return item.at("id") == id; });
            if (request.op == "group_delete") {
                if (group == groups.end()) throw RequestError(404, "group_missing", "This group no longer exists.");
                groups.erase(group);
                for (auto& person : replacement["people"]) {
                    auto& memberships = person["group_ids"];
                    memberships.erase(std::remove(memberships.begin(), memberships.end(), Json(id)), memberships.end());
                }
            } else {
                const auto name = name_field(body, false);
                for (const auto& item : groups)
                    if (item.at("id") != id && ascii_lower(item.at("name").get<std::string>()) == ascii_lower(name))
                        invalid("A group with that name already exists.");
                if (id.empty()) {
                    if (groups.size() >= MaxGroups) invalid("The gallery supports at most 50 groups.");
                    id = new_id('g');
                    groups.push_back({{"id", id}, {"name", name}, {"color", color_field(body)}, {"created_at", iso_time()}});
                } else {
                    if (group == groups.end()) throw RequestError(404, "group_missing", "This group no longer exists.");
                    (*group)["name"] = name;
                    if (body.contains("color")) (*group)["color"] = color_field(body);
                }
            }
            r.save_gallery(std::move(replacement));
            return committed({{"ok", true}, {"group_id", id}, {"people", r.public_people()}, {"groups", r.public_groups()}});
        }
        if (request.op == "capture_review") {
            r.prune();
            const auto id = text_field(body, "id", 40);
            const auto review = text_field(body, "review", 16);
            if (review != "wrong" && review != "correct" && review != "unreviewed")
                invalid("Choose correct, wrong or unreviewed.");
            auto capture = std::find_if(r.captures.begin(), r.captures.end(), [&](const auto& c) { return c.metadata.at("id") == id; });
            if (capture == r.captures.end()) throw RequestError(404, "capture_missing", "This capture has already expired or been deleted.");
            auto replacement = capture->metadata;
            replacement["review"] = review;
            replacement["embedding"] = capture->embedding;
            const auto serialized = replacement.dump();
            const auto bytes = serialized.size() + fs::file_size(r.root / "captures" / (id + ".jpg"));
            atomic_file(r.root / "captures" / (id + ".json"), serialized);
            replacement.erase("embedding");
            capture->metadata = std::move(replacement);
            r.storage_bytes = r.storage_bytes - capture->bytes + bytes;
            capture->bytes = bytes;
            if (review == "wrong") r.capture_duplicates.forget(id);
            r.prune();
            return committed({{"ok", true}, {"id", id}, {"review", review}});
        }
        if (request.op == "capture_delete") {
            const auto id = text_field(body, "id", 40);
            const auto capture = std::find_if(r.captures.begin(), r.captures.end(), [&](const auto& c) { return c.metadata.at("id") == id; });
            if (capture == r.captures.end()) throw RequestError(404, "capture_missing", "This capture has already expired or been deleted.");
            r.erase_capture(capture);
            return committed({{"ok", true}});
        }
        if (request.op == "captures_clear") {
            while (!r.captures.empty()) r.erase_capture(r.captures.begin());
            for (auto& track : r.tracks) track.capture_id.clear();
            return committed({{"ok", true}});
        }
        if (request.op == "events_clear") {
            atomic_file(r.root / "events.json", "[]");
            r.event_history = Json::array(); r.events_dirty = false;
            return committed({{"ok", true}});
        }
        if (request.op == "integration_test") {
            const auto channel = text_field(body, "channel", 16);
            if (channel != "axis" && channel != "webhook") invalid("Choose axis or webhook for the test.");
            if ((channel == "axis" && !r.config.at("axis_events_enabled").get<bool>()) ||
                (channel == "webhook" && !r.config.at("webhook_enabled").get<bool>()))
                invalid("Enable and save this integration before testing it.");
            RecognitionEvent event;
            event.id = new_id('e'); event.type = "test"; event.timestamp = iso_time(); event.channel = channel;
            r.remember_event(event);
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
            const auto mode = body.value("mode", "replace");
            if (mode != "replace" && mode != "merge") invalid("Choose merge or replace.");
            const auto dry_run = body.value("dry_run", false);
            const auto incoming = replacement.at("people").size();
            std::vector<std::pair<std::string, std::string>> decoded;
            std::uint64_t bytes = 0;
            std::set<std::string> used;
            // Assign new identifiers before writing any JPEG. Primary choices
            // follow the reference, while previous files remain valid until
            // the replacement gallery is durably committed.
            for (auto& person : replacement["people"]) {
                const auto old_primary = person.at("primary_reference_id").get<std::string>();
                person["primary_reference_id"] = "";
                person["reference_images"] = Json::array();
                for (auto& ref : person["references"]) {
                    const auto old_ref = ref.at("id").get<std::string>();
                    const auto old_image = ref.at("image_id").get<std::string>();
                    const auto new_ref = new_id('r');
                    ref["id"] = new_ref;
                    if (!old_image.empty()) {
                        if (!images.contains(old_image) || !images.at(old_image).is_string()) invalid("The backup is missing an enrolled reference image.");
                        auto image = decode64(images.at(old_image).get<std::string>());
                        ref["image_id"] = new_ref;
                        person["reference_images"].push_back(new_ref);
                        used.insert(old_image); bytes += image.size();
                        decoded.emplace_back(new_ref, std::move(image));
                    }
                    if (old_ref == old_primary) person["primary_reference_id"] = new_ref;
                }
            }
            if (used.size() != images.size()) invalid("The backup contains unreferenced images.");
            std::size_t skipped = 0;
            if (mode == "merge") {
                // Existing profiles always win. Never concatenate templates
                // for two people who happen to share a name or identifier.
                Json combined = r.gallery;
                std::map<std::string, std::string> group_names, group_map;
                std::set<std::string> ids, names, group_ids, retained;
                for (const auto& group : combined.at("groups")) {
                    group_names.emplace(ascii_lower(group.at("name")), group.at("id"));
                    group_ids.insert(group.at("id"));
                }
                for (auto& group : replacement["groups"]) {
                    const auto name = ascii_lower(group.at("name"));
                    const auto id = group.at("id").get<std::string>();
                    if (group_names.count(name)) group_map[id] = group_names.at(name);
                    else {
                        auto mapped = group_ids.count(id) ? new_id('g') : id;
                        group_map[id] = mapped;
                        group["id"] = mapped;
                        group_ids.insert(mapped);
                        combined["groups"].push_back(std::move(group));
                    }
                }
                for (const auto& person : combined.at("people")) {
                    ids.insert(person.at("id"));
                    names.insert(ascii_lower(person.at("name")));
                }
                for (auto& person : replacement["people"]) {
                    const auto name = ascii_lower(person.at("name"));
                    if (ids.count(person.at("id")) || names.count(name)) { ++skipped; continue; }
                    names.insert(name);
                    for (auto& id : person["group_ids"]) id = group_map.at(id.get<std::string>());
                    for (const auto& image : person.at("reference_images")) retained.insert(image);
                    combined["people"].push_back(std::move(person));
                }
                decoded.erase(std::remove_if(decoded.begin(), decoded.end(), [&](const auto& image) {
                    if (retained.count(image.first)) return false;
                    bytes -= image.second.size();
                    return true;
                }), decoded.end());
                replacement = validated_gallery(combined);
            }
            r.check_backup_limit(replacement, decoded);
            Json result{{"ok", true}, {"added", incoming - skipped}, {"skipped", skipped},
                {"total", replacement.at("people").size()}, {"dry_run", dry_run}};
            if (dry_run) return json_response(result);
            r.ensure_space(bytes + replacement.dump().size());
            try {
                for (const auto& image : decoded) atomic_file(r.root / "people" / (image.first + ".jpg"), image.second);
                r.save_gallery(std::move(replacement));
            } catch (...) {
                for (const auto& image : decoded) remove_file(r.root / "people" / (image.first + ".jpg"));
                throw;
            }
            result["people"] = r.public_people();
            result["groups"] = r.public_groups();
            return committed(result);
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
