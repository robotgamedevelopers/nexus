#include "notice_tray.h"

#include <algorithm>
#include <utility>

namespace nexus {

NoticeTray::Change NoticeTray::post(std::uint64_t session) {
    Change c;
    if (session == 0) return c;
    outstanding_.erase(std::remove(outstanding_.begin(), outstanding_.end(), session), outstanding_.end());
    outstanding_.push_back(session);
    c.addIcon = !icon_;
    icon_ = true;
    c.showBalloon = true;
    c.session = session;
    balloon_ = session;
    return c;
}

NoticeTray::Change NoticeTray::withdraw(std::uint64_t session) {
    Change c;
    const auto at = std::find(outstanding_.begin(), outstanding_.end(), session);
    if (session == 0 || at == outstanding_.end()) return c;
    outstanding_.erase(at);
    c.session = session;
    if (balloon_ == session && !faultKeepBalloon) {
        c.clearBalloon = true;
        balloon_ = 0;
    }
    if (outstanding_.empty() && icon_ && !faultKeepIcon) {
        c.removeIcon = true;
        icon_ = false;
        balloon_ = 0;   // the icon takes its balloon with it
    }
    return c;
}

std::uint64_t NoticeTray::balloonClicked() {
    return std::exchange(balloon_, 0);
}

std::uint64_t NoticeTray::iconClicked() const {
    return outstanding_.empty() ? 0 : outstanding_.back();
}

} // namespace nexus
