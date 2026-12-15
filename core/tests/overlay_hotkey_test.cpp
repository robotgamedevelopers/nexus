#include "window/overlay_hotkey.h"

#include <cstdio>

int main() {
    using nexus::core::window::OverlayHotkeyPress;
    using nexus::core::window::overlay_hotkey_hides;
    OverlayHotkeyPress press;
    if (press.update(false) || !press.update(true) || press.update(true) ||
        press.update(false) || !press.update(true)) {
        std::fputs("overlay hotkey must toggle once per press, then rearm on release\n", stderr);
        return 1;
    }
    if (overlay_hotkey_hides(false, false) || overlay_hotkey_hides(false, true) ||
        overlay_hotkey_hides(true, false) || !overlay_hotkey_hides(true, true)) {
        std::fputs("overlay hotkey must hide only a visible active overlay\n", stderr);
        return 1;
    }
    return 0;
}
