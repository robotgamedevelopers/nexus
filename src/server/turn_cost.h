// One supervisor's completed-turn readings. The live meter may move many times during a turn.
// Only adjacent final readings in the same session can price a turn (models/TurnCost.tla).
#pragma once

#include <optional>
#include <utility>

namespace nexus::server {

class TurnCost {
    std::optional<double> prior_;

public:
    std::optional<double> prior() const { return prior_; }
    void restore(std::optional<double> prior) { prior_ = prior; }

    void start(bool resumed) {
        prior_ = resumed ? std::nullopt : std::optional<double>{0.0};
    }

    std::optional<double> finish(std::optional<double> total) {
        const auto before = std::exchange(prior_, total);
        if (!before || !total || *total < *before) return std::nullopt;
        return *total - *before;
    }
};

} // namespace nexus::server
