#include "cursor.h"

namespace nexus {

CursorLook cursorLook(CursorState state) {
    switch (state) {
        case CursorState::Busy:
        case CursorState::Working: return CursorLook::Pulse;
        case CursorState::Idle: return CursorLook::Grey;
        case CursorState::Down:
        case CursorState::OutOfCredits: return CursorLook::Red;
        case CursorState::Lost: return CursorLook::Outline;
        case CursorState::None: break;
    }
    return CursorLook::None;
}

} // namespace nexus
