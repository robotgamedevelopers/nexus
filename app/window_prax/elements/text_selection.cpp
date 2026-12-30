#include "text_selection.h"

#include "pr/layout_frame.h"
#include "pr/layout_query.h"

#include <algorithm>
#include <limits>
#include <string_view>

namespace nexus::app::window_prax {

void TextSelection::clear() {
    ranges_.clear();
    pieces_.clear();
    selected_images_.clear();
    dragging_ = false;
}

void TextSelection::begin(PrLayoutTree* tree, std::uint64_t session, std::uint64_t places) {
    if (tree_ != tree || session_ != session || places_ != places) clear();
    tree_ = tree;
    session_ = session;
    places_ = places;
    blocks_.clear();
    paragraphs_.clear();
    asides_.clear();
    images_.clear();
    goes_on_.clear();
    quote_as_.clear();
}

bool TextSelection::image(PrLayoutNode box, window::ClipImage image) {
    images_.push_back({box, std::move(image), paragraphs_.size()});
    return std::find(selected_images_.begin(), selected_images_.end(), box) != selected_images_.end();
}

std::optional<window::ClipImage> TextSelection::image_at(const Frame& f, PrVec2 point, PrLayoutNode* box) const {
    if (images_.empty()) return std::nullopt;
    const PrLayoutNode top = f.topmost(point);
    for (const auto& im : images_) {
        if (!f.inside(top, im.node)) continue;
        if (box != nullptr) *box = im.node;
        return im.image;
    }
    return std::nullopt;
}

void TextSelection::paragraph(PrLayoutNode root, PrColor16 ink, std::optional<TextBlock> block) {
    paragraphs_.push_back(root);
    if (block) blocks_.emplace_back(*block, root);
    if (ranges_.empty()) return;
    text_nodes(root, [&](PrLayoutNode node) {
        const auto it = std::find_if(ranges_.begin(), ranges_.end(), [&](const Range& r) { return r.node == node; });
        if (it == ranges_.end()) return;
        const auto source = prLayoutNodeText(tree_, node);
        if (std::string_view(source.data, source.size) != it->source) return;
        PrLayoutHighlight h{};
        h.start = it->first;
        h.end = it->last;
        h.background = ink;
        prLayoutTreeFrameSetHighlights(tree_, node, &h, 1);
    });
}

void TextSelection::goes_on(PrLayoutNode node, std::string_view between) { goes_on_.emplace_back(node, between); }

void TextSelection::quote_as(PrLayoutNode node, std::string text) { quote_as_.emplace_back(node, std::move(text)); }

void TextSelection::select(PrLayoutTextPosition end) {
    // The text leaves of the paragraphs and the images between them, in reading order: an image stands before the
    // paragraph declared after it.
    struct Slice {
        PrLayoutNode node, paragraph;
        const Image* image;
    };
    std::vector<Slice> nodes;
    const auto images_after = [&](std::size_t count) {
        for (const auto& im : images_) {
            if (im.after == count) nodes.push_back({im.node, im.node, &im});
        }
    };
    for (std::size_t i = 0; i < paragraphs_.size(); ++i) {
        images_after(i);
        const auto p = paragraphs_[i];
        text_nodes(p, [&](PrLayoutNode n) { nodes.push_back({n, p, nullptr}); });
    }
    images_after(paragraphs_.size());
    const auto locate = [&](PrLayoutNode n) {
        return std::find_if(nodes.begin(), nodes.end(), [&](const Slice& s) { return s.image == nullptr && s.node == n; });
    };
    auto first = locate(anchor_.node), last = locate(end.node);
    if (first == nodes.end() || last == nodes.end()) return;
    auto start = anchor_.offset, stop = end.offset;
    if (first > last || (first == last && start > stop)) {
        std::swap(first, last);
        std::swap(start, stop);
    }
    ranges_.clear();
    pieces_.clear();
    selected_images_.clear();
    PrLayoutNode previous = kPrLayoutNodeNone;
    for (auto it = first; it <= last; ++it) {
        if (it->image != nullptr) {
            previous = it->node;
            pieces_.push_back({{}, it->image->image});
            selected_images_.push_back(it->node);
            continue;
        }
        const auto s = prLayoutNodeText(tree_, it->node);
        const auto a = it == first ? static_cast<std::uint32_t>(std::min<std::size_t>(start, s.size)) : 0u;
        const auto b = static_cast<std::uint32_t>(it == last ? std::min<std::size_t>(stop, s.size) : s.size);
        if (b <= a) continue;
        const bool new_paragraph = previous != kPrLayoutNodeNone && previous != it->paragraph;
        if (pieces_.empty() || pieces_.back().image) {
            pieces_.push_back({});
        } else if (new_paragraph) {
            const auto on = std::find_if(goes_on_.begin(), goes_on_.end(), [&](const auto& g) { return g.first == it->paragraph; });
            pieces_.back().text += on != goes_on_.end() ? on->second : "\n\n";
        }
        previous = it->paragraph;
        ranges_.push_back({it->node, a, b, std::string(s.data, s.size)});
        pieces_.back().text.append(s.data + a, b - a);
    }
}

bool TextSelection::event(const Frame& f, const PrAppEvent& e, PrLayoutNode viewport) {
    if (paragraphs_.empty() && images_.empty()) return false;
    if (e.kind == PrAppEventKind_Text || e.kind == PrAppEventKind_Paste) {
        clear();
        return false;
    }
    if (e.kind == PrAppEventKind_PointerCancel) {
        dragging_ = false;
        return false;
    }
    const bool down = e.kind == PrAppEventKind_PointerDown && e.pointer.button == 0;
    if (down) touching_ = e.pointer.type == PrAppPointerType_Touch;
    const bool drag = dragging_ && (e.kind == PrAppEventKind_PointerMove || e.kind == PrAppEventKind_PointerUp);
    if (!down && !drag) return false;
    // A finger never selects by dragging: its moves are the scroll's, and its lift only opens the link it was pressed on.
    if (drag && touching_) {
        if (e.kind == PrAppEventKind_PointerUp) dragging_ = false;
        return true;
    }
    const auto pos = e.pointer.position;
    if (down) {
        clear();
        if (!f.over(viewport, pos)) return false;   // elsewhere, or on something that lies over the transcript
        if (e.pointer.clicks == 2) {
            if (auto image = image_at(f, pos)) {
                quote_ = Quote{std::nullopt, {}, std::move(*image)};
                return true;
            }
        }
    }
    // The nearest paragraph's text: under the pointer, or its start or end when the pointer is above or below it.
    float nearest_line = std::numeric_limits<float>::infinity(), nearest_column = nearest_line;
    PrLayoutTextPosition hit{};
    PrLayoutNode hit_paragraph = kPrLayoutNodeNone;
    for (const auto p : paragraphs_) {
        if (!prLayoutNodeIsValid(tree_, p)) continue;
        auto r = prLayoutRectToPx(prLayoutNodeBounds(tree_, p, PrLayoutCoordinates_Viewport));
        PrLayoutTextPosition first{}, last{};
        text_nodes(p, [&](PrLayoutNode leaf) {
            const auto length = static_cast<std::uint32_t>(prLayoutNodeText(tree_, leaf).size);
            if (length == 0) return;
            const auto bounds = prLayoutRectToPx(prLayoutNodeBounds(tree_, leaf, PrLayoutCoordinates_Viewport));
            if (first.node == kPrLayoutNodeNone) {
                first = {leaf, 0};
                r.top = bounds.top;
                r.bottom = bounds.bottom;
            } else {
                r.top = std::min(r.top, bounds.top);
                r.bottom = std::max(r.bottom, bounds.bottom);
            }
            last = {leaf, length};
        });
        if (first.node == kPrLayoutNodeNone) continue;
        const float dx = std::max({r.left - pos.x, pos.x - r.right, 0.0f});
        const float dy = std::max({r.top - pos.y, pos.y - r.bottom, 0.0f});
        if (dy > nearest_line || (dy == nearest_line && dx >= nearest_column)) continue;
        PrLayoutTextPosition candidate{};
        if (pos.y < r.top || pos.y >= r.bottom) {
            candidate = pos.y < r.top ? first : last;
        } else {
            prLayoutTextPositionFromPoint(tree_, p, {prLayoutUnitFromPx(pos.x), prLayoutUnitFromPx(pos.y)}, &candidate);
            if (!asides_.empty()) {
                bool text = false;
                text_nodes(p, [&](PrLayoutNode leaf) { text = text || leaf == candidate.node; });
                if (!text) candidate = first;
            }
        }
        if (candidate.node == kPrLayoutNodeNone) continue;
        nearest_line = dy;
        nearest_column = dx;
        hit = candidate;
        hit_paragraph = p;
    }
    if (down) {
        if (hit.node == kPrLayoutNodeNone) return false;
        anchor_ = hit;
        dragging_ = true;
        if (e.pointer.clicks == 2 && nearest_line == 0 && nearest_column == 0) {
            clear();   // nothing stays selected
            Quote quote;
            for (const auto& [block, root] : blocks_) {
                if (root == hit_paragraph) {
                    quote.block = block;
                    break;
                }
            }
            // The innermost node, from the glyph out to its paragraph, that quotes as text of its own wins.
            for (auto n = hit.node; n != kPrLayoutNodeNone && quote.text.empty();
                 n = n == hit_paragraph ? kPrLayoutNodeNone : prLayoutNodeParent(tree_, n)) {
                for (const auto& [node, text] : quote_as_) {
                    if (node == n) {
                        quote.text = text;
                        break;
                    }
                }
            }
            if (!quote.text.empty()) quote.block.reset();
            if (!quote.block && quote.text.empty()) {
                text_nodes(hit_paragraph, [&](PrLayoutNode leaf) {
                    const auto text = prLayoutNodeText(tree_, leaf);
                    quote.text.append(text.data, text.size);
                });
            }
            quote_ = std::move(quote);
            return true;
        }
    }
    if (hit.node != kPrLayoutNodeNone) select(hit);
    if (e.kind == PrAppEventKind_PointerUp) dragging_ = false;
    return true;
}

}  // namespace nexus::app::window_prax
