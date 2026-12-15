#pragma once

#include "app/window/window_shell.h"
#include "core/window/clipboard_shortcut.h"

namespace nexus::app::window {

inline bool handle_prompt_clipboard_key(WindowShell& shell, const core::interface::Input& input, double now_sec) {
#if defined(__APPLE__)
    using core::window::ClipboardCommand;
    const ClipboardCommand command = core::window::clipboard_command(input.modifiers, input.key_sym);
    if (input.kind != core::interface::InputKind::key_down || command == ClipboardCommand::none ||
        shell.focused_composer_session() == 0) return false;
    if (!input.repeated && !input.composing) {
        (void)shell.transfer_prompt_selection(command == ClipboardCommand::cut, now_sec,
                                              core::window::write_native_clipboard_text);
    }
    return true;
#else
    (void)shell;
    (void)input;
    (void)now_sec;
    return false;
#endif
}

}  // namespace nexus::app::window
