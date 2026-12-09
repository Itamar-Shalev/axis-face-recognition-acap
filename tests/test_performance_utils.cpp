// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "performance_utils.hpp"

#include <future>
#include <iostream>
#include <string>

namespace {
int checks = 0;
void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
    ++checks;
}
using namespace std::chrono_literals;

void test_cpu_limits() {
    require(face_lab::effective_cpu_threads(4, 0) == 1, "Unknown hardware concurrency must use one worker");
    require(face_lab::effective_cpu_threads(4, 2) == 2, "Requests must respect available CPU threads");
    require(face_lab::effective_cpu_threads(20, 32) == 4, "More capable hardware must retain the four-worker bound");
    require(face_lab::effective_cpu_threads(1, 4) == 1, "A lower requested CPU budget must be honored");
}

void test_latest_frame_ownership() {
    face_lab::LatestFrameBuffer<std::string> frames;
    require(!frames.wait_take(0ms), "An empty nonblocking read must not invent a frame");
    frames.publish(std::make_unique<const std::string>("consumer's immutable pixels"));
    const auto held = frames.wait_take(0ms);
    for (int index = 1; index <= 1000; ++index)
        frames.publish(std::make_unique<const std::string>(std::to_string(index)));
    require(*held == "consumer's immutable pixels", "A producer must not overwrite pixels held by inference");
    const auto latest = frames.wait_take(0ms);
    require(latest && *latest == "1000", "Slow inference must receive the newest frame, never a FIFO backlog");
    require(frames.skipped() == 999, "Only superseded pending frames count as skipped");
    require(!frames.wait_take(0ms), "Taking the latest frame must leave no older queued data");
    frames.close();
    require(!frames.publish(std::make_unique<const std::string>("after stop")), "Shutdown must refuse additional frames");
    require(!frames.wait_take(0ms) && *held == "consumer's immutable pixels", "Shutdown must preserve already acquired frame ownership");
}

void test_failure_and_shutdown_wakeup() {
    face_lab::LatestFrameBuffer<int> failed;
    auto waiting = std::async(std::launch::async, [&] {
        try {
            failed.wait_take(2s);
            return std::string();
        } catch (const std::runtime_error& error) { return std::string(error.what()); }
    });
    require(waiting.wait_for(10ms) == std::future_status::timeout,
            "An idle consumer must wait rather than repeatedly returning empty frames");
    failed.fail(std::make_exception_ptr(std::runtime_error("VDO fixture failure")));
    require(waiting.wait_for(1s) == std::future_status::ready,
            "Producer failure must wake a waiting inference consumer");
    require(waiting.get() == "VDO fixture failure", "Producer failures must retain their cause on the consumer thread");
    require(!failed.publish(std::make_unique<const int>(2)), "Failed capture cannot silently resume publishing");

    face_lab::LatestFrameBuffer<int> stale;
    stale.publish(std::make_unique<const int>(9));
    stale.fail(std::make_exception_ptr(std::runtime_error("stream stopped")));
    bool raised = false;
    try { stale.wait_take(0ms); } catch (const std::runtime_error&) { raised = true; }
    require(raised, "Capture failure must take priority over a stale pending frame");

    face_lab::LatestFrameBuffer<int> closed;
    auto stopping = std::async(std::launch::async, [&] { return closed.wait_take(2s); });
    require(stopping.wait_for(10ms) == std::future_status::timeout, "The shutdown test must start with an idle consumer");
    closed.close();
    require(stopping.wait_for(1s) == std::future_status::ready && !stopping.get(),
            "Closing capture must wake an idle consumer promptly");
}
}  // namespace

int main() {
    try {
        test_cpu_limits();
        test_latest_frame_ownership();
        test_failure_and_shutdown_wakeup();
        std::cout << "Passed " << checks << " performance pipeline checks\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
