#include "link_heard.h"

#include <algorithm>

namespace nexus::app::sync {

namespace {
std::uint64_t since(std::uint64_t then, std::uint64_t now) { return now > then ? now - then : 0; }
}  // namespace

bool LinkHeard::observe(bool ready, std::uint64_t arrivals, std::uint64_t now_ms) {
    if (!ready || !known_ || arrivals != arrivals_) {
        known_ = ready;
        arrivals_ = arrivals;
        heard_at_ = now_ms;
        asked_at_.reset();
        return false;
    }
    if (asked_at_ || since(heard_at_, now_ms) < kAskHeardMs) return false;
    asked_at_ = now_ms;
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
    return {ready ? LinkPhase::Connected : LinkPhase::Connecting, heard_ms_ago(now_ms), ask};
}

std::uint64_t LinkHeard::heard_ms_ago(std::uint64_t now_ms) const {
    if (!known_) return 0;
    return asked_at_ ? kAskHeardMs + since(*asked_at_, now_ms) : std::min(since(heard_at_, now_ms), kAskHeardMs);
}

}  // namespace nexus::app::sync
