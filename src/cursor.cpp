#include "cursor.h"

namespace nexus {

CursorLook cursorLook(CursorState state) {
    switch (state) {
        case CursorState::Busy:
        case CursorState::Working: return CursorLook::Pulse;
        case CursorState::Idle: return CursorLook::Grey;
        case CursorState::Down: return CursorLook::Red;
        case CursorState::Lost: return CursorLook::Outline;
        // Out of credits, checking: no cursor; the bubble is the one status (Glenn, 2026-11-30: "No cursor is fine.").
        case CursorState::CreditsCheck: return CursorLook::None;
        case CursorState::None: break;
    }
    return CursorLook::None;
}

} // namespace nexus
