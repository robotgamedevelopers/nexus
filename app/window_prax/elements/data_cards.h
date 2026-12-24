// The answers the transcript draws as cards, known by their text: a harness's cost report, /usage's balances, /info.
// Their words are the game's (scripts/views/window_transcript.star cards); what is matched is the server's own text.
//
// Carried from v1.0.80 src/view.cpp: costReportBlocks (:69), the usage grid in message() (:4917-4975), sessionInfo (:4737).
#pragma once

#include "bubble.h"
#include "element.h"
#include "reply.h"

#include <string>
#include <string_view>

namespace nexus::app::window_prax {

struct CardLook {
    // The box of a usage answer.
    std::optional<PrColor> fill;
    float radius = 0, padding_x = 0, padding_y = 0;
    float gap = 0;            // between its blocks
    PrColor ink{};

    struct Usage {
        std::string title;    // above balances an older server sends
        std::string api_rate; // the line that says the session is on the API's rate
        float column_gap = 0;
    } usage;

    struct Cost {
        std::string title, by_model, api_time, elapsed, code_changes;
        std::string price_gap, value_gap;   // before a model's price, and between a name and its value
    } cost;

    struct Info {
        PrColor label_ink{};
        float label_gap = 0;       // from a label to its value
        float row_gap = 0, title_gap = 0, section_gap = 0;
        ReplyLook value;           // how a value's Markdown is drawn
    } info;

    bool read(Reader& r, const JsonValue& node, const std::string& where);

    // The box's fill, corners and padding on a node already made.
    void dress(Frame& f, PrLayoutNode node) const;
};

// Whether a notice is a usage answer: it stands in the card's box.
bool is_usage_notice(std::string_view source);
bool is_info_notice(std::string_view source);

// A cost report's plain lines as paragraphs to draw.
ChatMarkdown cost_report_blocks(std::string_view source, const CardLook::Cost& words);

// The balances of a "**Usage**" notice in two columns, its footers under them. False when it is not of that shape, and is
// drawn as Markdown.
bool draw_usage_grid(Frame& f, PrLayoutNode bubble, std::string_view source, const CardLook& look, ReplySink& sink);

// The /info answer: each section's title, and its rows in two columns. False when it is not of that shape.
bool draw_session_info(Frame& f, PrLayoutNode bubble, std::string_view source, const CardLook& look, ReplyDrawer& drawer,
                       float column_width, ReplySink& sink);

}  // namespace nexus::app::window_prax
