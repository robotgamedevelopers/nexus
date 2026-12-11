#pragma once
// Pure, platform-independent Win32 virtual-key -> keysym mapper and UTF-16 -> UTF-8 decoder (core.md M11).
// Compiled and unit-tested on Linux, macOS, and Windows.

#include <cstdint>

#include "interface/interface.h"

namespace nexus::core::window {

namespace win32_vk {
inline constexpr std::uint32_t kBack   = 0x08u;
inline constexpr std::uint32_t kTab    = 0x09u;
inline constexpr std::uint32_t kReturn = 0x0Du;
inline constexpr std::uint32_t kEscape = 0x1Bu;
inline constexpr std::uint32_t kPrior  = 0x21u;
inline constexpr std::uint32_t kNext   = 0x22u;
inline constexpr std::uint32_t kEnd    = 0x23u;
inline constexpr std::uint32_t kHome   = 0x24u;
inline constexpr std::uint32_t kLeft   = 0x25u;
inline constexpr std::uint32_t kUp     = 0x26u;
inline constexpr std::uint32_t kRight  = 0x27u;
inline constexpr std::uint32_t kDown   = 0x28u;
inline constexpr std::uint32_t kInsert = 0x2Du;
inline constexpr std::uint32_t kDelete = 0x2Eu;
inline constexpr std::uint32_t kF1     = 0x70u;
inline constexpr std::uint32_t kF12    = 0x7Bu;
inline constexpr std::uint32_t kF16    = 0x7Fu;
inline constexpr std::uint32_t kF24    = 0x87u;
}  // namespace win32_vk

inline std::uint32_t win32_vk_to_keysym(std::uint32_t vk, std::uint32_t modifiers) noexcept {
    switch (vk) {
        case win32_vk::kReturn: return 0xFF0Du;
        case win32_vk::kTab:    return 0xFF09u;
        case win32_vk::kBack:   return 0xFF08u;
        // Keep ASCII 27 for Escape so the default rescue chord (Ctrl+Alt+Shift+Esc, key_sym == 27) matches.
        case win32_vk::kEscape: return 27u;
        case win32_vk::kLeft:   return 0xFF51u;
        case win32_vk::kUp:     return 0xFF52u;
        case win32_vk::kRight:  return 0xFF53u;
        case win32_vk::kDown:   return 0xFF54u;
        case win32_vk::kHome:   return 0xFF50u;
        case win32_vk::kEnd:    return 0xFF57u;
        case win32_vk::kPrior:  return 0xFF55u;
        case win32_vk::kNext:   return 0xFF56u;
        case win32_vk::kInsert: return 0xFF63u;
        case win32_vk::kDelete: return 0xFFFFu;
        default:
            // Map F1..F24 (0x70..0x87) to X11 XK_F1..XK_F24 (0xFFBE..0xFFD5) so VK_F16 (0x7F) never collides with DEL.
            if (vk >= win32_vk::kF1 && vk <= win32_vk::kF24) {
                return 0xFFBEu + (vk - win32_vk::kF1);
            }
            if (vk >= static_cast<std::uint32_t>('A') && vk <= static_cast<std::uint32_t>('Z')) {
                return ((modifiers & interface::mod::shift) != 0u)
                           ? vk
                           : (vk + static_cast<std::uint32_t>('a' - 'A'));
            }
            return vk;
    }
}

struct Win32Utf16Decoder {
    std::uint16_t pending_high = 0u;

    void reset() noexcept { pending_high = 0u; }

    // Feed one WM_CHAR UTF-16 code unit; returns 0 (nothing emitted) or 1..4 UTF-8 bytes written to `out`.
    std::uint8_t feed(std::uint32_t code_unit, char out[4]) noexcept {
        if (code_unit > 0xFFFFu) {
            pending_high = 0u;
            return 0u;
        }
        if (code_unit >= 0xD800u && code_unit <= 0xDBFFu) {
            pending_high = static_cast<std::uint16_t>(code_unit);
            return 0u;
        }
        if (code_unit >= 0xDC00u && code_unit <= 0xDFFFu) {
            if (pending_high == 0u) return 0u;
            const std::uint32_t hi = static_cast<std::uint32_t>(pending_high) - 0xD800u;
            const std::uint32_t lo = code_unit - 0xDC00u;
            pending_high = 0u;
            const std::uint32_t cp = 0x10000u + ((hi << 10) | lo);
            out[0] = static_cast<char>(0xF0u | (cp >> 18));
            out[1] = static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu));
            out[2] = static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu));
            out[3] = static_cast<char>(0x80u | (cp & 0x3Fu));
            return 4u;
        }
        pending_high = 0u;
        if (code_unit < 0x20u || code_unit == 0x7Fu) return 0u;
        if (code_unit < 0x80u) {
            out[0] = static_cast<char>(code_unit);
            return 1u;
        }
        if (code_unit < 0x800u) {
            out[0] = static_cast<char>(0xC0u | (code_unit >> 6));
            out[1] = static_cast<char>(0x80u | (code_unit & 0x3Fu));
            return 2u;
        }
        out[0] = static_cast<char>(0xE0u | (code_unit >> 12));
        out[1] = static_cast<char>(0x80u | ((code_unit >> 6) & 0x3Fu));
        out[2] = static_cast<char>(0x80u | (code_unit & 0x3Fu));
        return 3u;
    }
};

}  // namespace nexus::core::window
