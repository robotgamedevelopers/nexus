#include "toggle_frame.h"

namespace nexus {

ToggleCarry toggleCarry(TogglePhase phase, ToggleLook look, bool animates) {
    // A frame at alpha 0 shows nothing at any scale: it is laid out whole, as the next frame's queries read it.
    constexpr ToggleLook kUnseen{0, 1};
    if (phase == TogglePhase::Veiled) return {0, animates ? kUnseen : ToggleLook{1, 1}};
    if (!(look.alpha > 0)) return {0, kUnseen};
    return {1, look};
}

} // namespace nexus
