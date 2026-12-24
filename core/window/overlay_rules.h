// When the overlay shows and hides: v1.0.80's rules (src/overlay.h, src/overlay.cpp), apart from the window that
// carries them out (window/overlay.h). No OS and no time: what the window reports comes in as arguments.
//
// The hotkey hides an overlay that is up with the keyboard, and shows it from any other state. Escape hides it. Once a
// shown overlay has had the keyboard, losing it hides it. One that never took the keyboard is hidden by the check after
// its show, rather than stand over other apps. The OS's app switcher, or a listed launcher opening, hides it at once.
//
// Model: core/models/CoreOverlay.tla.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::core::window {

enum class OverlayAct : std::uint8_t { none = 0, show, hide };

class OverlayRules {
public:
    // Hides an overlay that is visible with the keyboard; shows it otherwise.
    OverlayAct hotkey(bool visible, bool active) noexcept;
    OverlayAct escape(bool visible) noexcept;
    // Each frame: a visible overlay with the keyboard is noted as having had it; one that had it and lost it is hidden.
    OverlayAct observe(bool visible, bool active) noexcept;
    // The check after a show: a visible overlay without the keyboard is hidden.
    OverlayAct key_check(bool visible, bool active) noexcept;
    // The person used the OS's app switcher, or a launcher opened over the overlay.
    OverlayAct switched_away(bool visible) noexcept;
    // The overlay has had the keyboard since it was last shown.
    bool keyed() const noexcept { return keyed_; }

private:
    OverlayAct act(OverlayAct a) noexcept;
    bool keyed_ = false;
};

// Whether nexus may take back a keyboard the overlay lost without the person's doing.
bool overlay_may_restore_focus(bool enabled, bool visible, bool keyed, bool yielded) noexcept;
// After a hide: only an overlay that held the keyboard gives it back to the app from before, and not when the hide
// hands off to another program (the browser, the app switcher).
bool overlay_returns_focus(bool had_keyboard, bool hand_off) noexcept;

// macOS: Command and Tab, read while the overlay has the keyboard. The switcher takes Tab, so no event brings it.
bool app_switcher_held(bool command, bool tab) noexcept;

// A window on the screen: the window server's number, its owner's bundle id (empty for none) and its level.
struct ScreenWindow { std::uint32_t id = 0; std::string bundle; int layer = 0; };

// Bundle ids compare without case.
bool launcher_listed(const std::vector<std::string>& listed, std::string_view bundle);

// A listed launcher opening over the overlay. Its panel takes the keyboard without activating its app, so no
// notification comes: what shows it is a window of a listed app, outside the menu bar, that was not on the screen when
// the overlay took the keyboard.
class LauncherWatch {
public:
    void keyed(const std::vector<ScreenWindow>& on_screen, const std::vector<std::string>& listed);
    // True once for each opening.
    bool key_lost(const std::vector<ScreenWindow>& on_screen, const std::vector<std::string>& listed);

private:
    std::vector<std::uint32_t> seen_;
};

}  // namespace nexus::core::window
