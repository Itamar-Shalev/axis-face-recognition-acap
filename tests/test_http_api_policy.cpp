// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
// Test the request policy without opening a socket. Include the implementation
// so transport-internal policy functions do not become application APIs.
// Build with C++17, -pthread, -lfcgi and the app include directory.
#include "../app/http_api.cpp"

#include <iostream>
#include <vector>

namespace {
using Environment = std::map<std::string, std::string>;
int checks = 0;
const std::string test_write_token(64, 'a');

void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
    ++checks;
}

struct Prepared {
    face_lab::HttpRequest request;
    std::size_t length = 0;
};

Prepared verify(Environment environment, int expected,
                const std::string& write_token = test_write_token) {
    std::vector<std::string> entries;
    for (const auto& pair : environment) entries.push_back(pair.first + "=" + pair.second);
    std::vector<char*> pointers;
    for (auto& entry : entries) pointers.push_back(entry.data());
    pointers.push_back(nullptr);
    FCGX_Request raw{};
    raw.envp = pointers.data();
    Prepared result;
    const auto error = face_lab::prepare_request(raw, result.request, result.length, write_token);
    const int actual = error ? error->status : 200;
    require(actual == expected,
            "Expected " + std::to_string(expected) + ", received " + std::to_string(actual) +
            " for " + environment["QUERY_STRING"]);
    return result;
}

Environment get_request(const std::string& query = "op=state") {
    return {{"REQUEST_METHOD", "GET"}, {"QUERY_STRING", query}, {"HTTP_HOST", "10.0.0.23"},
            {"HTTPS", "on"}, {"SERVER_PORT", "443"}, {"CONTENT_LENGTH", "0"}};
}

Environment post_request(const std::string& op = "settings") {
    auto result = get_request("op=" + op);
    result["REQUEST_METHOD"] = "POST";
    result["CONTENT_LENGTH"] = "2";
    result["CONTENT_TYPE"] = "application/json";
    result["HTTP_X_FACELAB_REQUEST"] = "1";
    result["HTTP_X_FACELAB_CSRF"] = test_write_token;
    result["HTTP_ORIGIN"] = "https://10.0.0.23";
    result["HTTP_SEC_FETCH_SITE"] = "same-origin";
    return result;
}

void test_queries_and_methods() {
    verify(get_request(), 200);
    verify(get_request("op=history&offset=30&limit=15&q=Door+1&min_quality=80&review=wrong"), 200);
    verify(get_request("op=history&unknown_field=1"), 400);
    verify(get_request("op=history&limit=20&limit=1"), 400);
    verify(get_request("op=state&q=name"), 400);
    for (const auto& operation : face_lab::kGetOperations)
        verify(get_request("op=" + std::string(operation)), 200);
    for (const auto& operation : face_lab::kPostOperations) {
        verify(post_request(std::string(operation)), 200);
        verify(get_request("op=" + std::string(operation)), 405);
    }
    const auto decoded = verify(get_request("op=capture&id=face%2D12"), 200);
    require(decoded.request.query.at("id") == "face-12", "Decode valid URL components");
    for (const std::string query : {"", "op=", "op=state&", "op=state&op=frame",
             "op=state&%6fp=frame", "op=state&file=/etc/passwd", "op=state&id=%00",
             "op=state&id=%ff%", "op=state&id=%Q0", "op=state&&id=1", "op=state&id"})
        verify(get_request(query), 400);
    verify(get_request("op=unapproved"), 404);
    verify(get_request("op=state&id=" + std::string(1025, 'a')), 400);
    verify(get_request("op=state&id=" + std::string(4096, 'a')), 400);
    for (const std::string method : {"OPTIONS", "DELETE", "HEAD", "PATCH", "get", ""}) {
        auto input = get_request();
        input["REQUEST_METHOD"] = method;
        verify(input, 405);
    }
    verify(post_request("state"), 405);
    for (int c = 0; c < 32; ++c) {
        const char digits[] = "0123456789ABCDEF";
        std::string encoded = "%";
        encoded += digits[c / 16];
        encoded += digits[c % 16];
        verify(get_request("op=state&id=" + encoded), 400);
    }
    verify(get_request("op=state&id=%7f"), 400);
}

void test_origin_and_csrf() {
    auto input = post_request();
    verify(input, 200);
    input["HTTP_ORIGIN"] = "https://10.0.0.23:443";
    verify(input, 200);
    input.erase("HTTP_ORIGIN");
    input.erase("HTTP_SEC_FETCH_SITE");
    verify(input, 200);  // Non-browser API clients must also obtain a write token.
    for (const std::string origin : {"null",
             "https://10.0.0.23/", "https://x@10.0.0.23",
             "https://10.0.0.23?query", "https://10.0.0.23#fragment", "https://10.0.0.23:0",
             "https://10.0.0.23:65536", "https://[abc]", "https://10.0.0.23\r\n"}) {
        input = post_request();
        input["HTTP_ORIGIN"] = origin;
        verify(input, 403);
    }
    // The token establishes same-origin read access independently of backend
    // scheme reconstruction, including when Fetch Metadata is unavailable.
    input = post_request();
    input["HTTP_ORIGIN"] = "http://10.0.0.23";
    input.erase("HTTP_SEC_FETCH_SITE");
    verify(input, 200);
    for (const std::string site : {"same-site", "cross-site", "unknown"}) {
        input = post_request();
        input["HTTP_SEC_FETCH_SITE"] = site;
        verify(input, 403);
    }
    input = post_request();
    input["HTTP_HOST"] = "camera.local:8443";
    input["HTTP_ORIGIN"] = "https://CAMERA.local:8443";
    input["SERVER_PORT"] = "8443";
    verify(input, 200);
    input["HTTP_HOST"] = "[2001:db8::23]:8443";
    input["HTTP_ORIGIN"] = "https://[2001:0db8:0:0:0:0:0:23]:8443";
    verify(input, 200);
    input = post_request();
    input.erase("HTTP_HOST");
    input["SERVER_NAME"] = "10.0.0.23";
    verify(input, 200);
    input.erase("HTTPS");
    verify(input, 200);  // Default HTTPS port fallback.
    for (const std::string marker : {"", "true", "1,1", "1\r\n", "123456789"}) {
        input = post_request();
        input["HTTP_X_FACELAB_REQUEST"] = marker;
        verify(input, 403);
    }
    input = post_request();
    input.erase("HTTP_X_FACELAB_REQUEST");
    verify(input, 403);
}

void test_fastcgi_scheme_metadata() {
    // Reproduce an HTTPS GUI posting through a FastCGI hop that only describes
    // its internal HTTP connection, or supplies no scheme metadata at all.
    for (const std::string operation : {"settings", "enroll"}) {
        auto input = post_request(operation);
        input.erase("HTTPS");
        input["REQUEST_SCHEME"] = "http";
        input["SERVER_PORT"] = "80";
        verify(input, 200);
        input.erase("REQUEST_SCHEME");
        input.erase("SERVER_PORT");
        verify(input, 200);

        // A valid token resolves this real compatibility gap in 0.2.2. The
        // camera may omit Fetch Metadata and all external scheme information.
        input.erase("HTTP_SEC_FETCH_SITE");
        verify(input, 200);
        input["REQUEST_SCHEME"] = "http";
        input["SERVER_PORT"] = "80";
        input["HTTP_X_FORWARDED_PROTO"] = "https";
        input["HTTP_FORWARDED"] = "proto=https;host=10.0.0.23";
        verify(input, 200);
        input["HTTP_SEC_FETCH_SITE"] = "none";
        verify(input, 200);

        // Forwarded headers never substitute for a missing capability.
        input.erase("HTTP_X_FACELAB_CSRF");
        verify(input, 403);
        input["HTTP_X_FACELAB_CSRF"] = test_write_token;

        // Explicit cross-origin metadata remains denied even with a token.
        for (const std::string site : {"same-site", "cross-site"}) {
            input["HTTP_SEC_FETCH_SITE"] = site;
            verify(input, 403);
            input.erase("HTTP_ORIGIN");
            verify(input, 403);
            input["HTTP_ORIGIN"] = "https://10.0.0.23";
        }
    }

    auto input = post_request();
    input.erase("HTTPS");
    input["SERVER_PORT"] = "80";
    input["HTTP_HOST"] = "camera.local:8443";
    input["HTTP_ORIGIN"] = "https://CAMERA.local:8443";
    verify(input, 200);
    input["HTTP_ORIGIN"] = "https://camera.local";
    verify(input, 200);
    input["HTTP_HOST"] = "[2001:db8::23]:8443";
    input["HTTP_ORIGIN"] = "https://[2001:0db8:0:0:0:0:0:23]:8443";
    verify(input, 200);
    input["HTTP_ORIGIN"] = "https://[2001:db8::23]:9443";
    verify(input, 200);
    input["HTTP_ORIGIN"] = "https://[2001:db8::24]:8443";
    verify(input, 200);

    input = post_request();
    input.erase("HTTPS");
    input.erase("SERVER_PORT");
    input.erase("HTTP_HOST");
    input["SERVER_NAME"] = "10.0.0.23";
    verify(input, 200);
    input["SERVER_NAME"] = "internal.example";
    verify(input, 200);
    input.erase("SERVER_NAME");
    input["HTTP_X_FORWARDED_HOST"] = "10.0.0.23";
    verify(input, 200);
    input["HTTP_HOST"] = "other.example";
    verify(input, 200);
    input["HTTP_HOST"] = "10.0.0.23";
    input["HTTP_ORIGIN"] = "null";
    verify(input, 403);
    input["HTTP_ORIGIN"] = "https://10.0.0.23/extra";
    verify(input, 403);
    input["HTTP_ORIGIN"] = "https://10.0.0.23";
    input.erase("HTTP_X_FACELAB_REQUEST");
    verify(input, 403);
    input["HTTP_X_FACELAB_REQUEST"] = "1";
    input["CONTENT_TYPE"] = "text/plain";
    verify(input, 415);

    // Legacy/API clients still work with explicit, matching server metadata.
    input = post_request();
    input.erase("HTTP_SEC_FETCH_SITE");
    verify(input, 200);
    input.erase("HTTPS");
    input["SERVER_PORT"] = "8443";
    input["REQUEST_SCHEME"] = "https";
    input["HTTP_HOST"] = "camera.local:8443";
    input["HTTP_ORIGIN"] = "https://camera.local:8443";
    verify(input, 200);
    input["REQUEST_SCHEME"] = "http";
    input["HTTP_ORIGIN"] = "http://camera.local:8443";
    verify(input, 200);
}

void test_write_sessions() {
    std::string first, second;
    require(face_lab::create_write_token(first), "OS random token generation must succeed");
    require(face_lab::create_write_token(second), "A second token must be generated");
    require(first.size() == 64 && first.find_first_not_of("0123456789abcdef") == std::string::npos,
            "Token must contain 256 bits encoded as lower-case hex");
    require(first != second, "Separate API runtimes must have different tokens");
    require(face_lab::write_token_matches(first, first), "Identical token must match");
    require(!face_lab::write_token_matches(first, second), "Wrong-runtime token must fail");
    require(!face_lab::write_token_matches("", ""), "An uninitialized session must never authorize");
    for (std::size_t index : {std::size_t(0), std::size_t(63)}) {
        auto changed = first;
        changed[index] = first[index] == 'a' ? 'b' : 'a';
        require(!face_lab::write_token_matches(first, changed), "Every token byte must be checked");
    }

    for (const auto& op : face_lab::kPostOperations) {
        auto input = post_request(std::string(op));
        verify(input, 200);
        input.erase("HTTP_X_FACELAB_CSRF");
        verify(input, 403);
        for (const std::string& invalid : {std::string(), std::string(64, 'b'),
                std::string(63, 'a'), std::string(65, 'a'), std::string(64, 'A'), std::string("null")}) {
            input["HTTP_X_FACELAB_CSRF"] = invalid;
            verify(input, 403);
        }
        input["HTTP_X_FACELAB_CSRF"] = test_write_token;
        verify(input, 403, second);  // Previous runtime's token.
        verify(input, 403, "");
    }

    auto session = get_request("op=session");
    session["HTTP_ORIGIN"] = "https://external-camera.example:8443";
    session["HTTP_HOST"] = "internal-camera:80";
    session.erase("HTTPS");
    session["SERVER_PORT"] = "80";
    verify(session, 200);  // Read-only bootstrap works through the same proxy.
    session.erase("HTTP_HOST");
    session.erase("SERVER_PORT");
    verify(session, 200);
    for (const std::string site : {"cross-site", "same-site", "unexpected"}) {
        session["HTTP_SEC_FETCH_SITE"] = site;
        verify(session, 403);
    }
    session.erase("HTTP_SEC_FETCH_SITE");
    session["HTTP_ORIGIN"] = "null";
    verify(session, 403);
    verify(post_request("session"), 405);
    verify(get_request("op=session&callback=steal"), 400);
    verify(get_request("op=session&csrf_token=" + test_write_token), 400);

    // No compatibility relaxation is applied to existing read-only endpoints.
    auto read = get_request();
    read["HTTP_ORIGIN"] = "https://other.example";
    verify(read, 403);
    read["HTTP_ORIGIN"] = "http://10.0.0.23";
    verify(read, 403);
    read["HTTP_ORIGIN"] = "https://10.0.0.23";
    read.erase("HTTP_HOST");
    verify(read, 403);
}

void test_body_limits() {
    auto input = post_request();
    input["CONTENT_TYPE"] = "Application/JSON; charset=utf-8";
    verify(input, 200);
    input["CONTENT_TYPE"] = "application/x-www-form-urlencoded";
    verify(input, 415);
    input = post_request();
    input.erase("CONTENT_LENGTH");
    verify(input, 411);
    input["CONTENT_LENGTH"] = "0";
    verify(input, 400);
    for (const std::string length : {"-1", "a", "65537", "99999999999999999999999999999999999"}) {
        input["CONTENT_LENGTH"] = length;
        verify(input, 413);
    }
    input["CONTENT_LENGTH"] = "65536";
    require(verify(input, 200).length == 65536, "Ordinary POST body limit must be 64KiB");
    input = post_request("person_upload");
    input["CONTENT_LENGTH"] = "3145728";
    require(verify(input, 200).length == 3145728, "Photo upload needs a bounded 3MiB JSON envelope");
    input["CONTENT_LENGTH"] = "3145729";
    verify(input, 413);
    input["HTTP_X_FACELAB_CSRF"] = "";
    verify(input, 403); // Authorization precedes even the oversized body check.
    input = post_request("gallery_import");
    input["CONTENT_LENGTH"] = "67108864";
    require(verify(input, 200).length == 67108864, "Gallery import must permit a 64MiB backup");
    input["CONTENT_LENGTH"] = "67108865";
    verify(input, 413);
    input = get_request();
    input["CONTENT_LENGTH"] = "1";
    verify(input, 400);
}

void test_response_headers() {
    face_lab::HttpResponse response;
    response.body = "{}";
    response.headers.emplace("Content-Disposition", "attachment; filename=gallery.json");
    require(face_lab::response_valid(response), "Attachment header must be accepted");
    for (const std::string name : {"Content-Length", "Access-Control-Allow-Origin", "Status",
             "X-Content-Type-Options", "Transfer-Encoding", "Connection", "Invalid Name"}) {
        response.headers.clear();
        response.headers.emplace(name, "value");
        require(!face_lab::response_valid(response), "Unsafe response header must be rejected");
    }
    response.headers = {{"Content-Disposition", "attachment\r\nInjected: true"}};
    require(!face_lab::response_valid(response), "CRLF injection must be rejected");
    response.headers = {{"Content-Disposition", "attachment"}, {"content-disposition", "inline"}};
    require(!face_lab::response_valid(response), "Case-insensitive duplicate headers must be rejected");
    response.headers.clear();
    response.content_type = "application/json\r\nInjected: true";
    require(!face_lab::response_valid(response), "Content type injection must be rejected");
    response.content_type = "image/jpeg";
    response.body = std::string("\xff\x00\xd8", 3);
    require(face_lab::response_valid(response), "Binary bytes must be valid in response bodies");
}
}  // namespace

int main() {
    try {
        test_queries_and_methods();
        test_origin_and_csrf();
        test_fastcgi_scheme_metadata();
        test_write_sessions();
        test_body_limits();
        test_response_headers();
        std::cout << "Passed " << checks << " HTTP request policy checks\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
