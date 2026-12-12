// SPDX-License-Identifier: MIT
#include "dlpu_detector.hpp"
#include <glib.h>
#include <opencv2/imgproc.hpp>
#include <filesystem>
#include <fstream>
#include <syslog.h>

namespace face_lab {
namespace {
std::string bounded_file(const std::filesystem::path& path, std::size_t limit) {
    if (!std::filesystem::is_regular_file(path) || std::filesystem::is_symlink(path))
        throw std::runtime_error("DLPU candidate file is missing or is not a regular file");
    const auto size = std::filesystem::file_size(path);
    if (!size || size > limit) throw std::runtime_error("DLPU candidate file size is invalid");
    std::ifstream stream(path, std::ios::binary);
    std::string data(static_cast<std::size_t>(size), '\0');
    if (!stream.read(data.data(), static_cast<std::streamsize>(data.size())) || stream.peek() != EOF)
        throw std::runtime_error("Cannot read stable DLPU candidate file");
    return data;
}
void tensor_matches(const nlohmann::json& actual, const yunet::Tensor& expected) {
    const auto type = expected.type == yunet::ElementType::Int8 ? "int8" : "uint8";
    // Port and shape are authoritative for the TFLite output order; names are
    // also compared when exposed by Larod. Never guess a same-shaped cls/obj
    // head based on its dimensions.
    bool matches = actual.is_object();
    if (matches) {
        const auto shape = actual.find("shape"), dtype = actual.find("dtype"),
                   bytes = actual.find("bytes"), name = actual.find("name");
        matches = shape != actual.end() && shape->is_array() && shape->size() == expected.shape.size() &&
                  dtype != actual.end() && dtype->is_string() && *dtype == type &&
                  bytes != actual.end() && bytes->is_number_integer() && *bytes == expected.bytes &&
                  (name == actual.end() || (name->is_string() && (name->get_ref<const std::string&>().empty() || *name == expected.name)));
        if (matches) {
            for (std::size_t i = 0; i < expected.shape.size(); ++i) {
                if (!shape->at(i).is_number_integer() || shape->at(i) != expected.shape[i]) {
                    matches = false;
                    break;
                }
            }
        }
    }
    if (matches) return;
    // Keep logs actionable without allowing device-provided names or malformed
    // metadata to turn the status field into an unbounded diagnostic payload.
    const auto bounded = [](const nlohmann::json& value, std::size_t limit) {
        auto text = value.dump(-1, ' ', true, nlohmann::json::error_handler_t::replace);
        if (text.size() > limit) text = text.substr(0, limit) + "...";
        return text;
    };
    const auto field = [&](const char* key, std::size_t limit) {
        if (!actual.is_object() || !actual.contains(key)) return std::string("<missing>");
        return bounded(actual.at(key), limit);
    };
    const auto port = expected.semantic.empty() ? "input port " : "output port ";
    throw std::runtime_error("Loaded DLPU " + std::string(port) + std::to_string(expected.port) +
        " mismatch: expected name=" + bounded(expected.name, 96) + " shape=" + bounded(expected.shape, 96) +
        " dtype=" + type + " bytes=" + std::to_string(expected.bytes) +
        "; actual name=" + field("name", 96) + " shape=" + field("shape", 96) +
        " dtype=" + field("dtype", 32) + " bytes=" + field("bytes", 32));
}
}
DlpuDetector::DlpuDetector(std::string directory, std::string executable)
    : directory_(std::move(directory)), executable_(std::move(executable)) {}
void DlpuDetector::load_contract() {
    const std::filesystem::path directory(directory_);
    const auto contract_path = directory / "yunet_runtime.json";
    const auto model_path = directory / "yunet_int8.tflite";
    if (!std::filesystem::exists(contract_path) || !std::filesystem::exists(model_path))
        throw std::runtime_error("No calibrated DLPU detector is installed. Use a package built with a representative-image YuNet candidate.");
    auto parsed = yunet::parse_contract(nlohmann::json::parse(bounded_file(contract_path, 65536)));
    const auto model = bounded_file(model_path, 4 * 1024 * 1024);
    gchar* digest = g_compute_checksum_for_data(G_CHECKSUM_SHA256,
        reinterpret_cast<const guchar*>(model.data()), model.size());
    if (!digest) throw std::runtime_error("Cannot calculate DLPU model checksum");
    const bool matches = parsed.model_sha256 == digest;
    g_free(digest);
    if (!matches) throw std::runtime_error("DLPU model checksum does not match its tensor contract");
    contract_ = std::move(parsed);
    status_.available = true;
    status_.model_name = "YuNet int8 640 x 384";
    status_.model_sha256 = contract_->model_sha256;
    status_.model_calibration = std::to_string(contract_->calibration_count) + " representative images; camera accuracy validation pending";
}
void DlpuDetector::fail(const std::string& reason) {
    worker_.stop(); compiled_ = false;
    status_.error = reason.substr(0, 1024);
    status_.inference_ms = 0;
    status_.state = cpu_allowed() ? "fallback" : "failed";
    status_.detector_backend = cpu_allowed() ? "opencv-cpu" : "none";
    syslog(LOG_WARNING, "DLPU detector %s: %s", status_.state.c_str(), status_.error.c_str());
}
void DlpuDetector::validate_device(const nlohmann::json& metadata) {
    if (!contract_ || metadata.at("backend") != "a9-dlpu-tflite")
        throw std::runtime_error("Unexpected DLPU backend; refusing to claim acceleration");
    tensor_matches(metadata.at("input"), contract_->input);
    const auto& outputs = metadata.at("outputs");
    if (!outputs.is_array() || outputs.size() != contract_->outputs.size())
        throw std::runtime_error("Unexpected DLPU output port count");
    for (std::size_t i = 0; i < outputs.size(); ++i) tensor_matches(outputs.at(i), contract_->outputs.at(i));
    const double load_ms = metadata.at("load_ms").get<double>();
    if (!std::isfinite(load_ms) || load_ms < 0 || load_ms > 300000)
        throw std::runtime_error("Invalid DLPU model load timing");
    status_.load_ms = load_ms;
    // Model load is not successful inference. Keep the loading state until a
    // real camera frame completes, its outputs validate, and decoding succeeds.
    compiled_ = true;
}
void DlpuDetector::update(const std::string& mode) {
    if (mode != "cpu" && mode != "auto" && mode != "dlpu")
        throw std::invalid_argument("Invalid detector backend mode");
    if (mode != selected_) {
        worker_.stop(); contract_.reset(); compiled_ = false; selected_ = mode;
        status_ = AccelerationStatus{};
        status_.requested_backend = mode;
        if (mode == "cpu") return;
        status_.state = "loading";
        status_.detector_backend = cpu_allowed() ? "opencv-cpu" : "none";
        try {
            load_contract();
            worker_.start(executable_, (std::filesystem::path(directory_) / "yunet_int8.tflite").string());
        } catch (const std::exception& e) { fail(e.what()); }
    }
    if (worker_.started() && !compiled_) {
        try {
            const auto metadata = worker_.poll_ready();
            if (!metadata.is_null()) validate_device(metadata);
        } catch (const std::exception& e) { fail(e.what()); }
    }
}
bool DlpuDetector::detect(const cv::Mat& bgr, float score, float nms, int top_k, cv::Mat& faces) {
    if (!compiled_ || !contract_) return false;
    try {
        if (bgr.type() != CV_8UC3 || bgr.empty()) throw std::invalid_argument("DLPU input must be an 8-bit BGR image");
        const auto transform = yunet::make_transform(bgr.cols, bgr.rows);
        cv::resize(bgr, resized_, cv::Size(transform.resized_width, transform.resized_height), 0, 0, cv::INTER_LINEAR);
        if (!resized_.isContinuous()) resized_ = resized_.clone();
        yunet::quantize_bgr(*contract_, resized_.ptr<std::uint8_t>(), resized_.total() * 3, transform, input_);
        double job_ms = 0;
        const auto& packed = worker_.infer(input_, job_ms);
        std::size_t total = 4;
        for (const auto& output : contract_->outputs) total += output.bytes;
        if (packed.size() != total) throw std::runtime_error("DLPU output buffer size does not match model contract");
        std::vector<yunet::ByteView> outputs;
        std::size_t offset = 4;
        for (const auto& output : contract_->outputs) {
            outputs.push_back({packed.data() + offset, output.bytes});
            offset += output.bytes;
        }
        const auto decoded = yunet::decode(*contract_, outputs, transform, score, nms, top_k);
        faces.create(static_cast<int>(decoded.size()), 15, CV_32FC1);
        for (std::size_t row = 0; row < decoded.size(); ++row)
            std::copy(decoded[row].begin(), decoded[row].end(), faces.ptr<float>(static_cast<int>(row)));
        if (!status_.active()) syslog(LOG_INFO, "DLPU detector active: backend=a9-dlpu-tflite, SFace=opencv-cpu, model=%s", status_.model_sha256.c_str());
        status_.state = "ready"; status_.detector_backend = "a9-dlpu-tflite";
        status_.inference_ms = job_ms; status_.error.clear();
        return true;
    } catch (const std::exception& e) { fail(e.what()); return false; }
}
} // namespace face_lab
