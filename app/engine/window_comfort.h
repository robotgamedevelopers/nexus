// What the system says of moving pictures (v1.0.80: Prax's application backends and src/main.cpp savingPower): the
// person's Reduce Motion, and whether the machine saves power, on its battery or in its low power mode, and how
// scroll bars show. As in v1, macOS
// and Windows say; Linux says neither.
#pragma once

#include <optional>

namespace nexus::app::engine {

struct WindowComfort {
    bool reduced_motion = false;
    bool saving_power = false;
    // Whether scroll bars lie over the content and show while it scrolls, or stand beside it; none where the system says
    // nothing of them, which leaves Prax's own (v1.0.80 on Linux).
    std::optional<bool> overlay_scrollbars = std::nullopt;
};

// Asks the system now. The window role alone gives it to its engine (engine/engine_entry.cpp).
WindowComfort system_window_comfort();

}  // namespace nexus::app::engine
