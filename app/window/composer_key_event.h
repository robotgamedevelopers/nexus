#pragma once

#include "../../core/interface/interface.h"
#include "widget_renderer.h"

namespace nexus::app::window {

inline KeyEvent window_key_event(const core::interface::Input& input) noexcept {
    using core::interface::mod::alt;
    using core::interface::mod::control;
    using core::interface::mod::shift;
    using core::interface::mod::super;
    KeyEvent key{};
    key.repeated = input.repeated;
#if !defined(__APPLE__)
    key.mac_mode = false;
#endif
    key.shift = (input.modifiers & shift) != 0;
    key.ctrl = (input.modifiers & control) != 0;
    key.alt = (input.modifiers & alt) != 0;
    key.super_or_cmd = (input.modifiers & super) != 0;
    switch (input.key_sym) {
    case 8:
    case 127: key.key = KeyCode::Backspace; break;
    case 9: key.key = KeyCode::Tab; break;
    case 10:
    case 13: key.key = KeyCode::Enter; break;
    case 27: key.key = KeyCode::Escape; break;
    case 32: key.key = KeyCode::Space; break;
    case 'a': case 'A': key.key = KeyCode::CharA; break;
    case 'f': case 'F': key.key = KeyCode::CharF; break;
    case 'g': case 'G': key.key = KeyCode::CharG; break;
    case 'h': case 'H': key.key = KeyCode::CharH; break;
    case 'k': case 'K': key.key = KeyCode::CharK; break;
    case 'n': case 'N': key.key = KeyCode::CharN; break;
    case 't': case 'T': key.key = KeyCode::CharT; break;
    case 'w': case 'W': key.key = KeyCode::CharW; break;
#if defined(_WIN32)
    case 0x26: key.key = KeyCode::Up; break;
    case 0x28: key.key = KeyCode::Down; break;
    case 0x25: key.key = KeyCode::Left; break;
    case 0x27: key.key = KeyCode::Right; break;
    case 0x24: key.key = KeyCode::Home; break;
    case 0x23: key.key = KeyCode::End; break;
    case 0x2e: key.key = KeyCode::ForwardDelete; break;
#elif defined(__APPLE__)
    case 0xf700: key.key = KeyCode::Up; break;
    case 0xf701: key.key = KeyCode::Down; break;
    case 0xf702: key.key = KeyCode::Left; break;
    case 0xf703: key.key = KeyCode::Right; break;
    case 0xf729: key.key = KeyCode::Home; break;
    case 0xf72b: key.key = KeyCode::End; break;
    case 0xf728: key.key = KeyCode::ForwardDelete; break;
#else
    case 0xff51: key.key = KeyCode::Left; break;
    case 0xff52: key.key = KeyCode::Up; break;
    case 0xff53: key.key = KeyCode::Right; break;
    case 0xff54: key.key = KeyCode::Down; break;
    case 0xff50: key.key = KeyCode::Home; break;
    case 0xff57: key.key = KeyCode::End; break;
    case 0xffff: key.key = KeyCode::ForwardDelete; break;
#endif
    default: break;
    }
    return key;
}

}  // namespace nexus::app::window
