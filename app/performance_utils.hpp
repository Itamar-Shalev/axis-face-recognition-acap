// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace face_lab {

inline unsigned cpu_threads_available(unsigned hardware = std::thread::hardware_concurrency()) {
    // hardware_concurrency may return zero when the platform cannot report it.
    return std::clamp(hardware, 1U, 4U);
}

inline unsigned effective_cpu_threads(unsigned requested, unsigned hardware = std::thread::hardware_concurrency()) {
    return std::clamp(requested, 1U, cpu_threads_available(hardware));
}

struct PerformanceSample {
    std::string detector_backend = "opencv-cpu";
    int requested_fps = 0;
    int cpu_threads = 0;
    int detector_width = 0;
    double detector_ms = 0;
    double recognition_ms = 0;
    double preview_ms = 0;
    double total_ms = 0;
    std::uint64_t skipped_capture_frames = 0;
    std::string capture_request, capture_note, performance_profile;
    int target_fps = 0, tile_passes = 0, excluded_faces = 0;
    int preview_width = 0, preview_height = 0;
    bool motion_paused = false;
    std::vector<std::string> capture_resolutions;
    bool preview_encoded = false, sparse_nv12 = false;
    double capture_copy_ms = 0, source_ms = 0;
};

// One pending frame, not a FIFO. The consumer takes sole immutable ownership;
// replacing a pending frame can never change pixels already being analyzed.
// A producer failure takes precedence over queued data and wakes the consumer.
template<class T> class LatestFrameBuffer {
public:
    bool publish(std::unique_ptr<const T> frame) {
        if (!frame) throw std::invalid_argument("A latest frame cannot be null");
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (closed_ || failure_) return false;
            if (pending_) ++skipped_;
            pending_ = std::move(frame);
        }
        changed_.notify_one();
        return true;
    }

    std::unique_ptr<const T> wait_take(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait_for(lock, timeout, [&] { return pending_ || closed_ || failure_; });
        if (failure_) std::rethrow_exception(failure_);
        return std::move(pending_);
    }

    void fail(std::exception_ptr failure) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!failure_) failure_ = std::move(failure);
            pending_.reset();
            closed_ = true;
        }
        changed_.notify_all();
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
            pending_.reset();
        }
        changed_.notify_all();
    }

    std::uint64_t skipped() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return skipped_;
    }

private:
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::unique_ptr<const T> pending_;
    std::exception_ptr failure_;
    std::uint64_t skipped_ = 0;
    bool closed_ = false;
};

}  // namespace face_lab
