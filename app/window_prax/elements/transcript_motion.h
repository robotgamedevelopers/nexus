// The seam between the transcript's column (elements/transcript.*, piece W1b) and its moving part (piece W2: scrolling,
// selecting, copying, finding).
//
// The transcript element holds one TranscriptMotion and is one TranscriptColumn. Each Prax round, in this order:
//   1. the element makes the scroller and the column, groups the entries into items and measures the last layout;
//   2. motion.place(): where the view stands. The motion may set the scroller's scroll and its follow-end here;
//   3. the element declares the items in sight, telling the motion what text, links and images it drew;
//   4. motion.declared(): the find bar's matches are lit in what was declared, and a reveal is asked for.
// After the rounds, motion.laid_out(). An input goes to motion.event() first.
//
// An ITEM is what stands in the column as one: an entry, a run of tool lines (a work group), AI entries joined into one
// text, or a piece of a long AI entry. v1.0.80: TranscriptItems (src/view.h), itemsOf and heightOf (src/view.cpp).
#pragma once

#include "element.h"
#include "reply.h"

#include <compare>
#include <memory>

namespace nexus::app::window_prax {

// One block of an AI's reply: its entry (the place among the session's entries; entry_count() for the one still growing)
// and its number in it. The keys that step a selection move by these (v1: ChatSelection::Block).
struct TextBlock {
    std::size_t entry = 0;
    std::size_t part = 0;
    auto operator<=>(const TextBlock&) const = default;
};

// What the moving part asks of the column. Good for the round it is given in.
class TranscriptColumn {
public:
    virtual ~TranscriptColumn() = default;

    // ---- The items, oldest first ----
    virtual std::size_t item_count() const = 0;
    // An item's height with the gap below it, px: as last laid out, or an estimate from its text until it is.
    virtual float height_of(std::size_t item) const = 0;
    // Its node this round, none when it was not declared (it is out of sight; a spacer stands for it).
    virtual PrLayoutNode node_of(std::size_t item) const = 0;
    // Its source text, as a copy takes it: a reply's Markdown, a bus message's body, a work group's lines as shown.
    virtual std::string text_of(std::size_t item) const = 0;
    // The room above the first item, px.
    virtual float inset() const = 0;

    struct ItemPlace {
        std::size_t entry = 0;          // its first entry
        std::size_t entries = 1;        // how many it takes, the ones hidden between them counted
        std::uint32_t piece = 0;        // of a long entry, which piece of how many
        std::uint32_t pieces = 1;
        std::uint32_t from_paragraph = 0, from_at = 0;   // where the piece starts and ends in the entry's Markdown
        std::uint32_t to_paragraph = ~std::uint32_t(0), to_at = 0;
    };
    virtual ItemPlace place_of(std::size_t item) const = 0;

    // ---- The entries, sealed ones only, oldest first ----
    virtual std::uint64_t session() const = 0;
    // Moves when the entries are no longer the last round's with more after them (/clear, an earlier entry changed).
    virtual std::uint64_t generation() const = 0;
    // The same, but it stays when an entry only says something else now, in its place: what stands on another holds.
    virtual std::uint64_t places() const = 0;
    virtual std::size_t entry_count() const = 0;
    virtual const sync::SyncedTranscriptEntry& entry(std::size_t index) const = 0;
    virtual bool is_ai(std::size_t index) const = 0;
    // Whether the entry shows, hide mode and the game's filters applied.
    virtual bool entry_shown(std::size_t index) const = 0;
    // The texts find searches in an entry, as it is drawn (a tool line's label, a bus message's label and body, a
    // reply's paragraphs); none for an entry that does not show.
    virtual std::vector<std::string> find_units(std::size_t index) const = 0;
    // The same for ONE item, in the order they are drawn: a piece of a long reply gives its own part, any other item its
    // entries' units in order.
    virtual std::vector<std::string> item_find_units(std::size_t item) const = 0;
    // The source a double-click on that block quotes: a table as Markdown, a code block without its last line feeds, a
    // list item without its marker.
    virtual std::string block_text(const TextBlock& block) const = 0;
};

// Where the view stands this round.
struct TranscriptPlace {
    bool at_end = true;    // it follows the newest item; `offset` means nothing
    float offset = 0;      // px of the content above the view
};

class TranscriptMotion {
public:
    virtual ~TranscriptMotion() = default;
    // ---- What was drawn, in reading order, each round (reply.h ReplySink, with the entry it is in) ----
    // Text a drag selects and a double-click quotes: a block of an AI's reply, or, with none, another bubble's.
    virtual void paragraph(PrLayoutNode node, std::optional<TextBlock> block) { (void)node; (void)block; }
    // `node` goes on with the paragraph before it, `between` the two in a copy.
    virtual void goes_on(PrLayoutNode node, std::string_view between) { (void)node; (void)between; }
    virtual void link(PrLayoutNode leaf, const std::string& url) { (void)leaf; (void)url; }
    // A double-click on `node` quotes `text`, in place of its paragraph's own.
    virtual void quote_as(PrLayoutNode node, std::string text) { (void)node; (void)text; }
    virtual ReplySink::ImageMarks image(PrLayoutNode box, const ReplyImageDrawn& image) {
        (void)box; (void)image;
        return {};
    }
    // A node whose text find must not count or light and a drag must not select: a control's, or what nobody sees.
    virtual void aside(PrLayoutNode node) { (void)node; }
    // Whether something is selected: a press on a link then opens nothing.
    virtual bool selected() const { return false; }

    // The node's "motion" object (null for none): its fields are the moving part's own.
    virtual bool read(Reader& r, const JsonValue* node, const std::string& where) = 0;
    virtual void commit() = 0;

    // At the start of a round, before anything asks where a session stands: the places kept while no transcript was in the
    // tree are this one's again, and the shown session stands where the person's scrolling has it by now.
    virtual void take_up(Frame& f) { (void)f; }
    virtual TranscriptPlace place(Frame& f, const TranscriptColumn& column, PrLayoutNode scroller, float viewport) = 0;
    virtual void declared(Frame& f, const TranscriptColumn& column) { (void)f; (void)column; }
    virtual void laid_out(Frame& f, const TranscriptColumn& column) { (void)f; (void)column; }
    virtual bool event(Frame& f, const TranscriptColumn& column, const PrAppEvent& e) {
        (void)f; (void)column; (void)e;
        return false;
    }
    virtual bool wants_frame(double now_s) const { (void)now_s; return false; }
    // Whether an image's menu is open.
    virtual bool menu_open() const { return false; }

    // Where a session's view stands: nullopt at its end (and for one never shown). When hide mode changes, the element
    // reads it for each session, and gives back where the same entry stands in the other mode; the shown session's
    // scroller is moved by the next place().
    virtual std::optional<float> scrolled(std::uint64_t session) const = 0;
    // The offset the shown session's view had at the last layout, at its end too: what the person scrolls next is measured
    // from there, so the element keeps the entry at it.
    virtual std::optional<float> laid_at() const { return std::nullopt; }
    virtual void stand(std::uint64_t session, std::optional<float> offset) = 0;
    // The view goes to the newest item, whatever it showed (v1: View::cutFollow, followEndTab).
    void follow_end(std::uint64_t session) { stand(session, std::nullopt); }
};

// elements/transcript_motion.cpp.
std::unique_ptr<TranscriptMotion> make_transcript_motion();

}  // namespace nexus::app::window_prax
