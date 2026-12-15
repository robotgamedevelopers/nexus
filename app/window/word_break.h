#pragma once

#include "grapheme.h"

namespace nexus::app::window::draft_edit::word_break {

enum class Type {
    Other, Letter, Hebrew, Number, Katakana, Connector, Han, Hiragana, OtherLetter,
    MidLetter, MidNumber, MidBoth, Quote, DoubleQuote, Ignore,
};

struct Range {
    std::uint32_t first;
    std::uint32_t last;
    Type type;
};

inline constexpr Range ranges[] = {
#include "word_break_data.inc"
};

inline Type classify(std::uint32_t cp) noexcept {
    if (cp < 0x80) {
        if ((cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z')) return Type::Letter;
        if (cp >= '0' && cp <= '9') return Type::Number;
        switch (cp) {
        case '_': return Type::Connector;
        case '.': return Type::MidBoth;
        case ',': case ';': return Type::MidNumber;
        case ':': return Type::MidLetter;
        case '\'': return Type::Quote;
        case '"': return Type::DoubleQuote;
        default: return Type::Other;
        }
    }
    const auto* range = std::lower_bound(std::begin(ranges), std::end(ranges), cp,
                                        [](Range entry, std::uint32_t value) {
                                            return entry.last < value;
                                        });
    return range != std::end(ranges) && range->first <= cp ? range->type : Type::Other;
}

inline bool letter(Type type) noexcept {
    return type == Type::Letter || type == Type::Hebrew;
}

inline bool alphanumeric(Type type) noexcept {
    return letter(type) || type == Type::Number;
}

inline bool word(Type type) noexcept {
    return alphanumeric(type) || type == Type::Connector || type == Type::Katakana ||
           type == Type::Han || type == Type::Hiragana || type == Type::OtherLetter;
}

inline bool join(Type a, Type b) noexcept {
    if (!word(a) || !word(b)) return false;
    if (a == Type::OtherLetter || b == Type::OtherLetter) return false;
    if (a == b) return true;
    if (a == Type::Han || a == Type::Hiragana || b == Type::Han || b == Type::Hiragana) return false;
    return (alphanumeric(a) && alphanumeric(b)) || a == Type::Connector || b == Type::Connector;
}

inline bool bridges(Type a, Type middle, Type b) noexcept {
    if (middle == Type::DoubleQuote) return a == Type::Hebrew && b == Type::Hebrew;
    if (middle == Type::MidLetter || middle == Type::MidBoth || middle == Type::Quote) {
        if (letter(a) && letter(b)) return true;
    }
    return a == Type::Number && b == Type::Number &&
           (middle == Type::MidNumber || middle == Type::MidBoth || middle == Type::Quote);
}

struct Step {
    Type type;
    std::size_t boundary;
};

inline Step step(std::string_view text, std::size_t at, bool forward) noexcept {
    if (forward) {
        if (at == text.size()) return {Type::Other, at};
        return {classify(grapheme::decode(text, at).codepoint), grapheme::after_cluster(text, at)};
    }
    if (at == 0) return {Type::Other, at};
    const std::size_t last = grapheme::previous_scalar(text, at);
    if (grapheme::decode(text, last).prop.type == grapheme::Break::Regional) {
        // No flag in the run is a word. Skip the run in one scan so finding
        // successive flag boundaries does not repeatedly count the same prefix.
        std::size_t start = last;
        while (start > 0) {
            const std::size_t previous = grapheme::previous_scalar(text, start);
            if (grapheme::decode(text, previous).prop.type != grapheme::Break::Regional) break;
            start = previous;
        }
        return {Type::Other, grapheme::floor(text, start)};
    }
    const auto start = grapheme::floor(text, at - 1);
    return {classify(grapheme::decode(text, start).codepoint), start};
}

inline Step significant(std::string_view text, std::size_t at, bool forward) noexcept {
    Step out = step(text, at, forward);
    while (out.type == Type::Ignore) out = step(text, out.boundary, forward);
    return out;
}

inline std::size_t destination(std::string_view text, std::size_t at, bool forward) noexcept {
    Step current = significant(text, at, forward);
    while (!word(current.type)) {
        if (current.boundary == at) return at;
        at = current.boundary;
        current = significant(text, at, forward);
    }

    for (;;) {
        Step next = step(text, current.boundary, forward);
        while (next.type == Type::Ignore) {
            if (forward) current.boundary = next.boundary;
            next = step(text, next.boundary, forward);
        }
        if (join(current.type, next.type)) {
            current = next;
            continue;
        }
        if (next.boundary != current.boundary) {
            const Step after = significant(text, next.boundary, forward);
            if (bridges(current.type, next.type, after.type)) {
                current = after;
                continue;
            }
            // WB7a keeps a Hebrew letter and a trailing single quote together.
            if (forward && current.type == Type::Hebrew && next.type == Type::Quote) {
                return next.boundary;
            }
        }
        return current.boundary;
    }
}

}  // namespace nexus::app::window::draft_edit::word_break
