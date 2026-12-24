// How a message's text is drawn, every value of it the game's: the object scripts/views/window_reply.star
// reply_look(layer, kind) makes, one for each kind of bubble (the AI's reply, a notice, a person's message, one from
// another AI). The drawing is reply.h's; nothing here or there holds a word, a colour or a size of its own.
//
// Lengths are logical px at the text's scale: the game has multiplied them already.
#pragma once

#include "element.h"

#include <functional>
#include <map>
#include <optional>
#include <string>

namespace nexus::app::window_prax {

struct ReplyLook {
    // What the text is.
    bool markdown = true;            // false: each message is one plain label
    bool keep_breaks = false;        // a line feed in a paragraph stays one (a person's, a notice's, another AI's text)
    bool headings_as_text = false;   // a heading's text at the body's size and weight, as the prompt showed it
    bool bold = false;               // body text in the strong face
    bool prose = false;              // an AI's reply: wrapped at the measure, no short word alone on a last line, the
                                     // first line's text seated on the top edge
    bool images = false;             // an image it names by its path is drawn; else its path is words

    PrColor ink{};                       // the text
    std::optional<PrColor> link_ink;     // unset: the text's
    std::optional<PrColor> code_ink;     // unset: the text's
    std::map<std::string, PrColor, std::less<>> message_inks;   // the text's, for a message that is just these words

    // Where it wraps.
    float width_percent = 100.0f;    // of the column: tables, code and images; and the most prose may take
    float measure = 0.0f;            // the prose's width, where the column has the room
    float column_inset = 0.0f;       // taken off the column before the percentage: the panel's own padding

    // Between blocks.
    float paragraph_gap = 0.0f, heading_gap = 0.0f, lead_gap = 0.0f, item_gap = 0.0f;
    // A list's columns: its marker's, for each character of it, and the space after the marker.
    float list_column = 0.0f, list_gap = 0.0f;

    struct Code {
        bool chip = false;                 // inline code stands on a rounded fill
        PrColor fill{};
        float padding = 0.0f, radius = 0.0f, size_offset = 0.0f;
        float line_height = 1.0f;          // of the inline code's own size
        float hanging = 0.0f;              // a wrapped code line's next lines are this far in
    } code;

    struct Quote {
        PrColor bar{}, ink{};
        float width = 0.0f, gap = 0.0f;    // the bar, and from it to the text
        float line_height = 0.0f;
        float margin = 0.0f;               // to what stands above and below it
        float edge = 0.0f;                 // and at the message's own top and bottom edge
        std::string open, close;           // marks round the quoted text; empty for none
    } quote;

    struct Table {
        PrColor ink{}, border{}, header_fill{};
        std::optional<PrColor> link_ink;
        float border_width = 0.0f, padding_x = 0.0f, padding_y = 0.0f, radius = 0.0f;
        PrColor highlight_ink{}, highlight_fill{};
        float highlight_radius = 0.0f, highlight_padding = 0.0f;
    } table;

    struct Image {
        std::size_t most = 0;              // in one message; the next place says so, the rest show nothing
        float max_height = 0.0f, radius = 0.0f;
        float corner_share = 0.0f;         // the corner is at most this much of the shorter side
        PrColor waiting_ink{}, notice_ink{};
        PrColor selected{}, flash{};       // over it while a selection holds it, and as it is copied
        // The words of its place while there is no picture: {alt}, {path}, {image}, {count}, {reason}, {status}.
        std::string named, more, no_session, waiting, not_shown, undecodable;
        // Why the server refused one, by its code (scripts/views/reply_images.star): {path}, {detail}, and
        // {width} and {height} of a detail that is an extent. A code that is
        // not here is worded as "".
        std::map<std::string, std::string> refusals;
    } image;

    // The light of text that just came, on a display brighter than SDR white. A peak of 1 is none.
    struct Glyph {
        float peak = 1.0f, seconds = 0.0f, stagger = 0.0f, spacing = 0.0f;
    } glyph;

    // Reads the object at `node`; false once something was refused.
    bool read(Reader& r, const JsonValue& node, const std::string& where);
};

}  // namespace nexus::app::window_prax
