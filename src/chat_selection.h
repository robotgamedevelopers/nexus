#pragma once

#include "pr/app_event.h"
#include "pr/layout_tree.h"

#include <compare>
#include <optional>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus {

template<class F> void textNodes(PrLayoutTree* tree, PrLayoutNode root, const F& fn) {
    if (prLayoutNodeKind(tree, root) == PrLayoutNodeKind_Text) {
        fn(root);
        return;
    }
    for (auto c = prLayoutNodeFirstChild(tree, root); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(tree, c))
        textNodes(tree, c, fn);
}

// The text a quoted AI selection puts into a draft (Enter on a focused output selection, output_selection_keys "quote"):
// a blank line first when text stands before the place on its line or the line above it, then each line of the
// selection behind "> " (">" alone for an empty line), then two line feeds, so that the caret after it starts the
// reply. The person's message keeps the quote as Markdown, which every bubble draws as a quote (view.cpp quoteBar).
std::string quoteForPrompt(std::string_view selected, std::string_view before);

class ChatSelection {
public:
    void clear();
    struct Block {
        size_t entry, part;
        auto operator<=>(const Block&) const = default;
    };
    using ReadBlocks = std::function<std::vector<std::string>(size_t)>;
    void begin(PrLayoutTree* tree, size_t tab, uint64_t generation = 0);
    bool hasAI() const { return tip_.has_value(); }
    std::optional<Block> tip() const { return tip_; }   // the end the keys move: the message it is in has the focus
    void moveAI(int direction, size_t entries, const ReadBlocks& read);
    std::string aiText(const ReadBlocks& read) const;
    std::optional<Block> reveal;
    PrLayoutNode visible(Block id) const;
    void paragraph(PrLayoutNode root, PrColor16 ink, std::optional<Block> id = {});
    void link(PrLayoutNode leaf, const std::string& url);
    // A double-click on `node` (a paragraph declared this round, or a node inside one) quotes `text` in place of its
    // paragraph: a work group's line quotes the whole group, every line, the ones it no longer shows too; a table's
    // cell quotes only itself.
    void quoteAs(PrLayoutNode node, std::string text);
    // What a double-click on a paragraph asked to quote, given once: an AI's block (read by its place) or the text shown.
    struct Quote { std::optional<Block> block; std::string text; };
    std::optional<Quote> takeQuote();
    // C with the copy key (edit_keys.h outputCopyModifiers: Command or Control on a Mac; on a PC keyboard Alt with
    // `macMode`, Control without) copies the selection.
    bool event(const PrAppEvent& event, PrLayoutNode viewport, const std::function<bool(const std::string&)>& copy,
               const std::function<void(const std::string&)>& open = {}, bool macMode = true);
private:
    struct Link { PrLayoutNode leaf; std::string url; };
    std::vector<Link> links_;
    std::string pressedLink_;
    PrVec2 pressedAt_{};
    std::string linkAt(PrVec2 point, PrLayoutNode leaf) const;
    struct Range { PrLayoutNode node; uint32_t first, last; std::string source; };
    PrLayoutTree* tree_ = nullptr;
    size_t tab_ = 0;
    uint64_t generation_ = 0;
    std::vector<std::pair<Block, PrLayoutNode>> blocks_;
    std::optional<Block> origin_, tip_;
    std::vector<PrLayoutNode> paragraphs_;
    std::vector<std::pair<PrLayoutNode, std::string>> quoteAs_;
    std::vector<Range> ranges_;
    PrLayoutTextPosition anchor_{};
    bool dragging_ = false;
    // A finger's press on a touch screen (PrAppPointerType_Touch): its drag scrolls and selects nothing; it may still
    // open a link it lifts on, and a double tap quotes (owner, 2026-12-03: "the touch and drag in the output window is
    // scroll", "not select.", "double tap can select paragraph etc. that's fine -- and then quote.").
    bool touching_ = false;
    std::string text_;
    std::optional<Quote> quote_;
    void select(PrLayoutTextPosition end);
};

} // namespace nexus
