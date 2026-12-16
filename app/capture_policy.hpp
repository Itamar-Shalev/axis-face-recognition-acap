// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <limits>
#include <string>
#include <vector>

namespace face_lab {

struct CaptureQualityLimits {
    double detection = .90;
    double face_pixels = 100;
    double eye_distance = 32;
    double sharpness = 60;
    double focus = 55;
};

struct CaptureMeasurements {
    double detection = 0, width = 0, height = 0, eyes = 0, sharpness = 0;
    double focus = 0;
};

inline bool capture_focus_passes(double focus, double minimum) {
    return std::isfinite(focus) && focus >= 0 && focus <= 100 &&
           std::isfinite(minimum) && minimum >= 0 && minimum <= 100 && focus >= minimum;
}

// These are image-quality gates, not calibrated identity probabilities. Live
// detection and recognition can continue for faces that are not worth saving.
inline bool capture_quality_passes(const CaptureMeasurements& m, const CaptureQualityLimits& limits) {
    return std::isfinite(m.detection) && m.detection >= limits.detection && m.detection <= 1 &&
        std::isfinite(m.width) && std::isfinite(m.height) &&
        std::min(m.width, m.height) >= limits.face_pixels &&
        std::isfinite(m.eyes) && m.eyes >= limits.eye_distance &&
        std::isfinite(m.sharpness) && m.sharpness >= limits.sharpness &&
        capture_focus_passes(m.focus, limits.focus);
}

inline double capture_quality_rank(const CaptureMeasurements& m) {
    // Saturation prevents a very large/over-sharpened crop from dominating all
    // other evidence. Only candidates that passed the quality gate are ranked.
    return .45 * std::clamp(m.sharpness / 200., 0., 1.) +
        .25 * std::clamp(std::min(m.width, m.height) / 200., 0., 1.) +
        .15 * std::clamp(m.eyes / 64., 0., 1.) + .15 * std::clamp(m.detection, 0., 1.);
}

// Keep the historical quality score and identity thresholds comparable across
// upgrades. Prefer resolved detail over a slightly larger box or noisy edges.
inline double capture_selection_rank(const CaptureMeasurements& m, double quality_score) {
    if (!capture_focus_passes(m.focus, 0) || !std::isfinite(quality_score) ||
        quality_score < 0 || quality_score > 100)
        return std::numeric_limits<double>::quiet_NaN();
    return (.70 * m.focus + .30 * quality_score) / 100.;
}

class CaptureWindow {
public:
    struct Decision { bool replace_best = false; bool ready = false; };

    Decision observe(double rank, std::int64_t monotonic_ms, unsigned required) {
        if (!std::isfinite(rank) || required == 0 || required > 10) { reset(); return {}; }
        if (count_ && (monotonic_ms < last_ms_ || monotonic_ms - last_ms_ > 3000)) reset();
        const bool better = !count_ || rank > best_;
        if (better) best_ = rank;
        count_ = std::min(count_ + 1, 10U);
        last_ms_ = monotonic_ms;
        return {better, count_ >= required};
    }
    void reset() { count_ = 0; best_ = 0; last_ms_ = 0; }

private:
    unsigned count_ = 0;
    double best_ = 0;
    std::int64_t last_ms_ = 0;
};

class CaptureDuplicates {
public:
    static constexpr std::size_t Capacity = 128;
    static constexpr double ConservativeSimilarity = .92;
    struct Entry {
        std::string person_id, capture_id;
        std::vector<float> embedding;
        std::int64_t saved_ms = 0;
    };

    // Known identities are deduplicated by registered ID. Unknown faces need a
    // much stronger vector agreement than recognition's configurable threshold.
    // Different registered IDs are never merged, even with similar embeddings.
    std::string find(const std::string& person_id, const std::vector<float>& embedding,
                     std::int64_t monotonic_ms, int seconds) const {
        if (seconds <= 0 || embedding.size() != 128) return {};
        for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
            if (monotonic_ms < it->saved_ms || monotonic_ms - it->saved_ms >= seconds * 1000LL) continue;
            if (!person_id.empty() && !it->person_id.empty()) {
                if (person_id == it->person_id) return it->capture_id;
                continue;
            }
            double cosine = 0;
            if (it->embedding.size() != embedding.size()) continue;
            for (std::size_t k = 0; k < embedding.size(); ++k)
                cosine += static_cast<double>(embedding[k]) * it->embedding[k];
            if (std::isfinite(cosine) && cosine >= ConservativeSimilarity) return it->capture_id;
        }
        return {};
    }
    void remember(std::string person_id, std::string capture_id, std::vector<float> embedding,
                  std::int64_t monotonic_ms) {
        entries_.push_back({std::move(person_id), std::move(capture_id), std::move(embedding), monotonic_ms});
        while (entries_.size() > Capacity) entries_.pop_front();
    }
    void forget(const std::string& id) {
        entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [&](const auto& e) {
            return e.capture_id == id;
        }), entries_.end());
    }
    std::size_t size() const { return entries_.size(); }

private:
    std::deque<Entry> entries_;
};

}  // namespace face_lab
