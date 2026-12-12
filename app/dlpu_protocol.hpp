// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <vector>

namespace face_lab::dlpu_ipc {
// Local, versioned protocol. No pointers, native structs or arbitrary paths are
// accepted from the API. The only peer is this package's child process.
constexpr std::uint32_t Magic = 0x46444c31; // FDL1
constexpr std::size_t HeaderBytes = 12;
constexpr std::size_t MaxPayload = 2 * 1024 * 1024;
enum class Type : std::uint32_t { Ready = 1, Input = 2, Output = 3, Error = 4 };
using Clock = std::chrono::steady_clock;

inline std::uint32_t get32(const std::uint8_t* p) {
    return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) |
           (std::uint32_t(p[2]) << 8) | std::uint32_t(p[3]);
}
inline void put32(std::uint8_t* p, std::uint32_t n) {
    p[0] = n >> 24; p[1] = n >> 16; p[2] = n >> 8; p[3] = n;
}
inline void wait_fd(int fd, short events, Clock::time_point deadline) {
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) throw std::runtime_error("DLPU worker deadline exceeded");
        pollfd p{fd, events, 0};
        const int n = poll(&p, 1, static_cast<int>(std::min<std::int64_t>(left, 250)));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) throw std::runtime_error("Cannot poll DLPU worker");
        if (n == 0) continue;
        // Read queued data even when the sender has subsequently closed.
        if (p.revents & events) return;
        if (p.revents & (POLLERR | POLLHUP | POLLNVAL))
            throw std::runtime_error("DLPU worker disconnected");
    }
}
inline void send_all(int fd, const std::uint8_t* data, std::size_t bytes, Clock::time_point deadline) {
    while (bytes) {
        if (Clock::now() >= deadline) throw std::runtime_error("DLPU worker deadline exceeded");
        const auto sent = send(fd, data, bytes, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (sent > 0) { data += sent; bytes -= static_cast<std::size_t>(sent); }
        else if (sent < 0 && errno == EINTR) continue;
        else if (sent < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) wait_fd(fd, POLLOUT, deadline);
        else throw std::runtime_error("Cannot send data to DLPU worker");
    }
}
inline void send_packet(int fd, Type type, const std::uint8_t* data, std::size_t bytes, Clock::time_point deadline) {
    if (bytes > MaxPayload || (bytes && !data)) throw std::invalid_argument("Invalid DLPU packet size");
    std::array<std::uint8_t, HeaderBytes> header{};
    put32(header.data(), Magic); put32(header.data() + 4, static_cast<std::uint32_t>(type));
    put32(header.data() + 8, static_cast<std::uint32_t>(bytes));
    send_all(fd, header.data(), header.size(), deadline);
    send_all(fd, data, bytes, deadline);
}
inline void send_text(int fd, Type type, const std::string& text, Clock::time_point deadline) {
    send_packet(fd, type, reinterpret_cast<const std::uint8_t*>(text.data()), text.size(), deadline);
}

class Reader {
public:
    // Nonblocking: retain partial messages between calls. Allocation occurs
    // only after the complete, bounded header has been validated.
    bool poll_packet(int fd) {
        if (complete_) return true;
        while (received_ < HeaderBytes) {
            if (!read_some(fd, header_.data() + received_, HeaderBytes - received_)) return false;
        }
        if (!have_header_) {
            if (get32(header_.data()) != Magic) throw std::runtime_error("Invalid DLPU protocol magic");
            const auto type = get32(header_.data() + 4);
            if (type < 1 || type > 4) throw std::runtime_error("Invalid DLPU message type");
            type_ = static_cast<Type>(type);
            const auto size = get32(header_.data() + 8);
            if (size > MaxPayload) throw std::runtime_error("DLPU packet exceeds limit");
            body_.resize(size);
            have_header_ = true;
        }
        while (received_ - HeaderBytes < body_.size()) {
            const auto offset = received_ - HeaderBytes;
            if (!read_some(fd, body_.data() + offset, body_.size() - offset)) return false;
        }
        complete_ = true;
        return true;
    }
    void receive(int fd, Clock::time_point deadline) {
        while (!poll_packet(fd)) wait_fd(fd, POLLIN, deadline);
    }
    Type type() const { if (!complete_) throw std::logic_error("Incomplete packet"); return type_; }
    const std::vector<std::uint8_t>& body() const { return body_; }
    std::string text() const { return std::string(body_.begin(), body_.end()); }
    void reset() { received_ = 0; have_header_ = complete_ = false; body_.clear(); }
private:
    bool read_some(int fd, std::uint8_t* data, std::size_t count) {
        for (;;) {
            const auto n = recv(fd, data, count, MSG_DONTWAIT);
            if (n > 0) { received_ += static_cast<std::size_t>(n); return true; }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return false;
            throw std::runtime_error("DLPU worker disconnected");
        }
    }
    std::array<std::uint8_t, HeaderBytes> header_{};
    std::vector<std::uint8_t> body_;
    std::size_t received_ = 0;
    bool have_header_ = false, complete_ = false;
    Type type_ = Type::Error;
};
} // namespace face_lab::dlpu_ipc
