// The box a transcript entry's text stands in, and `bubble`, one such box as a node of its own, for what stands under the
// entries and is none: "Compacting", why a prompt was not sent, "Out of credits", a message on its way.
//
// Carried from v1.0.80 src/view.cpp: the records of Part::Entry, ReplyRow, ContinuedReply, Bubble, PersonBubble,
// CaptionBubble, CreditsBubble, SwitchBubble, CompactionBubble (:360-620), measureBalancedWidth and
// balancedSentMaxWidth (:3432-3647).
//
//   {"kind": "bubble", "key", "look": <a look>, "text": "..."}                         text, drawn as an entry's is
//   with "session": "7", a message to it: the images it was sent with stand above it
//   {"kind": "bubble", "key", "look": <a look>, "lines": [{"text", "role", "ink"}]}    a label a line
//
// A look (scripts/views/window_transcript.star entry_look), lengths in logical px at the text's scale:
//   side ("start", "end")    which edge of the column it stands on
//   margin_right             px from the column's right edge
//   raised                   it is its own layer over the column (what a person's and another AI's message are)
//   fill, radius, outline_width, outline_ink, padding_x, padding_y, max_width_percent
//   balanced                 its width is narrowed so its lines are even; `room_inset` px of the column are not its
//   role, ink                of its one line, where what it shows is a line and not a message
//   image_gap                between the images a person sent with a message, and between them and its text
//   text                     how a message in it is drawn (window_reply.star reply_look)
//   pending                  it is not sent yet: a dashed outline marches round it and its text breathes (v1:
//                            pendingBubble, paintBubbleOutline). width, ink; dash and gap, in widths of the line; seconds,
//                            a dash's step (0: still); breath, how much of its light the text gives up, every
//                            breath_seconds; still, no motion
#pragma once

#include "element.h"
#include "reply.h"

#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace nexus::app::window_prax {

struct PendingLook {
    float width = 0;
    PrColor ink{};
    float dash = 0, gap = 0, seconds = 0, breath = 0, breath_seconds = 1;
    bool still = false;
};

struct BubbleLook {
    bool at_end = false;
    float margin_right = 0;
    bool raised = false;
    std::optional<PrColor> fill;
    float radius = 0;
    float outline_width = 0;
    PrColor outline_ink{};
    float padding_x = 0, padding_y = 0;
    float max_width_percent = 100;
    bool balanced = false;
    float room_inset = 0;
    float image_gap = 0;   // between the images a message was sent with, and between them and its text
    PrKitTextRole role = PrKitTextRole_Body;
    std::optional<PrColor> ink;
    ReplyLook text;
    std::optional<PendingLook> pending;

    bool read(Reader& r, const JsonValue& node, const std::string& where);
};

// Style records of a plain element, each group the layout's own default until it is changed.
struct BoxStyles {
    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    std::optional<int> level;   // its stacking order, for a box that has one

    PrLayoutNode declare(Frame& f, PrLayoutNode parent, PrUiKey key = 0, PrUiFlags flags = 0) const;
    void fill(PrColor color) { decoration.background = prColor16FromColor(color); }
    void round(float radius);
    // Drawn inside the box's own edge, so it takes no room.
    void outline(float width, PrColor ink);
    void padding(float top, float right, float bottom, float left);
};

// The row across the column an entry stands in. `margin_top` moves it nearer the one above.
PrLayoutNode declare_entry_row(Frame& f, PrLayoutNode column, const BubbleLook& look, PrUiKey key, float margin_top = 0);
// The bubble in it. `max_width`, px, in place of the look's percentage.
PrLayoutNode declare_bubble(Frame& f, PrLayoutNode row, const BubbleLook& look, float max_width = 0);
// The images a person's message was sent with, in the order it names them, each its own rounded picture above the text's
// bubble. `text` is the message as sent, a line for each. Returns what the bubble says: an image drawn takes its line out;
// one this window does not hold, or that did not decode, is still named. Empty: nothing is left for a bubble.
std::string declare_sent_pictures(Frame& f, ReplyDrawer& drawer, PrLayoutNode row, const BubbleLook& look,
                                  std::uint64_t session, const std::string& text, float column_width);
// A label with its spaces and line feeds kept, as every line of the transcript is set.
PrLayoutNode declare_line(Frame& f, PrLayoutNode parent, std::string_view text, PrKitTextRole role,
                          const std::optional<PrColor>& ink);

// The widths that make a sent message's lines even, kept by text, face and room, so a round that draws a bubble again
// shapes nothing.
class BalancedWidths {
public:
    // The bubble's border-box width, or 0 for its widest: no paragraph wraps, it holds code, a table or an image, or a
    // word is wider than its room.
    float of(Frame& f, ReplyDrawer& drawer, const BubbleLook& look, std::string_view text, float column_width);
    std::uint64_t shapings() const { return shapings_; }

private:
    float measure(Frame& f, ReplyDrawer& drawer, const BubbleLook& look, std::string_view text, PrTextFont* font,
                  PrTextFont* quote_font, float inner_cap);

    struct LayoutFree { void operator()(PrTextLayout* layout) const { prTextLayoutDestroy(layout); } };
    std::unique_ptr<PrTextLayout, LayoutFree> layout_;
    std::unordered_map<std::string, float> widths_;
    std::uint64_t shapings_ = 0;
};

// What a bubble under the entries draws with, lent by the transcript that holds it, so that its text is selected and its
// links open as an entry's do.
struct BubbleHost {
    ReplyDrawer* drawer = nullptr;
    ReplySink* sink = nullptr;
    BalancedWidths* widths = nullptr;
    float column_width = 0;
};

class BubbleElement final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override;
    void commit() override { spec_ = std::move(next_); }
    void declare(Frame& f, PrLayoutNode parent) override;
    bool wants_frame(double now_s) const override {
        const auto& pending = spec_.look.pending;
        return (own_drawer_ && own_drawer_->wants_frame(now_s)) ||
               (pending && !pending->still && ((pending->width > 0 && pending->seconds > 0) || pending->breath > 0));
    }

    // For the rounds until the next call.
    void lend(const BubbleHost& host) { host_ = host; }

private:
    struct Line {
        std::string text;
        std::optional<PrKitTextRole> role;
        std::optional<PrColor> ink;
    };
    struct Spec {
        BubbleLook look;
        std::uint64_t session = 0;
        std::string text;
        std::vector<Line> lines;
    };
    // What the outline's painter reads when the frame is recorded, after the round that asked for it.
    struct Outline {
        PendingLook look;
        float radius = 0;
        unsigned step = 0;
    };
    static void paint_outline(void* context, PrVec2 size, PrDrawList* list);
    void declare_outline(Frame& f, PrLayoutNode bubble);

    Spec spec_, next_;
    Outline outline_;
    BubbleHost host_;
    std::unique_ptr<ReplyDrawer> own_drawer_;   // for one that stands outside a transcript
    BalancedWidths own_widths_;
};

std::unique_ptr<Element> make_bubble();

}  // namespace nexus::app::window_prax
