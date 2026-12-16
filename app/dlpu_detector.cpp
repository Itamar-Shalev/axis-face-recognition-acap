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
// Pack only the four source pixels that each DLPU input pixel actually
// depends on. For 3840x2160 -> 640x360, OpenCV's INTER_LINEAR sample centre
// is (6x+2.5, 6y+2.5). Each 2x2 patch shares one chroma pair. Converting the
// patches *before* interpolation preserves colour clipping and rounding.
// This intermediate must never feed SFace, quality, saved crops or preview.
const cv::Mat& UhdNv12::detector_input(const cv::Mat& raw) {
    CV_Assert(raw.type() == CV_8UC1 && raw.cols == 3840 && raw.rows == 3240);
    packed_.create(1080, 1280, CV_8UC1);
    for (int y = 0; y < 360; ++y) {
        const auto* y0 = raw.ptr(6*y + 2);
        const auto* y1 = raw.ptr(6*y + 3);
        const auto* uv = raw.ptr(2160 + 3*y + 1);
        auto* a = packed_.ptr(2*y);
        auto* b = packed_.ptr(2*y + 1);
        auto* c = packed_.ptr(720 + y);
        for (int x = 0; x < 640; ++x) {
            const int i = 6*x + 2;
            a[2*x] = y0[i]; a[2*x+1] = y0[i+1];
            b[2*x] = y1[i]; b[2*x+1] = y1[i+1];
            c[2*x] = uv[i]; c[2*x+1] = uv[i+1];
        }
    }
    cv::cvtColor(packed_, bgr_, cv::COLOR_YUV2BGR_NV12);
    // The ARM 2:1 cv::resize fast path can round differently from
    // the original 6:1 path. Apply its exact half-pixel weights once.
    input_.create(360, 640, CV_8UC3);
    for (int y = 0; y < input_.rows; ++y) {
        const auto* a = bgr_.ptr(2*y);
        const auto* b = bgr_.ptr(2*y+1);
        auto* out = input_.ptr(y);
        for (int x = 0; x < input_.cols; ++x)
            for (int c = 0; c < 3; ++c) {
                const int i = 6*x+c;
                out[3*x+c] = static_cast<unsigned char>((a[i]+a[i+3]+b[i]+b[i+3]+2) >> 2);
            }
    }
    return input_;
}

// The camera producer owns a tightly packed copy even for pitched input.
// Address both planes at original resolution, preserving the UV sample phase
// and the full-frame coordinates used by the quality and alignment routines.
void UhdNv12::convert_window(const cv::Mat& raw, const cv::Rect& rect, cv::Mat& bgr) {
    CV_Assert(raw.type() == CV_8UC1 && raw.cols == 3840 && raw.rows == 3240);
    CV_Assert(rect.x >= 0 && rect.y >= 0 && rect.width > 0 && rect.height > 0 &&
              rect.x <= 3840 - rect.width && rect.y <= 2160 - rect.height &&
              ((rect.x | rect.y | rect.width | rect.height) & 1) == 0);
    bgr.create(2160, 3840, CV_8UC3);
    const cv::Mat uv = raw.rowRange(2160, 3240).reshape(2);
    const cv::Rect chroma(rect.x/2, rect.y/2, rect.width/2, rect.height/2);
    cv::cvtColorTwoPlane(raw(rect), uv(chroma), bgr(rect), cv::COLOR_YUV2BGR_NV12);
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
        const cv::Size target(transform.resized_width, transform.resized_height);
        const cv::Mat* pixels = &bgr;
        if (bgr.size() != target || !bgr.isContinuous()) {
            cv::resize(bgr, resized_, target, 0, 0, cv::INTER_LINEAR);
            pixels = &resized_;
        }
        yunet::quantize_bgr(*contract_, pixels->ptr<std::uint8_t>(), pixels->total() * 3, transform, input_);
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
