// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
// On-camera YuNet detection with supervised ARTPEC-9 DLPU and CPU fallback.
// SFace remains on the CPU to preserve the installed gallery contract.
#include "detection_utils.hpp"
#include "edge_pipeline.hpp"
#include "recognition.hpp"
#include "lab_runtime.hpp"
#include "face_quality.hpp"
#include "photo_enrollment.hpp"
#include "dlpu_detector.hpp"

#include <opencv2/core.hpp>
#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/objdetect.hpp>

#include <bbox.h>
#include <vdo-buffer.h>
#include <vdo-channel.h>
#include <vdo-error.h>
#include <vdo-map.h>
#include <vdo-stream.h>
#include <vdo-types.h>

#include <algorithm>
#include <array>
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
#include <mutex>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <syslog.h>
#include <thread>
#include <vector>

namespace {
constexpr const char* kAppName = "face_recognition";
constexpr unsigned int kInput = 1;
namespace edge = face_lab::edge;
constexpr std::size_t kMaxVisibleFaces = 32;
volatile sig_atomic_t running = 1;
volatile sig_atomic_t reload_gallery = 0;
using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point begin) {
    return std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
}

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

// A capture session has one fixed format. Recycle its image buffers only
// after their last owner (consumer or superseded pending frame) lets go.
// There can be at most one producer, one pending frame and one consumer.
class PixelPool {
public:
    using Pixels = std::unique_ptr<unsigned char[]>;
    explicit PixelPool(std::size_t bytes) : bytes_(bytes) {}
    Pixels acquire() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (count_) return std::move(free_[--count_]);
        return Pixels(new unsigned char[bytes_]);
    }
    void recycle(Pixels owned) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (owned && count_ < free_.size()) free_[count_++] = std::move(owned);
    }
private:
    std::mutex mutex_;
    const std::size_t bytes_;
    std::array<Pixels, 3> free_;
    std::size_t count_ = 0;
};

struct CameraFrame {
    explicit CameraFrame(const std::shared_ptr<PixelPool>& owner)
        : pool(owner), pixels(pool->acquire()) {}
    ~CameraFrame() { pool->recycle(std::move(pixels)); }
    std::shared_ptr<PixelPool> pool;
    PixelPool::Pixels pixels;
    double copy_ms = 0;
};

// The worker alone accesses VDO after start. It returns each VDO buffer as soon
// as its pixels have been copied, even while the consumer is doing inference.
// There is only one pending frame; slower inference discards superseded frames
// instead of accumulating latency. No OpenCV work runs on this thread, so live
// setNumThreads changes remain confined to the inference thread.
class CaptureProducer {
public:
    CaptureProducer(VdoStream* stream, int fd, edge::Mode mode, unsigned pitch, int fps)
        : stream_(stream), fd_(fd), mode_(mode), pitch_(pitch),
          requested_fps_(fps), applied_fps_(fps), worker_([this, fps] { produce(fps); }) {}
    CaptureProducer(const CaptureProducer&) = delete;
    CaptureProducer& operator=(const CaptureProducer&) = delete;
    ~CaptureProducer() { stop(); }

    void request_fps(int fps) { requested_fps_.store(fps); }
    int applied_fps() const { return applied_fps_.load(); }
    bool refused_rate() const { return refused_rate_.load(); }
    std::unique_ptr<const CameraFrame> take() {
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
            const std::size_t row_bytes = mode_.width * (mode_.nv12 ? 1u : 3u);
            const std::size_t rows = mode_.height + (mode_.nv12 ? mode_.height / 2u : 0u);
            const auto pool = std::make_shared<PixelPool>(row_bytes * rows);
            const std::size_t required = (rows - 1u) * pitch_ + row_bytes;
            while (!stopping_.load()) {
                const int requested = requested_fps_.load();
                if (requested != current_fps) {
                    // A refused dynamic change must not kill an otherwise
                    // usable stream. Retry only on the next target change.
                    const bool accepted = vdo_stream_set_framerate(stream_, requested, error.out());
                    if (accepted) applied_fps_.store(requested);
                    else syslog(LOG_WARNING, "VDO rate change refused: %s", error.message().c_str());
                    refused_rate_.store(!accepted);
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
                    throw std::runtime_error("Incomplete or non-contiguous camera frame");
                const auto copy_start = Clock::now();
                auto copy = std::make_unique<CameraFrame>(pool);
                if (pitch_ == row_bytes) std::memcpy(copy->pixels.get(), pixels, rows * row_bytes);
                else for (std::size_t row = 0; row < rows; ++row)
                    std::memcpy(copy->pixels.get() + row * row_bytes, pixels + row * pitch_, row_bytes);
                copy->copy_ms = elapsed_ms(copy_start);
                if (!frame.release()) throw std::runtime_error("Failed returning VDO frame");
                last_frame = Clock::now();
                if (!latest_.publish(std::move(copy))) break;
            }
        } catch (...) { latest_.fail(std::current_exception()); }
    }

    VdoStream* stream_;
    int fd_;
    edge::Mode mode_;
    unsigned pitch_;
    std::atomic<int> requested_fps_, applied_fps_;
    std::atomic<bool> refused_rate_{false};
    std::atomic<bool> stopping_{false};
    face_lab::LatestFrameBuffer<CameraFrame> latest_;
    // Must be declared last: the worker may run as soon as construction starts.
    std::thread worker_;
};

struct Observation {
    facelab::NormalizedBox box;
    edge::FaceRow row;
    edge::ZoneDecision zone;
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

// Camera-wide boxes are optional. A missing/busy overlay channel must not
// stop recognition, storage or the independent live-view browser overlay.
class CameraOverlay {
public:
    void clear() {
        if (!boxes_) return;
        try { boxes_->clear_if_visible(); }
        catch (const std::exception& error) { failed(error); }
    }
    void draw(const std::vector<face_lab::VisibleFace>& visible) {
        if (visible.empty()) { clear(); return; }
        if (!boxes_ && Clock::now() < retry_) return;
        try {
            if (!boxes_) boxes_ = std::make_unique<Boxes>();
            boxes_->draw(visible);
        } catch (const std::exception& error) { failed(error); }
    }
    bool unavailable() const { return !boxes_ && Clock::now() < retry_; }
private:
    void failed(const std::exception& error) {
        syslog(LOG_WARNING, "Camera overlay unavailable: %s", error.what());
        boxes_.reset();
        retry_ = Clock::now() + std::chrono::seconds(30);
    }
    std::unique_ptr<Boxes> boxes_;
    Clock::time_point retry_{};
};

// Discover the analytics source independently of H.264 browser capabilities.
std::vector<edge::Mode> discover_modes() {
    std::vector<edge::Mode> modes;
    Error error;
    Object<VdoMap> desc(vdo_map_new());
    vdo_map_set_uint32(desc.get(), "input", kInput);
    Object<VdoChannel> channel(vdo_channel_get_ex(desc.get(), error.out()));
    if (!channel) {
        syslog(LOG_WARNING, "VDO input capabilities unavailable: %s", error.message().c_str());
        return {};
    }
    for (const bool nv12 : {true, false}) {
        Object<VdoMap> filter(vdo_map_new());
        vdo_map_set_uint32(filter.get(), "format", nv12 ? VDO_FORMAT_YUV : VDO_FORMAT_RGB);
        vdo_map_set_string(filter.get(), "select", "all");
        if (nv12) {
            vdo_map_set_string(filter.get(), "subformat", "NV12");
            vdo_map_set_uint32(filter.get(), "pixel.limit", 3840 * 2160);
        }
        std::unique_ptr<VdoResolutionSet, decltype(&g_free)> sizes(
            vdo_channel_get_resolutions(channel.get(), filter.get(), error.out()), g_free);
        if (!sizes) {
            syslog(LOG_WARNING, "No %s capability list: %s", nv12 ? "NV12" : "RGB", error.message().c_str());
            continue;
        }
        for (std::size_t i = 0; i < sizes->count; ++i) {
            const auto& size = sizes->resolutions[i];
            modes.push_back({size.width, size.height, nv12});
        }
    }
    return edge::candidates(std::move(modes), "auto");
}

struct CaptureSession {
    Object<VdoStream> stream;
    std::unique_ptr<CaptureProducer> capture;
    ~CaptureSession() {
        // Join before stopping the underlying VDO stream, including on a live
        // source change. No stream object is accessed by two threads at once.
        capture.reset();
        if (stream) vdo_stream_stop(stream.get());
    }
};

std::unique_ptr<CaptureSession> open_capture(edge::Mode mode, int fps) {
    Error error;
    Object<VdoMap> settings(vdo_map_new());
    vdo_map_set_double(settings.get(), "framerate", fps);
    vdo_map_set_boolean(settings.get(), "dynamic.framerate", TRUE);
    vdo_map_set_boolean(settings.get(), "socket.blocking", FALSE);
    vdo_map_set_int32(settings.get(), "socket.timeout_ms", 1000);
    vdo_map_set_uint32(settings.get(), "buffer.count", 2u);
    const VdoResolution size{mode.width, mode.height};
    Object<VdoStream> stream(mode.nv12 ?
        vdo_stream_nv12_new(settings.get(), kInput, size, error.out()) :
        vdo_stream_rgb_new(settings.get(), kInput, size, error.out()));
    if (!stream) throw std::runtime_error("Cannot create VDO stream: " + error.message());
    Object<VdoMap> info(vdo_stream_get_info(stream.get(), error.out()));
    if (!info) throw std::runtime_error("Cannot read VDO stream info: " + error.message());
    const auto width = vdo_map_get_uint32(info.get(), "width", 0);
    const auto height = vdo_map_get_uint32(info.get(), "height", 0);
    const auto pitch = vdo_map_get_uint32(info.get(), "pitch", 0);
    if (width != mode.width || height != mode.height || pitch < width * (mode.nv12 ? 1u : 3u) || pitch > 65536u)
        throw std::runtime_error("Unexpected VDO dimensions or row pitch");
    const guint32 fmt = mode.nv12 ? VDO_FORMAT_YUV : VDO_FORMAT_RGB;
    if (vdo_map_get_uint32(info.get(), "format", fmt) != fmt ||
        (mode.nv12 && std::strcmp(vdo_map_get_string(info.get(), "subformat", nullptr, ""), "NV12") != 0))
        throw std::runtime_error("Unexpected camera pixel format");
    const int fd = vdo_stream_get_fd(stream.get(), error.out());
    if (fd < 0) throw std::runtime_error("Cannot get VDO stream descriptor: " + error.message());
    auto session = std::make_unique<CaptureSession>();
    if (!vdo_stream_start(stream.get(), error.out()))
        throw std::runtime_error("Cannot start VDO stream: " + error.message());
    session->stream = std::move(stream);
    session->capture = std::make_unique<CaptureProducer>(session->stream.get(), fd, mode, pitch, fps);
    syslog(LOG_INFO, "Face Recognition Lab 0.4.1: VDO %s %ux%u pitch=%u target=%d fps",
           mode.nv12 ? "NV12" : "RGB", width, height, pitch, fps);
    return session;
}

cv::Size fitted(int width, int height, int longest_edge) {
    const double scale = std::min(1.0, static_cast<double>(longest_edge) / std::max(width, height));
    return {std::max(1, static_cast<int>(width * scale)), std::max(1, static_cast<int>(height * scale))};
}

// Detect global scene changes from a small image. Local motion should not stop
// the pipeline. This is an optional heuristic, not a PTZ position sensor.
class MotionGuard {
public:
    bool paused(const cv::Mat& bgr, bool enabled) {
        if (!enabled) {
            previous_.release();
            until_ = {};
            return false;
        }
        cv::Mat small, gray;
        cv::resize(bgr, small, cv::Size(64, 36), 0, 0, cv::INTER_LINEAR);
        cv::cvtColor(small, gray, cv::COLOR_BGR2GRAY);
        const auto now = Clock::now();
        if (!previous_.empty()) {
            cv::Mat change;
            cv::absdiff(gray, previous_, change);
            int moving = 0;
            for (int y : {0, 18}) for (int x : {0, 32})
                if (cv::countNonZero(change(cv::Rect(x, y, 32, 18)) > 30) > 32 * 18 / 3) ++moving;
            if (moving >= 3) until_ = now + std::chrono::milliseconds(750);
        }
        previous_ = gray;
        return now < until_;
    }
private:
    cv::Mat previous_;
    Clock::time_point until_{};
};

class Analyzer {
public:
    Analyzer(const facelab::Config& config, const cv::Ptr<cv::FaceDetectorYN>& detector,
             face_lab::DlpuDetector& dlpu, facelab::FaceGallery* recognizer)
        : config_(config), detector_(detector), dlpu_(dlpu), recognizer_(recognizer) {}

    std::vector<face_lab::FaceSample> analyze(cv::Mat& bgr, const face_lab::Json& options,
                                              face_lab::PerformanceSample& performance,
                                              const cv::Mat& sparse_raw = {}) {
        std::vector<Observation> observations;
        const double initial_source_ms = performance.source_ms;
        const auto detector_begin = Clock::now();
        const auto threshold = options.at("detection_threshold").get<float>();
        const auto cpu_width = options.at("detector_width").get<int>();
        const auto detect = [&](const edge::Region& region) {
            cv::Mat source;
            if (performance.sparse_nv12) {
                const auto prepare = Clock::now();
                source = uhd_.detector_input(sparse_raw);
                performance.source_ms += elapsed_ms(prepare);
            } else {
                source = bgr(cv::Rect(region.x, region.y, region.width, region.height));
            }
            cv::Size input = source.size();
            cv::Mat rows;
            if (dlpu_.detect(source, threshold, config_.nms, config_.top_k, rows))
                performance.detector_width = face_lab::yunet::kWidth;
            else if (dlpu_.cpu_allowed()) {
                if (performance.sparse_nv12) {
                    // Failure in Auto must retry this same frame on CPU using
                    // the full image and the CPU's original area interpolation.
                    const auto prepare = Clock::now();
                    cv::cvtColor(sparse_raw, bgr, cv::COLOR_YUV2BGR_NV12);
                    performance.source_ms += elapsed_ms(prepare);
                    source = bgr;
                    performance.sparse_nv12 = false;
                }
                input = fitted(source.cols, source.rows, cpu_width);
                detector_->setInputSize(input);
                detector_->setScoreThreshold(threshold);
                cv::resize(source, cpu_input_, input, 0, 0, cv::INTER_AREA);
                detector_->detect(cpu_input_, rows);
                performance.detector_width = std::max(input.width, input.height);
            } else return;
            if (rows.empty()) return;
            if (rows.type() != CV_32FC1 || rows.cols != 15)
                throw std::runtime_error("Unexpected YuNet output shape");
            for (int row = 0; row < rows.rows; ++row) {
                Observation face{};
                std::copy_n(rows.ptr<float>(row), 15, face.row.begin());
                if (face.row[14] < threshold || !edge::map_row(face.row, region, input.width, input.height,
                                                               bgr.cols, bgr.rows, face.box)) continue;
                face.zone = edge::zone_for(face.box, options.at("zones"));
                if (!face.zone.allow || std::min(face.row[2], face.row[3]) < face.zone.min_size) {
                    ++performance.excluded_faces;
                    continue;
                }
                observations.push_back(std::move(face));
            }
        };
        if (!performance.motion_paused) {
            detect({0, 0, bgr.cols, bgr.rows});
            if ((options.at("tiling").get<bool>() || performance.performance_profile == "quality") &&
                std::max(bgr.cols, bgr.rows) >= 1000 && (dlpu_.status().active() || dlpu_.cpu_allowed())) {
                detect(edge::tile(bgr.cols, bgr.rows, tile_index_++));
                performance.tile_passes = 1;
            }
        }
        // In required-DLPU mode, suppress partial results on a failed tile.
        if (!dlpu_.cpu_allowed() && !dlpu_.status().active()) observations.clear();
        performance.detector_backend = dlpu_.status().detector_backend;
        std::stable_sort(observations.begin(), observations.end(), [](const auto& a, const auto& b) {
            return a.row[14] > b.row[14];
        });
        std::vector<Observation> kept;
        for (const auto& face : observations) {
            if (std::none_of(kept.begin(), kept.end(), [&](const auto& other) {
                return edge::iou(other.box, face.box) > std::min(.50F, config_.nms);
            })) kept.push_back(face);
            if (kept.size() >= kMaxVisibleFaces) break;
        }
        std::stable_sort(kept.begin(), kept.end(), [](const auto& a, const auto& b) {
            return edge::area(a.box) > edge::area(b.box);
        });
        // Report source preparation separately even when it happens lazily.
        performance.detector_ms = std::max(0., elapsed_ms(detector_begin) -
            (performance.source_ms - initial_source_ms));
        if (performance.sparse_nv12 && !kept.empty()) {
            // Build a single chroma-aligned union after zones and NMS. Only
            // the qualified source windows are read by measurement and SFace.
            // A full-image consumer such as preview never uses the sparse path.
            const auto prepare = Clock::now();
            cv::Rect window;
            for (const auto& face : kept) {
                const auto box = edge::face_window(face.row, bgr.cols, bgr.rows);
                window |= cv::Rect(box.x, box.y, box.width, box.height);
            }
            face_lab::UhdNv12::convert_window(sparse_raw, window, bgr);
            performance.source_ms += elapsed_ms(prepare);
        }
        const auto recognition_begin = Clock::now();
        std::vector<face_lab::FaceSample> samples;
        samples.reserve(kept.size());
        const auto limit = options.at("max_identity_faces").get<std::size_t>();
        std::size_t evaluated = 0;
        for (auto& face : kept) {
            const cv::Mat row(1, 15, CV_32FC1, face.row.data());
            // bgr owns the pixels and is untouched through publish_frame,
            // so encode only if this observation becomes a capture candidate.
            const bool capture = recognizer_ && evaluated < limit && options.at("save_captures").get<bool>();
            auto sample = face_lab::measure_face(bgr, row, face.box, options, capture, true);
            sample.zone = face.zone.name;
            if (sample.quality_reasons.empty()) {
                if (!recognizer_) sample.quality_reasons.push_back("recognition_disabled");
                else if (evaluated >= limit) sample.quality_reasons.push_back("processing_limit");
                else {
                    sample.embedding = recognizer_->extract(bgr, row);
                    if (sample.embedding.empty()) sample.quality_reasons.push_back("alignment_failed");
                    ++evaluated;
                }
            }
            samples.push_back(std::move(sample));
        }
        performance.recognition_ms = std::chrono::duration<double, std::milli>(Clock::now() - recognition_begin).count();
        return samples;
    }
private:
    const facelab::Config& config_;
    cv::Ptr<cv::FaceDetectorYN> detector_;
    face_lab::DlpuDetector& dlpu_;
    facelab::FaceGallery* recognizer_;
    cv::Mat cpu_input_;
    face_lab::UhdNv12 uhd_;
    unsigned tile_index_ = 0;
};

void help() {
    std::cout << "Face Recognition Lab (ARTPEC-9 DLPU / CPU)\n"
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
        "Automatic VDO capture up to 3840x2160. Detector longest side up to 640. Up to 32 faces have boxes.\n"
        "Recognition checks the largest faces first, up to --max-faces.\n"
        "SIGHUP reloads the gallery. SIGTERM/SIGINT clear the overlay and stop.\n";
}

int run(const facelab::Config& config) {
    install_signal_handlers();
    std::mutex inference_mutex;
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

    const auto detector = cv::FaceDetectorYN::create(
        config.model, "", cv::Size(640, 360), config.score, config.nms, config.top_k,
        cv::dnn::DNN_BACKEND_OPENCV, cv::dnn::DNN_TARGET_CPU);
    if (detector.empty()) throw std::runtime_error("Cannot create YuNet face detector");
    std::unique_ptr<facelab::FaceGallery> recognizer;
    if (config.recognition) recognizer = std::make_unique<facelab::FaceGallery>(config.recognition_model, "");
    if (config.recognition) {
        runtime.set_upload_processor([&inference_mutex, detector_path = config.model,
                                      recognition_path = config.recognition_model](const std::string& jpeg, const face_lab::Json& options) {
            // Native video remains independent. Upload inference temporarily
            // shares the analysis CPU budget and never runs under runtime lock.
            std::lock_guard<std::mutex> lock(inference_mutex);
            return face_lab::enroll_uploaded_photo(jpeg, options, detector_path, recognition_path);
        });
    }
    face_lab::HttpApi api([&runtime](const face_lab::HttpRequest& request) { return runtime.handle(request); });
    if (!api.start(startup_error)) throw std::runtime_error("Cannot start application API: " + startup_error);
    if (!running) return EXIT_SUCCESS;
    face_lab::DlpuDetector dlpu;
    dlpu.update(initial_options.at("detector_backend").get<std::string>());
    runtime.record_acceleration(dlpu.status());

    CameraOverlay boxes;
    Analyzer analyzer(config, detector, dlpu, recognizer.get());
    MotionGuard motion;
    edge::RateControl control;
    std::unique_ptr<CaptureSession> session;
    std::string request, source_note;
    std::vector<edge::Mode> modes;
    std::vector<std::string> available;
    std::size_t candidate = 0;
    std::uint64_t skipped_prior = 0, last_skipped = 0;
    bool source_fault = false;
    unsigned good_frames = 0;
    auto last_frame = Clock::now();
    auto last_report = last_frame;
    std::size_t processed = 0;
    double total_ms = 0;
    cv::Mat bgr, preview_image;
    const auto close_session = [&] {
        if (session) skipped_prior += session->capture->skipped();
        last_skipped = skipped_prior;
        session.reset();
        good_frames = 0;
        bgr.release();
        motion = MotionGuard{};
        control = edge::RateControl{};
        boxes.clear();
        runtime.set_running(false);
    };
    while (running) {
        if (reload_gallery) {
            reload_gallery = 0;
            runtime.reload_gallery();
            boxes.clear();
            syslog(LOG_INFO, "Private gallery reloaded");
        }
        if (Clock::now() - last_frame > std::chrono::seconds(2)) {
            boxes.clear();
            events.set_presence(false);
        }
        const auto options = runtime.settings();
        if (!options.at("camera_overlay").get<bool>()) boxes.clear();
        dlpu.update(options.at("detector_backend").get<std::string>());
        runtime.record_acceleration(dlpu.status());
        const auto requested_source = options.at("capture_resolution").get<std::string>();
        if (request != requested_source || candidate >= modes.size()) {
            close_session();
            request = requested_source;
            const auto supported = discover_modes();
            available = edge::names(supported);
            modes = edge::candidates(supported, request);
            // Older firmware may expose neither channel list. Retain the 0.3
            // path as a last resort without claiming it is advertised.
            if (modes.empty()) modes.push_back({1280, 720, false});
            candidate = 0;
        }
        const auto mode = modes.at(candidate);
        const int width = static_cast<int>(mode.width), height = static_cast<int>(mode.height);
        const int requested_fps = options.at("analysis_fps").get<int>();
        const auto profile = options.at("performance_profile").get<std::string>();
        const int target_fps = control.configure(profile, requested_fps);
        std::unique_ptr<const CameraFrame> frame;
        try {
            if (!session) {
                try {
                    session = open_capture(mode, target_fps);
                } catch (const std::runtime_error&) {
                    // Some cameras only accept high resolution at lower FPS.
                    // Try preserving the preferred dimensions before reducing
                    // them. The producer will still try the requested rate.
                    if (target_fps <= 1 || mode.pixels() < 1920U * 1080U) throw;
                    session = open_capture(mode, 1);
                }
                source_note = mode.nv12 ? "NV12" : "RGB24";
                if (available.empty()) source_note += " (VDO list unavailable, using compatibility mode)";
                else if (candidate || (request != "auto" && request != mode.name()))
                    source_note += " (preferred mode unavailable, using " + mode.name() + ")";
            }
            session->capture->request_fps(target_fps);
            frame = session->capture->take();
        } catch (const std::exception& error) {
            const bool interrupted = good_frames > 0;
            const bool rediscover = good_frames >= 10;
            close_session();
            const auto reason = "VDO " + mode.name() + " failed: " + std::string(error.what()).substr(0, 256);
            syslog(LOG_WARNING, "%s", reason.c_str());
            if (rediscover) candidate = modes.size();
            else ++candidate;
            if (interrupted || candidate >= modes.size()) {
                source_fault = true;
                runtime.set_error(reason);
            }
            if (candidate >= modes.size()) {
                // Keep the API available so an operator can change the source.
                for (int i = 0; running && i < 20; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }
        if (!running) break;
        if (!frame) continue;
        if (source_fault) { runtime.set_error(""); source_fault = false; }
        if (!good_frames) runtime.set_running(true);
        if (good_frames < 10) ++good_frames;
        const auto begin = Clock::now();
        std::unique_lock<std::mutex> inference_lock(inference_mutex);
        const int requested_threads = static_cast<int>(face_lab::effective_cpu_threads(options.at("cpu_threads").get<unsigned>()));
        if (requested_threads != configured_threads) {
            cv::setNumThreads(requested_threads);
            configured_threads = requested_threads;
            cpu_threads = std::clamp(cv::getNumThreads(), 1, configured_threads);
        }
        // A single full-resolution source supplies all passes, quality checks,
        // SFace alignment and stored crops. Never crop from detector tensors.
        const cv::Mat raw(mode.nv12 ? height * 3 / 2 : height, width,
                          mode.nv12 ? CV_8UC1 : CV_8UC3, frame->pixels.get());
        const bool preview_needed = runtime.preview_requested();
        const bool guard_enabled = options.at("pause_on_motion").get<bool>();
        face_lab::PerformanceSample performance;
        performance.capture_copy_ms = frame->copy_ms;
        performance.sparse_nv12 = edge::sparse_source(mode, dlpu.status().active(),
            options.at("tiling").get<bool>() || profile == "quality", guard_enabled, preview_needed);
        const auto source_begin = Clock::now();
        if (performance.sparse_nv12) {
            // Keep the original NV12 frame alive until quality and identity
            // extraction complete. Only allocate the reusable canvas here.
            bgr.create(height, width, CV_8UC3);
        } else {
            cv::cvtColor(raw, bgr, mode.nv12 ? cv::COLOR_YUV2BGR_NV12 : cv::COLOR_RGB2BGR);
            frame.reset();
        }
        performance.source_ms = elapsed_ms(source_begin);
        performance.capture_request = request;
        performance.capture_resolutions = available;
        performance.capture_note = source_note;
        if (boxes.unavailable() && options.at("camera_overlay").get<bool>())
            performance.capture_note += " (camera overlay unavailable)";
        performance.performance_profile = profile;
        performance.requested_fps = requested_fps;
        performance.target_fps = session->capture->applied_fps();
        if (session->capture->refused_rate()) performance.capture_note += " (VDO rejected the frame-rate change)";
        performance.cpu_threads = cpu_threads;
        performance.motion_paused = motion.paused(bgr, guard_enabled);
        auto samples = analyzer.analyze(bgr, options, performance, performance.sparse_nv12 ? raw : cv::Mat{});
        frame.reset();
        if (!running) break;
        // The native H.264 player does not consume the synchronized JPEG.
        // A separate on-demand frame with matching boxes serves that viewer.
        std::string preview;
        if (preview_needed) {
            const auto preview_begin = Clock::now();
            const auto size = fitted(width, height, 1280);
            cv::resize(bgr, preview_image, size, 0, 0, cv::INTER_LINEAR);
            preview = face_lab::jpeg_bytes(preview_image, 75);
            performance.preview_width = size.width;
            performance.preview_height = size.height;
            performance.preview_encoded = true;
            performance.preview_ms = elapsed_ms(preview_begin);
        }
        inference_lock.unlock();
        performance.total_ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
        performance.skipped_capture_frames = skipped_prior + session->capture->skipped();
        const auto visible = runtime.publish_frame(std::move(samples), std::move(preview), width, height, performance.total_ms,
                                                  &performance, &dlpu.status());
        if (options.at("camera_overlay").get<bool>()) boxes.draw(visible);
        const auto now = Clock::now();
        performance.total_ms = std::chrono::duration<double, std::milli>(now - begin).count();
        performance.skipped_capture_frames = skipped_prior + session->capture->skipped();
        if (!performance.motion_paused)
            control.observe(performance.total_ms, performance.skipped_capture_frames - last_skipped);
        last_skipped = performance.skipped_capture_frames;
        runtime.record_performance(performance);
        last_frame = now;
        total_ms += performance.total_ms;
        ++processed;
        const double seconds = std::chrono::duration<double>(now - last_report).count();
        if (seconds >= 5) {
            syslog(LOG_INFO, "detector=%s identity=opencv-cpu %dx%d target=%d %.2f processed_fps, %.1f ms mean frame, threads=%d, detector_width=%d, faces=%zu, skipped=%llu",
                dlpu.status().detector_backend.c_str(), width, height, performance.target_fps, processed / seconds, total_ms / processed,
                cpu_threads, performance.detector_width, visible.size(), static_cast<unsigned long long>(performance.skipped_capture_frames));
            processed = 0; total_ms = 0; last_report = now;
        }
    }
    session.reset();
    runtime.set_running(false);
    api.stop();
    events.stop();
    runtime.flush();
    syslog(LOG_INFO, "Stopped; private gallery and bounded history saved");
    return EXIT_SUCCESS;
}
} // namespace

int main(int argc, char** argv) {
    // exec-only internal entry. No VDO, gallery, events or API are initialized in
    // the worker, so a Larod compiler/job failure cannot trap those services.
    if (argc == 4 && std::string(argv[1]) == "--dlpu-worker") {
        char* end = nullptr;
        errno = 0;
        const long parent = std::strtol(argv[3], &end, 10);
        if (errno || !end || *end || parent <= 1 || parent > 2147483647L) return EXIT_FAILURE;
        return face_lab::dlpu_worker_main(argv[2], static_cast<pid_t>(parent));
    }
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
