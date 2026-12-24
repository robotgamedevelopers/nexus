// What a painter of text tells the transcript's moving part about what it drew this round: which nodes are paragraphs a
// drag selects, which leaves are links, what a double-click quotes, which boxes are images. v1.0.80: ChatSelection
// (src/chat_selection.h), whose paragraph(), link(), quoteAs() and image() these are.
//
// The painters (the reply element's text, the transcript's bubbles and tool lines) call it; the moving part
// (transcript_motion.h) is what hears it. In reading order, every round, after its node is made.
#pragma once

#include "pr/layout_tree.h"

#include <compare>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace nexus::app::window_prax {

// One block of an AI's reply: its entry (the place among the session's entries) and which of its blocks, images aside.
// The keys that step a selection move by these (v1: ChatSelection::Block).
struct TextBlock {
    std::size_t entry = 0;
    std::size_t part = 0;
    auto operator<=>(const TextBlock&) const = default;
};

// An image drawn: what a copy or a quote of it needs to name it. Its bytes are asked for by path when they are wanted.
struct ImageMark {
    std::string path;
    std::string alt;
    std::string blob_id;
};

class TextMarks {
public:
    virtual ~TextMarks() = default;

    // A node whose text a drag selects and a double-click quotes. `block` for a block of an AI's reply alone.
    virtual void paragraph(PrLayoutNode node, std::optional<TextBlock> block = {}) { (void)node; (void)block; }
    // A text leaf that opens `url` when pressed.
    virtual void link(PrLayoutNode leaf, std::string_view url) { (void)leaf; (void)url; }
    // A double-click on `node` quotes `text`, in place of its paragraph's own.
    virtual void quote_as(PrLayoutNode node, std::string text) { (void)node; (void)text; }
    // An image's frame. True: the selection holds it, and it is drawn so.
    virtual bool image(PrLayoutNode box, const ImageMark& mark) { (void)box; (void)mark; return false; }
};

}  // namespace nexus::app::window_prax
