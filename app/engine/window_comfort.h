// What the system says of moving pictures (v1.0.80: Prax's application backends and src/main.cpp savingPower): the
// person's Reduce Motion, and whether the machine saves power, on its battery or in its low power mode, and how
// scroll bars show. As in v1, macOS
// and Windows say; Linux says neither.
#pragma once

namespace nexus::app::engine {

struct WindowComfort {
    bool reduced_motion = false;
    bool saving_power = false;
    bool overlay_scrollbars = false;    // scroll bars lie over the content and show while it scrolls
};

// Asks the system now. The window role alone gives it to its engine (engine/engine_entry.cpp).
WindowComfort system_window_comfort();

}  // namespace nexus::app::engine
