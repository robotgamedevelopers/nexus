#include "overlay.h"

#include <algorithm>

namespace nexus {

// Each show and each hide starts the overlay's keyboard history again.
OverlayAct OverlayRules::act(OverlayAct a) {
    if (a != OverlayAct::None)
        keyed_ = false;
    return a;
}

OverlayAct OverlayRules::hotkey(bool visible, bool active) {
    return act(visible && active ? OverlayAct::Hide : OverlayAct::Show);
}

OverlayAct OverlayRules::escape(bool visible) {
    return act(visible ? OverlayAct::Hide : OverlayAct::None);
}

OverlayAct OverlayRules::observe(bool visible, bool active) {
    if (!visible) {
        keyed_ = false;
        return OverlayAct::None;
    }
    if (active) {
        keyed_ = true;
        return OverlayAct::None;
    }
    return act(keyed_ ? OverlayAct::Hide : OverlayAct::None);
}

OverlayAct OverlayRules::keyCheck(bool visible, bool active) {
    if (visible && active) {
        keyed_ = true;
        return OverlayAct::None;
    }
    return act(visible ? OverlayAct::Hide : OverlayAct::None);
}

OverlayAct OverlayRules::switchedAway(bool visible) {
    return act(visible ? OverlayAct::Hide : OverlayAct::None);
}

bool appSwitcherHeld(SwitcherOs os, HeldKeys held) {
    switch (os) {
    case SwitcherOs::Mac: return held.command && held.tab;
    case SwitcherOs::Windows:
    case SwitcherOs::Linux: return held.alt || held.super;
    }
    return false;
}

bool SwitchOnLoss::frame(bool visible, bool active, SwitcherOs os) {
    const bool switched = had_ && visible && !active && appSwitcherHeld(os, held_);
    had_ = visible && active;
    // Keys from before a loss are stale once it is seen: the compositor sends no release to a window without the
    // keyboard, and sends the modifiers afresh when it gives the keyboard back.
    if (!active) held_ = {};
    return switched;
}

bool overlayMayRestoreFocus(bool enabled, bool visible, bool keyed, bool yielded) {
    return enabled && visible && keyed && !yielded;
}

bool overlayReturnsFocus(bool hadKeyboard, bool handOff) {
    return hadKeyboard && !handOff;
}

void OverlayFocusOwner::otherActivated(std::uintptr_t window, bool overlayShown) {
    if (window == 0) return;
    lastOther_ = window;
    if (overlayShown) owner_ = window;
}

void OverlayFocusOwner::shown(std::uintptr_t front) {
    if (front != 0) owner_ = front;
    else if (owner_ == 0) owner_ = lastOther_;
}

std::uintptr_t OverlayFocusOwner::hidden(bool giveBack, std::uintptr_t front,
        const std::function<bool(std::uintptr_t)>& alive) {
    std::uintptr_t to = owner_;
    owner_ = 0;
    if (!giveBack) return 0;
    for (const std::uintptr_t each : {to, front, lastOther_}) {
        if (each != 0 && alive(each)) return each;
    }
    return 0;
}

bool launcherListed(const std::vector<std::string>& listed, std::string_view bundle) {
    // Bundle ids compare without case (Apple's rule for CFBundleIdentifier).
    auto same = [bundle](const std::string& each) {
        if (each.size() != bundle.size()) return false;
        for (std::size_t n = 0; n < each.size(); ++n) {
            const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; };
            if (lower(each[n]) != lower(bundle[n])) return false;
        }
        return true;
    };
    return !bundle.empty() && std::any_of(listed.begin(), listed.end(), same);
}

namespace {
// The menu bar's levels (kCGMainMenuWindowLevel, kCGStatusWindowLevel): a launcher's status item stands there always.
bool inMenuBar(int layer) { return layer == 24 || layer == 25; }
} // namespace

void LauncherWatch::keyed(const std::vector<ScreenWindow>& onScreen, const std::vector<std::string>& listed) {
    seen_.clear();
    for (const auto& w : onScreen)
        if (launcherListed(listed, w.bundle)) seen_.push_back(w.id);
}

bool LauncherWatch::keyLost(const std::vector<ScreenWindow>& onScreen, const std::vector<std::string>& listed) {
    bool opened = false;
    for (const auto& w : onScreen) {
        if (!launcherListed(listed, w.bundle) || inMenuBar(w.layer)) continue;
        if (std::find(seen_.begin(), seen_.end(), w.id) != seen_.end()) continue;
        seen_.push_back(w.id);
        opened = true;
    }
    return opened;
}

bool overlayCloseFailed(bool opened, bool stopping) {
    return !opened && !stopping;
}

} // namespace nexus
