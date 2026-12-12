// SPDX-License-Identifier: MIT
#include "dlpu_process.hpp"
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
namespace face_lab {
using namespace dlpu_ipc;
DlpuProcess::~DlpuProcess() { stop(); }
void DlpuProcess::start(const std::string& executable, const std::string& model) {
    stop();
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0)
        throw std::runtime_error("Cannot create DLPU worker channel");
    // Reserve fd 3 for the child. Avoid dup2/close collisions with inherited
    // descriptor numbers, including applications launched with stdin closed.
    const int parent = fcntl(pair[0], F_DUPFD_CLOEXEC, 10);
    const int child = fcntl(pair[1], F_DUPFD_CLOEXEC, 10);
    close(pair[0]); close(pair[1]);
    if (parent < 0 || child < 0) {
        if (parent >= 0) close(parent);
        if (child >= 0) close(child);
        throw std::runtime_error("Cannot reserve DLPU worker channel");
    }
    posix_spawn_file_actions_t actions;
    int rc = posix_spawn_file_actions_init(&actions);
    if (rc != 0) { close(parent); close(child); throw std::runtime_error("Cannot initialize DLPU spawn"); }
    rc = posix_spawn_file_actions_adddup2(&actions, child, 3);
    if (!rc) rc = posix_spawn_file_actions_addclose(&actions, parent);
    if (!rc) rc = posix_spawn_file_actions_addclose(&actions, child);
    const std::string parent_id = std::to_string(getpid());
    std::vector<char*> argv{const_cast<char*>(executable.c_str()), const_cast<char*>("--dlpu-worker"),
                           const_cast<char*>(model.c_str()), const_cast<char*>(parent_id.c_str()), nullptr};
    pid_t spawned = -1;
    if (!rc) rc = posix_spawn(&spawned, executable.c_str(), &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(child);
    if (rc != 0) { close(parent); throw std::runtime_error("Cannot start DLPU worker: " + std::string(std::strerror(rc))); }
    fd_ = parent; pid_ = spawned; ready_ = false; reader_.reset();
    deadline_ = Clock::now() + std::chrono::minutes(5);
}
nlohmann::json DlpuProcess::poll_ready() {
    if (fd_ < 0) throw std::logic_error("DLPU worker has not started");
    if (ready_) throw std::logic_error("DLPU ready metadata already consumed");
    if (Clock::now() >= deadline_) throw std::runtime_error("DLPU model compilation exceeded five minutes");
    if (!reader_.poll_packet(fd_)) return {};
    if (reader_.type() == Type::Error) throw std::runtime_error(reader_.text());
    if (reader_.type() != Type::Ready || reader_.body().size() > 65536)
        throw std::runtime_error("Invalid DLPU startup response");
    auto metadata = nlohmann::json::parse(reader_.text());
    reader_.reset(); ready_ = true;
    return metadata;
}
const std::vector<std::uint8_t>& DlpuProcess::infer(const std::vector<std::uint8_t>& input, double& job_ms) {
    if (!ready_) throw std::logic_error("DLPU model is not ready");
    reader_.reset();
    const auto deadline = Clock::now() + std::chrono::seconds(3);
    send_packet(fd_, Type::Input, input.data(), input.size(), deadline);
    reader_.receive(fd_, deadline);
    if (reader_.type() == Type::Error) throw std::runtime_error(reader_.text());
    if (reader_.type() != Type::Output || reader_.body().size() < 4)
        throw std::runtime_error("Invalid DLPU inference response");
    job_ms = get32(reader_.body().data()) / 1000.0;
    return reader_.body(); // first four bytes carry elapsed microseconds
}
void DlpuProcess::stop() noexcept {
    if (fd_ >= 0) { shutdown(fd_, SHUT_RDWR); close(fd_); fd_ = -1; }
    if (pid_ > 0) {
        // Allow the idle worker to notice EOF and destroy its tensors/model.
        // Keep this grace period short even while compilation is blocked.
        for (int attempt = 0; attempt < 20; ++attempt) {
            const auto reaped = waitpid(pid_, nullptr, WNOHANG);
            if (reaped == pid_ || (reaped < 0 && errno == ECHILD)) { pid_ = -1; break; }
            poll(nullptr, 0, 5);
        }
    }
    if (pid_ > 0) {
        // A model load/job may be blocked inside the service. Do not join that
        // operation in the GUI process. Session disconnect reclaims the model.
        kill(pid_, SIGKILL);
        while (waitpid(pid_, nullptr, 0) < 0 && errno == EINTR) {}
        pid_ = -1;
    }
    ready_ = false; reader_.reset();
}
} // namespace face_lab
