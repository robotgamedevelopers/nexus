#include "client_reload_attempts.h"

namespace nexus {

bool ReloadAttempts::due(const std::string& revision, std::uint64_t marker, std::uint64_t now) {
    if (state_ == ReloadState::Trying) return false;
    const bool same = revision == revision_ && (marker_ == 0 || marker == marker_);
    if (same && !(state_ == ReloadState::Retrying && now >= retryAt_)) return false;
    if (!same) {
        revision_ = revision;
        marker_ = marker;
        attempts_ = 0;
    }
    state_ = ReloadState::Trying;
    ++attempts_;
    return true;
}

void ReloadAttempts::ended(ReloadOutcome outcome, std::uint64_t now) {
    if (state_ != ReloadState::Trying) return;
    switch (outcome) {
    case ReloadOutcome::Loaded: state_ = ReloadState::Loaded; break;
    case ReloadOutcome::Incompatible: state_ = ReloadState::Incompatible; break;
    case ReloadOutcome::Failed:
        if (attempts_ < kReloadAttempts) {
            state_ = ReloadState::Retrying;
            retryAt_ = now + (kReloadRetryFirstMs << (attempts_ - 1));
        } else {
            state_ = ReloadState::GivenUp;
        }
        break;
    }
}

std::optional<std::uint64_t> ReloadAttempts::retryIn(std::uint64_t now) const {
    if (state_ != ReloadState::Retrying) return std::nullopt;
    return retryAt_ > now ? retryAt_ - now : 0;
}

}  // namespace nexus
