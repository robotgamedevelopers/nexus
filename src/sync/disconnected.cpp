#include "sync/disconnected.h"

namespace nexus::sync {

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
            if (graceOver(now)) state_ = NoticeState::Shown;
            break;
        case NoticeState::Shown:
            break;
    }
}

bool DisconnectNotice::graceOver(std::uint64_t now) const {
    return state_ == NoticeState::Grace && now >= since_ && now - since_ >= kDisconnectedGraceMs;
}

} // namespace nexus::sync
