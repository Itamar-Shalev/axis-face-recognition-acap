// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "dlpu_process.hpp"
#include "larod_model.hpp"

#include <cmath>
#include <csignal>
#include <cstdlib>
#include <dirent.h>
#include <limits>
#include <stdexcept>
#include <sys/prctl.h>
#include <sys/un.h>
#include <unistd.h>

namespace face_lab {
namespace {
constexpr int kChannel = 3;

void prepare_worker(pid_t expected_parent) {
    if (expected_parent <= 1) throw std::runtime_error("Invalid DLPU supervisor PID");
    sigset_t mask;
    sigemptyset(&mask);
    if (sigprocmask(SIG_SETMASK, &mask, nullptr) != 0)
        throw std::runtime_error("Cannot reset DLPU worker signal mask");
    struct sigaction action{};
    action.sa_handler = SIG_DFL;
    sigemptyset(&action.sa_mask);
    for (const auto signal : {SIGTERM, SIGINT, SIGHUP})
        if (sigaction(signal, &action, nullptr) != 0)
            throw std::runtime_error("Cannot reset DLPU worker signal handler");

    // Do this before opening models or connecting to Larod, after ensuring a
    // previously ignored SIGTERM cannot swallow the parent-death notification.
    // The parent could have died between posix_spawn and this exec starting.
    if (prctl(PR_SET_PDEATHSIG, SIGTERM) != 0)
        throw std::runtime_error("Cannot configure DLPU worker parent-death signal");
    if (getppid() != expected_parent)
        throw std::runtime_error("DLPU supervisor exited before worker startup");

    int type = 0;
    socklen_t size = sizeof(type);
    if (getsockopt(kChannel, SOL_SOCKET, SO_TYPE, &type, &size) != 0 || type != SOCK_STREAM)
        throw std::runtime_error("Invalid DLPU worker socket");
    sockaddr_un address{};
    size = sizeof(address);
    if (getsockname(kChannel, reinterpret_cast<sockaddr*>(&address), &size) != 0 ||
        address.sun_family != AF_UNIX)
        throw std::runtime_error("DLPU worker requires a local Unix socket");

    // The exec'd child must not keep HTTP, VDO, event-delivery, or other parent
    // descriptors alive. The enumeration fd itself is preserved until closedir.
    DIR* directory = opendir("/proc/self/fd");
    if (!directory) throw std::runtime_error("Cannot enumerate inherited worker descriptors");
    const int enumeration_fd = dirfd(directory);
    errno = 0;
    while (dirent* entry = readdir(directory)) {
        char* end = nullptr;
        errno = 0;
        const long descriptor = std::strtol(entry->d_name, &end, 10);
        if (!errno && end && *end == '\0' && descriptor > kChannel &&
            descriptor <= std::numeric_limits<int>::max() && descriptor != enumeration_fd)
            close(static_cast<int>(descriptor));
        errno = 0;
    }
    const int directory_errno = errno;
    closedir(directory);
    if (directory_errno) throw std::runtime_error("Cannot finish inherited descriptor enumeration");
}

nlohmann::json describe(const LarodTensorInfo& tensor) {
    return {{"name", tensor.name}, {"shape", tensor.dimensions},
            {"dtype", tensor.type == LarodElementType::Int8 ? "int8" : "uint8"},
            {"bytes", tensor.packed_bytes}};
}

void report_error(const char* message) noexcept {
    try {
        const std::string text = std::string(message ? message : "Unknown DLPU worker error").substr(0, 4096);
        dlpu_ipc::send_text(kChannel, dlpu_ipc::Type::Error, text,
                            dlpu_ipc::Clock::now() + std::chrono::seconds(1));
    } catch (...) {
        // The parent may already have stopped the worker. Never retry or hold
        // shutdown waiting for an unavailable supervisor.
    }
}
}  // namespace

int dlpu_worker_main(const std::string& model_path, pid_t expected_parent) {
    using namespace dlpu_ipc;
    try {
        prepare_worker(expected_parent);
        LarodModel model(model_path);
        if (model.input().packed_bytes > MaxPayload)
            throw std::runtime_error("DLPU input exceeds the worker protocol limit");
        nlohmann::json output_metadata = nlohmann::json::array();
        std::size_t output_bytes = 4;
        for (const auto& tensor : model.outputs()) {
            if (tensor.packed_bytes > MaxPayload - output_bytes)
                throw std::runtime_error("DLPU output exceeds the worker protocol limit");
            output_bytes += tensor.packed_bytes;
            output_metadata.push_back(describe(tensor));
        }
        const auto ready = nlohmann::json{{"backend", model.backend()}, {"load_ms", model.load_ms()},
                                          {"input", describe(model.input())},
                                          {"outputs", std::move(output_metadata)}}.dump();
        if (ready.size() > 65536) throw std::runtime_error("DLPU startup metadata exceeds limit");
        send_text(kChannel, Type::Ready, ready, Clock::now() + std::chrono::seconds(3));

        // Both the outgoing storage and Larod's mappings are reused. Reader
        // retains capacity between packets, so frames create no tensor buffers.
        std::vector<std::uint8_t> output(output_bytes);
        Reader reader;
        for (;;) {
            reader.receive(kChannel, Clock::now() + std::chrono::hours(24));
            if (reader.type() != Type::Input || reader.body().size() != model.input().packed_bytes)
                throw std::runtime_error("DLPU worker received an invalid input frame");
            const auto& tensors = model.run(reader.body().data(), reader.body().size());
            const double micros = model.last_job_ms() * 1000.0;
            if (!std::isfinite(micros) || micros < 0 ||
                micros > static_cast<double>(std::numeric_limits<std::uint32_t>::max()))
                throw std::runtime_error("DLPU job duration is outside protocol bounds");
            put32(output.data(), static_cast<std::uint32_t>(std::llround(micros)));
            std::size_t offset = 4;
            for (const auto& tensor : tensors) {
                if (tensor.size() > output.size() - offset)
                    throw std::runtime_error("DLPU output size changed after model loading");
                std::copy(tensor.begin(), tensor.end(), output.begin() + static_cast<std::ptrdiff_t>(offset));
                offset += tensor.size();
            }
            if (offset != output.size()) throw std::runtime_error("DLPU output size changed after model loading");
            send_packet(kChannel, Type::Output, output.data(), output.size(),
                         Clock::now() + std::chrono::seconds(3));
            reader.reset();
        }
    } catch (const std::exception& error) {
        report_error(error.what());
    } catch (...) {
        report_error("Unexpected DLPU worker failure");
    }
    close(kChannel);
    return 1;
}

}  // namespace face_lab
