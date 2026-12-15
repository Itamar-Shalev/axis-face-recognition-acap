// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "recognition.hpp"

#include <glib.h>
#include <opencv2/dnn.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <utility>

namespace facelab {
namespace {

constexpr const char* kModelSha256 =
    "0ba9fbfa01b5270c96627c4ef784da859931e02f04419c829e83484087c34e79";
constexpr std::size_t kMaxGalleryBytes = 16U * 1024U * 1024U;
constexpr std::size_t kMaxPeople = 1000;
constexpr std::size_t kMaxTemplatesPerPerson = 20;
constexpr std::size_t kMaxTotalTemplates = 2000;
constexpr std::size_t kMaxDimension = 4096;
constexpr std::size_t kMaxNameBytes = 96;

[[noreturn]] void galleryError(const std::string& reason) {
    throw std::runtime_error("Invalid enrollment gallery: " + reason);
}

void verifyModel(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        throw std::runtime_error("Cannot open SFace model: " + path);
    }
    std::unique_ptr<GChecksum, decltype(&g_checksum_free)> checksum(
        g_checksum_new(G_CHECKSUM_SHA256), &g_checksum_free);
    if (!checksum) {
        throw std::runtime_error("Cannot initialize SFace checksum verification");
    }
    std::array<char, 65536> chunk{};
    while (stream) {
        stream.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto count = stream.gcount();
        if (count > 0) {
            g_checksum_update(checksum.get(),
                              reinterpret_cast<const guchar*>(chunk.data()),
                              static_cast<gssize>(count));
        }
    }
    if (!stream.eof() || std::string(g_checksum_get_string(checksum.get())) != kModelSha256) {
        throw std::runtime_error("SFace model SHA-256 does not match the pinned model");
    }
}

std::string validName(const cv::FileNode& node) {
    if (!node.isString()) {
        galleryError("each person must have a text name");
    }
    const auto name = static_cast<std::string>(node);
    if (name.empty() || name.size() > kMaxNameBytes || name.find('\0') != std::string::npos ||
        !g_utf8_validate(name.data(), static_cast<gssize>(name.size()), nullptr) ||
        g_ascii_strcasecmp(name.c_str(), "Unknown") == 0) {
        galleryError("name is empty, too long, reserved, or not valid UTF-8");
    }
    for (const char* pos = name.c_str(); *pos != '\0'; pos = g_utf8_next_char(pos)) {
        const auto category = g_unichar_type(g_utf8_get_char(pos));
        if (category == G_UNICODE_CONTROL || category == G_UNICODE_FORMAT ||
            category == G_UNICODE_SURROGATE || category == G_UNICODE_UNASSIGNED ||
            category == G_UNICODE_LINE_SEPARATOR || category == G_UNICODE_PARAGRAPH_SEPARATOR) {
            galleryError("names cannot contain control or formatting characters");
        }
    }
    if (g_unichar_isspace(g_utf8_get_char(name.c_str())) ||
        g_unichar_isspace(g_utf8_get_char(g_utf8_find_prev_char(name.c_str(),
                                                             name.c_str() + name.size())))) {
        galleryError("names cannot have leading or trailing whitespace");
    }
    return name;
}

cv::Mat readTemplate(const cv::FileNode& node, std::size_t dimension) {
    if (!node.isSeq() || node.size() != dimension) {
        galleryError("embedding dimensions do not match the gallery metadata");
    }
    cv::Mat result(1, static_cast<int>(dimension), CV_32F);
    std::size_t index = 0;
    double squared_norm = 0.0;
    for (const auto& component : node) {
        if (!component.isInt() && !component.isReal()) {
            galleryError("an embedding contains a nonnumeric component");
        }
        const auto value = static_cast<double>(component);
        if (!std::isfinite(value) || std::abs(value) > 1.0001) {
            galleryError("an embedding contains a nonfinite or unnormalized component");
        }
        result.at<float>(0, static_cast<int>(index++)) = static_cast<float>(value);
        squared_norm += value * value;
    }
    if (std::abs(std::sqrt(squared_norm) - 1.0) > 0.001) {
        galleryError("embeddings must have unit L2 norm");
    }
    cv::normalize(result, result, 1.0, 0.0, cv::NORM_L2);
    return result;
}

}  // namespace

FaceGallery::FaceGallery(const std::string& model_path,
                         const std::string& gallery_path,
                         float threshold,
                         float ambiguity_margin)
    : gallery_path_(gallery_path), threshold_(threshold), ambiguity_margin_(ambiguity_margin) {
    if (!std::isfinite(threshold_) || threshold_ < 0.0F || threshold_ > 1.0F ||
        !std::isfinite(ambiguity_margin_) || ambiguity_margin_ < 0.0F ||
        ambiguity_margin_ > 1.0F) {
        throw std::invalid_argument("Identity threshold and ambiguity margin must be in [0, 1]");
    }
    verifyModel(model_path);
    recognizer_ = cv::FaceRecognizerSF::create(model_path, "",
                                               cv::dnn::DNN_BACKEND_OPENCV,
                                               cv::dnn::DNN_TARGET_CPU);
    reload();
}

std::size_t FaceGallery::templateCount() const noexcept {
    std::size_t count = 0;
    for (const auto& person : people_) {
        count += person.templates.size();
    }
    return count;
}

void FaceGallery::reload() {
    people_.clear();
    embedding_dimension_ = 0;

    struct stat info {};
    if (stat(gallery_path_.c_str(), &info) != 0) {
        if (errno == ENOENT) {
            return;
        }
        throw std::runtime_error("Cannot access enrollment gallery: " + gallery_path_);
    }
    if (!S_ISREG(info.st_mode) || info.st_size <= 0 ||
        static_cast<std::uintmax_t>(info.st_size) > kMaxGalleryBytes) {
        galleryError("file must be regular, nonempty, and at most 16 MiB");
    }
    std::ifstream stream(gallery_path_, std::ios::binary);
    std::string serialized(static_cast<std::size_t>(info.st_size), '\0');
    if (!stream.read(serialized.data(), static_cast<std::streamsize>(serialized.size()))) {
        galleryError("file could not be read completely");
    }

    cv::FileStorage storage(serialized, cv::FileStorage::READ | cv::FileStorage::MEMORY |
                                          cv::FileStorage::FORMAT_JSON);
    if (!storage.isOpened()) {
        galleryError("JSON could not be parsed");
    }
    if (!storage["schema_version"].isInt() || static_cast<int>(storage["schema_version"]) != 1) {
        galleryError("schema_version must be 1");
    }
    if (!storage["model_sha256"].isString() ||
        static_cast<std::string>(storage["model_sha256"]) != kModelSha256) {
        galleryError("gallery was enrolled with a different model");
    }
    if (!storage["embedding_dimension"].isInt()) {
        galleryError("embedding_dimension must be an integer");
    }
    const auto dimension_value = static_cast<int>(storage["embedding_dimension"]);
    if (dimension_value < 1 || static_cast<std::size_t>(dimension_value) > kMaxDimension) {
        galleryError("embedding_dimension is outside the supported range");
    }
    const auto dimension = static_cast<std::size_t>(dimension_value);
    const auto entries = storage["people"];
    if (!entries.isSeq() || entries.size() > kMaxPeople) {
        galleryError("people must be a list containing at most 1000 people");
    }

    std::vector<Person> people;
    std::set<std::string> names;
    std::size_t total_templates = 0;
    for (const auto& entry : entries) {
        if (!entry.isMap()) {
            galleryError("each person must be an object");
        }
        Person person;
        person.name = validName(entry["name"]);
        if (!names.insert(person.name).second) {
            galleryError("duplicate names are not allowed");
        }
        const auto templates = entry["templates"];
        if (!templates.isSeq() || templates.empty() || templates.size() > kMaxTemplatesPerPerson) {
            galleryError("each person needs 1 to 20 reference templates");
        }
        total_templates += templates.size();
        if (total_templates > kMaxTotalTemplates) {
            galleryError("the gallery exceeds 2000 reference templates");
        }
        for (const auto& face_template : templates) {
            person.templates.push_back(readTemplate(face_template, dimension));
        }
        people.push_back(std::move(person));
    }
    people_ = std::move(people);
    embedding_dimension_ = dimension;
}

std::vector<float> FaceGallery::extract(const cv::Mat& bgr, const cv::Mat& face_row) {
    if (bgr.empty() || bgr.type() != CV_8UC3 || face_row.type() != CV_32F ||
        face_row.rows != 1 || face_row.cols < 14 ||
        !cv::checkRange(face_row, true, nullptr)) {
        return {};
    }
    // Degenerate landmarks cannot define a useful similarity transform.
    const float eye_dx = face_row.at<float>(0, 4) - face_row.at<float>(0, 6);
    const float eye_dy = face_row.at<float>(0, 5) - face_row.at<float>(0, 7);
    if (eye_dx * eye_dx + eye_dy * eye_dy < 1.0F) {
        return {};
    }

    cv::Mat aligned;
    cv::Mat embedding;
    recognizer_->alignCrop(bgr, face_row, aligned);
    recognizer_->feature(aligned, embedding);
    if (embedding.type() != CV_32F || embedding.total() != 128 ||
        !cv::checkRange(embedding, true, nullptr)) {
        throw std::runtime_error("SFace output differs from the enrolled embedding format");
    }
    const auto norm = cv::norm(embedding, cv::NORM_L2);
    if (!std::isfinite(norm) || norm < std::numeric_limits<float>::epsilon()) {
        return {};
    }
    embedding = embedding.reshape(1, 1);
    embedding /= norm;
    return std::vector<float>(embedding.ptr<float>(), embedding.ptr<float>() + embedding.total());
}

RecognitionResult FaceGallery::recognize(const cv::Mat& bgr, const cv::Mat& face_row) {
    if (!enrolled()) return {};
    const auto values = extract(bgr, face_row);
    if (values.empty() || values.size() != embedding_dimension_) return {};
    const cv::Mat embedding(1, static_cast<int>(values.size()), CV_32F, const_cast<float*>(values.data()));

    std::vector<TemplateScore> scores;
    scores.reserve(templateCount());
    for (const auto& person : people_) {
        for (const auto& face_template : person.templates) {
            const auto score = static_cast<float>(embedding.dot(face_template));
            scores.push_back({person.name, score});
        }
    }
    return select_identity(scores, threshold_, ambiguity_margin_);
}

}  // namespace facelab
