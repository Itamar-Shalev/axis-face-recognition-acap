// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
// On-camera YuNet + SFace inference. Both models run on the CPU in this version.
#include "detection_utils.hpp"
#include "recognition.hpp"
#include "lab_runtime.hpp"

#include <opencv2/core.hpp>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/objdetect.hpp>

#include <bbox.h>
#include <vdo-buffer.h>
#include <vdo-error.h>
#include <vdo-map.h>
#include <vdo-stream.h>
#include <vdo-types.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <filesystem>
#include <iostream>
#include <memory>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <syslog.h>
#include <thread>
#include <vector>

namespace {
constexpr const char* kAppName = "face_recognition";
constexpr unsigned int kInput = 1;
constexpr unsigned int kCaptureWidth = 1280;
constexpr unsigned int kCaptureHeight = 720;
constexpr std::size_t kMaxVisibleFaces = 32;
volatile sig_atomic_t running = 1;
volatile sig_atomic_t reload_gallery = 0;
using Clock = std::chrono::steady_clock;

void signal_handler(int signal) {
    if (signal == SIGHUP) reload_gallery = 1;
    else running = 0;
}

void install_signal_handlers() {
    struct sigaction action{};
    action.sa_handler = signal_handler;
    sigemptyset(&action.sa_mask);
    for (const int signal : {SIGINT, SIGTERM, SIGHUP}) {
        if (sigaction(signal, &action, nullptr) != 0)
            throw std::runtime_error(std::string("Cannot install signal handler: ") + std::strerror(errno));
    }
}

struct ObjectUnref {
    template<typename T> void operator()(T* object) const noexcept {
        if (object) g_object_unref(object);
    }
};
template<typename T> using Object = std::unique_ptr<T, ObjectUnref>;

class Error {
public:
    ~Error() { clear(); }
    GError** out() { clear(); return &value_; }
    void clear() noexcept { g_clear_error(&value_); }
    bool no_data() const { return g_error_matches(value_, VDO_ERROR, VDO_ERROR_NO_DATA); }
    std::string message() const { return value_ ? value_->message : "no error details"; }
private:
    GError* value_ = nullptr;
};

class Frame {
public:
    Frame(VdoStream* stream, VdoBuffer* buffer) : stream_(stream), buffer_(buffer) {}
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;
    ~Frame() { release(); }
    VdoBuffer* get() const { return buffer_; }
    bool release() noexcept {
        if (!buffer_) return true;
        GError* error = nullptr;
        const bool success = vdo_stream_buffer_unref(stream_, &buffer_, &error);
        if (!success) {
            syslog(LOG_ERR, "Cannot return VDO buffer: %s", error ? error->message : "unknown error");
            // A failed return can leave a local reference that still needs releasing.
            if (buffer_) { g_object_unref(buffer_); buffer_ = nullptr; }
        }
        g_clear_error(&error);
        return success;
    }
private:
    VdoStream* stream_;
    VdoBuffer* buffer_;
};

struct RgbFrame {
    std::vector<unsigned char> pixels;
};

// The worker alone accesses VDO after start. It returns each VDO buffer as soon
// as its pixels have been copied, even while the consumer is doing inference.
// There is only one pending frame; slower inference discards superseded frames
// instead of accumulating latency. No OpenCV work runs on this thread, so live
// setNumThreads changes remain confined to the inference thread.
class CaptureProducer {
public:
    CaptureProducer(VdoStream* stream, int fd, unsigned width, unsigned height, unsigned pitch, int fps)
        : stream_(stream), fd_(fd), width_(width), height_(height), pitch_(pitch),
          requested_fps_(fps), worker_([this, fps] { produce(fps); }) {}
    CaptureProducer(const CaptureProducer&) = delete;
    CaptureProducer& operator=(const CaptureProducer&) = delete;
    ~CaptureProducer() { stop(); }

    void request_fps(int fps) { requested_fps_.store(fps); }
    std::unique_ptr<const RgbFrame> take() {
        return latest_.wait_take(std::chrono::milliseconds(250));
    }
    std::uint64_t skipped() const { return latest_.skipped(); }
    void stop() {
        stopping_.store(true);
        latest_.close();
        if (worker_.joinable()) worker_.join();
    }

private:
    void produce(int current_fps) noexcept {
        try {
            Error error;
            auto last_frame = Clock::now();
            const std::size_t row_bytes = static_cast<std::size_t>(width_) * 3u;
            const std::size_t required = (static_cast<std::size_t>(height_) - 1u) * pitch_ + row_bytes;
            while (!stopping_.load()) {
                const int requested = requested_fps_.load();
                if (requested != current_fps) {
                    if (!vdo_stream_set_framerate(stream_, requested, error.out()))
                        throw std::runtime_error("Cannot update VDO analysis frame rate: " + error.message());
                    current_fps = requested;
                }
                if (Clock::now() - last_frame > std::chrono::seconds(15))
                    throw std::runtime_error("No VDO frames for 15 seconds; check camera video");
                pollfd descriptor{fd_, POLLIN, 0};
                const int ready = poll(&descriptor, 1, 100);
                if (stopping_.load()) break;
                if (ready < 0) {
                    if (errno == EINTR) continue;
                    throw std::runtime_error(std::string("VDO poll failed: ") + std::strerror(errno));
                }
                if (ready == 0) continue;
                if (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))
                    throw std::runtime_error("VDO stream descriptor stopped or failed");
                if (!(descriptor.revents & POLLIN)) continue;
                VdoBuffer* raw = vdo_stream_get_buffer(stream_, error.out());
                if (!raw && error.no_data()) { error.clear(); continue; }
                if (!raw) throw std::runtime_error("Cannot obtain VDO frame: " + error.message());
                Frame frame(stream_, raw);
                const auto* pixels = static_cast<const unsigned char*>(vdo_buffer_get_data(frame.get()));
                VdoFrame* metadata = vdo_buffer_get_frame(frame.get());
                if (!pixels || !vdo_buffer_is_contiguous(frame.get()) ||
                    vdo_buffer_get_capacity(frame.get()) < required || !metadata || vdo_frame_get_size(metadata) < required)
                    throw std::runtime_error("Incomplete or non-contiguous RGB frame");
                auto copy = std::make_unique<RgbFrame>();
                copy->pixels.resize(row_bytes * height_);
                for (unsigned row = 0; row < height_; ++row)
                    std::memcpy(copy->pixels.data() + row * row_bytes, pixels + static_cast<std::size_t>(row) * pitch_, row_bytes);
                if (!frame.release()) throw std::runtime_error("Failed returning VDO frame");
                last_frame = Clock::now();
                if (!latest_.publish(std::move(copy))) break;
            }
        } catch (...) { latest_.fail(std::current_exception()); }
    }

    VdoStream* stream_;
    int fd_;
    unsigned width_, height_, pitch_;
    std::atomic<int> requested_fps_;
    std::atomic<bool> stopping_{false};
    face_lab::LatestFrameBuffer<RgbFrame> latest_;
    // Must be declared last: the worker may run as soon as construction starts.
    std::thread worker_;
};

struct Observation {
    facelab::NormalizedBox box;
    int row;
    bool evaluated = false;
    facelab::RecognitionResult identity;
};

class Boxes {
public:
    Boxes() : box_(bbox_view_new(kInput)),
              green_(bbox_color_from_rgb(50, 220, 100)),
              orange_(bbox_color_from_rgb(255, 170, 40)),
              blue_(bbox_color_from_rgb(80, 170, 255)) {
        if (!box_) throw std::runtime_error(std::string("Cannot create bounding-box overlay: ") + std::strerror(errno));
        if (!bbox_coordinates_frame_normalized(box_) || !bbox_style_outline(box_) ||
            !bbox_thickness_medium(box_)) {
            const auto reason = std::string("Cannot configure bounding-box overlay: ") + std::strerror(errno);
            bbox_destroy(box_);
            box_ = nullptr;
            throw std::runtime_error(reason);
        }
    }
    Boxes(const Boxes&) = delete;
    Boxes& operator=(const Boxes&) = delete;
    ~Boxes() { clear_noexcept(); if (box_) bbox_destroy(box_); }
    void draw(const std::vector<face_lab::VisibleFace>& observations) {
        if (!bbox_clear(box_)) throw std::runtime_error("Cannot clear previous bounding boxes");
        for (const auto& face : observations) {
            if (!bbox_color(box_, face.state == "recognized" ? green_ : face.state == "unknown" ? orange_ : blue_))
                throw std::runtime_error("Cannot set bounding-box color");
            const auto& b = face.box;
            if (!bbox_rectangle(box_, b.left, b.top, b.right, b.bottom))
                throw std::runtime_error("Cannot queue face bounding box");
        }
        if (!bbox_commit(box_, 0u))
            throw std::runtime_error(std::string("Cannot update bounding-box overlay: ") + std::strerror(errno));
        visible_ = !observations.empty();
    }
    void clear_if_visible() { if (visible_) draw({}); }
private:
    void clear_noexcept() noexcept {
        if (!box_) return;
        const bool cleared = bbox_clear(box_);
        const bool committed = bbox_commit(box_, 0u);
        if (!cleared || !committed) syslog(LOG_WARNING, "Could not clear bounding-box overlay on exit");
    }
    bbox_t* box_;
    bbox_color_t green_, orange_, blue_;
    bool visible_ = false;
};

struct StopStream {
    VdoStream* stream;
    ~StopStream() { vdo_stream_stop(stream); }
};

void help() {
    std::cout << "Face Recognition Lab (CPU)\n"
        "Usage: face_recognition [detector.onnx] [options]\n"
        "  --fps 1..15                Legacy option; set analysis rate in GUI\n"
        "  --score 0.1..1             Legacy initial score; GUI settings take precedence\n"
        "  --nms 0.1..1               Overlap suppression threshold; default 0.3\n"
        "  --top-k 1..5000            Detector candidate cap; default 500\n"
        "  --max-faces 1..20          Legacy option; set identity limit in GUI\n"
        "  --recognition-model PATH   SFace ONNX model\n"
        "  --gallery PATH             Local enrollment JSON; default localdata/gallery.json\n"
        "  --match-threshold 0..1     Legacy option; set matching threshold in GUI\n"
        "  --no-recognition           Detection-only diagnostic mode\n"
        "  --help                     Show this help\n"
        "Capture requests RGB 1280x720; detector longest side 640. Up to 32 faces have boxes.\n"
        "Recognition checks the largest faces first, up to --max-faces.\n"
        "SIGHUP reloads the gallery. SIGTERM/SIGINT clear the overlay and stop.\n";
}

std::string jpeg_bytes(const cv::Mat& bgr, int quality = 80) {
    std::vector<unsigned char> output;
    if (!cv::imencode(".jpg", bgr, output, {cv::IMWRITE_JPEG_QUALITY, quality}))
        throw std::runtime_error("JPEG encoding failed");
    return std::string(reinterpret_cast<const char*>(output.data()), output.size());
}

face_lab::FaceSample measure_face(const cv::Mat& source, const cv::Mat& row,
                                  const facelab::NormalizedBox& box,
                                  const face_lab::Json& settings) {
    const auto* p = row.ptr<float>();
    face_lab::FaceSample sample;
    sample.box = box;
    sample.detection_score = p[14];
    sample.face_width = (box.right - box.left) * source.cols;
    sample.face_height = (box.bottom - box.top) * source.rows;
    sample.eye_distance = std::hypot(p[4] - p[6], p[5] - p[7]);
    const cv::Rect bounds(0, 0, source.cols, source.rows);
    const int crop_left = static_cast<int>(std::floor(p[0]));
    const int crop_top = static_cast<int>(std::floor(p[1]));
    const auto crop = cv::Rect(crop_left, crop_top,
        static_cast<int>(std::ceil(p[0] + p[2])) - crop_left,
        static_cast<int>(std::ceil(p[1] + p[3])) - crop_top) & bounds;
    if (crop.width < 2 || crop.height < 2) {
        sample.quality_reasons.push_back("invalid_crop");
        return sample;
    }
    cv::Mat gray, normalized, laplacian;
    cv::cvtColor(source(crop), gray, cv::COLOR_BGR2GRAY);
    cv::resize(gray, normalized, cv::Size(128, 128), 0, 0, cv::INTER_AREA);
    cv::Laplacian(normalized, laplacian, CV_64F);
    cv::Scalar mean, deviation;
    cv::meanStdDev(laplacian, mean, deviation);
    sample.blur = deviation[0] * deviation[0];
    if (std::min(sample.face_width, sample.face_height) < settings.at("min_face_pixels").get<int>())
        sample.quality_reasons.push_back("face_too_small");
    if (sample.eye_distance < settings.at("min_eye_distance").get<int>())
        sample.quality_reasons.push_back("eyes_too_close");
    if (sample.blur < settings.at("min_blur").get<int>())
        sample.quality_reasons.push_back("image_blurred");
    if (p[0] < 0 || p[1] < 0 || p[0] + p[2] > source.cols || p[1] + p[3] > source.rows)
        sample.quality_reasons.push_back("face_clipped");
    for (int point = 4; point < 14; point += 2) {
        if (p[point] < 0 || p[point] >= source.cols || p[point + 1] < 0 || p[point + 1] >= source.rows) {
            sample.quality_reasons.push_back("landmarks_clipped");
            break;
        }
    }
    // Reject degenerate alignment rather than registering corrupted templates.
    if (sample.eye_distance > p[2] * .95 || p[2] <= 0 || p[3] <= 0)
        sample.quality_reasons.push_back("invalid_landmarks");
    const double factor = std::min(1.0, 240.0 / std::max(crop.width, crop.height));
    cv::Mat thumbnail;
    cv::resize(source(crop), thumbnail,
        cv::Size(std::max(1, static_cast<int>(crop.width * factor)), std::max(1, static_cast<int>(crop.height * factor))),
        0, 0, cv::INTER_AREA);
    sample.thumbnail = jpeg_bytes(thumbnail, 82);
    if (sample.thumbnail.size() > 32768) sample.thumbnail = jpeg_bytes(thumbnail, 55);
    if (sample.thumbnail.size() > 32768) sample.thumbnail.clear();
    return sample;
}

int run(const facelab::Config& config) {
    install_signal_handlers();
    face_lab::EventDispatcher events;
    const std::filesystem::path gallery_path(config.gallery);
    if (gallery_path.filename() != "gallery.json")
        throw std::invalid_argument("The GUI runtime requires a gallery.json filename");
    face_lab::LabRuntime runtime(gallery_path.parent_path().empty() ? "." : gallery_path.parent_path().string(), events);
    const auto initial_options = runtime.settings();
    int configured_threads = static_cast<int>(face_lab::effective_cpu_threads(initial_options.at("cpu_threads").get<unsigned>()));
    cv::setNumThreads(configured_threads);
    int cpu_threads = std::clamp(cv::getNumThreads(), 1, configured_threads);
    std::string startup_error;
    if (!events.configure(runtime.event_config(), startup_error))
        throw std::runtime_error("Invalid stored event configuration: " + startup_error);
    if (!events.start(startup_error))
        throw std::runtime_error("Cannot start event dispatcher: " + startup_error);
    face_lab::HttpApi api([&runtime](const face_lab::HttpRequest& request) { return runtime.handle(request); });
    if (!api.start(startup_error)) throw std::runtime_error("Cannot start application API: " + startup_error);

    const auto detector = cv::FaceDetectorYN::create(
        config.model, "", cv::Size(640, 360), config.score, config.nms, config.top_k,
        cv::dnn::DNN_BACKEND_OPENCV, cv::dnn::DNN_TARGET_CPU);
    if (detector.empty()) throw std::runtime_error("Cannot create YuNet face detector");
    std::unique_ptr<facelab::FaceGallery> recognizer;
    if (config.recognition) recognizer = std::make_unique<facelab::FaceGallery>(config.recognition_model, "");
    if (!running) return EXIT_SUCCESS;

    Error error;
    Object<VdoMap> settings(vdo_map_new());
    const int initial_fps = initial_options.at("analysis_fps").get<int>();
    vdo_map_set_double(settings.get(), "framerate", initial_fps);
    vdo_map_set_boolean(settings.get(), "dynamic.framerate", TRUE);
    vdo_map_set_boolean(settings.get(), "socket.blocking", FALSE);
    // Buffer return and stream-control calls are synchronous even with
    // nonblocking capture. Bound these so producer stop/join cannot hang.
    vdo_map_set_int32(settings.get(), "socket.timeout_ms", 1000);
    vdo_map_set_uint32(settings.get(), "buffer.count", 2u);
    Object<VdoStream> stream(vdo_stream_rgb_new(
        settings.get(), kInput, VdoResolution{kCaptureWidth, kCaptureHeight}, error.out()));
    if (!stream) throw std::runtime_error("Cannot create RGB VDO stream: " + error.message());
    Object<VdoMap> info(vdo_stream_get_info(stream.get(), error.out()));
    if (!info) throw std::runtime_error("Cannot read VDO stream info: " + error.message());
    const auto width = vdo_map_get_uint32(info.get(), "width", 0);
    const auto height = vdo_map_get_uint32(info.get(), "height", 0);
    const auto pitch = vdo_map_get_uint32(info.get(), "pitch", 0);
    if (width == 0 || height == 0 || width > 4096 || height > 4096 || pitch < width * 3u || pitch > 65536u)
        throw std::runtime_error("Unexpected RGB frame dimensions or row pitch");
    if (vdo_map_get_uint32(info.get(), "format", VDO_FORMAT_RGB) != VDO_FORMAT_RGB)
        throw std::runtime_error("VDO did not return packed RGB24");
    int detector_width = initial_options.at("detector_width").get<int>();
    const auto input_size = [&](int longest_edge) {
        const double scale = std::min(1.0, static_cast<double>(longest_edge) / std::max(width, height));
        return cv::Size(std::max(1, static_cast<int>(width * scale)), std::max(1, static_cast<int>(height * scale)));
    };
    cv::Size detector_size = input_size(detector_width);
    detector->setInputSize(detector_size);
    const int fd = vdo_stream_get_fd(stream.get(), error.out());
    if (fd < 0) throw std::runtime_error("Cannot get VDO stream descriptor: " + error.message());
    Boxes boxes;
    if (!vdo_stream_start(stream.get(), error.out()))
        throw std::runtime_error("Cannot start VDO stream: " + error.message());
    StopStream stop{stream.get()};
    // Destruction joins this producer before StopStream stops/frees VDO.
    CaptureProducer capture(stream.get(), fd, width, height, pitch, initial_fps);
    syslog(LOG_INFO, "Face Recognition Lab 0.2.3: RGB %ux%u pitch=%u, detector %dx%d, CPU threads=%d, requested_fps=%d. Open Apps > Face Recognition Lab > Open.",
        width, height, pitch, detector_size.width, detector_size.height, cpu_threads, initial_fps);
    auto last_frame = Clock::now();
    auto last_report = last_frame;
    std::size_t processed = 0;
    double total_ms = 0;
    cv::Mat bgr, detection_image;
    while (running) {
        if (reload_gallery) {
            reload_gallery = 0;
            runtime.reload_gallery();
            boxes.clear_if_visible();
            syslog(LOG_INFO, "Private gallery reloaded");
        }
        if (Clock::now() - last_frame > std::chrono::seconds(2)) {
            boxes.clear_if_visible();
            events.set_presence(false);
        }
        const auto options = runtime.settings();
        const int requested_fps = options.at("analysis_fps").get<int>();
        capture.request_fps(requested_fps);
        auto frame = capture.take();
        if (!running) break;
        if (!frame) continue;
        const auto begin = Clock::now();
        const int requested_threads = static_cast<int>(face_lab::effective_cpu_threads(options.at("cpu_threads").get<unsigned>()));
        if (requested_threads != configured_threads) {
            cv::setNumThreads(requested_threads);
            configured_threads = requested_threads;
            cpu_threads = std::clamp(cv::getNumThreads(), 1, configured_threads);
        }
        if (options.at("detector_width").get<int>() != detector_width) {
            detector_width = options.at("detector_width").get<int>();
            detector_size = input_size(detector_width);
            detector->setInputSize(detector_size);
        }
        // OpenCV's read-only InputArray API uses a mutable pointer constructor;
        // cvtColor writes a separate BGR buffer and never modifies this frame.
        const cv::Mat rgb(static_cast<int>(height), static_cast<int>(width), CV_8UC3,
                          const_cast<unsigned char*>(frame->pixels.data()));
        cv::cvtColor(rgb, bgr, cv::COLOR_RGB2BGR);
        frame.reset();
        face_lab::PerformanceSample performance;
        performance.requested_fps = requested_fps;
        performance.cpu_threads = cpu_threads;
        performance.detector_width = std::max(detector_size.width, detector_size.height);
        const auto detector_begin = Clock::now();
        detector->setScoreThreshold(options.at("detection_threshold").get<float>());
        cv::resize(bgr, detection_image, detector_size, 0, 0, cv::INTER_AREA);
        cv::Mat detections;
        detector->detect(detection_image, detections);
        performance.detector_ms = std::chrono::duration<double, std::milli>(Clock::now() - detector_begin).count();
        const auto recognition_begin = Clock::now();
        std::vector<Observation> observations;
        if (!detections.empty()) {
            if (detections.type() != CV_32FC1 || detections.cols != 15)
                throw std::runtime_error("Unexpected YuNet output shape");
            // Map boxes and all five landmarks independently with the actual
            // X/Y resize ratios. SFace alignment uses the original 720p image.
            const float sx = static_cast<float>(width) / detector_size.width;
            const float sy = static_cast<float>(height) / detector_size.height;
            for (int row = 0; row < detections.rows; ++row) {
                auto* p = detections.ptr<float>(row);
                if (!cv::checkRange(detections.row(row), true, nullptr)) continue;
                p[0] *= sx; p[2] *= sx; p[1] *= sy; p[3] *= sy;
                for (int point = 4; point < 14; point += 2) { p[point] *= sx; p[point + 1] *= sy; }
                facelab::NormalizedBox box{};
                if (p[14] < options.at("detection_threshold").get<float>() ||
                    !facelab::normalize_box(p[0], p[1], p[2], p[3], width, height, box)) continue;
                // Prevent unbounded/overflowing rectangle arithmetic from a
                // malformed model result before constructing OpenCV crop ROIs.
                if (std::abs(p[0]) > width * 2 || std::abs(p[1]) > height * 2 || p[2] > width * 2 || p[3] > height * 2) continue;
                observations.push_back(Observation{box, row, false, {}});
            }
        }
        std::stable_sort(observations.begin(), observations.end(), [](const auto& a, const auto& b) {
            return (a.box.right - a.box.left) * (a.box.bottom - a.box.top) >
                   (b.box.right - b.box.left) * (b.box.bottom - b.box.top);
        });
        if (observations.size() > kMaxVisibleFaces) observations.resize(kMaxVisibleFaces);
        std::vector<face_lab::FaceSample> samples;
        std::size_t evaluated = 0;
        for (const auto& face : observations) {
            auto sample = measure_face(bgr, detections.row(face.row), face.box, options);
            if (sample.quality_reasons.empty()) {
                if (!recognizer) sample.quality_reasons.push_back("recognition_disabled");
                else if (evaluated >= options.at("max_identity_faces").get<std::size_t>()) sample.quality_reasons.push_back("processing_limit");
                else {
                    sample.embedding = recognizer->extract(bgr, detections.row(face.row));
                    if (sample.embedding.empty()) sample.quality_reasons.push_back("alignment_failed");
                    ++evaluated;
                }
            }
            samples.push_back(std::move(sample));
        }
        if (!running) break;
        performance.recognition_ms = std::chrono::duration<double, std::milli>(Clock::now() - recognition_begin).count();
        const auto preview_begin = Clock::now();
        auto preview = jpeg_bytes(bgr, 75);
        performance.preview_ms = std::chrono::duration<double, std::milli>(Clock::now() - preview_begin).count();
        const auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
        const auto visible = runtime.publish_frame(std::move(samples), std::move(preview), width, height, elapsed);
        boxes.draw(visible);
        const auto now = Clock::now();
        performance.total_ms = std::chrono::duration<double, std::milli>(now - begin).count();
        performance.skipped_capture_frames = capture.skipped();
        runtime.record_performance(performance);
        last_frame = now;
        total_ms += std::chrono::duration<double, std::milli>(now - begin).count();
        ++processed;
        const double seconds = std::chrono::duration<double>(now - last_report).count();
        if (seconds >= 5) {
            syslog(LOG_INFO, "CPU %.2f processed_fps, %.1f ms mean frame, threads=%d, detector=%d, faces=%zu, identity_checks=%zu, skipped=%llu; details in app GUI",
                processed / seconds, total_ms / processed, cpu_threads, performance.detector_width, visible.size(), evaluated,
                static_cast<unsigned long long>(performance.skipped_capture_frames));
            processed = 0; total_ms = 0; last_report = now;
        }
    }
    capture.stop();
    runtime.set_running(false);
    api.stop();
    events.stop();
    runtime.flush();
    syslog(LOG_INFO, "Stopped; private gallery and bounded history saved");
    return EXIT_SUCCESS;
}
} // namespace

int main(int argc, char** argv) {
    openlog(kAppName, LOG_PID | LOG_CONS, LOG_USER);
    try {
        std::vector<std::string> args;
        for (int i = 1; i < argc; ++i) args.emplace_back(argv[i]);
        const auto config = facelab::parse_args(args);
        if (config.help) { help(); closelog(); return EXIT_SUCCESS; }
        const int status = run(config);
        closelog();
        return status;
    } catch (const std::exception& error) {
        syslog(LOG_ERR, "Face Recognition Lab stopped: %s", error.what());
        std::cerr << "Face Recognition Lab: " << error.what() << '\n';
        closelog();
        return EXIT_FAILURE;
    }
}
