// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace face_lab {
// YuNet's five landmark coordinates are an inexpensive consistency/pose gate,
// not a calibrated head-pose estimator or proof that an image is a real person.
inline std::vector<std::string> face_geometry_reasons(const std::array<float, 15>& p) {
    for (float value : p) if (!std::isfinite(value)) return {"invalid_landmarks"};
    if (p[2] <= 0 || p[3] <= 0) return {"invalid_landmarks"};
    const double ex = p[6] - p[4], ey = p[7] - p[5];
    const double distance = std::hypot(ex, ey);
    if (distance < 1 || distance > .95 * p[2]) return {"invalid_landmarks"};
    for (int point = 4; point < 14; point += 2) {
        if (p[point] < p[0] - .1 * p[2] || p[point] > p[0] + 1.1 * p[2] ||
            p[point + 1] < p[1] - .1 * p[3] || p[point + 1] > p[1] + 1.1 * p[3])
            return {"invalid_landmarks"};
    }
    const double mx = (p[4] + p[6]) / 2.0, my = (p[5] + p[7]) / 2.0;
    // Coordinates measured in eye-distance units, correcting moderate roll.
    const auto horizontal = [&](double x, double y) { return ((x - mx) * ex + (y - my) * ey) / (distance * distance); };
    const auto vertical = [&](double x, double y) { return (-(x - mx) * ey + (y - my) * ex) / (distance * distance); };
    const double nose_x = horizontal(p[8], p[9]), nose_y = vertical(p[8], p[9]);
    const double mouth_x = horizontal((p[10] + p[12]) / 2.0, (p[11] + p[13]) / 2.0);
    const double mouth_y = vertical((p[10] + p[12]) / 2.0, (p[11] + p[13]) / 2.0);
    const double mouth_width = std::hypot(p[12] - p[10], p[13] - p[11]) / distance;
    if (nose_y < .05 || nose_y > 1.5 || mouth_y < nose_y + .05 || mouth_y > 2.1 ||
        mouth_width < .2 || mouth_width > 1.6) return {"invalid_landmarks"};
    if (ex <= 0 || std::abs(ey) / distance > .55 || distance / p[2] < .24 ||
        std::abs(nose_x) > .48 || std::abs(mouth_x) > .5 || p[2] / p[3] < .45 || p[2] / p[3] > 1.4)
        return {"face_not_frontal"};
    return {};
}
}  // namespace face_lab
