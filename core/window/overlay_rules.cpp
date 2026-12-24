// nexus core, layer 8: the overlay's rules, carried from v1.0.80 src/overlay.cpp.
#include "window/overlay_rules.h"

#include <algorithm>

namespace nexus::core::window {

// Each show and each hide starts the overlay's keyboard history again.
OverlayAct OverlayRules::act(OverlayAct a) noexcept {
    if (a != OverlayAct::none) keyed_ = false;
    return a;
}

OverlayAct OverlayRules::hotkey(bool visible, bool active) noexcept {
    return act(visible && active ? OverlayAct::hide : OverlayAct::show);
}

OverlayAct OverlayRules::escape(bool visible) noexcept { return act(visible ? OverlayAct::hide : OverlayAct::none); }

OverlayAct OverlayRules::observe(bool visible, bool active) noexcept {
    if (!visible || active) {
        keyed_ = visible;
        return OverlayAct::none;
    }
    return act(keyed_ ? OverlayAct::hide : OverlayAct::none);
}

OverlayAct OverlayRules::key_check(bool visible, bool active) noexcept {
    if (visible && active) {
        keyed_ = true;
        return OverlayAct::none;
    }
    return act(visible ? OverlayAct::hide : OverlayAct::none);
}

OverlayAct OverlayRules::switched_away(bool visible) noexcept {
    return act(visible ? OverlayAct::hide : OverlayAct::none);
}

bool overlay_may_restore_focus(bool enabled, bool visible, bool keyed, bool yielded) noexcept {
    return enabled && visible && keyed && !yielded;
}

bool overlay_returns_focus(bool had_keyboard, bool hand_off) noexcept { return had_keyboard && !hand_off; }

bool app_switcher_held(bool command, bool tab) noexcept { return command && tab; }

bool launcher_listed(const std::vector<std::string>& listed, std::string_view bundle) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
    const auto same = [&](const std::string& each) {
        return each.size() == bundle.size() &&
               std::equal(each.begin(), each.end(), bundle.begin(), [&](char a, char b) { return lower(a) == lower(b); });
    };
    return !bundle.empty() && std::any_of(listed.begin(), listed.end(), same);
}

void LauncherWatch::keyed(const std::vector<ScreenWindow>& on_screen, const std::vector<std::string>& listed) {
    seen_.clear();
    for (const auto& w : on_screen)
        if (launcher_listed(listed, w.bundle)) seen_.push_back(w.id);
}

bool LauncherWatch::key_lost(const std::vector<ScreenWindow>& on_screen, const std::vector<std::string>& listed) {
    bool opened = false;
    for (const auto& w : on_screen) {
        // The menu bar's levels (kCGMainMenuWindowLevel, kCGStatusWindowLevel): a status item stands there always.
        const bool in_menu_bar = w.layer == 24 || w.layer == 25;
        if (in_menu_bar || !launcher_listed(listed, w.bundle)) continue;
        if (std::find(seen_.begin(), seen_.end(), w.id) != seen_.end()) continue;
        seen_.push_back(w.id);
        opened = true;
    }
    return opened;
}

}  // namespace nexus::core::window
