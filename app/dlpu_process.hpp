// SPDX-License-Identifier: MIT
#pragma once
#include "dlpu_protocol.hpp"
#include "third_party/json.hpp"
#include <string>
#include <sys/types.h>
#include <vector>

namespace face_lab {
// Larod runs in an exec'd child, never a forked copy of camera/API threads.
// Compilation and a hung inference cannot trap application shutdown or its API.
class DlpuProcess {
public:
    DlpuProcess() = default;
    ~DlpuProcess();
    DlpuProcess(const DlpuProcess&) = delete;
    DlpuProcess& operator=(const DlpuProcess&) = delete;
    void start(const std::string& executable, const std::string& model);
    // Empty until the actual Larod model has loaded. Throws on timeout/error.
    nlohmann::json poll_ready();
    // Returns packed output bytes in model-port order. job_ms excludes IPC.
    const std::vector<std::uint8_t>& infer(const std::vector<std::uint8_t>& input, double& job_ms);
    void stop() noexcept;
    bool started() const { return pid_ > 0; }
private:
    int fd_ = -1;
    pid_t pid_ = -1;
    bool ready_ = false;
    dlpu_ipc::Clock::time_point deadline_;
    dlpu_ipc::Reader reader_;
};
int dlpu_worker_main(const std::string& model, pid_t expected_parent);
} // namespace face_lab
