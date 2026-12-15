// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#include "http_api.hpp"

#include <fcgiapp.h>

#include <algorithm>
#include <arpa/inet.h>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <syslog.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace face_lab {
namespace {

constexpr std::size_t kBodyLimit = 64 * 1024;
constexpr std::size_t kPhotoUploadLimit = 3 * 1024 * 1024;
constexpr std::size_t kGalleryImportLimit = 64 * 1024 * 1024;
constexpr std::size_t kResponseLimit = 80 * 1024 * 1024;
constexpr std::size_t kQueryLimit = 4096;
constexpr std::array<std::string_view, 8> kGetOperations = {
    "state", "frame", "capture", "portrait", "reference", "gallery_export", "session", "history"};
constexpr std::array<std::string_view, 15> kPostOperations = {
    "enroll", "person_update", "person_delete", "capture_delete", "captures_clear",
    "settings", "events_clear", "integration_test", "gallery_import", "person_upload",
    "person_reference_primary", "person_reference_delete", "group_save", "group_delete", "capture_review"};

HttpResponse failure(int status, const char* message, const char* code = "http_request_failed") {
    HttpResponse response;
    response.status = status;
    // All messages and codes passed here are fixed strings, never request data.
    response.body = std::string("{\"ok\":false,\"error\":\"") + code + "\",\"message\":\"" +
                    message + "\"}";
    if (status == 405) response.headers.emplace("Allow", "GET, POST");
    return response;
}

std::string lower_ascii(std::string value) {
    for (auto& c : value) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return value;
}

bool ascii_alphanumeric(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

std::string trim_ascii(std::string value) {
    const auto begin = value.find_first_not_of(" \t");
    if (begin == std::string::npos) return {};
    return value.substr(begin, value.find_last_not_of(" \t") - begin + 1);
}

bool bounded_param(FCGX_Request& request, const char* name, std::size_t limit,
                   std::string& result) {
    const char* raw = FCGX_GetParam(name, request.envp);
    if (!raw) {
        result.clear();
        return true;
    }
    const std::size_t length = ::strnlen(raw, limit + 1);
    if (length > limit) return false;
    result.assign(raw, length);
    return true;
}

// Apache supplies administrator authentication for this endpoint. A fresh,
// process-local capability proves that a POST caller could read its protected
// JSON session response. The browser's same-origin policy prevents another
// origin from reading it; no CORS permission is emitted by this API.
// Never persist, log, put in URLs, or reuse this value after API restart.
bool create_write_token(std::string& result) {
    std::array<unsigned char, 32> random{};
    std::size_t offset = 0;
    while (offset < random.size()) {
        const auto received = ::getrandom(random.data() + offset, random.size() - offset, 0);
        if (received < 0 && errno == EINTR) continue;
        if (received <= 0) return false;
        offset += static_cast<std::size_t>(received);
    }
    constexpr char hex[] = "0123456789abcdef";
    result.clear();
    result.reserve(random.size() * 2);
    for (const auto byte : random) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 15]);
    }
    return true;
}

bool write_token_matches(const std::string& expected, const std::string& supplied) {
    if (expected.size() != 64 || supplied.size() != expected.size()) return false;
    // Compare all bytes; token contents must not control an early return.
    volatile unsigned int difference = 0;
    for (std::size_t i = 0; i < expected.size(); ++i)
        difference |= static_cast<unsigned char>(expected[i]) ^
                      static_cast<unsigned char>(supplied[i]);
    return difference == 0;
}

int hex_digit(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

bool decode_query_component(std::string_view value, std::string& decoded) {
    decoded.clear();
    decoded.reserve(value.size());
    for (std::size_t i = 0; i < value.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(value[i]);
        if (c == '%') {
            if (i + 2 >= value.size()) return false;
            const int high = hex_digit(value[i + 1]);
            const int low = hex_digit(value[i + 2]);
            if (high < 0 || low < 0) return false;
            c = static_cast<unsigned char>(high * 16 + low);
            i += 2;
        } else if (c == '+') {
            c = ' ';
        }
        if (c < 0x20 || c == 0x7f) return false;
        decoded.push_back(static_cast<char>(c));
    }
    return true;
}

bool parse_query(const std::string& raw, HttpRequest& request) {
    if (raw.empty() || raw.size() > kQueryLimit) return false;
    std::size_t start = 0;
    while (start < raw.size()) {
        const auto end = raw.find('&', start);
        const auto part = std::string_view(raw).substr(
            start, end == std::string::npos ? raw.size() - start : end - start);
        const auto equals = part.find('=');
        if (equals == std::string_view::npos) return false;
        std::string key, value;
        if (!decode_query_component(part.substr(0, equals), key) ||
            !decode_query_component(part.substr(equals + 1), value)) return false;
        if (value.size() > 1024) return false;
        if (!request.query.emplace(std::move(key), std::move(value)).second)
            return false;
        if (end == std::string::npos) break;
        start = end + 1;
        if (start == raw.size()) return false;
    }
    const auto op = request.query.find("op");
    if (op == request.query.end() || op->second.empty()) return false;
    request.op = op->second;
    static const std::set<std::string> history_keys = {
        "offset", "limit", "q", "person_id", "group_id", "state", "zone",
        "min_quality", "min_similarity", "from", "to", "review"};
    for (const auto& pair : request.query) {
        const auto& key = pair.first;
        if (key == "op") continue;
        if (request.op == "history" ? history_keys.count(key) == 0 : (key != "seq" && key != "id"))
            return false;
    }
    return true;
}

template<std::size_t N>
bool contains(const std::array<std::string_view, N>& values, const std::string& value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

bool parse_size(const std::string& raw, std::size_t limit, std::size_t& result) {
    if (raw.empty()) return false;
    result = 0;
    for (const unsigned char c : raw) {
        if (c < '0' || c > '9') return false;
        const std::size_t digit = c - '0';
        if (result > limit / 10 || (result == limit / 10 && digit > limit % 10))
            return false;
        result = result * 10 + digit;
    }
    return true;
}

struct Authority {
    std::string host;
    unsigned int port = 0;
};

bool parse_authority(const std::string& raw, unsigned int default_port,
                     Authority& result) {
    if (raw.empty() || raw.size() > 512) return false;
    std::string port;
    if (raw.front() == '[') {
        const auto bracket = raw.find(']');
        if (bracket == std::string::npos || bracket == 1) return false;
        // Normalize equivalent IPv6 forms; zone identifiers and user
        // information are deliberately unsupported in browser origins.
        const auto literal = raw.substr(1, bracket - 1);
        in6_addr address{};
        char normalized[INET6_ADDRSTRLEN]{};
        if (::inet_pton(AF_INET6, literal.c_str(), &address) != 1 ||
            !::inet_ntop(AF_INET6, &address, normalized, sizeof(normalized))) return false;
        result.host = std::string("[") + normalized + "]";
        if (bracket + 1 < raw.size()) {
            if (raw[bracket + 1] != ':') return false;
            port = raw.substr(bracket + 2);
            if (port.empty()) return false;
        }
    } else {
        const auto colon = raw.find(':');
        result.host = lower_ascii(raw.substr(0, colon));
        if (result.host.empty()) return false;
        for (const unsigned char c : result.host) {
            if (!(ascii_alphanumeric(c) || c == '.' || c == '-' || c == '_')) return false;
        }
        if (colon != std::string::npos) {
            port = raw.substr(colon + 1);
            if (port.empty()) return false;
        }
    }
    if (port.empty()) {
        result.port = default_port;
        return true;
    }
    std::size_t number = 0;
    if (!parse_size(port, 65535, number) || number == 0) return false;
    result.port = static_cast<unsigned int>(number);
    return true;
}

bool parse_origin(const std::string& origin, std::string& scheme, Authority& authority) {
    const auto separator = origin.find("://");
    if (separator == std::string::npos) return false;
    scheme = lower_ascii(origin.substr(0, separator));
    if (scheme != "http" && scheme != "https") return false;
    return parse_authority(origin.substr(separator + 3), scheme == "https" ? 443 : 80,
                           authority);
}

// Legacy read-only routes can use the metadata as defense in depth. Writes use
// the session capability instead: FastCGI's Host/scheme can describe an internal
// connection and Fetch Metadata is not guaranteed to reach the application.
// Return only fixed diagnostic codes, never request-derived values.
const char* origin_rejection_reason(FCGX_Request& request, const std::string& origin,
                                    bool browser_same_origin) {
    std::string origin_scheme;
    Authority origin_authority;
    if (!parse_origin(origin, origin_scheme, origin_authority)) return "invalid_origin";

    std::string host;
    if (!bounded_param(request, "HTTP_HOST", 512, host) ||
        (host.empty() && !bounded_param(request, "SERVER_NAME", 512, host)))
        return "invalid_request_host";
    if (host.empty()) return "missing_request_host";
    Authority request_authority;
    if (!parse_authority(host, origin_scheme == "https" ? 443 : 80, request_authority))
        return "invalid_request_host";
    if (origin_authority.host != request_authority.host ||
        origin_authority.port != request_authority.port) return "authority_mismatch";

    // A same-origin browser signal includes scheme, host and port. Continue to
    // check the Origin syntax and Host authority above, but do not contradict
    // that signal using the scheme of an internal FastCGI connection. Without
    // Fetch Metadata (older browsers/API clients), require the strict scheme
    // comparison below. Forwarded/X-Forwarded-* headers are never trusted.
    if (browser_same_origin) return nullptr;

    std::string https, scheme, server_port;
    if (!bounded_param(request, "HTTPS", 16, https) ||
        !bounded_param(request, "REQUEST_SCHEME", 16, scheme) ||
        !bounded_param(request, "SERVER_PORT", 6, server_port))
        return "invalid_request_scheme";
    https = lower_ascii(https);
    scheme = lower_ascii(scheme);
    if (https == "on" || https == "1") scheme = "https";
    else if (scheme != "http" && scheme != "https") {
        if (https == "off" || https == "0" || server_port == "80") scheme = "http";
        else if (server_port == "443") scheme = "https";
        else return "missing_request_scheme";
    }
    return scheme == origin_scheme ? nullptr : "scheme_mismatch";
}

bool json_content_type(const std::string& value) {
    const auto delimiter = value.find(';');
    return lower_ascii(trim_ascii(value.substr(0, delimiter))) == "application/json";
}

std::optional<HttpResponse> prepare_request(FCGX_Request& request, HttpRequest& input,
                                           std::size_t& length, const std::string& write_token) {
    length = 0;
    std::string query;
    if (!bounded_param(request, "REQUEST_METHOD", 16, input.method) ||
        !bounded_param(request, "QUERY_STRING", kQueryLimit, query))
        return failure(400, "Invalid request metadata");
    if (input.method != "GET" && input.method != "POST")
        return failure(405, "Only GET and POST are supported");
    if (!parse_query(query, input)) return failure(400, "Invalid or duplicated query parameters");

    const bool get_operation = contains(kGetOperations, input.op);
    const bool post_operation = contains(kPostOperations, input.op);
    if (!get_operation && !post_operation) return failure(404, "Unknown API operation");
    if ((input.method == "GET" && !get_operation) ||
        (input.method == "POST" && !post_operation))
        return failure(405, "The operation does not support this method");

    std::string origin, fetch_site;
    if (!bounded_param(request, "HTTP_ORIGIN", 1024, origin) ||
        !bounded_param(request, "HTTP_SEC_FETCH_SITE", 32, fetch_site))
        return failure(403, "Invalid request origin");
    if (!fetch_site.empty() && fetch_site != "same-origin" && fetch_site != "none") {
        syslog(LOG_WARNING, "API request rejected: origin_policy=fetch_site method=%s op=%s",
               input.method.c_str(), input.op.c_str());
        return failure(403, "Cross-origin requests are not allowed");
    }
    if (!origin.empty()) {
        const char* reason = nullptr;
        if (post_operation || input.op == "session") {
            // The session route has no side effect and returns non-cacheable,
            // non-executable JSON. SOP, authentication and the denied preflight
            // protect its token, independently of forwarded target metadata.
            // Explicit cross-site Fetch Metadata was already rejected above.
            std::string scheme;
            Authority authority;
            if (!parse_origin(origin, scheme, authority)) reason = "invalid_origin";
        } else {
            reason = origin_rejection_reason(request, origin, fetch_site == "same-origin");
        }
        if (reason) {
            syslog(LOG_WARNING,
                   "API request rejected: origin_policy=%s fetch_metadata=%s method=%s op=%s",
                   reason, fetch_site.empty() ? "missing" : fetch_site.c_str(),
                   input.method.c_str(), input.op.c_str());
            return failure(403, "Cross-origin requests are not allowed");
        }
    }

    std::string content_length;
    if (!bounded_param(request, "CONTENT_LENGTH", 24, content_length))
        return failure(413, "Request body exceeds the permitted size");
    if (input.method == "POST") {
        std::string media_type, marker;
        if (!bounded_param(request, "CONTENT_TYPE", 128, media_type) ||
            !json_content_type(media_type))
            return failure(415, "Content-Type must be application/json");
        if (!bounded_param(request, "HTTP_X_FACELAB_REQUEST", 8, marker) || marker != "1")
            return failure(403, "X-FaceLab-Request header is required");
        std::string supplied_token;
        if (!bounded_param(request, "HTTP_X_FACELAB_CSRF", 64, supplied_token) ||
            !write_token_matches(write_token, supplied_token)) {
            syslog(LOG_WARNING, "API request rejected: write_session=invalid method=POST op=%s",
                   input.op.c_str());
            return failure(403,
                "The write session is missing or expired. Refresh the application and try again.",
                "write_session_required");
        }
        if (content_length.empty()) return failure(411, "Content-Length is required");

        const auto limit = input.op == "gallery_import" ? kGalleryImportLimit :
            input.op == "person_upload" ? kPhotoUploadLimit : kBodyLimit;
        if (!parse_size(content_length, limit, length))
            return failure(413, "Request body exceeds the permitted size or has invalid length");
        if (length == 0) return failure(400, "A JSON request body is required");
    } else if (!content_length.empty() && content_length != "0") {
        return failure(400, "GET requests must not have a body");
    }

    return std::nullopt;
}

HttpResponse process(FCGX_Request& request, const HttpApi::Handler& handler,
                     const std::string& write_token) {
    HttpRequest input;
    std::size_t length = 0;
    if (auto error = prepare_request(request, input, length, write_token)) {
        // Rejected metadata can leave unread input. Never wait for an
        // untrusted body or carry its records into the next request.
        request.keepConnection = 0;
        return std::move(*error);
    }
    if (length > 0) {
        input.body.resize(length);
        const int received = FCGX_GetStr(input.body.data(), static_cast<int>(length), request.in);
        if (received < 0 || static_cast<std::size_t>(received) != length) {
            request.keepConnection = 0;
            return failure(400, "Incomplete request body");
        }
    }
    // Reading Content-Length bytes does not consume the zero-length STDIN
    // record. It may arrive after PARAMS or after the last data record.
    // libfcgi frees the reader at Finish, so consume the terminator here
    // before reusing a connection, even for GET and session requests.
    if (request.keepConnection &&
        (FCGX_GetChar(request.in) != EOF || FCGX_GetError(request.in) != 0)) {
        request.keepConnection = 0;
        return failure(400, "Invalid FastCGI request body boundary");
    }
    if (input.op == "session") {
        HttpResponse response;
        response.body = "{\"ok\":true,\"csrf_token\":\"" + write_token + "\"}";
        return response;
    }
    try {
        return handler(input);
    } catch (const std::exception&) {
        syslog(LOG_ERR, "HTTP request handler failed");
        return failure(500, "The operation could not be completed");
    } catch (...) {
        syslog(LOG_ERR, "HTTP request handler failed with an unknown exception");
        return failure(500, "The operation could not be completed");
    }
}

bool header_value_valid(const std::string& value, std::size_t limit) {
    if (value.empty() || value.size() > limit) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return c >= 0x20 && c != 0x7f;
    });
}

bool response_valid(const HttpResponse& response) {
    if (response.status < 200 || response.status > 599 || response.body.size() > kResponseLimit ||
        !header_value_valid(response.content_type, 128) || response.headers.size() > 16)
        return false;
    std::set<std::string> seen;
    for (const auto& item : response.headers) {
        if (item.first.empty() || item.first.size() > 64 || !header_value_valid(item.second, 1024))
            return false;
        for (const unsigned char c : item.first) {
            if (!(ascii_alphanumeric(c) || std::strchr("!#$%&'*+-.^_`|~", c))) return false;
        }
        const auto name = lower_ascii(item.first);
        if (!seen.insert(name).second || name.rfind("access-control-", 0) == 0 ||
            name == "content-length" || name == "content-type" || name == "cache-control" ||
            name == "pragma" || name == "content-security-policy" ||
            name == "x-content-type-options" || name == "x-frame-options" ||
            name == "cross-origin-resource-policy" || name == "referrer-policy" ||
            name == "status" || name == "connection" || name == "transfer-encoding") return false;
    }
    return true;
}

const char* reason_phrase(int status) {
    switch (status) {
        case 200: return "OK";
        case 201: return "Created";
        case 202: return "Accepted";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 409: return "Conflict";
        case 410: return "Gone";
        case 411: return "Length Required";
        case 413: return "Content Too Large";
        case 415: return "Unsupported Media Type";
        case 422: return "Unprocessable Content";
        case 429: return "Too Many Requests";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default: return "Response";
    }
}

bool write_bytes(FCGX_Stream* stream, const std::string& bytes) {
    std::size_t position = 0;
    while (position < bytes.size()) {
        const auto chunk = std::min<std::size_t>(bytes.size() - position, 65536);
        const int written = FCGX_PutStr(bytes.data() + position, static_cast<int>(chunk), stream);
        if (written <= 0) return false;
        position += static_cast<std::size_t>(written);
    }
    return true;
}

void respond(FCGX_Request& request, HttpResponse response) {
    if (!response_valid(response)) {
        syslog(LOG_ERR, "HTTP handler returned an invalid response");
        response = failure(500, "The operation returned an invalid response");
    }
    std::string headers = "Status: " + std::to_string(response.status) + " " +
                          reason_phrase(response.status) + "\r\n";
    headers += "Content-Type: " + response.content_type + "\r\n";
    headers += "Content-Length: " + std::to_string(response.body.size()) + "\r\n";
    headers += "Cache-Control: no-store, max-age=0\r\n"
               "Pragma: no-cache\r\n"
               "X-Content-Type-Options: nosniff\r\n"
               "X-Frame-Options: SAMEORIGIN\r\n"
               "Cross-Origin-Resource-Policy: same-origin\r\n"
               "Referrer-Policy: no-referrer\r\n"
               "Content-Security-Policy: default-src 'none'; frame-ancestors 'self'\r\n";
    for (const auto& item : response.headers)
        headers += item.first + ": " + item.second + "\r\n";
    headers += "\r\n";
    if (write_bytes(request.out, headers)) write_bytes(request.out, response.body);
}

}  // namespace

struct HttpApi::Impl {
    explicit Impl(Handler function) : handler(std::move(function)) {}

    Handler handler;
    std::string write_token;
    std::atomic<bool> active{false};
    std::atomic<bool> stopping{false};
    int listener = -1;
    // Only the worker closes this duplicate. stop() uses it under the mutex to
    // interrupt the socket, never a descriptor whose lifetime libfcgi controls.
    std::mutex connection_mutex;
    int cancellation_fd = -1;
    std::string socket_path;
    // Record the filesystem entry after bind. A socket descriptor's inode is
    // different from its pathname inode on Linux, so fstat(listener) is not a
    // substitute for this identity when deciding what shutdown may unlink.
    dev_t socket_device = 0;
    ino_t socket_inode = 0;
    bool owns_socket_entry = false;
    std::thread worker;

    bool guard_connection(int connection) noexcept {
        // Accepted AF_UNIX sockets do not inherit the listener's I/O timeouts.
        // Apply them before libfcgi reads even the first protocol header.
        timeval timeout{};
        timeout.tv_sec = 3;
        if (::setsockopt(connection, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
            ::setsockopt(connection, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0)
            return false;
        const int duplicate = ::fcntl(connection, F_DUPFD_CLOEXEC, 0);
        if (duplicate < 0) return false;
        std::lock_guard<std::mutex> lock(connection_mutex);
        cancellation_fd = duplicate;
        // Covers stop() racing between accept() and registration.
        if (stopping.load()) ::shutdown(cancellation_fd, SHUT_RDWR);
        return true;
    }

    void release_connection() noexcept {
        std::lock_guard<std::mutex> lock(connection_mutex);
        if (cancellation_fd >= 0) ::close(cancellation_fd);
        cancellation_fd = -1;
    }

    void cancel_connection() noexcept {
        std::lock_guard<std::mutex> lock(connection_mutex);
        if (cancellation_fd >= 0) ::shutdown(cancellation_fd, SHUT_RDWR);
    }

    void serve_connection(int connection) noexcept {
        if (!guard_connection(connection)) {
            ::close(connection);
            syslog(LOG_ERR, "Cannot configure the FastCGI connection");
            return;
        }
        FCGX_Request request{};
        // libfcgi's public request structure exposes the accepted descriptor.
        // Attach a connection accepted by us, with no internal listening socket:
        // a malformed/closed request must not make FCGX_Accept_r silently accept
        // a different, unguarded connection. Initial keepConnection prevents its
        // initial Finish call from closing the just-attached descriptor.
        if (FCGX_InitRequest(&request, -1, FCGI_FAIL_ACCEPT_ON_INTR) != 0) {
            syslog(LOG_ERR, "Cannot initialize the FastCGI request");
            ::close(connection);
            release_connection();
            return;
        }
        request.ipcFd = connection;
        request.keepConnection = 1;
        while (!stopping.load()) {
            const int result = FCGX_Accept_r(&request);
            if (result != 0) break;
            if (!stopping.load()) {
                try {
                    respond(request, process(request, handler, write_token));
                } catch (...) {
                    // Never expose request data or application secrets in logs.
                    syslog(LOG_ERR, "FastCGI request could not be processed");
                }
            }
            FCGX_Finish_r(&request);
            if (request.ipcFd < 0) break;
            // FCGI_KEEP_CONN requests continue on this same guarded socket.
        }
        FCGX_Free(&request, 1);
        // Keep the cancellation handle alive through Finish/Free as they can
        // also block while flushing or draining the underlying connection.
        release_connection();
    }

    void serve() noexcept {
        while (!stopping.load()) {
            const int connection = ::accept(listener, nullptr, nullptr);
            if (connection < 0) {
                if (stopping.load()) break;
                if (errno == EINTR || errno == ECONNABORTED) continue;
                syslog(LOG_ERR, "FastCGI accept stopped unexpectedly");
                break;
            }
            serve_connection(connection);
        }
        active = false;
    }

    void cleanup_socket() noexcept {
        if (listener >= 0) {
            ::close(listener);
            listener = -1;
        }
        struct stat current{};
        if (owns_socket_entry && !socket_path.empty() &&
            ::lstat(socket_path.c_str(), &current) == 0 && S_ISSOCK(current.st_mode) &&
            current.st_dev == socket_device && current.st_ino == socket_inode)
            ::unlink(socket_path.c_str());
        owns_socket_entry = false;
        socket_path.clear();
    }
};

HttpApi::HttpApi(Handler handler) : impl_(std::make_unique<Impl>(std::move(handler))) {}
HttpApi::~HttpApi() { stop(); }

bool HttpApi::start(std::string& error) {
    error.clear();
    if (impl_->worker.joinable() || impl_->active.load()) {
        error = "The HTTP API is already started";
        return false;
    }
    if (!impl_->handler) {
        error = "The HTTP API requires a request handler";
        return false;
    }
    impl_->write_token.clear();
    if (!create_write_token(impl_->write_token)) {
        error = "Cannot initialize the API write session from operating-system randomness";
        return false;
    }
    const char* socket = std::getenv("FCGI_SOCKET_NAME");
    if (!socket || socket[0] != '/' || std::strchr(socket, ':') ||
        ::strnlen(socket, sizeof(sockaddr_un::sun_path)) >= sizeof(sockaddr_un::sun_path)) {
        error = "AXIS did not provide a valid FCGI_SOCKET_NAME Unix socket";
        return false;
    }
    impl_->socket_path = socket;
    struct stat prior{};
    const int inspected = ::lstat(socket, &prior);
    if (inspected == 0) {
        syslog(LOG_INFO, "FastCGI startup: existing endpoint mode=%#o uid=%lu euid=%lu path=%s",
               static_cast<unsigned int>(prior.st_mode),
               static_cast<unsigned long>(prior.st_uid),
               static_cast<unsigned long>(::geteuid()), socket);
        // AXIS supplies this runtime path in the process environment. Its
        // initial entry need not already be a socket owned by this app. Match
        // the official SDK example: FCGX_OpenSocket replaces the pathname
        // before binding. A symlink is unlinked, never followed. Keep a guard
        // against deleting a nonempty data file, directory or special device.
        const bool replaceable = S_ISSOCK(prior.st_mode) || S_ISLNK(prior.st_mode) ||
                                 (S_ISREG(prior.st_mode) && prior.st_size == 0);
        if (!replaceable) {
            error = "The FastCGI endpoint contains a nonempty file or unsupported file type; see startup metadata";
            impl_->socket_path.clear();
            return false;
        }
    }
    if (inspected != 0 && errno != ENOENT) {
        error = std::string("Cannot inspect the FastCGI socket path: ") + std::strerror(errno);
        impl_->socket_path.clear();
        return false;
    }
    if (FCGX_Init() != 0) {
        error = "Cannot initialize FastCGI";
        impl_->socket_path.clear();
        return false;
    }
    impl_->listener = FCGX_OpenSocket(socket, 16);
    if (impl_->listener < 0) {
        error = std::string("Cannot create the FastCGI socket: ") + std::strerror(errno);
        impl_->socket_path.clear();
        return false;
    }
    struct stat created{};
    if (::lstat(socket, &created) != 0 || !S_ISSOCK(created.st_mode) ||
        created.st_uid != ::geteuid()) {
        error = "Cannot verify the newly created FastCGI socket";
        impl_->cleanup_socket();
        return false;
    }
    impl_->socket_device = created.st_dev;
    impl_->socket_inode = created.st_ino;
    impl_->owns_socket_entry = true;
    // AXIS Apache connects as another account. The SDK example grants mode
    // 0777; a Unix socket only requires read/write permissions (0666). The
    // platform-supplied path and HTTP admin rule remain the access boundary.
    if (::chmod(socket, S_IRUSR | S_IWUSR | S_IRGRP | S_IWGRP | S_IROTH | S_IWOTH) != 0) {
        error = std::string("Cannot grant the camera web server access to the FastCGI socket: ") +
                std::strerror(errno);
        impl_->cleanup_socket();
        return false;
    }
    impl_->stopping = false;
    impl_->active = true;
    try {
        impl_->worker = std::thread([this] { impl_->serve(); });
    } catch (...) {
        impl_->active = false;
        error = "Cannot start the HTTP API worker";
        impl_->cleanup_socket();
        return false;
    }
    syslog(LOG_INFO, "FastCGI API ready: path=%s uid=%lu mode=0666", socket,
           static_cast<unsigned long>(::geteuid()));
    return true;
}

void HttpApi::stop() noexcept {
    impl_->stopping = true;
    if (impl_->listener >= 0) ::shutdown(impl_->listener, SHUT_RDWR);
    impl_->cancel_connection();
    if (impl_->worker.joinable()) impl_->worker.join();
    impl_->active = false;
    impl_->cleanup_socket();
    impl_->write_token.clear();
}

bool HttpApi::running() const noexcept { return impl_->active.load(); }

}  // namespace face_lab
