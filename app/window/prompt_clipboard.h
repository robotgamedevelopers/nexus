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

inline bool handle_window_clipboard_key(WindowShell& shell, const core::interface::Input& input, double now_sec) {
    if (handle_prompt_clipboard_key(shell, input, now_sec)) return true;
#if defined(__APPLE__)
    using core::window::ClipboardCommand;
    return input.kind == core::interface::InputKind::key_down && !input.repeated && !input.composing &&
           core::window::clipboard_command(input.modifiers, input.key_sym) == ClipboardCommand::copy &&
           shell.transfer_transcript_selection(now_sec, core::window::write_native_clipboard_text);
#else
    return false;
#endif
}

}  // namespace nexus::app::window
