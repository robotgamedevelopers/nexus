#pragma once

#include "pr/app_event.h"
#include "pr/layout_tree.h"

#include <compare>
#include <optional>
#include <functional>
#include <string>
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
    void moveAI(int direction, size_t entries, const ReadBlocks& read);
    std::string aiText(const ReadBlocks& read) const;
    std::optional<Block> reveal;
    PrLayoutNode visible(Block id) const;
    void paragraph(PrLayoutNode root, PrColor16 ink, std::optional<Block> id = {});
    void link(PrLayoutNode leaf, const std::string& url);
    bool event(const PrAppEvent& event, PrLayoutNode viewport, const std::function<bool(const std::string&)>& copy,
               const std::function<void(const std::string&)>& open = {});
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
    std::vector<Range> ranges_;
    PrLayoutTextPosition anchor_{};
    bool dragging_ = false;
    std::string text_;
    void select(PrLayoutTextPosition end);
};

} // namespace nexus
