// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
// Host fixture used by test_http_api_transport.py. No AXIS camera APIs or models.
#include "http_api.hpp"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <string>

int main() {
    // The counter is only accessed by the HTTP worker. Transport tests read it
    // through GET to prove rejected requests never reach the mutation handler.
    unsigned int mutation_count = 0;
    face_lab::HttpApi server([&](const face_lab::HttpRequest& request) {
        face_lab::HttpResponse response;
        response.body = "{\"ok\":true,\"mutation_count\":" +
                        std::to_string(mutation_count) + "}";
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
        if (request.method == "POST") {
            ++mutation_count;
            response.body = "{\"size\":" + std::to_string(request.body.size()) + "}";
        }
        return response;
    });
    std::string error;
    if (!server.start(error)) {
        std::cerr << error << '\n';
        return 1;
    }
    std::cout << "READY\n" << std::flush;
    std::string command;
    while (std::getline(std::cin, command) && command == "restart") {
        server.stop();
        if (!server.start(error)) {
            std::cerr << error << '\n';
            return 3;
        }
        std::cout << "RESTARTED\n" << std::flush;
    }
    const auto start = std::chrono::steady_clock::now();
    server.stop();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    std::cout << "STOPPED " << elapsed << '\n';
    return server.running() ? 2 : 0;
}
