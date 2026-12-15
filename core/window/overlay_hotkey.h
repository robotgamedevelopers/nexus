#pragma once

namespace nexus::core::window {

// Carbon reports transitions, with repeated press events possible while held.
class OverlayHotkeyPress {
public:
    bool update(bool pressed) noexcept {
        const bool first_press = pressed && !held_;
        held_ = pressed;
        return first_press;
    }

private:
    bool held_ = false;
};

inline bool overlay_hotkey_hides(bool visible, bool active) noexcept {
    return visible && active;
}

}  // namespace nexus::core::window
