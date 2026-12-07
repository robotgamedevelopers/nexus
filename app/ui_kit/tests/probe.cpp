#include "ui_test_harness.h"

int main() {
    nexus::ui_kit::UiNodeArena arena;
    nexus::ui_kit::LockedUiPolicy policy;
    std::string err;
    const uint8_t empty[4] = {0, 0, 0, 0};
    (void)arena.decode_from(empty, sizeof(empty), err);
    (void)policy.is_chord_locked("Ctrl+Shift+Esc");
    const auto look = nexus::ui_kit::compute_cursor_pip_look(
        nexus::ui_kit::CursorPipInputs{false, true, false, false, false});
    return look == nexus::ui_kit::CursorPipLook::Pulse ? 0 : 1;
}
