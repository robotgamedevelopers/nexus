#include "transcript_items.h"

#include <algorithm>
#include <cmath>

namespace nexus::app::window {

namespace {

std::uint32_t line_feeds(std::string_view text) {
    return static_cast<std::uint32_t>(std::count(text.begin(), text.end(), '\n'));
}

std::uint32_t bytes_of(const Entry& e) { return static_cast<std::uint32_t>(e.text.size()); }

// A paragraph's gap, not an entry's: how much closer an item that continues the reply above it stands.
float closer(const ItemSizes& sizes) { return sizes.entry_gap - sizes.line_pitch; }

}  // namespace

bool ItemSizes::operator==(const ItemSizes& o) const {
    return entry_gap == o.entry_gap && line_pitch == o.line_pitch && list_item_gap == o.list_item_gap &&
           body_size == o.body_size && bubble_padding_x == o.bubble_padding_x && bubble_padding_y == o.bubble_padding_y &&
           person_percent == o.person_percent && bubble_percent == o.bubble_percent && tool_pitch == o.tool_pitch &&
           tool_gap == o.tool_gap && tool_padding_y == o.tool_padding_y && work_lines == o.work_lines;
}

std::vector<std::uint64_t> unchanged_entries(const std::vector<EntrySign>& was, const std::vector<Entry>& now,
                                             std::size_t count) {
    std::vector<std::uint64_t> seqs;
    seqs.reserve(was.size());
    count = std::min(count, now.size());
    std::size_t next = 0;
    for (const EntrySign& sign : was) {
        while (next < count && now[next].entry_seq < sign.seq) ++next;
        seqs.push_back(next < count && entry_sign(now[next]) == sign ? sign.seq : 0);
    }
    return seqs;
}

void TranscriptItems::clear() {
    const float width = width_;
    *this = TranscriptItems{};
    width_ = width;
}

void TranscriptItems::clear_for(const std::vector<std::uint64_t>& seqs, const ItemSizes& sizes) {
    if (entries_ == 0 && !kept_.empty()) {
        // Not grouped since the last time: what was kept then stands, but for the entries that changed or went.
        std::vector<std::uint64_t> same;
        for (const std::uint64_t seq : seqs) {
            if (seq != 0) same.push_back(seq);
        }
        kept_.erase(std::remove_if(kept_.begin(), kept_.end(), [&](const Kept& k) {
            return !std::binary_search(same.begin(), same.end(), k.first) || !std::binary_search(same.begin(), same.end(), k.last);
        }), kept_.end());
        return;
    }
    std::vector<Kept> kept;
    std::vector<Item> parts;
    for (std::size_t i = 0, next = 0; i < items_.size(); i = next) {
        // A cut entry's pieces are kept together; any other item stands alone.
        next = i + 1;
        while (items_[i].piece.count > 1 && next < items_.size() && items_[next].first == items_[i].first) ++next;
        const std::size_t first = items_[i].first, last = first + items_[i].count - 1;
        bool same = last < seqs.size();
        for (std::size_t e = first; same && e <= last; ++e) same = seqs[e] != 0;
        bool measured = false;
        for (std::size_t j = i; j < next; ++j) measured = measured || items_[j].height > 0;
        if (!same || !measured) continue;
        kept.push_back({seqs[first], seqs[last], parts.size(), next - i});
        for (std::size_t j = i; j < next; ++j) {
            parts.push_back(items_[j]);
            if (parts.back().height > 0) parts.back().height = std::max(parts.back().height - gap_below(j, sizes), 0.0f);
        }
    }
    clear();
    kept_ = std::move(kept);
    kept_parts_ = std::move(parts);
}

// Gives the items just grouped the heights clear_for kept, and a long entry the pieces it was cut into.
void TranscriptItems::take_back(const ItemSource& source) {
    std::vector<Item> items;
    items.reserve(items_.size() + kept_parts_.size());
    std::vector<std::size_t> measured;   // the ones whose height still lacks the gap below it
    auto at = kept_.begin();
    for (const Item& item : items_) {
        const std::uint64_t first = source.entries[item.first].entry_seq;
        const std::uint64_t last = source.entries[item.first + item.count - 1].entry_seq;
        while (at != kept_.end() && at->first < first) ++at;
        items.push_back(item);
        if (item.height > 0 || at == kept_.end() || at->first != first || at->last != last) continue;
        const Item* part = &kept_parts_[at->part];
        if (at->parts == 1 ? part->chars != item.chars : item.piece.count != 0) continue;   // it joins others than it did
        items.pop_back();
        for (std::size_t p = 0; p < at->parts; ++p) {
            Item back = part[p];
            back.first = item.first;
            back.count = item.count;
            if (p == 0) back.gap = item.gap;
            if (back.height > 0) measured.push_back(items.size());
            items.push_back(back);
        }
    }
    items_ = std::move(items);
    for (const std::size_t i : measured) items_[i].height += gap_below(i, source.sizes);
    kept_.clear();
    kept_parts_.clear();
}

void TranscriptItems::forget_heights() {
    for (auto& item : items_) item.height = 0;
    for (auto& part : kept_parts_) part.height = 0;
}

void TranscriptItems::push(Item item) { items_.push_back(item); }

void TranscriptItems::drop_last() {
    items_.pop_back();
    const auto gone = [&](std::uint32_t i) { return i >= items_.size(); };
    declared_.erase(std::remove_if(declared_.begin(), declared_.end(), gone), declared_.end());
    held_.erase(std::remove_if(held_.begin(), held_.end(), gone), held_.end());
}

// The last item, if it is a piece of an entry, made that whole entry again, one item not to be cut: what goes on its block
// is about to join it, and pieces are cut from one entry's text.
void TranscriptItems::uncut_last() {
    if (items_.empty()) return;
    const EntryPiece last = items_.back().piece;
    const std::size_t first = items_.size() - 1 - (last.count > 1 ? last.index : 0);
    std::uint32_t lines = 0, chars = 0;
    for (std::size_t j = first; j < items_.size(); ++j) {
        lines += items_[j].lines;
        chars += items_[j].chars;
    }
    items_.resize(first + 1);
    items_.back().lines = lines;
    items_.back().chars = chars;
    items_.back().height = 0;
    items_.back().piece = EntryPiece{};
    const auto gone = [&](std::uint32_t i) { return i >= items_.size(); };
    held_.erase(std::remove_if(held_.begin(), held_.end(), gone), held_.end());
    declared_.erase(std::remove_if(declared_.begin(), declared_.end(), gone), declared_.end());
}

void TranscriptItems::cut(std::size_t i, std::vector<PieceSpan> spans) {
    if (spans.size() <= 1) {
        items_[i].piece = EntryPiece{};
        return;
    }
    const Item whole = items_[i];
    const std::size_t more = spans.size() - 1;
    items_.insert(items_.begin() + static_cast<std::ptrdiff_t>(i), more, whole);
    for (std::size_t p = 0; p < spans.size(); ++p) {
        Item& item = items_[i + p];
        item.count = 1;
        item.lines = spans[p].lines;
        item.chars = spans[p].chars;
        item.height = 0;
        item.gap = p == 0 ? whole.gap : spans[p].gap;
        item.piece = spans[p].piece;
        item.piece.index = static_cast<std::uint32_t>(p);
        item.piece.count = static_cast<std::uint32_t>(spans.size());
    }
    for (auto* list : {&held_, &declared_}) {
        for (auto& at : *list) {
            if (at > i) at += static_cast<std::uint32_t>(more);
        }
    }
}

// A long reply that is cut in the other mode has the same pieces here, with the heights that mode laid out: a view inside
// it stands in the same text, and nothing of it is guessed that was laid out there. So has a joined reply its height.
void TranscriptItems::mirror(const ItemSource& source, const TranscriptItems& other) {
    const auto& theirs = other.items_;
    for (std::size_t i = items_.size(); i-- > 0;) {
        const Item& item = items_[i];
        if (item.piece.count == 1 && (item.count == 1 || item.height > 0)) continue;   // group() has a whole entry's
        if (source.entries[item.first].kind != EntryKind::Ai || (item.piece.count > 1 && item.piece.index != 0)) continue;
        const auto at = std::lower_bound(theirs.begin(), theirs.end(), item.first,
                                         [](const Item& x, std::uint32_t entry) { return x.first < entry; });
        if (at == theirs.end() || at->first != item.first || at->count != item.count) continue;
        const std::size_t from = static_cast<std::size_t>(at - theirs.begin()), pieces = at->piece.count;
        if (item.count > 1 ? pieces != 1 || at->chars != item.chars : pieces < 2) continue;
        if (from + pieces > theirs.size() || (item.piece.count > 1 && item.piece.count != pieces)) continue;
        if (item.piece.count == 0) {
            std::vector<PieceSpan> spans;
            for (std::size_t p = 0; p < pieces; ++p) {
                const Item& piece = theirs[from + p];
                spans.push_back({piece.piece, piece.lines, piece.chars, piece.gap});
            }
            cut(i, std::move(spans));
        }
        for (std::size_t p = 0; p < pieces; ++p) {
            const float height = theirs[from + p].height;
            if (height > 0 && !(items_[i + p].height > 0)) {
                items_[i + p].height =
                    std::max(height - other.gap_below(from + p, source.sizes) + gap_below(i + p, source.sizes), 0.0f);
            }
        }
    }
}

void TranscriptItems::group(const ItemSource& source, const TranscriptItems* other) {
    const auto& entries = source.entries;
    const std::size_t count = std::min(source.count, entries.size());
    const float shorter = closer(source.sizes);
    const auto other_item = [&](std::size_t entry) -> const Item* {
        if (other == nullptr) return nullptr;
        const auto at = std::lower_bound(other->items_.begin(), other->items_.end(), entry,
                                         [](const Item& item, std::size_t e) { return item.first < e; });
        if (at == other->items_.end() || at->first != entry || at->count != 1 || !(at->height > 0)) return nullptr;
        return &*at;
    };
    // An item's height in the other mode, with an entry's gap below it, however that mode spaced what follows.
    const auto other_height = [&](const Item& item) {
        const std::size_t next = static_cast<std::size_t>(&item - other->items_.data()) + 1;
        const bool shortened = next < other->items_.size() && other->items_[next].gap == ItemGap::Reply;
        return item.height + (shortened ? shorter : 0);
    };
    std::size_t grouped = std::max(count, entries_);
    for (std::size_t i = entries_; i < count; ++i) {
        const Entry& e = entries[i];
        const bool ai = e.kind == EntryKind::Ai, tool = e.kind == EntryKind::Tool;
        if (source.hide && source.rules.folds_peer_talk && e.peer) {
            const PeerTalk shown = peer_talk(entries, count, i, source.busy, source.growing_peer);
            if (shown == PeerTalk::Undecided) {   // until it is known, nothing after it is laid out
                grouped = i;
                break;
            }
            if (shown == PeerTalk::Hidden) continue;
        } else if (entry_hidden(e, source.rules, source.hide)) {
            continue;
        }
        const bool after_ai = !items_.empty() && entries[items_.back().first].kind == EntryKind::Ai;
        // AI text that goes on the block of the AI entry before it, with nothing shown between, is that item's: the two
        // draw as one text, wherever the server cut the block.
        if (ai && e.continues && after_ai) {
            uncut_last();
            Item& last = items_.back();
            last.lines += line_feeds(e.text);
            last.chars += bytes_of(e);
            last.count = static_cast<std::uint32_t>(i + 1 - last.first);
            last.height = 0;
            continue;
        }
        // AI text after AI text with nothing shown between reads as one reply in both modes, so a change of hide mode
        // never moves AI blocks when nothing visible stands between them.
        const bool continues = ai && after_ai;
        if (continues && items_.back().height > 0) {
            items_.back().height = std::max(items_.back().height - shorter, 0.0f);
        }
        if (tool && i != 0 && entries[i - 1].kind == EntryKind::Tool && !items_.empty() &&
            items_.back().first + items_.back().count == i) {
            Item& last = items_.back();
            last.lines += 1;
            last.chars += bytes_of(e);
            last.count += 1;
            last.height = 0;
            continue;
        }
        Item item;
        item.first = static_cast<std::uint32_t>(i);
        item.lines = 1 + line_feeds(e.text);
        item.chars = bytes_of(e);
        item.gap = continues ? ItemGap::Reply : ItemGap::Entry;
        // A long entry stands as one item until it comes into sight, and is cut into its pieces then, so that a long
        // reply arriving parses nothing on the frame it arrives.
        const bool is_long = source.pieces && ai && e.text.size() > kPieceEntryBytes;
        if (is_long) item.piece.count = 0;
        if (!tool && !is_long) {
            if (const Item* known = other_item(i); known != nullptr) item.height = other_height(*known);
        }
        // A run of account switches with nothing shown between them is one bubble, the latest; and so is a run of
        // compactions.
        if (!items_.empty() && items_.back().count == 1) {
            const Entry& above = entries[items_.back().first];
            const bool switches = !switch_line(e).empty() && !switch_line(above).empty();
            const bool compactions = e.compaction && above.compaction;
            if (switches || compactions) drop_last();
        }
        push(item);
    }
    entries_ = grouped;
    if (!kept_.empty()) take_back(source);
    // Heights the other mode has measured since these items were grouped.
    if (other != nullptr && (width_ < 1 || other->width_ < 1 || std::abs(width_ - other->width_) < 1)) {
        for (std::size_t m = 0; m < items_.size(); ++m) {
            Item& item = items_[m];
            if (item.height > 0 || item.count != 1 || item.piece.count != 1) continue;
            if (entries[item.first].kind == EntryKind::Tool) continue;
            const Item* known = other_item(item.first);
            if (known == nullptr || known->piece.count != 1) continue;
            const bool shortened = m + 1 < items_.size() && items_[m + 1].gap == ItemGap::Reply;
            item.height = std::max(other_height(*known) - (shortened ? shorter : 0), 0.0f);
        }
        mirror(source, *other);
    }
}

void TranscriptItems::laid_out(float width, const std::vector<std::pair<std::size_t, float>>& heights,
                               const ItemSizes& sizes) {
    if (width >= 1) width_ = width;
    for (const auto& [item, height] : heights) {
        if (item < items_.size() && height > 0) items_[item].height = height + gap_below(item, sizes);
    }
}

float TranscriptItems::gap_above(std::size_t i, const ItemSizes& sizes) const {
    switch (i < items_.size() ? items_[i].gap : ItemGap::Entry) {
        case ItemGap::Reply:
        case ItemGap::Paragraph: return sizes.line_pitch;
        case ItemGap::ListItem: return sizes.list_item_gap;
        case ItemGap::Flush: return 0;
        case ItemGap::Entry: break;
    }
    return sizes.entry_gap;
}

float TranscriptItems::height(std::size_t i, const ItemSource& source) const {
    const Item& item = items_[i];
    if (item.height > 0) return item.height;
    const ItemSizes& s = source.sizes;
    const float gap = gap_below(i, s);
    const EntryKind kind = source.entries[item.first].kind;
    if (kind == EntryKind::Tool) {
        const auto lines = static_cast<float>(std::min(item.count, std::max(s.work_lines, 1u)));
        return std::max(lines * s.tool_pitch + (lines - 1) * s.tool_gap + 2 * s.tool_padding_y + gap, 1.0f);
    }
    // Characters of the body face are about half its size wide.
    const float per_char = 0.5f * s.body_size;
    const float percent = kind == EntryKind::Person ? s.person_percent : s.bubble_percent;
    const float width = std::max(width_ * percent / 100 - 2 * s.bubble_padding_x, 1.0f);
    const float rows = static_cast<float>(item.lines) + std::floor(static_cast<float>(item.chars) * per_char / width);
    // At least a pixel, whatever sizes the game gave: the items in sight are then never the whole conversation.
    return std::max(rows * s.line_pitch + 2 * s.bubble_padding_y + gap, 1.0f);
}

ItemsInSight TranscriptItems::in_sight(const ItemSource& source, bool at_end, float offset, float viewport, float inset,
                                       std::uint64_t frame, const CutFn& cut_entry, bool from_top) {
    // The first round of a frame keeps what the frame before it declared (its last round's), the overscan's free items;
    // after a frame that declared nothing here there are none.
    if (frame != frame_) {
        held_.clear();
        if (frame_ != 0 && frame_ + 1 == frame) held_ = declared_;
        std::sort(held_.begin(), held_.end());
        frame_ = frame;
    }
    declared_.clear();
    ItemsInSight sight;
    if (items_.empty()) return sight;
    const auto height_of = [&](std::size_t i) { return height(i, source); };
    for (bool again = true; again;) {
        const std::size_t n = items_.size();
        sight = ItemsInSight{0, n, 0, 0};
        std::uint32_t budget = frame != 0 ? kOverscanBytes : ~std::uint32_t(0);
        const auto overscan = [&](std::size_t i) {
            if (std::binary_search(held_.begin(), held_.end(), static_cast<std::uint32_t>(i))) return true;
            if (items_[i].chars > budget) return false;
            budget -= items_[i].chars;
            return true;
        };
        if (at_end) {
            // From the newest back: a screen in sight, then a second screen's worth above it.
            float tall = 0;
            sight.first = n;
            while (sight.first > 0 && tall < viewport) tall += height_of(--sight.first);
            while (sight.first > 0 && tall < 2 * viewport && overscan(sight.first - 1)) tall += height_of(--sight.first);
            for (std::size_t i = 0; i < sight.first; ++i) sight.above += height_of(i);
        } else {
            const float top = from_top ? offset : offset - viewport;
            const float bottom = offset + 2 * viewport;
            float y = inset;
            sight.first = n;
            for (std::size_t i = 0; i < n; ++i) {
                const float h = height_of(i);
                if (sight.first == n && y + h > top) sight.first = i;
                if (sight.first != n && y > bottom) {
                    sight.end = i;
                    break;
                }
                if (sight.first == n) sight.above += h;
                y += h;
            }
            // No item reaches the top (the content shrank): the last one is declared, and the room above it is that of
            // the items before it alone.
            if (sight.first == n) {
                sight.first = n - 1;
                sight.above -= height_of(sight.first);
            }
            // The overscan below the view, as far as it may go this frame. The one above stays whole: an item there laid
            // out later would change its height above the view.
            float at = inset + sight.above;
            for (std::size_t i = sight.first; i < sight.end; ++i) {
                if (i > sight.first && at >= offset + viewport && !overscan(i)) {
                    sight.end = i;
                    break;
                }
                at += height_of(i);
            }
            for (std::size_t i = sight.end; i < n; ++i) sight.below += height_of(i);
        }
        again = false;
        for (std::size_t i = sight.end; i-- > sight.first;) {
            if (items_[i].piece.count != 0) continue;
            cut(i, cut_entry ? cut_entry(items_[i].first) : std::vector<PieceSpan>{});
            again = true;
        }
    }
    for (std::size_t i = sight.first; i < sight.end; ++i) declared_.push_back(static_cast<std::uint32_t>(i));
    return sight;
}

std::optional<TranscriptItems::Anchor> TranscriptItems::anchor(const ItemSource& source, float offset, float inset) const {
    float y = inset;
    float entry_top = y;   // the top of the entry's first item: a long entry has one a piece
    for (std::size_t i = 0; i < items_.size(); ++i) {
        const float h = height(i, source);
        if (items_[i].piece.index == 0) entry_top = y;
        if (y + h > offset) return Anchor{items_[i].first, offset - entry_top};
        y += h;
    }
    return std::nullopt;
}

float TranscriptItems::end(const ItemSource& source, float inset) const {
    float y = inset;
    for (std::size_t i = 0; i < items_.size(); ++i) y += height(i, source);
    return y;
}

std::optional<float> TranscriptItems::offset_of(const ItemSource& source, const Anchor& at, float inset) const {
    float y = inset;
    std::size_t i = 0;
    while (i < items_.size() && items_[i].first + items_[i].count <= at.entry) y += height(i++, source);
    if (i == items_.size()) return std::nullopt;
    if (items_[i].first <= at.entry) {
        float tall = 0;
        for (std::size_t j = i; j < items_.size() && items_[j].first == items_[i].first; ++j) tall += height(j, source);
        // The view at its very top stands above the first item, in the room there: as far above it still.
        y += std::min(std::max(at.into, -inset), std::max(tall - 1, 0.0f));
    }
    return y;
}

}  // namespace nexus::app::window
