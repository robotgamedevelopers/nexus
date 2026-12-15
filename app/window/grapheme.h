#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string_view>

namespace nexus::app::window::draft_edit::grapheme {

// Unicode extended grapheme clusters, UAX #29 default rules. Offsets are UTF-8 bytes.
enum class Break { Other, CR, LF, Control, Extend, ZWJ, Regional, Prepend, Spacing,
                   L, V, T, LV, LVT };
enum class Indic { None, Consonant, Extend, Linker };

struct Range {
    std::uint32_t first, last;
    std::uint8_t value;
};

inline constexpr Range ranges[] = {
#include "grapheme_data.inc"
};

struct Properties {
    Break type;
    bool pictograph;
    Indic indic;
};

inline Properties properties(std::uint32_t cp) noexcept {
    if (cp < 0x80) {
        const Break type = cp == '\r' ? Break::CR : cp == '\n' ? Break::LF
                           : cp < 0x20 || cp == 0x7f ? Break::Control : Break::Other;
        return {type, false, Indic::None};
    }
    if (cp >= 0xac00 && cp <= 0xd7a3) {
        return {(cp - 0xac00) % 28 == 0 ? Break::LV : Break::LVT, false, Indic::None};
    }
    const auto* range = std::lower_bound(std::begin(ranges), std::end(ranges), cp,
                                         [](Range entry, std::uint32_t value) {
                                             return entry.last < value;
                                         });
    if (range == std::end(ranges) || range->first > cp) return {};
    return {static_cast<Break>(range->value & 0xf), (range->value & 0x10) != 0,
            static_cast<Indic>(range->value >> 5)};
}

struct Scalar {
    Properties prop;
    std::size_t end;
    std::uint32_t codepoint;
};

inline Scalar decode(std::string_view text, std::size_t at) noexcept {
    const auto lead = static_cast<unsigned char>(text[at]);
    if (lead < 0x80) return {properties(lead), at + 1, lead};
    const Scalar invalid{{Break::Control, false, Indic::None}, at + 1, 0xfffd};
    if (lead < 0xc2 || lead > 0xf4) return invalid;
    const std::size_t width = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    if (width > text.size() - at) return invalid;
    std::uint32_t cp = lead & (0x7fu >> width);
    for (std::size_t i = 1; i < width; ++i) {
        const auto byte = static_cast<unsigned char>(text[at + i]);
        if ((byte & 0xc0u) != 0x80u) return invalid;
        cp = (cp << 6) | (byte & 0x3fu);
    }
    if ((width == 3 && cp < 0x800) || (width == 4 && cp < 0x10000) ||
        (cp >= 0xd800 && cp <= 0xdfff) || cp > 0x10ffff) return invalid;
    return {properties(cp), at + width, cp};
}

inline bool control(Break type) noexcept {
    return type == Break::CR || type == Break::LF || type == Break::Control;
}

struct Cluster {
    Properties previous{};
    bool pictograph_before_extends = false;
    bool pictograph_before_zwj = false;
    bool indic_consonant = false;
    bool indic_linker = false;
    bool odd_regional_count = false;

    void append(Properties current) noexcept {
        pictograph_before_zwj = current.type == Break::ZWJ && pictograph_before_extends;
        if (current.type != Break::Extend || current.pictograph) {
            pictograph_before_extends = current.pictograph;
        }
        if (current.indic == Indic::Linker) {
            indic_linker = indic_consonant;
        } else if (current.indic != Indic::Extend) {
            indic_consonant = current.indic == Indic::Consonant;
            indic_linker = false;
        }
        odd_regional_count = current.type == Break::Regional && !odd_regional_count;
        previous = current;
    }

    bool joins(Properties current) const noexcept {
        const Break a = previous.type;
        const Break b = current.type;
        if (a == Break::CR && b == Break::LF) return true;
        if (control(a) || control(b)) return false;
        if (a == Break::L && (b == Break::L || b == Break::V || b == Break::LV || b == Break::LVT)) return true;
        if ((a == Break::LV || a == Break::V) && (b == Break::V || b == Break::T)) return true;
        if ((a == Break::LVT || a == Break::T) && b == Break::T) return true;
        if (b == Break::Extend || b == Break::ZWJ || b == Break::Spacing || a == Break::Prepend) return true;
        if (current.indic == Indic::Consonant && indic_linker) return true;
        if (current.pictograph && pictograph_before_zwj) return true;
        return b == Break::Regional && odd_regional_count;
    }
};

inline std::size_t after_cluster(std::string_view text, std::size_t start) noexcept {
    if (start >= text.size()) return text.size();
    Scalar current = decode(text, start);
    Cluster cluster;
    cluster.append(current.prop);
    while (current.end < text.size()) {
        const Scalar next = decode(text, current.end);
        if (!cluster.joins(next.prop)) break;
        cluster.append(next.prop);
        current = next;
    }
    return current.end;
}

// Find the start of the scalar ending at a known byte boundary. Invalid
// bytes are individual scalars and never hide a valid UTF-8 prefix.
inline std::size_t previous_scalar(std::string_view text, std::size_t end) noexcept {
    const std::size_t last = end - 1;
    std::size_t at = last;
    while (at > 0 && last - at < 3 &&
           (static_cast<unsigned char>(text[at]) & 0xc0u) == 0x80u) --at;
    return decode(text, at).end == end ? at : last;
}

inline bool context_free_break(Properties left, Properties right) noexcept {
    if (right.type == Break::Regional && left.type == Break::Regional) return false;
    if (right.pictograph && left.type == Break::ZWJ) return false;
    if (right.indic == Indic::Consonant &&
        (left.indic == Indic::Extend || left.indic == Indic::Linker)) return false;
    Cluster pair;
    pair.append(left);
    return !pair.joins(right);
}

inline std::size_t floor(std::string_view text, std::size_t offset) noexcept {
    if (offset >= text.size()) return text.size();
    if (offset > 0 && static_cast<unsigned char>(text[offset - 1]) < 0x80 &&
        static_cast<unsigned char>(text[offset]) < 0x80 &&
        (text[offset - 1] != '\r' || text[offset] != '\n')) return offset;
    // Recover the containing scalar if the offset lands in a UTF-8 sequence.
    std::size_t at = offset;
    while (at > 0 && offset - at < 3 &&
           (static_cast<unsigned char>(text[at]) & 0xc0u) == 0x80u) --at;
    if (decode(text, at).end <= offset) at = offset;

    // Restart at the nearest break which is independent of earlier context.
    // Ordinary Latin and CJK text do not need a scan back to the draft start.
    Properties right = decode(text, at).prop;
    while (at > 0) {
        const std::size_t left_at = previous_scalar(text, at);
        const Properties left = decode(text, left_at).prop;
        if (context_free_break(left, right)) break;
        at = left_at;
        right = left;
    }
    while (at < offset) {
        const std::size_t next = after_cluster(text, at);
        if (next > offset) break;
        at = next;
    }
    return at;
}

}  // namespace nexus::app::window::draft_edit::grapheme
