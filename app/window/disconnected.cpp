#include "disconnected.h"

namespace nexus::app::window {

// models/Disconnected.tla NextNotice.
void DisconnectNotice::observe(bool lost, std::uint64_t now) {
    if (!lost) {
        state_ = NoticeState::Live;
        return;
    }
    switch (state_) {
        case NoticeState::Live:
            state_ = NoticeState::Grace;
            since_ = now;
            break;
        case NoticeState::Grace:
            if (grace_over(now)) state_ = NoticeState::Shown;
            break;
        case NoticeState::Shown:
            break;
    }
}

bool DisconnectNotice::grace_over(std::uint64_t now) const {
    return state_ == NoticeState::Grace && now >= since_ && now - since_ >= kDisconnectedGraceMs;
}

} // namespace nexus::app::window
