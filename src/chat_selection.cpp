#include "chat_selection.h"
#include "edit_keys.h"
#include "style.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace nexus {

std::string quoteForPrompt(std::string_view selected, std::string_view before) {
    while (!selected.empty() && (selected.back() == '\n' || selected.back() == '\r' || selected.back() == ' ' ||
                                 selected.back() == '\t'))
        selected.remove_suffix(1);
    while (!selected.empty() && (selected.front() == '\n' || selected.front() == '\r'))
        selected.remove_prefix(1);
    if (selected.empty()) return {};
    std::string out = before.empty() || before.ends_with("\n\n") ? "" : before.ends_with('\n') ? "\n" : "\n\n";
    for (;;) {
        const auto end = selected.find('\n');
        auto line = selected.substr(0, end);
        if (line.ends_with('\r')) line.remove_suffix(1);
        out += line.empty() ? ">" : "> ";
        out += line;
        out += '\n';
        if (end == selected.npos) break;
        selected.remove_prefix(end + 1);
    }
    return out + "\n";
}

std::optional<ChatSelection::Quote> ChatSelection::takeQuote() {
    return std::exchange(quote_, std::nullopt);
}

void ChatSelection::clear() {
    origin_.reset(); tip_.reset(); reveal.reset();
    ranges_.clear();
    text_.clear();
    pieces_.clear();
    selectedImages_.clear();
    pressedLink_.clear();
    dragging_ = false;
}

void ChatSelection::begin(PrLayoutTree* tree, size_t tab, uint64_t generation) {
    if (tab_ != tab || tree_ != tree || generation_ != generation) {
        clear();
    }
    tree_ = tree;
    tab_ = tab;
    generation_ = generation;
    blocks_.clear();
    paragraphs_.clear();
    images_.clear();
    links_.clear();
    quoteAs_.clear();
}

bool ChatSelection::image(PrLayoutNode box, ClipImage image) {
    images_.push_back({box, std::move(image), paragraphs_.size()});
    return std::find(selectedImages_.begin(), selectedImages_.end(), box) != selectedImages_.end();
}

bool ChatSelection::spansImage() const {
    return std::any_of(pieces_.begin(), pieces_.end(), [](const ClipPiece& p) { return p.image.has_value(); });
}

namespace {
bool insideNode(PrLayoutTree* tree, PrLayoutNode node, PrVec2 p) {
    if (!tree || !prLayoutNodeIsValid(tree, node)) return false;
    const auto r = prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}
} // namespace

std::optional<ClipImage> ChatSelection::imageAt(PrVec2 point, PrLayoutNode viewport, PrLayoutNode* box) const {
    if (images_.empty() || !insideNode(tree_, viewport, point)) return std::nullopt;
    for (const auto& im : images_)
        if (insideNode(tree_, im.node, point)) {
            if (box) *box = im.node;
            return im.image;
        }
    return std::nullopt;
}

void ChatSelection::paragraph(PrLayoutNode root, PrColor16 ink, std::optional<Block> id) {
    paragraphs_.push_back(root);
    if (id) blocks_.emplace_back(*id, root);
    if (tip_ && ranges_.empty()) {
        if (id && *id >= std::min(*origin_, *tip_) && *id <= std::max(*origin_, *tip_))
            textNodes(tree_, root, [&](PrLayoutNode n) {
                PrLayoutHighlight h{};
                h.end = static_cast<uint32_t>(prLayoutNodeText(tree_, n).size);
                h.background = ink;
                prLayoutTreeFrameSetHighlights(tree_, n, &h, 1);
            });
        return;
    }
    if (ranges_.empty()) return;
    textNodes(tree_, root, [&](PrLayoutNode node) {
        const auto it = std::find_if(ranges_.begin(), ranges_.end(), [&](const Range& range) { return range.node == node; });
        if (it == ranges_.end()) return;
        const auto source = prLayoutNodeText(tree_, node);
        if (std::string_view(source.data, source.size) != it->source) return;
        PrLayoutHighlight h{};
        h.start = it->first; h.end = it->last; h.background = ink;
        prLayoutTreeFrameSetHighlights(tree_, node, &h, 1);
    });
}

void ChatSelection::quoteAs(PrLayoutNode node, std::string text) {
    quoteAs_.emplace_back(node, std::move(text));
}

PrLayoutNode ChatSelection::visible(Block id) const {
    for (const auto& [block, root] : blocks_) if (block == id) return root;
    return kPrLayoutNodeNone;
}

void ChatSelection::moveAI(int direction, size_t entries, const ReadBlocks& read) {
    if (!tip_ || tip_->entry >= entries) return;
    Block next = *tip_;
    if (direction < 0 && next.part) --next.part;
    else if (direction > 0 && next.part + 1 < read(next.entry).size()) ++next.part;
    else {
        for (;;) {
            if (direction < 0) {
                if (!next.entry) return;
                --next.entry;
            } else if (++next.entry >= entries) return;
            const auto count = read(next.entry).size();
            if (count) { next.part = direction < 0 ? count - 1 : 0; break; }
        }
    }
    // Shift+Up/Down extends by whole blocks. Until then a mouse selection keeps its exact endpoints.
    ranges_.clear(); text_.clear(); pieces_.clear();
    tip_ = reveal = next;
}

std::string ChatSelection::aiText(const ReadBlocks& read) const {
    std::string result;
    if (!tip_) return result;
    if (!ranges_.empty()) return text_;
    const auto lo = std::min(*origin_, *tip_), hi = std::max(*origin_, *tip_);
    for (size_t i = lo.entry; i <= hi.entry; ++i) {
        const auto parts = read(i);
        for (size_t j = 0; j < parts.size(); ++j) {
            if (Block{i,j} < lo || Block{i,j} > hi) continue;
            if (!result.empty()) result += "\n\n";
            result += parts[j];
        }
    }
    return result;
}

void ChatSelection::select(PrLayoutTextPosition end, bool released) {
    // The text nodes of the paragraphs and the images between them, in reading order: an image stands before the
    // paragraph declared after it.
    struct Slice { PrLayoutNode node, paragraph; const Image* image; };
    std::vector<Slice> nodes;
    const auto imagesAfter = [&](std::size_t count) {
        for (const auto& im : images_) if (im.after == count) nodes.push_back({im.node, im.node, &im});
    };
    for (std::size_t i = 0; i < paragraphs_.size(); ++i) {
        imagesAfter(i);
        const auto p = paragraphs_[i];
        textNodes(tree_, p, [&](PrLayoutNode n) { nodes.push_back({n, p, nullptr}); });
    }
    imagesAfter(paragraphs_.size());
    auto locate = [&](PrLayoutNode n) {
        return std::find_if(nodes.begin(), nodes.end(), [&](Slice s) { return !s.image && s.node == n; });
    };
    auto first = locate(anchor_.node), last = locate(end.node);
    if (first == nodes.end() || last == nodes.end()) return;
    auto start = anchor_.offset, stop = end.offset;
    const bool backwards = first > last || (first == last && start > stop);
    if (backwards) {
        std::swap(first, last); std::swap(start, stop);
    }
    ranges_.clear(); text_.clear(); pieces_.clear(); selectedImages_.clear();
    // Only an entirely AI text selection takes the output keys. Mixed selections retain normal clipboard behaviour.
    bool focus = released;
    std::optional<Block> low, high;
    auto block = blocks_.begin();
    PrLayoutNode previous = kPrLayoutNodeNone;
    for (auto it = first; it <= last; ++it) {
        if (it->image) {
            focus = false;
            // An image between the ends is taken whole: its words in the text, itself in the pieces.
            if (previous) text_ += "\n\n";
            text_ += imageClipText(it->image->image, imagePattern);
            previous = it->node;
            pieces_.push_back({{}, it->image->image});
            selectedImages_.push_back(it->node);
            continue;
        }
        const auto s = prLayoutNodeText(tree_, it->node);
        const uint32_t a = it == first ? static_cast<uint32_t>(std::min<size_t>(start,s.size)) : 0;
        const uint32_t b = static_cast<uint32_t>(it == last ? std::min<size_t>(stop,s.size) : s.size);
        if (b > a) {
            if (focus && previous != it->paragraph) {
                while (block != blocks_.end() && block->second != it->paragraph) ++block;
                if (block == blocks_.end()) focus = false;
                else {
                    if (!low) low = block->first;
                    high = block->first;
                }
            }
            const bool newParagraph = previous && previous != it->paragraph;
            if (newParagraph) text_ += "\n\n";
            if (pieces_.empty() || pieces_.back().image) pieces_.push_back({});
            else if (newParagraph) pieces_.back().text += "\n\n";
            previous = it->paragraph;
            ranges_.push_back({it->node,a,b,std::string(s.data,s.size)});
            text_.append(s.data+a,b-a);
            pieces_.back().text.append(s.data+a,b-a);
        }
    }
    if (focus && low) {
        origin_ = backwards ? high : low;
        tip_ = backwards ? low : high;
    }
}

void ChatSelection::link(PrLayoutNode leaf, const std::string& url) {
    links_.push_back({leaf, url});
}

std::string ChatSelection::linkAt(PrVec2 point, PrLayoutNode leaf) const {
    if (!leaf || links_.empty()) return {};
    for (const auto& link : links_) {
        if (link.leaf != leaf) continue;
        // Hit actual glyph lines. The empty space after a wrapped link belongs to the paragraph.
        const auto length = static_cast<uint32_t>(prLayoutNodeText(tree_, leaf).size);
        const auto coords = PrLayoutCoordinates_Viewport;
        std::vector<PrLayoutRect> boxes(prLayoutNodeTextRangeBoxes(tree_, leaf, 0, length, coords, nullptr, 0));
        prLayoutNodeTextRangeBoxes(tree_, leaf, 0, length, coords, boxes.data(), static_cast<uint32_t>(boxes.size()));
        for (const auto box : boxes) {
            const auto r = prLayoutRectToPx(box);
            if (point.x >= r.left && point.x < r.right && point.y >= r.top && point.y < r.bottom) return link.url;
        }
    }
    return {};
}

bool ChatSelection::event(const PrAppEvent& e, PrLayoutNode viewport, const std::function<bool(const std::string&)>& copy,
                          const std::function<void(const std::string&)>& open, bool macMode, double linkSlop) {
    if (paragraphs_.empty() && images_.empty()) return false;
    const auto mods = PrAppModifierFlags(e.modifiers & ~PrAppModifierFlag_CapsLock);
    if (e.kind == PrAppEventKind_KeyDown && e.keyboard.key == PrAppKey('C') &&
        outputCopyModifiers(style::kKeyboardPlatform, macMode, mods) && !text_.empty() && copy) {
        // A selection across an image writes every flavour at once (image_clip.h); text alone, as ever.
        if (spansImage() && copyPieces ? copyPieces(pieces_) : copy(text_)) {
            clear();
        }
        return true;
    }
    if (e.kind == PrAppEventKind_Text || e.kind == PrAppEventKind_Paste) {
        clear();
    }
    if (e.kind == PrAppEventKind_PointerCancel) { dragging_ = false; touching_ = false; return false; }
    const bool down = e.kind == PrAppEventKind_PointerDown && e.pointer.button == 0;
    if (down) touching_ = e.pointer.type == PrAppPointerType_Touch;
    // A finger never selects by dragging, on any touch screen (phone or tablet, iOS or Android): its moves are the
    // scroll's, and its lift only opens the link it was pressed on.
    if (touching_ && dragging_ && (e.kind == PrAppEventKind_PointerMove || e.kind == PrAppEventKind_PointerUp)) {
        const auto pos = e.pointer.position;
        if (std::abs(pos.x - pressedAt_.x) > linkSlop || std::abs(pos.y - pressedAt_.y) > linkSlop) pressedLink_.clear();
        if (e.kind == PrAppEventKind_PointerUp) {
            dragging_ = false;
            touching_ = false;
            if (open && !pressedLink_.empty()) open(pressedLink_);
            pressedLink_.clear();
        }
        return true;
    }
    if (!down && !(dragging_ && (e.kind == PrAppEventKind_PointerMove || e.kind == PrAppEventKind_PointerUp))) return false;
    if (down) clear();
    const auto pos = e.pointer.position;
    if (down) {
        if (!prLayoutNodeIsValid(tree_, viewport)) return false;
        const auto area = prLayoutRectToPx(prLayoutNodeBounds(tree_, viewport, PrLayoutCoordinates_Viewport));
        if (pos.x < area.left || pos.x >= area.right || pos.y < area.top || pos.y >= area.bottom) return false;
        // A double-click (a double tap) on a reply's image quotes the image itself (issue #1098): the host attaches
        // its bytes to the draft. Nothing stays selected.
        if (e.pointer.clicks == 2)
            if (auto image = imageAt(pos, viewport)) {
                quote_ = Quote{std::nullopt, {}, std::move(*image)};
                return true;
            }
    }
    float nearestLine = std::numeric_limits<float>::infinity();
    float nearestColumn = std::numeric_limits<float>::infinity();
    PrLayoutTextPosition hit{};
    PrLayoutNode hitParagraph = kPrLayoutNodeNone;
    for (auto p : paragraphs_) {
        auto r = prLayoutRectToPx(prLayoutNodeBounds(tree_, p, PrLayoutCoordinates_Viewport));
        PrLayoutTextPosition first{}, last{};
        textNodes(tree_, p, [&](PrLayoutNode leaf) {
            const auto length = static_cast<uint32_t>(prLayoutNodeText(tree_, leaf).size);
            if (!length) return;
            const auto bounds = prLayoutRectToPx(prLayoutNodeBounds(tree_, leaf, PrLayoutCoordinates_Viewport));
            if (!first.node) {
                first = {leaf, 0};
                r.top = bounds.top;
                r.bottom = bounds.bottom;
            } else {
                r.top = std::min(r.top, bounds.top);
                r.bottom = std::max(r.bottom, bounds.bottom);
            }
            last = {leaf, static_cast<uint32_t>(length)};
        });
        if (!first.node) continue;
        const float dx = std::max({r.left-pos.x, pos.x-r.right, 0.0f});
        const float dy = std::max({r.top-pos.y, pos.y-r.bottom, 0.0f});
        if (dy > nearestLine || (dy == nearestLine && dx >= nearestColumn)) continue;
        PrLayoutTextPosition candidate{};
        if (pos.y < r.top || pos.y >= r.bottom) {
            candidate = pos.y < r.top ? first : last;
        } else {
            prLayoutTextPositionFromPoint(tree_, p, {prLayoutUnitFromPx(pos.x),prLayoutUnitFromPx(pos.y)}, &candidate);
        }
        if (candidate.node) {
            nearestLine = dy; nearestColumn = dx; hit = candidate; hitParagraph = p;
        }
    }
    if (down && !hit.node) return false;
    if (down) {
        anchor_ = hit;
        dragging_ = true;
        pressedAt_ = pos;
        pressedLink_ = linkAt(pos, hit.node);
        // A double-click on a paragraph asks for it whole as a quote (takeQuote; Glenn, 2026-11-29): an AI's block by
        // its place, which the view reads as its Markdown source; a work group's line by every line of its group, and a
        // table's cell by its own text (quoteAs); any other paragraph (a notice, a bus message, the person's text) by the
        // text it shows. Nothing stays selected.
        if (e.pointer.clicks == 2 && nearestLine == 0 && nearestColumn == 0 && hit.node) {
            clear();
            Quote quote;
            for (const auto& [block, root] : blocks_) if (root == hitParagraph) { quote.block = block; break; }
            // The innermost node from the glyph out to its paragraph that quotes as text of its own (quoteAs) wins.
            for (auto n = hit.node; n != kPrLayoutNodeNone && quote.text.empty();
                    n = n == hitParagraph ? kPrLayoutNodeNone : prLayoutNodeParent(tree_, n))
                for (const auto& [node, text] : quoteAs_) if (node == n) { quote.text = text; break; }
            if (!quote.text.empty()) quote.block.reset();
            if (!quote.block && quote.text.empty())
                textNodes(tree_, hitParagraph, [&](PrLayoutNode leaf) {
                    const auto text = prLayoutNodeText(tree_, leaf);
                    quote.text.append(text.data, text.size);
                });
            quote_ = std::move(quote);
            return true;
        }
    }
    if (std::abs(pos.x - pressedAt_.x) > linkSlop || std::abs(pos.y - pressedAt_.y) > linkSlop) pressedLink_.clear();
    if (hit.node) select(hit, e.kind == PrAppEventKind_PointerUp);
    if (e.kind == PrAppEventKind_PointerUp) {
        dragging_ = false;
        if (open && !pressedLink_.empty() && text_.empty() && linkAt(pos, hit.node) == pressedLink_)
            open(pressedLink_);
        pressedLink_.clear();
    }
    return true;
}
} // namespace nexus
