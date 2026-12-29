// The transcript's items: which entries stand together as one, how tall each is, and which are in sight. Only those in
// sight, and a screen either side, are laid out each round; spacers stand for the rest, so a round costs the same with
// fifty entries or fifty thousand. Pure: no Prax, no clock; the element (app/window_prax/elements/transcript.cpp) draws
// what this says, and tells it the heights the layout gave.
//
// Carried from v1.0.80: TranscriptItems (src/view.h:239-302), itemsOf, uncutItem, cutItem, measure, gapAbove, heightOf
// and the first half of declareItems (src/view.cpp:2658-3215), toggleHideMode's anchor (:2590). The model:
// app/window/models/AppTranscriptItems.tla.
#pragma once

#include "entry_lines.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <optional>
#include <utility>
#include <vector>

namespace nexus::app::window {

// A place in an AI entry's Markdown: a paragraph, and in it a byte of its drawn text or a row of a table; 0 is its start.
struct EntryCut {
    std::uint32_t paragraph = 0;
    std::uint32_t at = 0;
};

// The part of an entry one item lays out: from `from` up to `to` (to.at 0: up to the start of to.paragraph; a paragraph
// past the last: to the end). An entry laid out whole is one piece. count 0: a long entry not cut yet.
struct EntryPiece {
    EntryCut from;
    EntryCut to{~std::uint32_t(0), 0};
    std::uint32_t index = 0;
    std::uint32_t count = 1;
};

// How an item stands below the one above it.
enum class ItemGap : std::uint8_t {
    Entry,       // an entry's gap (the column's)
    Reply,       // AI text after AI text with nothing shown between: a paragraph's gap
    Paragraph,   // the next piece of an entry, after a paragraph: a paragraph's gap
    ListItem,    // the next piece of an entry, after an item of the same list: the list's gap
    Flush,       // the next piece of an entry, inside a paragraph (lines, rows): no gap
};

// A long entry's piece as the reply's painter cuts it.
struct PieceSpan {
    EntryPiece piece;
    std::uint32_t lines = 1;
    std::uint32_t chars = 0;
    ItemGap gap = ItemGap::Entry;
};

// A long AI entry is laid out by pieces past this many bytes, so that the frame that brings it into sight sets the pieces
// in sight and not the whole entry; and the overscan takes on this much new text a frame.
inline constexpr std::uint32_t kPieceEntryBytes = 6 * 1024;
inline constexpr std::uint32_t kOverscanBytes = 4096;

// The sizes an item's height is estimated from until it is laid out, and the gaps between items: px, the text scale in.
struct ItemSizes {
    float entry_gap = 0, line_pitch = 0, list_item_gap = 0;
    float body_size = 0, bubble_padding_x = 0, bubble_padding_y = 0;
    float person_percent = 100, bubble_percent = 100;   // the widest a bubble is, of the column
    float tool_pitch = 0, tool_gap = 0, tool_padding_y = 0;
    std::uint32_t work_lines = 1;                       // the most lines a work group shows

    bool operator==(const ItemSizes& o) const;
    bool operator!=(const ItemSizes& o) const { return !(*this == o); }
};

struct Item {
    std::uint32_t first = 0;     // its first entry
    std::uint32_t count = 1;     // its entries: a run of tool lines, or an AI text with what goes on its block (the
                                 // entries hidden between them counted)
    std::uint32_t lines = 1;     // its line feeds and one, summed over a run of tool lines
    std::uint32_t chars = 0;     // its bytes of text
    float height = 0;            // px with the gap below it, as last laid out; 0 until it is
    ItemGap gap = ItemGap::Entry;
    EntryPiece piece;
};

// What grouping reads.
struct ItemSource {
    const std::vector<Entry>& entries;
    std::size_t count = 0;        // the entries that are whole: one still growing, the last, is not among them
    const EntryRules& rules;
    const ItemSizes& sizes;
    bool hide = false;            // hide mode
    bool busy = false;            // the AI's turn runs: only folded peer talk asks
    bool growing_peer = false;
    bool pieces = true;           // long entries are laid out by their pieces
};

// The items in sight, [first, end), and the room the ones before and after them take.
struct ItemsInSight {
    std::size_t first = 0, end = 0;
    float above = 0, below = 0;
};

// An entry as it was grouped, enough to tell whether it still is what it was.
struct EntrySign {
    std::uint64_t seq = 0;
    std::size_t bytes = 0;
    EntryKind kind = EntryKind::Ai;
    std::size_t words = 0;      // of a notice, its text's hash: a usage card written again is often as long as it was

    bool operator==(const EntrySign& o) const {
        return seq == o.seq && bytes == o.bytes && kind == o.kind && words == o.words;
    }
    // The same entry, whatever it says.
    bool same_entry(const EntrySign& o) const { return seq == o.seq && kind == o.kind; }
};
inline EntrySign entry_sign(const Entry& e) {
    return {e.entry_seq, e.text.size(), e.kind, e.kind == EntryKind::CommandNotice ? std::hash<std::string>{}(e.text) : 0};
}
// The numbers of the entries `was` signs that are the same among the first `count` of `now`; 0 for one that changed or went.
// Both rise by number.
std::vector<std::uint64_t> unchanged_entries(const std::vector<EntrySign>& was, const std::vector<Entry>& now,
                                             std::size_t count);

class TranscriptItems {
public:
    std::size_t size() const noexcept { return items_.size(); }
    bool empty() const noexcept { return items_.empty(); }
    const Item& operator[](std::size_t i) const { return items_[i]; }
    const std::vector<Item>& all() const noexcept { return items_; }
    // The entries grouped so far.
    std::size_t entries() const noexcept { return entries_; }
    // The column's width at the last layout, px; 0 until there is one.
    float width() const noexcept { return width_; }
    // The width to guess heights with until there is a layout (v1: measure(), "if (items.width < 1)"): without one every
    // guess is of text a character wide, and a place worked out from it is nowhere near.
    void assume_width(float width) noexcept { if (width_ < 1) width_ = width; }

    void clear();
    // As clear(), for entries that are to be grouped again because one of them changed or came between: the heights laid
    // out are kept by the entries' own numbers (`seqs`, of the entries grouped so far, rising; 0 for one whose height is
    // not to be kept, since it changed), and the next group() gives
    // them back. Without it a view scrolled up would stand on guesses for all that is above it.
    void clear_for(const std::vector<std::uint64_t>& seqs, const ItemSizes& sizes);
    // Groups the entries that arrived since. `other`: the same entries in hide mode's other state, whose heights an item
    // of one entry takes. The entries before entries() must be the ones it grouped: otherwise clear() first.
    void group(const ItemSource& source, const TranscriptItems* other);
    // Every height is laid out again (the text scale or a look changed).
    void forget_heights();

    // What the last layout gave: the column's width, and the height of an item it held, without the gap below it.
    void laid_out(float width, const std::vector<std::pair<std::size_t, float>>& heights, const ItemSizes& sizes);

    float gap_above(std::size_t i, const ItemSizes& sizes) const;
    float gap_below(std::size_t i, const ItemSizes& sizes) const { return gap_above(i + 1, sizes); }
    // With the gap below it: as last laid out, or an estimate from its text.
    float height(std::size_t i, const ItemSource& source) const;

    // The items to declare, for a view `viewport` px tall at its end, or `offset` px down a content whose first item
    // stands `inset` px in. A long entry it takes in is cut into the pieces `cut` gives for the entry. `frame` counts
    // frames (0: a window that counts none, whose overscan is whole at once). `from_top`: the item at `offset` is the
    // first one declared, so it stands exactly where the heights say.
    using CutFn = std::function<std::vector<PieceSpan>(std::size_t entry)>;
    ItemsInSight in_sight(const ItemSource& source, bool at_end, float offset, float viewport, float inset,
                          std::uint64_t frame, const CutFn& cut, bool from_top = false);

    // Where a view stands, by entry: the entry of the item at its top, and how far into the entry the top is.
    struct Anchor {
        std::size_t entry = 0;
        float into = 0;
    };
    std::optional<Anchor> anchor(const ItemSource& source, float offset, float inset) const;
    // Where the items end, and what is drawn below them begins; the gap below the last is counted.
    float end(const ItemSource& source, float inset) const;
    // The offset at which the same entry stands here; nullopt when it and every entry after it is hidden.
    std::optional<float> offset_of(const ItemSource& source, const Anchor& at, float inset) const;

    // The places the last frame declared, moved as items came and went, and this frame's (the model's held and declared).
    const std::vector<std::uint32_t>& held() const noexcept { return held_; }
    const std::vector<std::uint32_t>& declared() const noexcept { return declared_; }

private:
    void push(Item item);
    void drop_last();
    void uncut_last();
    void take_back(const ItemSource& source);
    void mirror(const ItemSource& source, const TranscriptItems& other);
    void cut(std::size_t i, std::vector<PieceSpan> spans);

    std::vector<Item> items_;
    // What clear_for kept, until the next group(): each item, or a cut entry's pieces, by the numbers of its first and last
    // entry, with its parts, their heights without the gap below.
    struct Kept {
        std::uint64_t first, last;
        std::size_t part, parts;
    };
    std::vector<Kept> kept_;
    std::vector<Item> kept_parts_;
    std::size_t entries_ = 0;
    float width_ = 0;
    // The items the last frame declared: the overscan keeps them at no cost, and takes on at most kOverscanBytes of
    // others a frame.
    std::vector<std::uint32_t> held_;
    std::vector<std::uint32_t> declared_;   // the ones in_sight() gave last
    std::uint64_t frame_ = 0;
};

}  // namespace nexus::app::window
