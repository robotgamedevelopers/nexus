#pragma once

#include <cstdint>

namespace nexus::core::window {

class Win32Utf16Decoder {
public:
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

private:
    std::uint16_t pending_high = 0u;
};

}  // namespace nexus::core::window
