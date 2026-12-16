// SPDX-License-Identifier: MIT
// Native integration test for the real detector, decoder, checksum, and process
// supervisor. The child is a SYNTHETIC UNIT TEST FIXTURE, not a Larod device or
// a calibrated neural model. All model/contract files are temporary and removed.
// Build with app/dlpu_detector.cpp app/dlpu_process.cpp and opencv4/glib-2.0.
#include "dlpu_detector.hpp"
#include "edge_pipeline.hpp"
#include <opencv2/imgproc.hpp>
#include "dlpu_protocol.hpp"

#include <glib.h>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <sys/prctl.h>
#include <thread>
#include <unistd.h>

namespace {
using face_lab::DlpuDetector;
using namespace face_lab::dlpu_ipc;
using nlohmann::json;
namespace fs = std::filesystem;
int checks = 0;
constexpr double kLoadMs = 12.5;
constexpr const char* kFixtureModel = "SYNTHETIC UNIT TEST FIXTURE ONLY; NOT A TFLITE MODEL\n";

void expect(bool condition, const char* why) {
    ++checks;
    if (!condition) throw std::runtime_error(why);
}
bool contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
void write_file(const fs::path& path, const std::string& content) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(content.data(), static_cast<std::streamsize>(content.size()));
    if (!file) throw std::runtime_error("Cannot write synthetic unit fixture");
}
std::string read_file(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("Cannot read synthetic unit fixture");
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
std::string sha256(const std::string& bytes) {
    gchar* digest = g_compute_checksum_for_data(G_CHECKSUM_SHA256,
        reinterpret_cast<const guchar*>(bytes.data()), bytes.size());
    if (!digest) throw std::runtime_error("Cannot hash synthetic unit fixture");
    const std::string value(digest);
    g_free(digest);
    return value;
}

struct TemporaryDirectory {
    fs::path path;
    TemporaryDirectory() {
        auto pattern = (fs::temp_directory_path() / "face-lab-detector-unit-XXXXXX").string();
        std::vector<char> bytes(pattern.begin(), pattern.end());
        bytes.push_back('\0');
        const auto* created = mkdtemp(bytes.data());
        if (!created) throw std::runtime_error("Cannot create synthetic unit fixture directory");
        path = created;
    }
    ~TemporaryDirectory() { std::error_code ec; fs::remove_all(path, ec); }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
};

json fixture_contract(const std::string& scenario) {
    // These validation fields intentionally simulate a valid contract only in
    // this isolated test. This byte sequence is never included in app packages.
    json j = {{"schema_version", 1}, {"kind", "yunet"}, {"backend", "a9-dlpu-tflite"},
        {"model_sha256", sha256(kFixtureModel)}, {"source_sha256", face_lab::yunet::kSourceSha256},
        {"calibration", {{"kind", "representative_images"}, {"count", 100}}},
        {"preprocessing", {{"layout", "NHWC"}, {"color_order", "BGR"}, {"resize", "fit_top_left"},
            {"interpolation", "linear"}, {"normalization", "none"}, {"pad_value", 0}}},
        {"validation", {{"host_int8_inference_verified", true}, {"constant_shape_rewrite_exact", true},
            {"float_translation_max_relative_error", 0.00001}, {"device_load_verified", false},
            {"accuracy_verified", false}}},
        {"input", {{"port", 0}, {"tensor_index", 0}, {"name", "image"}, {"shape", {1, 384, 640, 3}},
            {"dtype", "int8"}, {"scale", 1.0}, {"zero_point", -128}}},
        {"outputs", json::array()}, {"synthetic_unit_fixture_only", true}, {"unit_scenario", scenario}};
    // Deliberately shuffled: output port order must not be guessed from shapes.
    const std::vector<std::string> semantics = {"bbox_16", "cls_16", "cls_8", "kps_32", "obj_8", "obj_32",
        "kps_16", "cls_32", "obj_16", "kps_8", "bbox_32", "bbox_8"};
    for (std::size_t port = 0; port < semantics.size(); ++port) {
        const auto& semantic = semantics[port];
        const int stride = std::stoi(semantic.substr(semantic.find('_') + 1));
        const int channels = semantic.rfind("bbox", 0) == 0 ? 4 : semantic.rfind("kps", 0) == 0 ? 10 : 1;
        j["outputs"].push_back({{"port", port}, {"tensor_index", 100 + port},
            {"name", "output_" + std::to_string(port)}, {"semantic", semantic},
            {"shape", {1, (384 / stride) * (640 / stride), channels}}, {"dtype", "int8"},
            {"scale", channels == 1 ? 1.0 / 256 : .125}, {"zero_point", channels == 1 ? -128 : 0}});
    }
    return j;
}

struct Candidate {
    TemporaryDirectory directory;
    json contract;
    explicit Candidate(const std::string& scenario) : contract(fixture_contract(scenario)) {
        write_file(directory.path / "yunet_int8.tflite", kFixtureModel);
        save_contract();
    }
    void save_contract() { write_file(directory.path / "yunet_runtime.json", contract.dump()); }
    std::string path() const { return directory.path.string(); }
};

json tensor_metadata(const face_lab::yunet::Tensor& tensor) {
    return {{"name", tensor.name}, {"shape", tensor.shape},
        {"dtype", tensor.type == face_lab::yunet::ElementType::Int8 ? "int8" : "uint8"},
        {"bytes", tensor.bytes}};
}

int synthetic_worker(const fs::path& model_path, pid_t parent) {
    if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0 || getppid() != parent) return 2;
    if (read_file(model_path) != kFixtureModel) throw std::runtime_error("Not a synthetic unit fixture model");
    const auto definition = json::parse(read_file(model_path.parent_path() / "yunet_runtime.json"));
    if (!definition.value("synthetic_unit_fixture_only", false)) return 2;
    const auto contract = face_lab::yunet::parse_contract(definition);
    const auto scenario = definition.at("unit_scenario").get<std::string>();
    json metadata = {{"backend", "a9-dlpu-tflite"}, {"load_ms", kLoadMs},
        {"input", tensor_metadata(contract.input)}, {"outputs", json::array()}};
    for (const auto& tensor : contract.outputs) metadata["outputs"].push_back(tensor_metadata(tensor));
    if (scenario == "wrong-backend") metadata["backend"] = "armnn-cpu-tflite";
    if (scenario == "wrong-input-shape") metadata["input"]["shape"] = {1, 3, 384, 640};
    if (scenario == "wrong-output-shape") metadata["outputs"][1]["shape"] = {1, 1, 960};
    if (scenario == "wrong-output-type") metadata["outputs"][1]["dtype"] = "uint8";
    if (scenario == "wrong-output-bytes") metadata["outputs"][1]["bytes"] = 959;
    if (scenario == "fractional-output-bytes") metadata["outputs"][1]["bytes"] = 960.5;
    if (scenario == "wrong-output-name") metadata["outputs"][1]["name"] = contract.outputs[8].name;
    if (scenario == "oversized-output-name") metadata["outputs"][1]["name"] = std::string(8192, 'x') + "\n";
    if (scenario == "wrong-output-count") metadata["outputs"].erase(0);
    if (scenario == "no-device-names") {
        metadata["input"]["name"] = "";
        for (auto& output : metadata["outputs"]) output["name"] = "";
    }
    send_text(3, Type::Ready, metadata.dump(), Clock::now() + std::chrono::seconds(2));
    Reader request;
    unsigned jobs = 0;
    for (;;) {
        // EOF is the supervisor's graceful shutdown request for this fixture.
        try { request.receive(3, Clock::now() + std::chrono::seconds(15)); }
        catch (const std::exception&) { return 0; }
        const auto& input = request.body();
        if (request.type() != Type::Input || input.size() != contract.input.bytes ||
            input[0] != 145 || input[1] != 216 || input[2] != 103 || input[640 * 360 * 3] != 128 || input.back() != 128) {
            send_text(3, Type::Error, "Synthetic unit fixture received incorrect BGR quantization/padding",
                Clock::now() + std::chrono::seconds(1));
            return 2;
        }
        ++jobs;
        if (scenario == "after-first-job-error" && jobs > 1) {
            send_text(3, Type::Error, "Synthetic unit fixture job failed", Clock::now() + std::chrono::seconds(1));
            return 0;
        }
        std::size_t bytes = 4;
        for (const auto& tensor : contract.outputs) bytes += tensor.bytes;
        std::vector<std::uint8_t> output(bytes, 0);
        // Quantized raw zero decodes to .5 for every cls/obj score, below the
        // test's .8 threshold. A completed zero-face result is still inference.
        put32(output.data(), 4321);
        if (scenario == "short-output") output.pop_back();
        send_packet(3, Type::Output, output.data(), output.size(), Clock::now() + std::chrono::seconds(2));
        if (scenario == "exit-after-first-job") return 0;
        request.reset();
    }
}

void wait_metadata(DlpuDetector& detector, const std::string& mode) {
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    while (detector.status().state == "loading" && detector.status().load_ms != kLoadMs) {
        detector.update(mode);
        if (Clock::now() >= deadline) throw std::runtime_error("Synthetic worker did not send metadata");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

void check_uhd_pixels() {
    namespace edge = face_lab::edge;
    // Differential test against 0.4.0's full conversion and INTER_LINEAR.
    // Include the extremes to exercise integer rounding and colour clipping.
    cv::Mat nv12(3240, 3840, CV_8UC1), original, fast, reference, canvas;
    cv::RNG rng(4187);
    rng.fill(nv12, cv::RNG::UNIFORM, 0, 256);
    cv::cvtColor(nv12, original, cv::COLOR_YUV2BGR_NV12);
    cv::resize(original, reference, cv::Size(640, 360), 0, 0, cv::INTER_LINEAR);
    face_lab::UhdNv12 sampler;
    const auto& packed = sampler.detector_input(nv12);
    expect(packed.cols == 640 && packed.rows == 360, "UHD detector sample layout");
    cv::resize(packed, fast, reference.size(), 0, 0, cv::INTER_LINEAR);
    expect(cv::norm(fast, reference, cv::NORM_INF) == 0, "Every UHD detector input byte must match");
    auto a = face_lab::yunet::make_transform(original.cols, original.rows);
    auto b = face_lab::yunet::make_transform(packed.cols, packed.rows);
    expect(a.resized_width == b.resized_width && a.resized_height == b.resized_height &&
           b.resized_width == 640 && b.resized_height == 360, "Detector shape and padding unchanged");
    const auto contract = face_lab::yunet::parse_contract(fixture_contract("good"));
    std::vector<std::uint8_t> before, after;
    face_lab::yunet::quantize_bgr(contract, reference.ptr(), reference.total()*3, a, before);
    face_lab::yunet::quantize_bgr(contract, fast.ptr(), fast.total()*3, b, after);
    expect(before == after, "Every padded, quantized DLPU input byte must match");
    const edge::FaceRow face{2617.5F,683,700,900,2780,925,3110,922,2920,1120,2800,1310,3070,1310,.95F};
    const auto bounds = edge::face_window(face, 3840, 2160);
    const cv::Rect roi(bounds.x,bounds.y,bounds.width,bounds.height);
    expect(roi.area() < 3840*2160/2 && roi.x > 0 && roi.y > 0, "Nontrivial face conversion window");
    canvas = cv::Mat::zeros(2160,3840,CV_8UC3);
    for (const auto& rect: {roi,cv::Rect(3838,2158,2,2),cv::Rect(0,0,3840,80)}) {
        face_lab::UhdNv12::convert_window(nv12, rect, canvas);
        expect(cv::norm(original(rect), canvas(rect), cv::NORM_INF) == 0, "Native face window bytes match");
    }
    expect(canvas.at<cv::Vec3b>(100,10) == cv::Vec3b(0,0,0), "Pixels outside source window untouched");
    bool rejected = false;
    try { face_lab::UhdNv12::convert_window(nv12, cv::Rect(45,10,60,80), canvas); }
    catch (const cv::Exception&) { rejected = true; }
    expect(rejected, "Reject misaligned chroma window");
    rejected = false;
    try { sampler.detector_input(nv12.rowRange(0, 1620)); }
    catch (const cv::Exception&) { rejected = true; }
    expect(rejected, "Reject incomplete NV12 source");
    nv12.setTo(cv::Scalar(128));
    const auto& reused = sampler.detector_input(nv12);
    cv::cvtColor(nv12, original, cv::COLOR_YUV2BGR_NV12);
    expect(cv::norm(reused, original(cv::Rect(0,0,reused.cols,reused.rows)), cv::NORM_INF) == 0,
           "Reused detector scratch must not retain old samples");
}

void run_checks() {
    check_uhd_pixels();
    const cv::Mat frame(720, 1280, CV_8UC3, cv::Scalar(17, 88, 231));
    cv::Mat faces;
    {
        TemporaryDirectory absent;
        DlpuDetector detector(absent.path.string());
        detector.update("auto");
        expect(detector.status().state == "fallback" && detector.cpu_allowed(), "Missing candidate allows automatic CPU fallback");
        expect(!detector.status().active() && !detector.status().available, "Missing model cannot appear available or active");
        expect(detector.status().detector_backend == "opencv-cpu", "Fallback names the CPU backend");
        expect(contains(detector.status().error, "No calibrated DLPU"), "Missing candidate has actionable diagnostic");
        expect(!detector.detect(frame, .8f, .3f, 100, faces), "Missing candidate never performs synthetic inference");
        detector.update("dlpu");
        expect(detector.status().state == "failed" && !detector.cpu_allowed(), "Required mode fails without silently enabling CPU");
        expect(detector.status().detector_backend == "none" && !detector.status().active(), "Required missing model reports no active detector");
        detector.update("cpu");
        expect(detector.status().state == "cpu" && detector.cpu_allowed() && detector.status().error.empty(), "CPU mode clears old DLPU failure");
    }
    {
        Candidate candidate("good");
        candidate.contract["calibration"] = {{"kind", "synthetic_smoke"}, {"count", 8}};
        candidate.save_contract();
        DlpuDetector detector(candidate.path(), "/nonexistent/unit-worker");
        detector.update("auto");
        expect(detector.status().state == "fallback" && contains(detector.status().error, "synthetic"), "Synthetic smoke calibration is refused before process launch");
        expect(!detector.status().available, "Synthetic candidate is not available for normal runtime");
    }
    {
        Candidate candidate("good");
        write_file(candidate.directory.path / "yunet_int8.tflite", std::string(kFixtureModel) + "tampered");
        DlpuDetector detector(candidate.path(), "/nonexistent/unit-worker");
        detector.update("auto");
        expect(detector.status().state == "fallback" && contains(detector.status().error, "checksum"), "Actual model bytes must match the contract SHA-256 before launch");
        expect(!detector.status().available && !detector.status().active(), "Checksum mismatch never claims availability or activation");
    }
    {
        Candidate candidate("good");
        DlpuDetector detector(candidate.path());
        detector.update("auto");
        expect(detector.status().state == "loading" && !detector.status().active(), "Starting model load does not claim ready");
        expect(detector.cpu_allowed() && detector.status().detector_backend == "opencv-cpu", "CPU analysis remains allowed during automatic compilation");
        expect(detector.status().model_sha256 == sha256(kFixtureModel), "Status records the digest of the actual candidate bytes");
        wait_metadata(detector, "auto");
        expect(detector.status().load_ms == kLoadMs && detector.status().state == "loading", "Valid loaded metadata remains loading until a real input job");
        expect(!detector.status().active() && detector.status().inference_ms == 0, "Metadata alone cannot claim accelerated inference");
        expect(detector.detect(frame, .8f, .3f, 100, faces), "Real detector path accepts valid zero-face worker output");
        expect(faces.empty(), "Scores below threshold produce zero faces rather than invented detections");
        expect(detector.status().state == "ready" && detector.status().active(), "First completed valid job activates DLPU state");
        expect(detector.status().detector_backend == "a9-dlpu-tflite", "Active detector reports only the verified backend");
        expect(detector.status().recognition_backend == "opencv-cpu", "SFace recognition is not falsely labeled accelerated");
        expect(std::abs(detector.status().inference_ms - 4.321) < .000001, "Status exposes measured worker job duration");
        expect(detector.detect(frame, .8f, .3f, 100, faces), "Second frame reuses the same loaded worker");
        detector.update("cpu");
        expect(detector.status().state == "cpu" && !detector.status().active() && !detector.status().available, "Switch to CPU clears the active DLPU state");
        expect(detector.status().model_sha256.empty() && detector.status().inference_ms == 0, "Switch to CPU clears stale model and timing");
        expect(!detector.detect(frame, .8f, .3f, 100, faces), "Disabled DLPU cannot continue using its old worker");
    }
    {
        Candidate candidate("no-device-names");
        DlpuDetector detector(candidate.path());
        detector.update("dlpu");
        wait_metadata(detector, "dlpu");
        expect(!detector.cpu_allowed() && !detector.status().active(), "Required mode stays unready before its first job");
        expect(detector.detect(frame, .8f, .3f, 100, faces) && detector.status().active(), "Unnamed device tensors use validated port order and shapes");
    }
    for (const auto* scenario : {"wrong-backend", "wrong-input-shape", "wrong-output-shape", "wrong-output-type",
             "wrong-output-bytes", "fractional-output-bytes", "wrong-output-name", "oversized-output-name", "wrong-output-count"}) {
        Candidate candidate(scenario);
        DlpuDetector detector(candidate.path());
        detector.update("auto");
        wait_metadata(detector, "auto");
        expect(detector.status().state == "fallback" && detector.cpu_allowed(), "Incompatible worker metadata selects CPU fallback");
        expect(!detector.status().active() && detector.status().detector_backend == "opencv-cpu", "Rejected metadata cannot label CPU as DLPU");
        expect(!detector.detect(frame, .8f, .3f, 100, faces), "Rejected metadata cannot reach inference");
        if (std::string(scenario) == "wrong-input-shape")
            expect(contains(detector.status().error, "input port 0") && contains(detector.status().error, "expected") &&
                contains(detector.status().error, "actual"), "Input mismatch identifies its port and expected/actual metadata");
        if (std::string(scenario) == "wrong-output-name")
            expect(contains(detector.status().error, "output port 1") && contains(detector.status().error, "output_1") &&
                contains(detector.status().error, "output_8") && contains(detector.status().error, "dtype=int8"),
                "Same-shaped cls/obj name mismatch identifies the precise runtime port");
        if (std::string(scenario) == "oversized-output-name")
            expect(detector.status().error.size() < 700 && !contains(detector.status().error, "\n"), "Untrusted metadata is bounded and escaped in diagnostics");
    }
    for (const auto* mode : {"auto", "dlpu"}) {
        Candidate candidate("after-first-job-error");
        DlpuDetector detector(candidate.path());
        detector.update(mode);
        wait_metadata(detector, mode);
        expect(detector.detect(frame, .8f, .3f, 100, faces) && detector.status().active(), "Job-error fixture first establishes a genuinely completed result");
        expect(!detector.detect(frame, .8f, .3f, 100, faces), "Later inference error is propagated");
        expect(!detector.status().active() && detector.status().inference_ms == 0, "Inference failure clears prior active state and job timing");
        const bool automatic = std::string(mode) == "auto";
        expect(detector.status().state == (automatic ? "fallback" : "failed") && detector.cpu_allowed() == automatic,
            "Inference failure obeys automatic versus required-mode policy");
        expect(contains(detector.status().error, "Synthetic unit fixture job failed"), "Inference error reason remains visible");
        detector.update(mode);
        expect(!detector.detect(frame, .8f, .3f, 100, faces), "Failed worker is not reused and cannot return a stale result");
    }
    for (const auto* scenario : {"short-output", "exit-after-first-job"}) {
        Candidate candidate(scenario);
        DlpuDetector detector(candidate.path());
        detector.update("auto");
        wait_metadata(detector, "auto");
        if (std::string(scenario) == "exit-after-first-job")
            expect(detector.detect(frame, .8f, .3f, 100, faces), "Worker-exit fixture delivers its last complete frame");
        expect(!detector.detect(frame, .8f, .3f, 100, faces), "Truncated output or departed worker cannot complete another frame");
        expect(detector.status().state == "fallback" && !detector.status().active(), "Malformed output or worker exit resets acceleration status");
    }
    {
        TemporaryDirectory absent;
        DlpuDetector detector(absent.path.string(), "/nonexistent/unit-worker");
        detector.update("cpu");
        expect(detector.status().state == "cpu" && detector.status().error.empty(), "Explicit CPU mode does not load a model or launch a child");
        expect(detector.status().recognition_backend == "opencv-cpu", "Detector mode never changes the recognition backend");
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string(argv[1]) == "--dlpu-worker")
            return synthetic_worker(argv[2], static_cast<pid_t>(std::stol(argv[3])));
        run_checks();
        std::cout << checks << " DLPU detector/process integration checks passed (synthetic unit fixture only)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "DLPU detector test: " << error.what() << '\n';
        return 1;
    }
}
