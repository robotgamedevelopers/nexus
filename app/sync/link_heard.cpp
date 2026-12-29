#include "link_heard.h"

#include <algorithm>

namespace nexus::app::sync {

// models/AppLinkHeard.tla Frame.
bool LinkHeard::observe(bool ready, std::uint64_t arrivals, std::uint64_t now_ms) {
    const std::uint64_t gap = now_ms > last_frame_ms_ ? now_ms - last_frame_ms_ : 0;
    last_frame_ms_ = now_ms;
    if (!ready || !known_ || arrivals != arrivals_) {
        known_ = ready;
        arrivals_ = arrivals;
        silent_ms_ = 0;
        asked_ = false;
        return false;
    }
    silent_ms_ += std::min(gap, kFrameGapMs);
    if (asked_ || silent_ms_ < kAskHeardMs) return false;
    asked_ = true;
    silent_ms_ = kAskHeardMs;   // the answer's time starts with the question
    return true;
}

LinkHeard::Reading LinkHeard::read(const std::optional<ChannelTransport::Standing>& standing, bool ready,
                                   std::uint64_t arrivals, std::uint64_t now_ms) {
    if (standing) {
        const auto phase = standing->connected && ready ? LinkPhase::Connected
                           : !standing->problem.empty() ? LinkPhase::Failed
                                                        : LinkPhase::Connecting;
        return {phase, standing->heard_ms_ago, false};
    }
    const bool ask = observe(ready, arrivals, now_ms);
    return {ready ? LinkPhase::Connected : LinkPhase::Connecting, silent_ms_, ask};
}

}  // namespace nexus::app::sync
