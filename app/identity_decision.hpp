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
    bool ambiguous = false;
};

struct TemplateScore {
    std::string_view name;
    float cosine;
};

// Streaming top-two reduction for an already grouped gallery. Call once per
// identity with its best reference. The input names must outlive this object.
class IdentityRanking {
public:
    bool observe_person(std::string_view name, float score) {
        if (name.empty() || name == "Unknown" || !std::isfinite(score) ||
            score < -1.00001F || score > 1.00001F) {
            valid_ = false;
            return false;
        }
        score = std::clamp(score, -1.0F, 1.0F);
        if (score > best_) {
            runner_up_ = best_;
            best_ = score;
            name_ = name;
            return true;
        }
        runner_up_ = std::max(runner_up_, score);
        return false;
    }

    RecognitionResult decide(float threshold, float margin) const {
        RecognitionResult result;
        if (!valid_ || name_.empty() || !std::isfinite(threshold) || threshold < 0 || threshold > 1 ||
            !std::isfinite(margin) || margin < 0 || margin > 1) return result;
        result.score = best_;
        result.runner_up_score = runner_up_ >= -1 ? runner_up_ : 0;
        // An exact tie must not identify someone, even with zero margin.
        result.ambiguous = best_ >= threshold && runner_up_ >= -1 &&
            (best_ == runner_up_ || best_ - runner_up_ < margin);
        if (best_ >= threshold && !result.ambiguous) {
            result.known = true;
            result.name = std::string(name_);
        }
        return result;
    }
private:
    bool valid_ = true;
    float best_ = -2, runner_up_ = -2;
    std::string_view name_;
};

// The legacy API accepts unordered templates and must group them by person.
inline RecognitionResult select_identity(const std::vector<TemplateScore>& templates,
                                         float threshold,
                                         float ambiguity_margin) {
    std::map<std::string_view, float> people;
    for (const auto& candidate : templates) {
        if (candidate.name.empty() || candidate.name == "Unknown" ||
            !std::isfinite(candidate.cosine) || candidate.cosine < -1.00001F ||
            candidate.cosine > 1.00001F) {
            return {};
        }
        const float score = std::clamp(candidate.cosine, -1.0F, 1.0F);
        const auto inserted = people.emplace(candidate.name, score);
        if (!inserted.second) {
            inserted.first->second = std::max(inserted.first->second, score);
        }
    }
    IdentityRanking ranking;
    for (const auto& person : people) ranking.observe_person(person.first, person.second);
    return ranking.decide(threshold, ambiguity_margin);
}
}  // namespace facelab
