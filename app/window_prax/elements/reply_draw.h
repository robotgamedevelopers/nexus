// One message being declared, in one round: the state ReplyDrawer::draw keeps on its stack (reply.cpp, reply_table.cpp).
// Nothing outside those two files includes this.
#pragma once

#include "reply.h"

#include "pr/geom.h"
#include "pr/kit_box.h"
#include "pr/kit_text.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/layout_style.h"
#include "pr/layout_value.h"

#include <algorithm>
#include <functional>

namespace nexus::app::window_prax {

inline PrLayoutLength px(float v) { return prLayoutLengthPx(v); }

inline void set_radius(PrLayoutDecorationStyle& d, float r) {
    for (PrLayoutLength& l : d.radii) l = px(r);
}

inline void set_padding(PrLayoutBoxStyle& box, float top, float right, float bottom, float left) {
    box.padding[PrRectSide_Top] = px(top);
    box.padding[PrRectSide_Right] = px(right);
    box.padding[PrRectSide_Bottom] = px(bottom);
    box.padding[PrRectSide_Left] = px(left);
}

template <typename Edit>
void restyle_font(Frame& f, PrLayoutNode node, Edit&& edit) {
    f.restyle(node, [&](PrLayoutStyle& record) {
        auto font = prLayoutFontStyleRecord(f.tree, record.groups[PrLayoutGroup_Font]);
        edit(font);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(f.tree, &font);
    });
}

// The kit's text in `role`, its spaces and line ends kept, as every text of the transcript is set (v1: textStyle).
inline PrKitTextStyle text_style(PrKitTextRole role) {
    PrKitTextStyle style{};
    style.role = role;
    style.wrap = PrKitWrap_Auto;
    style.preserve = true;
    return style;
}

struct ReplyDrawer::Piece {
    std::size_t begin = 0, end = 0;   // of the paragraph's drawn text
    PrTextFont* font = nullptr;
    float inset = 0.0f;               // what the piece's box adds to the line round its text: a code chip's padding
};

struct ReplyDrawer::Draw {
    ReplyDrawer& d;
    Frame& f;
    const ReplyLook& look;
    const ReplyMessage& m;
    ReplySink& sink;
    std::size_t part = 0;
    PrColor own_ink = look.ink;   // the text's, or the message's own (look.message_inks)

    void run(PrLayoutNode parent);

    // Text.
    PrLayoutNode label(PrLayoutNode parent, std::string_view text, PrKitTextStyle style);
    PrLayoutNode span(PrLayoutNode parent, PrKitTextRole role, PrKitWrap wrap);
    void ink(PrLayoutNode node, PrColor color, bool inline_box);
    void make_inline(PrLayoutNode node);
    void line_break(PrLayoutNode paragraph);
    void inline_code(PrLayoutNode span);
    void quote_pitch(PrLayoutNode node);
    void light(PrLayoutNode leaf, std::size_t start, PrColor color);
    void light_all(PrLayoutNode node, std::size_t start);
    void link(PrLayoutNode leaf, const std::string& url);
    void select(PrLayoutNode node) { sink.paragraph(node, part++); }

    // Widths.
    float room() const;                                // tables, code and images
    float measure(float indent) const;                 // prose
    float indent_of(const ChatParagraph& p, bool quoted) const;
    void place_measure(PrLayoutNode text, float indent);
    PrTextFont* run_font(PrKitTextRole role, bool inline_code, bool emphasized);
    std::size_t orphan_break(std::string_view drawn, const std::vector<Piece>& pieces, float width);

    // Blocks.
    PrLayoutNode column(PrLayoutNode parent, float gap);
    PrLayoutNode quote_bar(PrLayoutNode parent, bool above, bool below);
    void plain(PrLayoutNode parent);
    void paragraph_text(PrLayoutNode text, const ChatParagraph& p, bool quoted, bool last, std::size_t from,
                        std::size_t to, std::size_t& source_at);
    float first_line_clearance(PrKitTextRole role, float line_height) const;
    void seat(PrLayoutNode block, const ChatMarkdown& paragraphs);
    void seat_by(PrLayoutNode block, float band);
    void place_line(PrLayoutNode parent, const std::string& text, PrColor color);
    void image(PrLayoutNode parent, const ChatParagraph& p, std::size_t index);

    // Tables (reply_table.cpp).
    PrLayoutNode table(PrLayoutNode parent, const ChatParagraph& p, std::size_t from, std::size_t to);
    std::string table_key(const ChatParagraph& p) const;
    std::vector<bool> whole_words_of(const std::vector<float>& longest) const;
    std::vector<bool> whole_words(const ChatParagraph& p);
    const TableSizing& sizing(const ChatParagraph& p);
    float text_width(std::string_view text, PrKitTextRole role);
};

// The bar the parser puts before each quoted paragraph, in UTF-8.
inline constexpr std::string_view kQuoteMark = "\xE2\x94\x82 ";

inline bool drawn_quote(const ChatParagraph& p) {
    return !p.runs.empty() && p.runs.front().role == PrKitTextRole_Body && p.runs.front().text.starts_with(kQuoteMark);
}

}  // namespace nexus::app::window_prax
