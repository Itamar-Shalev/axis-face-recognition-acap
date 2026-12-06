// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
// On-camera YuNet + SFace inference. Both models run on the CPU in this version.
#include "detection_utils.hpp"
#include "recognition.hpp"

#include <opencv2/core.hpp>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/objdetect.hpp>

#include <bbox.h>
#include <vdo-buffer.h>
#include <vdo-error.h>
#include <vdo-map.h>
#include <vdo-stream.h>
#include <vdo-types.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <memory>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <syslog.h>
#include <vector>

namespace {
constexpr const char* kAppName = "face_recognition";
constexpr unsigned int kInput = 1;
constexpr unsigned int kCaptureWidth = 640;
constexpr unsigned int kCaptureHeight = 360;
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
    void draw(const std::vector<Observation>& observations) {
        if (!bbox_clear(box_)) throw std::runtime_error("Cannot clear previous bounding boxes");
        for (const auto& face : observations) {
            if (!bbox_color(box_, face.evaluated ? (face.identity.known ? green_ : orange_) : blue_))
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
        "  --fps 1..15                Capture rate; default 3\n"
        "  --score 0.1..1             Face detection threshold; default 0.8\n"
        "  --nms 0.1..1               Overlap suppression threshold; default 0.3\n"
        "  --top-k 1..5000            Detector candidate cap; default 500\n"
        "  --max-faces 1..20          Identity checks per frame; default 5\n"
        "  --recognition-model PATH   SFace ONNX model\n"
        "  --gallery PATH             Local enrollment JSON; default localdata/gallery.json\n"
        "  --match-threshold 0..1     Cosine match threshold; default 0.5\n"
        "  --no-recognition           Detection-only diagnostic mode\n"
        "  --help                     Show this help\n"
        "Capture requests RGB 640x360. Up to 32 largest faces have video boxes.\n"
        "Recognition checks the largest faces first, up to --max-faces.\n"
        "SIGHUP reloads the gallery. SIGTERM/SIGINT clear the overlay and stop.\n";
}

std::string identity_summary(const std::vector<Observation>& observations, bool enrolled) {
    if (!enrolled) return "gallery not enrolled; detection only";
    std::ostringstream output;
    output << std::fixed << std::setprecision(3);
    for (std::size_t i = 0; i < observations.size(); ++i) {
        if (i) output << "; ";
        output << "face " << (i + 1) << ": ";
        const auto& face = observations[i];
        if (!face.evaluated) output << "Not evaluated (per-frame limit)";
        else output << face.identity.name << " cosine=" << face.identity.score;
    }
    return output.str();
}

int run(const facelab::Config& config) {
    install_signal_handlers();
    cv::setNumThreads(1);
    const auto detector = cv::FaceDetectorYN::create(
        config.model, "", cv::Size(kCaptureWidth, kCaptureHeight),
        config.score, config.nms, config.top_k,
        cv::dnn::DNN_BACKEND_OPENCV, cv::dnn::DNN_TARGET_CPU);
    if (detector.empty()) throw std::runtime_error("Cannot create YuNet face detector");

    std::unique_ptr<facelab::FaceGallery> gallery;
    if (config.recognition) {
        gallery = std::make_unique<facelab::FaceGallery>(
            config.recognition_model, config.gallery, config.match_threshold, 0.05F);
        syslog(LOG_INFO, "Gallery loaded: %zu people, %zu reference templates",
               gallery->peopleCount(), gallery->templateCount());
        if (!gallery->enrolled())
            syslog(LOG_NOTICE, "No enrollment gallery. Detecting faces only; upload a gallery then restart or send SIGHUP.");
    } else {
        syslog(LOG_NOTICE, "Recognition disabled by --no-recognition; detecting faces only");
    }
    if (!running) return EXIT_SUCCESS;

    Error error;
    Object<VdoMap> settings(vdo_map_new());
    vdo_map_set_double(settings.get(), "framerate", config.fps);
    Object<VdoStream> stream(vdo_stream_rgb_new(
        settings.get(), kInput, VdoResolution{kCaptureWidth, kCaptureHeight}, error.out()));
    if (!stream) throw std::runtime_error("Cannot create RGB VDO stream: " + error.message());
    Object<VdoMap> info(vdo_stream_get_info(stream.get(), error.out()));
    if (!info) throw std::runtime_error("Cannot read VDO stream info: " + error.message());
    const auto width = vdo_map_get_uint32(info.get(), "width", 0);
    const auto height = vdo_map_get_uint32(info.get(), "height", 0);
    const auto pitch = vdo_map_get_uint32(info.get(), "pitch", 0);
    if (width == 0 || height == 0 || width > 4096 || height > 4096 ||
        pitch < width * 3u || pitch > 65536u)
        throw std::runtime_error("Unexpected RGB frame dimensions or row pitch");
    if (vdo_map_get_uint32(info.get(), "format", VDO_FORMAT_RGB) != VDO_FORMAT_RGB)
        throw std::runtime_error("VDO did not return packed RGB24");
    detector->setInputSize(cv::Size(static_cast<int>(width), static_cast<int>(height)));
    const int fd = vdo_stream_get_fd(stream.get(), error.out());
    if (fd < 0) throw std::runtime_error("Cannot get VDO stream descriptor: " + error.message());
    Boxes boxes;
    if (!vdo_stream_start(stream.get(), error.out()))
        throw std::runtime_error("Cannot start VDO stream: " + error.message());
    StopStream stop{stream.get()};
    syslog(LOG_INFO,
           "Started CPU face recognition: RGB %ux%u pitch=%u requested_fps=%.1f threads=1 score=%.2f match=%.2f max_faces=%d. Names are in App log; boxes are on video.",
           width, height, pitch, config.fps, config.score, config.match_threshold, config.max_faces);

    auto last_frame = Clock::now();
    auto last_report = last_frame;
    auto last_identity = last_frame - std::chrono::seconds(5);
    std::string previous_identities;
    std::size_t processed = 0;
    double inference_ms = 0.0;
    cv::Mat bgr;
    while (running) {
        if (reload_gallery) {
            reload_gallery = 0;
            boxes.clear_if_visible();
            previous_identities.clear();
            if (gallery) {
                gallery->reload(); // Invalid data fails closed by throwing.
                syslog(LOG_INFO, "Gallery reloaded: %zu people, %zu reference templates",
                       gallery->peopleCount(), gallery->templateCount());
            }
        }
        if (Clock::now() - last_frame > std::chrono::seconds(2)) boxes.clear_if_visible();
        if (Clock::now() - last_frame > std::chrono::seconds(15))
            throw std::runtime_error("No VDO frames for 15 seconds; restart after checking camera video");
        pollfd descriptor{fd, POLLIN, 0};
        const int ready = poll(&descriptor, 1, 1000);
        if (!running) break;
        if (ready < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error(std::string("VDO poll failed: ") + std::strerror(errno));
        }
        if (ready == 0) {
            continue;
        }
        if (descriptor.revents & (POLLERR | POLLHUP | POLLNVAL))
            throw std::runtime_error("VDO stream descriptor stopped or failed");
        if (!(descriptor.revents & POLLIN)) continue;

        VdoBuffer* raw_buffer = vdo_stream_get_buffer(stream.get(), error.out());
        if (!raw_buffer && error.no_data()) { error.clear(); continue; }
        if (!raw_buffer) throw std::runtime_error("Cannot obtain VDO frame: " + error.message());
        {
            Frame frame(stream.get(), raw_buffer);
            void* pixels = vdo_buffer_get_data(frame.get());
            const std::size_t required = (static_cast<std::size_t>(height) - 1u) * pitch + width * 3u;
            VdoFrame* metadata = vdo_buffer_get_frame(frame.get());
            if (!pixels || !vdo_buffer_is_contiguous(frame.get()) ||
                vdo_buffer_get_capacity(frame.get()) < required || !metadata ||
                vdo_frame_get_size(metadata) < required)
                throw std::runtime_error("Incomplete or non-contiguous RGB frame");
            const cv::Mat rgb(static_cast<int>(height), static_cast<int>(width), CV_8UC3, pixels, pitch);
            cv::cvtColor(rgb, bgr, cv::COLOR_RGB2BGR);
            // Inference must not retain a buffer owned by the camera video service.
            if (!frame.release()) throw std::runtime_error("Failed returning VDO frame");
        }
        const auto begin = Clock::now();
        cv::Mat detections;
        detector->detect(bgr, detections);
        std::vector<Observation> observations;
        if (!detections.empty()) {
            if (detections.type() != CV_32FC1 || detections.cols != 15)
                throw std::runtime_error("Unexpected YuNet output shape");
            observations.reserve(static_cast<std::size_t>(detections.rows));
            for (int row = 0; row < detections.rows; ++row) {
                const float* values = detections.ptr<float>(row);
                facelab::NormalizedBox box{};
                if (!std::isfinite(values[14]) || values[14] < config.score ||
                    !facelab::normalize_box(values[0], values[1], values[2], values[3],
                                           static_cast<int>(width), static_cast<int>(height), box)) continue;
                observations.push_back(Observation{box, row, false, {}});
            }
        }
        std::stable_sort(observations.begin(), observations.end(), [](const auto& a, const auto& b) {
            return (a.box.right - a.box.left) * (a.box.bottom - a.box.top) >
                   (b.box.right - b.box.left) * (b.box.bottom - b.box.top);
        });
        const auto total_detected = observations.size();
        if (observations.size() > kMaxVisibleFaces) observations.resize(kMaxVisibleFaces);
        const bool enrolled = gallery && gallery->enrolled();
        if (enrolled) {
            const auto count = std::min(observations.size(), static_cast<std::size_t>(config.max_faces));
            for (std::size_t i = 0; i < count && running; ++i) {
                auto& face = observations[i];
                face.identity = gallery->recognize(bgr, detections.row(face.row));
                face.evaluated = true;
            }
        }
        if (!running) break;
        boxes.draw(observations);
        const auto now = Clock::now();
        // These watchdogs measure waiting for video, excluding CPU inference time.
        last_frame = now;
        inference_ms += std::chrono::duration<double, std::milli>(now - begin).count();
        ++processed;
        const auto identities = identity_summary(observations, enrolled);
        if (now - last_identity >= std::chrono::seconds(1) &&
            (identities != previous_identities || now - last_identity >= std::chrono::seconds(5))) {
            syslog(LOG_INFO, "faces=%zu displayed=%zu; %s", total_detected, observations.size(), identities.c_str());
            previous_identities = identities;
            last_identity = now;
        }
        const double seconds = std::chrono::duration<double>(now - last_report).count();
        if (seconds >= 5.0) {
            syslog(LOG_INFO, "CPU performance: %.2f processed_fps, %.1f ms mean inference/overlay, frames=%zu",
                   processed / seconds, inference_ms / processed, processed);
            processed = 0;
            inference_ms = 0.0;
            last_report = now;
        }
    }
    syslog(LOG_INFO, "Stopping; clearing face boxes and releasing video stream");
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
