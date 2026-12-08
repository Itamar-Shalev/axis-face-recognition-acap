// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
// Host fixture used by test_http_api_transport.py. No AXIS camera APIs or models.
#include "http_api.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>

int main() {
    face_lab::HttpApi server([](const face_lab::HttpRequest& request) {
        face_lab::HttpResponse response;
        response.body = "{\"ok\":true}";
        const auto id = request.query.find("id");
        if (id != request.query.end() && id->second == "throw")
            throw std::runtime_error("sensitive fixture exception must not be exposed");
        if (id != request.query.end() && id->second == "header_injection")
            response.headers.emplace("Content-Disposition", "attachment\r\nInjected: true");
        if (id != request.query.end() && id->second == "cors_override")
            response.headers.emplace("Access-Control-Allow-Origin", "*");
        if (request.op == "frame") {
            response.content_type = "image/jpeg";
            response.body = std::string("\xff\xd8\x00\xff\xd9", 5);
        }
        if (request.op == "gallery_export")
            response.headers.emplace("Content-Disposition", "attachment; filename=gallery.json");
        if (request.method == "POST")
            response.body = "{\"size\":" + std::to_string(request.body.size()) + "}";
        return response;
    });
    std::string error;
    if (!server.start(error)) {
        std::cerr << error << '\n';
        return 1;
    }
    std::cout << "READY\n" << std::flush;
    std::string command;
    std::getline(std::cin, command);
    const auto start = std::chrono::steady_clock::now();
    server.stop();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    std::cout << "STOPPED " << elapsed << '\n';
    return server.running() ? 2 : 0;
}
