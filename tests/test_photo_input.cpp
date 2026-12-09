// SPDX-License-Identifier: MIT
#include "jpeg_bounds.hpp"
#include "face_geometry.hpp"
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
int checks = 0;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); ++checks; }
std::string header(int width, int height, unsigned char sof = 0xc0) {
    std::string out;
    for (unsigned char c : {0xff, 0xd8, 0xff}) out.push_back(static_cast<char>(c));
    out.push_back(static_cast<char>(sof));
    for (unsigned char c : {0, 17, 8}) out.push_back(static_cast<char>(c));
    out.push_back(static_cast<char>((height >> 8) & 255)); out.push_back(static_cast<char>(height & 255));
    out.push_back(static_cast<char>((width >> 8) & 255)); out.push_back(static_cast<char>(width & 255));
    for (unsigned char c : {3, 1, 0x11, 0, 2, 0x11, 0, 3, 0x11, 0,
            0xff, 0xda, 0, 12, 3, 1, 0, 2, 0, 3, 0, 0, 63, 0, 0, 0xff, 0xd9}) out.push_back(static_cast<char>(c));
    return out;
}
void reject(const std::string& bytes) {
    bool rejected = false;
    try { face_lab::bounded_jpeg_dimensions(bytes); } catch (const std::invalid_argument&) { rejected = true; }
    check(rejected, "Unsafe JPEG header accepted");
}
}
int main() {
    try {
        for (const auto marker : {0xc0, 0xc1, 0xc2}) {
            const auto dimensions = face_lab::bounded_jpeg_dimensions(header(1600, 900, marker));
            check(dimensions.width == 1600 && dimensions.height == 900, "JPEG dimension parsing");
        }
        check(face_lab::bounded_jpeg_dimensions(header(2048, 2048)).width == 2048, "Bounded maximum dimensions");
        for (const auto& bytes : {std::string(), std::string("not an image"), header(65535, 65535),
                header(2049, 64), header(63, 64), header(64, 0), header(64, 64, 0xc3),
                std::string(2 * 1024 * 1024 + 1, 'x')}) reject(bytes);
        auto image = header(320, 240);
        for (std::size_t n = 0; n < image.size(); ++n) reject(image.substr(0, n));
        auto invalid = image; invalid[5] = 1; reject(invalid); // segment length
        invalid = image; invalid[6] = 12; reject(invalid); // precision
        invalid = image; invalid[11] = 4; reject(invalid); // CMYK
        invalid = image; invalid[1] = 0; reject(invalid); // no SOI
        invalid = image; invalid[2] = 0; reject(invalid); // no marker
        invalid = image; invalid.insert(21, image.substr(2, 19)); reject(invalid); // two frame headers
        std::array<float,15> face{50, 40, 200, 240, 100, 110, 200, 110, 150, 160, 115, 210, 185, 210, .97F};
        check(face_lab::face_geometry_reasons(face).empty(), "Ordinary frontal geometry should pass");
        auto moved = face;
        for (int i : {0, 4, 6, 8, 10, 12}) moved[i] += 200;
        for (int i : {1, 5, 7, 9, 11, 13}) moved[i] += 100;
        check(face_lab::face_geometry_reasons(moved).empty(), "Geometry must be translation invariant");
        auto scaled = face; for (int i = 0; i < 14; ++i) scaled[i] *= .5F;
        check(face_lab::face_geometry_reasons(scaled).empty(), "Geometry must be scale invariant");
        for (int i = 0; i < 15; ++i) {
            auto bad = face; bad[i] = std::numeric_limits<float>::quiet_NaN();
            check(!face_lab::face_geometry_reasons(bad).empty(), "Nonfinite geometry must be rejected");
        }
        auto bad = face; bad[8] = 215;
        check(face_lab::face_geometry_reasons(bad) == std::vector<std::string>{"face_not_frontal"}, "Strong yaw should be filtered");
        bad = face; bad[6] = bad[4]; bad[7] = bad[5];
        check(!face_lab::face_geometry_reasons(bad).empty(), "Collapsed eyes must fail");
        bad = face; bad[11] = bad[13] = 100;
        check(!face_lab::face_geometry_reasons(bad).empty(), "Mouth above eyes must fail");
        bad = face; bad[10] = -100;
        check(!face_lab::face_geometry_reasons(bad).empty(), "Landmark outside face must fail");
        bad = face; bad[2] = 0;
        check(!face_lab::face_geometry_reasons(bad).empty(), "Degenerate face must fail");
        std::cout << checks << " bounded photo / landmark checks passed\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
