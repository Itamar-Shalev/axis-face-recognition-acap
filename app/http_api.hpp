// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>

namespace face_lab {

struct HttpRequest {
    std::string method;
    std::string op;
    std::map<std::string, std::string> query;
    std::string body;
};

struct HttpResponse {
    int status = 200;
    std::string content_type = "application/json";
    // May contain binary bytes, for example a JPEG frame or face portrait.
    std::string body;
    std::map<std::string, std::string> headers;
};

// Uses the socket supplied by AXIS in FCGI_SOCKET_NAME. Apache authenticates the
// /local/face_recognition/api.cgi endpoint with the manifest's admin access rule.
// The handler runs on a dedicated worker thread and must not block on inference
// or outbound integrations. It must synchronize its own application state.
// GET op=session is handled by the adapter: its non-cacheable JSON capability
// is required as X-FaceLab-CSRF on every POST and rotates on each start().
class HttpApi {
public:
    using Handler = std::function<HttpResponse(const HttpRequest&)>;

    explicit HttpApi(Handler handler);
    ~HttpApi();
    HttpApi(const HttpApi&) = delete;
    HttpApi& operator=(const HttpApi&) = delete;

    // Call lifecycle methods from the owning application thread, after its
    // signal handlers are installed. Errors do not contain request contents.
    bool start(std::string& error);
    void stop() noexcept;
    bool running() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace face_lab
