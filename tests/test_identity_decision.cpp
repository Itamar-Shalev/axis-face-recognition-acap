// SPDX-License-Identifier: MIT
#include "../app/identity_decision.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}  // namespace

int main() {
    using facelab::select_identity;
    try {
        auto match = select_identity({{"Itamar", 0.8F}}, 0.5F, 0.05F);
        require(match.known && match.name == "Itamar", "A clear single identity should match");

        match = select_identity({{"Itamar", 0.49F}}, 0.5F, 0.05F);
        require(!match.known && match.name == "Unknown", "A low score must reject the nearest identity");

        match = select_identity({{"Itamar", 0.8F}, {"Other", 0.79F}}, 0.5F, 0.05F);
        require(!match.known, "Two close distinct identities must remain Unknown");

        match = select_identity({{"Itamar", 0.8F}, {"Itamar", 0.79F}, {"Other", 0.4F}},
                                0.5F, 0.05F);
        require(match.known && match.name == "Itamar", "References of the same person are not runner-ups");
        require(std::abs(match.runner_up_score - 0.4F) < 1e-6F,
                "Runner-up score must belong to another identity");

        match = select_identity({{"Itamar", 0.2F}, {"Other", 0.6F}, {"Itamar", 0.9F}},
                                0.5F, 0.05F);
        require(match.known && match.name == "Itamar", "Each identity must use its strongest reference");

        require(!select_identity({}, 0.5F, 0.05F).known, "An empty gallery cannot identify anyone");
        const auto nan = std::numeric_limits<float>::quiet_NaN();
        const auto infinity = std::numeric_limits<float>::infinity();
        require(!select_identity({{"Itamar", nan}}, 0.5F, 0.05F).known, "NaN must fail closed");
        require(!select_identity({{"Itamar", 0.9F}, {"Other", infinity}}, 0.5F, 0.05F).known,
                "Invalid numeric evidence cannot be ignored in favor of a confident score");
        require(!select_identity({{"Itamar", 1.5F}}, 0.5F, 0.05F).known,
                "Out-of-range cosine scores must be rejected");

        // Binary-exact fractions exercise inclusive boundaries without depending
        // on rounding in decimal float subtraction.
        require(select_identity({{"Itamar", 0.5F}}, 0.5F, 0.05F).known,
                "The exact threshold is inclusive");
        require(select_identity({{"Itamar", 0.75F}, {"Other", 0.5F}}, 0.5F, 0.25F).known,
                "The exact ambiguity margin is inclusive");
        require(!select_identity({{"Itamar", 0.75F}, {"Other", 0.625F}}, 0.5F, 0.25F).known,
                "A margin smaller than the configured threshold must be rejected");
        require(!select_identity({{"Itamar", 0.8F}, {"Other", 0.8F}}, 0.5F, 0.05F).known,
                "A tied pair of identities must remain Unknown");
        const auto tie = select_identity({{"Itamar", .8F}, {"Other", .8F}}, .5F, 0);
        require(tie.ambiguous && !tie.known, "Disabling extra margin must not allow a tie to identify someone");
        require(!select_identity({{"Itamar", .3F}, {"Other", .3F}}, .5F, 0).ambiguous,
                "Subthreshold ties are unknown, not ambiguous");
        require(!select_identity({{"Itamar", 0.8F}}, nan, 0.05F).known,
                "An invalid threshold must fail closed");
        require(!select_identity({{"Unknown", 0.8F}}, 0.5F, 0.05F).known,
                "Unknown is reserved, never a recognized person");
        std::cout << "identity decision tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
