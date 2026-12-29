// The transcript's selection (v1.0.80 src/chat_selection.*, carried by piece W2): a drag across the paragraphs drawn this
// round selects their text, images between them taken whole; a double-click quotes the paragraph under it, or the image.
//
// Left out, because nothing in v1.0.80 can reach it: a selection of an AI's blocks stepped by keys (moveAI, aiText), whose
// first block nothing there sets any more. Pressing a link is the reply drawer's (elements/reply.h).
#pragma once

#include "transcript_motion.h"

#include "clip_content.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

class TextSelection {
public:
    // What a double-click asked to quote: an AI's block, by its place; or the text shown; or an image itself.
    struct Quote {
        std::optional<TextBlock> block;
        std::string text;
        std::optional<window::ClipImage> image;
    };

    void clear();
    // A round begins: what it draws is told again. A selection stands only in the session and entries it was made in.
    void begin(PrLayoutTree* tree, std::uint64_t session, std::uint64_t places);
    void paragraph(PrLayoutNode root, PrColor16 ink, std::optional<TextBlock> block);
    void goes_on(PrLayoutNode node, std::string_view between);
    void aside(PrLayoutNode node) { asides_.push_back(node); }
    void quote_as(PrLayoutNode node, std::string text);
    // True when the selection holds the image.
    bool image(PrLayoutNode box, window::ClipImage image);

    std::optional<window::ClipImage> image_at(const Frame& f, PrVec2 point, PrLayoutNode* box = nullptr) const;
    // The selection in reading order, an image a piece of its own; empty with none.
    const std::vector<window::ClipPiece>& pieces() const noexcept { return pieces_; }
    std::optional<Quote> take_quote() { return std::exchange(quote_, std::nullopt); }

    // Whether the selection takes the input: a press on `viewport` (then its moves and release are this element's alone).
    // A scroll never is taken, and a press elsewhere only clears it.
    bool event(const Frame& f, const PrAppEvent& e, PrLayoutNode viewport);

private:
    struct Range {
        PrLayoutNode node;
        std::uint32_t first, last;
        std::string source;
    };
    struct Image {
        PrLayoutNode node;
        window::ClipImage image;
        std::size_t after;   // the paragraphs declared before it
    };
    void select(PrLayoutTextPosition end);
    // Calls `fn` on each text leaf under `root` that is no aside's, in order. Of the tree as last committed.
    template <typename F>
    void text_nodes(PrLayoutNode root, const F& fn) const {
        if (std::find(asides_.begin(), asides_.end(), root) != asides_.end()) return;
        if (prLayoutNodeKind(tree_, root) == PrLayoutNodeKind_Text) {
            fn(root);
            return;
        }
        for (auto c = prLayoutNodeFirstChild(tree_, root); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(tree_, c)) {
            text_nodes(c, fn);
        }
    }

    PrLayoutTree* tree_ = nullptr;
    std::uint64_t session_ = 0, places_ = 0;
    std::vector<PrLayoutNode> paragraphs_, asides_;
    std::vector<std::pair<TextBlock, PrLayoutNode>> blocks_;
    std::vector<Image> images_;
    std::vector<std::pair<PrLayoutNode, std::string>> goes_on_, quote_as_;
    std::vector<Range> ranges_;
    std::vector<PrLayoutNode> selected_images_;
    std::vector<window::ClipPiece> pieces_;
    PrLayoutTextPosition anchor_{};
    bool touching_ = false;   // the press is a finger's
    bool dragging_ = false;
    std::optional<Quote> quote_;
};

}  // namespace nexus::app::window_prax
