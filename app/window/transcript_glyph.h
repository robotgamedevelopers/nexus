#pragma once

#include "core/vendor/rescue_font/rescue_font.h"

#include <cstdint>
#include <string_view>

namespace nexus::app::window {

// Consume one Unicode scalar per bitmap cell. Replace a malformed lead byte
// without swallowing a subsequent ASCII character.
inline std::uint32_t take_glyph_scalar(std::string_view& text) noexcept {
    const auto lead = static_cast<unsigned char>(text.front());
    text.remove_prefix(1);
    if (lead < 0x80u) return lead;
    if (lead < 0xC2u || lead > 0xF4u) return 0xFFFDu;
    const unsigned tails = lead < 0xE0u ? 1u : lead < 0xF0u ? 2u : 3u;
    if (text.size() < tails) return 0xFFFDu;
    std::uint32_t scalar = lead & (0x3Fu >> tails);
    for (unsigned i = 0; i < tails; ++i) {
        const auto next = static_cast<unsigned char>(text[i]);
        if ((next & 0xC0u) != 0x80u) return 0xFFFDu;
        scalar = (scalar << 6u) | (next & 0x3Fu);
    }
    if ((tails == 2u && scalar < 0x800u) || (tails == 3u && scalar < 0x10000u) ||
        (scalar >= 0xD800u && scalar <= 0xDFFFu) || scalar > 0x10FFFFu) return 0xFFFDu;
    text.remove_prefix(tails);
    return scalar;
}

// Supplement the bundled fixed-cell face with the v1 inline math symbols
// outside its Latin-1 and arrow ranges.
inline const std::uint8_t* transcript_glyph_8x16(std::uint32_t scalar) noexcept {
    static constexpr std::uint8_t both_arrows[16] = {0, 0, 0, 0, 0, 0x24, 0x42, 0xff, 0x42, 0x24};
    static constexpr std::uint8_t implies[16] = {0, 0, 0, 0, 0x08, 0x04, 0xfe, 0x01, 0xfe, 0x04, 0x08};
    static constexpr std::uint8_t not_equal[16] = {0, 0, 0, 0x04, 0x08, 0x08, 0x7e, 0x10, 0x7e, 0x20, 0x20, 0x40};
    static constexpr std::uint8_t approximately[16] = {0, 0, 0, 0, 0, 0x00, 0x32, 0x4c, 0x00, 0x32, 0x4c};
    static constexpr std::uint8_t less_equal[16] = {0, 0, 0, 0x02, 0x0c, 0x30, 0x40, 0x30, 0x0c, 0x02, 0, 0x7e};
    static constexpr std::uint8_t greater_equal[16] = {0, 0, 0, 0x40, 0x30, 0x0c, 0x02, 0x0c, 0x30, 0x40, 0, 0x7e};
    static constexpr std::uint8_t infinity[16] = {0, 0, 0, 0, 0, 0, 0x66, 0x99, 0x89, 0x99, 0x66};
    switch (scalar) {
        case 0x2194: return both_arrows;
        case 0x21d2: return implies;
        case 0x221e: return infinity;
        case 0x2248: return approximately;
        case 0x2260: return not_equal;
        case 0x2264: return less_equal;
        case 0x2265: return greater_equal;
        default: return nexus_rescue_glyph_8x16(scalar);
    }
}

}  // namespace nexus::app::window
