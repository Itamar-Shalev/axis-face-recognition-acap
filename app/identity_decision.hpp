// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Itamar Shalev
#pragma once

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace facelab {

struct RecognitionResult {
    std::string name = "Unknown";
    float score = 0.0F;
    float runner_up_score = 0.0F;
    bool known = false;
};

struct TemplateScore {
    std::string_view name;
    float cosine;
};

// Aggregate reference photographs by identity before looking at the runner-up.
// A second photograph of Itamar must not make an otherwise clear Itamar match
// ambiguous. Invalid numeric results fail closed instead of choosing a name.
inline RecognitionResult select_identity(const std::vector<TemplateScore>& templates,
                                         float threshold,
                                         float ambiguity_margin) {
    RecognitionResult result;
    if (!std::isfinite(threshold) || threshold < 0.0F || threshold > 1.0F ||
        !std::isfinite(ambiguity_margin) || ambiguity_margin < 0.0F || ambiguity_margin > 1.0F) {
        return result;
    }
    std::map<std::string_view, float> people;
    for (const auto& candidate : templates) {
        if (candidate.name.empty() || candidate.name == "Unknown" ||
            !std::isfinite(candidate.cosine) || candidate.cosine < -1.00001F ||
            candidate.cosine > 1.00001F) {
            return result;
        }
        const float score = std::clamp(candidate.cosine, -1.0F, 1.0F);
        const auto inserted = people.emplace(candidate.name, score);
        if (!inserted.second) {
            inserted.first->second = std::max(inserted.first->second, score);
        }
    }
    if (people.empty()) {
        return result;
    }

    float best = -2.0F;
    float runner_up = -2.0F;
    std::string_view best_name;
    for (const auto& person : people) {
        if (person.second > best) {
            runner_up = best;
            best = person.second;
            best_name = person.first;
        } else {
            runner_up = std::max(runner_up, person.second);
        }
    }
    result.score = best;
    result.runner_up_score = people.size() > 1 ? runner_up : 0.0F;
    if (best >= threshold && (people.size() == 1 || best - runner_up >= ambiguity_margin)) {
        result.known = true;
        result.name = std::string(best_name);
    }
    return result;
}

}  // namespace facelab
