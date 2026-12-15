#pragma once

#include "interface/interface.h"

#include <string_view>

namespace nexus::core::window {

enum class ClipboardCommand { none, copy, cut };

inline ClipboardCommand clipboard_command(std::uint32_t modifiers, std::uint32_t symbol) noexcept {
    if ((modifiers & ~interface::mod::caps_lock) != interface::mod::super) return ClipboardCommand::none;
    if (symbol == 'c' || symbol == 'C') return ClipboardCommand::copy;
    if (symbol == 'x' || symbol == 'X') return ClipboardCommand::cut;
    return ClipboardCommand::none;
}

#if defined(__APPLE__)
bool write_native_clipboard_text(std::string_view text);
#endif

}  // namespace nexus::core::window
