// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include <cstddef>
#include <stdexcept>
#include <string_view>

namespace face_lab {
struct JpegDimensions { int width = 0, height = 0; };

// Inspect the bounded JPEG header BEFORE a decoder allocates pixel memory.
// Browser uploads are re-encoded as ordinary 8-bit JPEGs; other image formats,
// deferred heights and exotic JPEG coding modes are intentionally unsupported.
inline JpegDimensions bounded_jpeg_dimensions(std::string_view bytes) {
    const auto fail = []() -> void {
        throw std::invalid_argument("Choose a valid JPEG image up to 2 MiB and 2048 pixels per side.");
    };
    if (bytes.size() < 4 || bytes.size() > 2U * 1024U * 1024U) fail();
    const auto at = [&](std::size_t index) { return static_cast<unsigned char>(bytes[index]); };
    if (at(0) != 0xff || at(1) != 0xd8 || at(bytes.size() - 2) != 0xff || at(bytes.size() - 1) != 0xd9) fail();
    JpegDimensions result;
    std::size_t offset = 2;
    while (offset + 1 < bytes.size()) {
        if (at(offset++) != 0xff) fail();
        while (offset < bytes.size() && at(offset) == 0xff) ++offset;
        if (offset >= bytes.size()) fail();
        const unsigned marker = at(offset++);
        if (marker == 0 || marker == 0xd8 || marker == 0xd9 || marker == 1 ||
            (marker >= 0xd0 && marker <= 0xd7)) fail();
        if (offset + 2 > bytes.size()) fail();
        const std::size_t length = (static_cast<std::size_t>(at(offset)) << 8U) | at(offset + 1);
        if (length < 2 || length > bytes.size() - offset) fail();
        const bool sof = marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc;
        if (sof) {
            if (result.width || (marker != 0xc0 && marker != 0xc1 && marker != 0xc2) || length < 8) fail();
            if (at(offset + 2) != 8) fail();
            result.height = (at(offset + 3) << 8U) | at(offset + 4);
            result.width = (at(offset + 5) << 8U) | at(offset + 6);
            const auto components = at(offset + 7);
            if ((components != 1 && components != 3) || length != 8U + 3U * components ||
                result.width < 64 || result.height < 64 || result.width > 2048 || result.height > 2048 ||
                static_cast<std::size_t>(result.width) * result.height > 4U * 1024U * 1024U) fail();
        }
        if (marker == 0xda) {
            if (!result.width || length < 6) fail();
            return result;
        }
        offset += length;
    }
    fail();
    return {};
}
}  // namespace face_lab
