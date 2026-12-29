#include "transcript.h"

#include "bubble.h"
#include "data_cards.h"
#include "goal.h"
#include "kit_names.h"
#include "reply.h"
#include "scanner.h"
#include "transcript_motion.h"

#include "app/sync/session_cursor.h"
#include "app/window/transcript_items.h"

#include "pr/kit_button.h"
#include "pr/kit_icon.h"
#include "pr/layout_query.h"
#include "pr/layout_value.h"

#include <algorithm>
#include <charconv>
#include <map>
#include <set>
#include <utility>

namespace nexus::app::window_prax {

namespace {

using window::Entry;
using window::EntryKind;
using window::EntryPiece;
using window::Item;
using window::ItemGap;
using window::ItemSizes;
using window::ItemSource;
using window::TranscriptItems;

struct ColumnLook {
    bool panel = false;
    float width_percent = 100;
    std::optional<PrColor> fill;
    float radius = 0, outline_width = 0;
    PrColor outline_ink{};
    float margin_top = 0;
    float padding_top = 0, padding_right = 0, padding_bottom = 0, padding_left = 0;
    float inset_top = 0, flush_top = 0;
};

struct ToolLook {
    float gap = 0;
    std::uint32_t lines = 1;
    window::ToolWords prompts, previews;
    std::map<std::string, PrColor, std::less<>> inks;
    std::optional<PrColor> prompt_ink, link_ink;
    bool links = false;
    std::optional<float> chevron_size;
    float chevron_gap = 0;
    PrColor chevron_ink{};
};

// Where the state's lights stand, px.
struct BarPlace {
    float margin_top = 0, margin_first = 0, margin_broken = 0, margin_bottom = 0;
    float left = 0, right = 0, bottom = 0, glow = 0;   // beside the person's bubble
};

struct Spec {
    std::uint64_t session = 0;
    bool hide = false, compacting = false;
    ColumnLook column;
    ItemSizes sizes;
    window::EntryRules rules;
    BubbleLook ai, person, notice, bus, tool, switched, compaction;
    std::map<std::string, PrColor, std::less<>> message_inks;   // a person's message that is just this text
    std::string show_details, hide_details;
    std::optional<PrColor> mark_ink;
    std::string bus_label;
    PrKitTextRole bus_label_role = PrKitTextRole_Meta;
    std::string running, done, merging, closed_all;
    ToolLook tools;
    CardLook cards;
    float link_slop = 0;
    std::vector<Element*> children, waiting;
    ScannerBar* bar = nullptr;
    BarPlace bar_place;
    double flash_peak = 1, flash_seconds = 0;
    std::vector<std::string> sending;
    JsonValue drawn_with;   // the looks and the column as the game gave them: another look, other heights
};

// Reads `node`'s fields with the reader's own checks, each into a plain value.
struct Fields {
    Reader& r;
    const JsonValue& node;
    const std::string& where;

    bool length(const char* name, float& out, double lo = 0.0) const {
        std::optional<float> v;
        if (!r.length(node, name, v, where, lo)) return false;
        if (v) out = *v;
        return true;
    }
    bool flag(const char* name, bool& out) const {
        std::optional<bool> v;
        if (!r.flag(node, name, v, where)) return false;
        if (v) out = *v;
        return true;
    }
    bool color(const char* name, PrColor& out) const {
        std::optional<PrColor> v;
        if (!r.color(node, name, v, where)) return false;
        if (v) out = *v;
        return true;
    }
    bool colors(const char* name, std::map<std::string, PrColor, std::less<>>& out) const {
        const auto* map = Reader::field(node, name);
        if (map == nullptr) return true;
        if (map->as_object() == nullptr) return r.fail(where + "." + name + " is not an object");
        for (const auto& [key, value] : *map->as_object()) {
            const auto* hex = value.as_string();
            const auto ink = hex != nullptr ? parse_color(*hex) : std::nullopt;
            if (!ink) return r.fail(where + "." + name + "." + key + " is not a colour");
            out[key] = *ink;
        }
        return true;
    }
    bool strings(const char* name, std::vector<std::string>& out) const {
        const auto* list = Reader::field(node, name);
        if (list == nullptr) return true;
        const auto* items = list->as_array();
        if (items == nullptr) return r.fail(where + "." + name + " is not a list");
        for (const auto& item : *items) {
            const auto* s = item.as_string();
            if (s == nullptr) return r.fail(where + "." + name + " holds something that is not text");
            out.push_back(*s);
        }
        return true;
    }
    bool words(const char* name, window::ToolWords& out) const {
        const auto* map = Reader::field(node, name);
        if (map == nullptr) return true;
        if (map->as_object() == nullptr) return r.fail(where + "." + name + " is not an object");
        for (const auto& [key, value] : *map->as_object()) {
            const auto* s = value.as_string();
            if (s == nullptr) return r.fail(where + "." + name + "." + key + " is not text");
            out[key] = *s;
        }
        return true;
    }
};

ItemGap gap_of(ReplyJoin join) {
    switch (join) {
        case ReplyJoin::Paragraph: return ItemGap::Paragraph;
        case ReplyJoin::ListItem: return ItemGap::ListItem;
        case ReplyJoin::Flush: return ItemGap::Flush;
        case ReplyJoin::Entry: break;
    }
    return ItemGap::Entry;
}

ReplyPiece reply_piece(const EntryPiece& p) {
    return ReplyPiece{{p.from.paragraph, p.from.at}, {p.to.paragraph, p.to.at}, p.index, p.count};
}

// `text` cut to fit `room` px as `measure` measures it, between whole characters, with no mark (v1: ellipsize).
template <typename Measure>
std::string cut_to_fit(const std::string& text, float room, Measure&& measure) {
    if (measure(text) <= room) return text;
    std::vector<std::size_t> cuts{0};
    for (std::size_t i = 1; i < text.size(); ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) cuts.push_back(i);
    }
    std::size_t lo = 0, hi = cuts.size();   // cuts[lo] is the longest found to fit; none from hi on does
    while (hi - lo > 1) {
        const std::size_t mid = (lo + hi) / 2;
        (measure(std::string_view(text).substr(0, cuts[mid])) <= room ? lo : hi) = mid;
    }
    return text.substr(0, cuts[lo]);
}

constexpr std::string_view kQuoteBar = "\xE2\x94\x82 ";

// The texts find searches in a part of a message, as they are drawn (v1: findUnits, pieceMatches).
void paragraph_units(const ChatMarkdown& paragraphs, const EntryPiece& piece, std::vector<std::string>& out) {
    const std::size_t end = std::min<std::size_t>(
        paragraphs.size(), piece.to.at > 0 ? std::size_t(piece.to.paragraph) + 1 : std::size_t(piece.to.paragraph));
    for (std::size_t i = piece.from.paragraph; i < end; ++i) {
        const auto& paragraph = paragraphs[i];
        const std::size_t from = i == piece.from.paragraph ? piece.from.at : 0;
        const std::size_t to = i == piece.to.paragraph && piece.to.at > 0 ? piece.to.at : SIZE_MAX;
        if (!paragraph.table_rows.empty()) {
            for (std::size_t r = from; r < std::min(to, paragraph.table_rows.size()); ++r) {
                for (const auto& cell : paragraph.table_rows[r]) {
                    for (const auto& run : cell.runs) out.push_back(run.text);
                }
            }
            continue;
        }
        if (!paragraph.marker.empty() && from == 0) out.push_back(paragraph.marker);
        std::size_t at = 0;
        for (const auto& run : paragraph.runs) {
            std::string_view text = run.text;
            if (run.decoration && text.starts_with(kQuoteBar)) text.remove_prefix(kQuoteBar.size());
            const std::size_t start = at;
            at += text.size();
            const std::size_t a = std::max(start, from), b = std::min(at, to);
            if (a < b) out.emplace_back(text.substr(a - start, b - a));
        }
    }
}

class Transcript final : public Element, public TranscriptColumn {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override;
    void commit() override;
    void declare(Frame& f, PrLayoutNode parent) override;
    void laid_out(Frame& f) override;
    // Its image menu's keys come before what is typed into the tab; the rest of it is the window's own.
    engine::KeyHolder key_part() const override {
        return motion_->menu_open() ? engine::KeyHolder::ImageMenu : engine::KeyHolder::Window;
    }
    bool keys_open(const Frame&) const override { return motion_->menu_open(); }

    bool event(Frame& f, const PrAppEvent& e) override {
        if (held_ == nullptr) return false;
        // A press on a button of a notice's is the button's: no selection starts there.
        bool button = false;
        if (e.kind == PrAppEventKind_PointerDown) {
            for (const PrLayoutNode node : buttons_) button = button || f.over(node, e.pointer.position);
        }
        const bool taken = !button && motion_->event(f, *this, e);
        // After the selection: a lift that selects opens no link.
        drawer_.event(f, e, motion_->selected(), spec_.link_slop);
        return taken;
    }
    std::uint64_t shapings() const override { return drawer_.shapings() + widths_.shapings() + goal_.shapings(); }
    bool wants_frame(double now_s) const override {
        return drawer_.wants_frame(now_s) || motion_->wants_frame(now_s) || !trail_.ranges.empty() || goal_.wants_frame() || !flashes_.empty();
    }

    // ---- TranscriptColumn ----
    std::size_t item_count() const override { return held_->shown(spec_.hide).size(); }
    float height_of(std::size_t item) const override { return items().height(item, source()); }
    PrLayoutNode node_of(std::size_t item) const override {
        // The items declared stand in a row.
        if (declared_.empty() || item < declared_.front().first) return kPrLayoutNodeNone;
        const std::size_t at = item - declared_.front().first;
        return at < declared_.size() ? declared_[at].second : kPrLayoutNodeNone;
    }
    std::string text_of(std::size_t item) const override;
    float inset() const override { return kept_->inset; }
    ItemPlace place_of(std::size_t item) const override {
        const Item& i = items()[item];
        return {i.first, i.count, i.piece.index, std::max(i.piece.count, 1u), i.piece.from.paragraph, i.piece.from.at,
                i.piece.to.paragraph, i.piece.to.at};
    }
    std::uint64_t session() const override { return spec_.session; }
    std::uint64_t generation() const override { return held_->generation; }
    std::uint64_t places() const override { return held_->places; }
    std::size_t entry_count() const override { return whole_; }
    const Entry& entry(std::size_t index) const override { return (*entries_)[index]; }
    bool is_ai(std::size_t index) const override { return entry(index).kind == EntryKind::Ai; }
    bool entry_shown(std::size_t index) const override;
    std::vector<std::string> find_units(std::size_t index) const override;
    std::vector<std::string> item_find_units(std::size_t item) const override;
    std::string block_text(const TextBlock& block) const override;

private:
    // What is kept of a session's entries. Both of hide mode's groupings are, so a change of mode finds the heights it
    // laid out before.
    struct Held {
        std::uint64_t revision = 0;
        std::uint64_t sealed_revision = 0;
        std::uint64_t generation = 1;
        std::uint64_t places = 1;                // moves with it, but for an entry that only says something else now
        TranscriptItems all, hidden;             // hide mode off, and on
        std::vector<window::EntrySign> signs;    // the entries as they were grouped
        // `below`: past every item, in what is drawn under them (a reply still growing, a bubble being sent): `seq` is the
        // number the next entry has, `into` how far under the items. `growing`: the reply that still grew under a view at its
        // end, 0 for none.
        struct At { std::uint64_t seq; float into; bool below = false; std::uint64_t growing = 0; };
        std::optional<At> at;                    // where the view stood at the last layout: the entry at its top, and how far in
        bool flush = false;                      // it was taller than its page at the last layout
        bool stood_again = false;                // it was moved there since the last round
        TranscriptItems& shown(bool hide) { return hide ? hidden : all; }
    };
    // Kept for as long as the window lives, past a tree that leaves the conversation out (a menu drawn by hand, another
    // tab, the lock): a view scrolled up comes back over the same heights. Numbers alone, and the game's own look:
    // nothing of what was said.
    struct Kept {
        std::map<std::uint64_t, Held> sessions;
        std::optional<bool> hide;      // the mode of the last round
        window::EntryRules rules;      // what the items were grouped by,
        JsonValue drawn_with;          // and laid out with
        float inset = 0;               // the room above the first item at the last layout
    };

    // Hands what the reply's drawer drew to the moving part, with the entry it is in.
    class Marks final : public ReplySink {
    public:
        explicit Marks(Transcript& owner) : owner_(owner) {}
        std::optional<std::size_t> entry;   // an AI's entry; none for another bubble
        void paragraph(PrLayoutNode node, std::optional<std::size_t> part) override {
            std::optional<TextBlock> block;
            if (entry && part) block = TextBlock{*entry, *part};
            owner_.motion_->paragraph(node, block);
        }
        void aside(PrLayoutNode node) override { owner_.motion_->aside(node); }
        void goes_on(PrLayoutNode node, std::string_view between) override { owner_.motion_->goes_on(node, between); }
        void link(PrLayoutNode leaf, const std::string& url) override { owner_.motion_->link(leaf, url); }
        void quote_as(PrLayoutNode node, std::string text) override { owner_.motion_->quote_as(node, std::move(text)); }
        ImageMarks image(PrLayoutNode box, const ReplyImageDrawn& image) override {
            return owner_.motion_->image(box, image);
        }

    private:
        Transcript& owner_;
    };

    const TranscriptItems& items() const { return held_->shown(spec_.hide); }
    ItemSource source() const { return source_of(now_, spec_.hide); }
    struct Entries {
        const std::vector<Entry>* all = nullptr;
        std::uint64_t revision = 0;
        std::size_t whole = 0;              // the entries that are whole: one still growing is after them
        const Entry* growing = nullptr;     // the AI's text still being written, with something in it
        std::uint64_t sealed_revision = 0;  // of the whole ones; 0: not known
        bool busy = false;                  // the AI's turn runs
    };
    Entries entries_of(Frame& f, std::uint64_t session) const;
    ItemSource source_of(const Entries& now, bool hide) const {
        return {*now.all, now.whole, spec_.rules, spec_.sizes, hide, now.busy, now.growing != nullptr && now.growing->peer,
                spec_.ai.text.markdown};
    }
    bool take(Held& held, const Entries& now);
    void stand_again(std::uint64_t session, Held& held, const Entries& now);
    // Whether the reply that grew under a view at its end is whole now. Its height is a guess until it is laid out, so a
    // scroll that leaves the end in this very frame goes on from the end, which is exact.
    static bool closed_under_end(const Held& held) {
        return held.at && held.at->growing != 0 && !held.signs.empty() && held.signs.back().seq >= held.at->growing;
    }
    void refresh(Frame& f);
    // A width for the mode that was never laid out: the other's, or the prompt's share of the window (v1: measure()).
    void assume_width(const Frame& f, Held& held) const {
        const float laid = std::max(held.all.width(), held.hidden.width());
        const float width = laid >= 1 ? laid : f.width * spec_.column.width_percent / 100;
        held.all.assume_width(width);
        held.hidden.assume_width(width);
    }
    void measure(Frame& f);
    PrLayoutNode declare_item(Frame& f, PrLayoutNode column, std::size_t i);
    void declare_notice(Frame& f, PrLayoutNode row, std::size_t i);
    PrLayoutNode declare_tools(Frame& f, PrLayoutNode column, std::size_t i, PrUiKey key);
    void declare_tool_line(Frame& f, PrLayoutNode tools, std::string_view text, float room, const std::string& whole);
    void draw(Frame& f, PrLayoutNode bubble, const BubbleLook& look, ReplyMessage message, std::optional<std::size_t> entry);
    bool read_waiting(Reader& r, const JsonValue& node, const std::string& where);
    bool read_bar(Reader& r, const JsonValue& node, const std::string& where);
    bool read_flash(Reader& r, const JsonValue& node, const std::string& where);
    void take_sent(Frame& f);
    double flash_of(const Frame& f, std::size_t entry, const std::string& text) const;
    void declare_all(Frame& f, PrLayoutNode column, const std::vector<Element*>& nodes);
    void declare_bar(Frame& f, PrLayoutNode column, bool after);
    void draw_card(Frame& f, PrLayoutNode box, const BubbleLook& look, std::string_view text,
                   std::optional<std::size_t> entry);
    std::string joined(std::size_t item, bool with_growing, std::vector<std::pair<std::size_t, std::size_t>>* starts) const;
    bool usage_answer(std::size_t index, std::string_view text) const {
        return window::is_cost_report(text) || window::answers_usage(*entries_, index);
    }
    ChatMarkdown card_blocks(std::string_view text) const {
        return window::is_cost_report(text) ? cost_report_blocks(text, spec_.cards.cost) : drawer_.markdown(text, true);
    }
    std::string tool_label(std::string_view text) const {
        return window::tool_label(text, spec_.tools.previews, spec_.tools.prompts);
    }
    float column_width(const Frame& f) const {
        const float laid = items().width();
        return laid >= 1 ? laid : f.width * spec_.column.width_percent / 100;
    }

    Spec spec_, next_;
    std::unique_ptr<TranscriptMotion> motion_ = make_transcript_motion();
    GoalBox goal_;
    struct Flash {
        std::string text;
        std::uint64_t session = 0, places = 0;
        std::size_t first = 0;   // the entry it can be, and those after
        double since = 0;
    };
    std::vector<Flash> flashes_;
    std::vector<std::string> sending_;   // as of the last round
    std::uint64_t sending_session_ = 0;
    mutable ReplyDrawer drawer_;   // its parses are kept as they are asked for
    BalancedWidths widths_;
    Marks marks_{*this};

    std::shared_ptr<Kept> kept_ = std::make_shared<Kept>();
    Held* held_ = nullptr;                          // the shown session's; never null once declared
    Entries now_;                                   // its entries this round, and the parts of them used most
    const std::vector<Entry>* entries_ = nullptr;
    std::size_t whole_ = 0;
    const Entry* growing_ = nullptr;
    bool growing_joins_ = false;                    // it is drawn in the last item, as one text with it
    // The notices whose detail is open, by session and entry: numbers alone, and past another tab's showing.
    using OpenDetails = std::set<std::pair<std::uint64_t, std::uint64_t>>;
    std::shared_ptr<OpenDetails> open_details_ = std::make_shared<OpenDetails>();

    std::vector<std::pair<std::size_t, PrLayoutNode>> declared_;   // the last round's items
    PrLayoutNode column_ = kPrLayoutNodeNone;                       // and its column
    std::vector<PrLayoutNode> buttons_;                             // the notices' buttons in it
    std::uint64_t column_session_ = 0;
    bool column_hide_ = false;
    std::map<std::string, std::vector<ChatLink>, std::less<>> tool_links_;

    // The light of the text that just came, in the entry it came to.
    GlyphTrail trail_;
    std::uint64_t trail_session_ = 0, trail_places_ = 0;
    std::size_t trail_entry_ = 0, trail_bytes_ = 0;
};

// ---- What the game gives ----------------------------------------------------------------------------------------------

bool Transcript::read(Reader& r, const JsonValue& node, const std::string& where) {
    next_ = {};
    std::string session;
    const Fields top{r, node, where};
    if (!r.text(node, "session", session, where) || !top.flag("hide", next_.hide) ||
        !top.flag("compacting", next_.compacting) || !top.length("link_slop", next_.link_slop)) {
        return false;
    }
    if (!session.empty()) {
        const auto [end, bad] = std::from_chars(session.data(), session.data() + session.size(), next_.session);
        if (bad != std::errc{} || end != session.data() + session.size()) return r.fail(where + ".session is no session's id");
    }
    static const JsonValue kNone{jl::JsonObject{}};
    const auto part = [&](const JsonValue& from, const char* name) -> const JsonValue& {
        const auto* found = Reader::field(from, name);
        return found != nullptr ? *found : kNone;
    };
    const JsonValue &column = part(node, "column"), &looks = part(node, "looks"), &rules = part(node, "rules");
    for (const auto& [value, name] : {std::pair{&column, ".column"}, {&looks, ".looks"}, {&rules, ".rules"}}) {
        if (value->as_object() == nullptr) return r.fail(where + name + " is not an object");
    }

    const std::string at_column = where + ".column";
    const Fields c{r, column, at_column};
    ColumnLook& look = next_.column;
    ItemSizes& sizes = next_.sizes;
    std::optional<float> share;
    if (!c.flag("panel", look.panel) || !r.number(column, "width_percent", 0, 100, share, at_column) ||
        !r.color(column, "fill", look.fill, at_column) || !c.length("radius", look.radius) ||
        !c.length("outline_width", look.outline_width) || !c.color("outline_ink", look.outline_ink) ||
        !c.length("margin_top", look.margin_top) || !c.length("padding_top", look.padding_top) ||
        !c.length("padding_right", look.padding_right) || !c.length("padding_bottom", look.padding_bottom) ||
        !c.length("padding_left", look.padding_left) || !c.length("inset_top", look.inset_top) ||
        !c.length("flush_top", look.flush_top) || !c.length("gap", sizes.entry_gap) ||
        !c.length("reply_gap", sizes.line_pitch) || !c.length("item_gap", sizes.list_item_gap) ||
        !c.length("body_size", sizes.body_size) || !c.length("tool_pitch", sizes.tool_pitch)) {
        return false;
    }
    if (share) look.width_percent = *share;

    const std::string at_looks = where + ".looks";
    const std::pair<const char*, BubbleLook*> kinds[] = {
        {"ai", &next_.ai},         {"person", &next_.person},     {"notice", &next_.notice},        {"bus", &next_.bus},
        {"tool", &next_.tool},     {"switch", &next_.switched},   {"compaction", &next_.compaction},
    };
    for (const auto& [name, out] : kinds) {
        const auto* one = Reader::field(looks, name);
        if (one == nullptr) return r.fail(at_looks + "." + name + " is missing");
        if (!out->read(r, *one, at_looks + "." + name)) return false;
    }
    const JsonValue &notice = part(looks, "notice"), &bus = part(looks, "bus"), &tool = part(looks, "tool");
    const JsonValue& words = part(part(looks, "compaction"), "words");
    std::optional<PrKitTextRole> label_role;
    const std::string at_words = at_looks + ".compaction.words", at_tool = at_looks + ".tool",
                      at_person = at_looks + ".person";
    if (!r.text(notice, "show_details", next_.show_details, at_looks + ".notice") ||
        !r.text(notice, "hide_details", next_.hide_details, at_looks + ".notice") ||
        !r.color(notice, "mark_ink", next_.mark_ink, at_looks + ".notice") ||
        !r.text(bus, "label", next_.bus_label, at_looks + ".bus") ||
        !r.choice(bus, "label_role", kRoles, label_role, at_looks + ".bus") ||
        !r.text(words, "running", next_.running, at_words) || !r.text(words, "done", next_.done, at_words) ||
        !r.text(words, "merging", next_.merging, at_words) || !r.text(words, "closed_all", next_.closed_all, at_words)) {
        return false;
    }
    if (label_role) next_.bus_label_role = *label_role;
    const Fields t{r, tool, at_tool};
    ToolLook& tools = next_.tools;
    std::optional<double> lines;
    if (!t.length("gap", tools.gap) || !r.number(tool, "lines", 1, 1000, lines, at_tool) ||
        !t.words("prompts", tools.prompts) || !t.words("previews", tools.previews) ||
        !r.color(tool, "prompt_ink", tools.prompt_ink, at_tool) || !r.color(tool, "link_ink", tools.link_ink, at_tool) ||
        !t.flag("links", tools.links)) {
        return false;
    }
    if (lines) tools.lines = static_cast<std::uint32_t>(*lines);
    if (!t.colors("inks", tools.inks) || !Fields{r, part(looks, "person"), at_person}.colors("inks", next_.message_inks)) {
        return false;
    }
    if (const auto* chevron = Reader::field(tool, "chevron")) {
        const std::string at = at_tool + ".chevron";
        const Fields v{r, *chevron, at};
        if (chevron->as_object() == nullptr) return r.fail(at + " is not an object");
        if (!r.length(*chevron, "size", tools.chevron_size, at) || !v.length("gap", tools.chevron_gap) ||
            !v.color("ink", tools.chevron_ink)) {
            return false;
        }
    }
    sizes.bubble_padding_x = next_.person.padding_x;
    sizes.bubble_padding_y = next_.person.padding_y;
    sizes.person_percent = next_.person.max_width_percent;
    sizes.bubble_percent = next_.bus.max_width_percent;
    sizes.tool_gap = tools.gap;
    sizes.tool_padding_y = next_.tool.padding_y;
    sizes.work_lines = tools.lines;

    const std::string at_rules = where + ".rules";
    const Fields u{r, rules, at_rules};
    std::vector<std::string> hidden_kinds;
    if (!u.flag("show_tools", next_.rules.show_tools) || !u.flag("show_notices", next_.rules.show_notices) ||
        !u.strings("hidden_tool_prefixes", next_.rules.hidden_tool_prefixes) ||
        !u.strings("hidden_notice_fragments", next_.rules.hidden_notice_fragments) || !u.strings("kinds", hidden_kinds) ||
        !u.strings("notice_fragments", next_.rules.hide_mode_fragments) ||
        !u.flag("folds_peer_talk", next_.rules.folds_peer_talk)) {
        return false;
    }
    for (const auto& kind : hidden_kinds) {
        if (kind == "tool") next_.rules.hides_tools = true;
        else if (kind == "bus") next_.rules.hides_bus = true;
        else if (kind == "notice") next_.rules.hides_notices = true;
        else return r.fail(at_rules + ".kinds: hide mode does not hide '" + kind + "'");
    }
    const auto* cards = Reader::field(node, "cards");
    if (cards != nullptr && !next_.cards.read(r, *cards, where + ".cards")) return false;
    next_.drawn_with = JsonValue(jl::JsonObject{{"column", column}, {"looks", looks}, {"cards", part(node, "cards")}});
    return motion_->read(r, Reader::field(node, "motion"), where + ".motion") && r.children(node, next_.children, where) &&
           read_waiting(r, node, where) && read_bar(r, node, where) && read_flash(r, node, where) &&
           goal_.read(r, Reader::field(node, "goal"), where + ".goal");
}

bool Transcript::read_waiting(Reader& r, const JsonValue& node, const std::string& where) {
    const auto* list = Reader::field(node, "waiting");
    if (list == nullptr) return true;
    const auto* items = list->as_array();
    if (items == nullptr) return r.fail(where + ".waiting is not a list");
    for (std::size_t i = 0; i < items->size(); ++i) {
        Element* element = r.child((*items)[i], where + ".waiting[" + std::to_string(i) + "]");
        if (element == nullptr) return false;
        next_.waiting.push_back(element);
    }
    return true;
}

bool Transcript::read_flash(Reader& r, const JsonValue& node, const std::string& where) {
    const auto* flash = Reader::field(node, "flash");
    if (flash == nullptr) return true;
    const std::string at = where + ".flash";
    if (flash->as_object() == nullptr) return r.fail(at + " is not an object");
    std::optional<double> peak, seconds;
    if (!r.number(*flash, "peak", 1, 8, peak, at) || !r.number(*flash, "seconds", 0, 10, seconds, at) ||
        !Fields{r, *flash, at}.strings("sending", next_.sending)) {
        return false;
    }
    next_.flash_peak = peak.value_or(1.0);
    next_.flash_seconds = seconds.value_or(0.0);
    return true;
}

// The messages sent since the last round, each lit from now. What was on its way when the session came to show is old.
void Transcript::take_sent(Frame& f) {
    std::erase_if(flashes_, [&](const Flash& flash) { return f.time_s - flash.since >= spec_.flash_seconds; });
    const bool same = sending_session_ == spec_.session;
    if (same && sending_ == spec_.sending) return;
    if (same && spec_.flash_peak > 1 && spec_.flash_seconds > 0 && !prUiUserPreferences(f.ui).reducedMotion) {
        auto known = sending_;
        for (const auto& text : spec_.sending) {
            if (const auto old = std::find(known.begin(), known.end(), text); old != known.end()) known.erase(old);
            else flashes_.push_back({text, spec_.session, held_->places, whole_, f.time_s});
        }
    }
    sending_ = spec_.sending;
    sending_session_ = spec_.session;
}

// The light of a message's words where it is an entry: from the peak down to 1, in steps of 1/128 (v1: View::sentFlashes).
double Transcript::flash_of(const Frame& f, std::size_t entry, const std::string& text) const {
    double gain = 1;
    for (const auto& flash : flashes_) {
        if (flash.session != spec_.session || flash.places != held_->places || entry < flash.first || flash.text != text) continue;
        const double peak = std::clamp(static_cast<double>(prUiDisplay(f.ui).headroom), 1.0, spec_.flash_peak);
        const double left = std::clamp(1 - (f.time_s - flash.since) / spec_.flash_seconds, 0.0, 1.0);
        gain = std::round(128 * (1 + (peak - 1) * left * left)) / 128;
    }
    return gain;
}

bool Transcript::read_bar(Reader& r, const JsonValue& node, const std::string& where) {
    const auto* bar = Reader::field(node, "bar");
    if (bar == nullptr) return true;
    const std::string at = where + ".bar", at_beside = at + ".beside";
    const auto* drawn = Reader::field(*bar, "node");
    const auto* beside = Reader::field(*bar, "beside");
    if (bar->as_object() == nullptr || drawn == nullptr || beside == nullptr || beside->as_object() == nullptr) {
        return r.fail(at + " needs node and beside");
    }
    BarPlace& p = next_.bar_place;
    const Fields b{r, *bar, at}, s{r, *beside, at_beside};
    if (!b.length("margin_top", p.margin_top, -kMaxLength) || !b.length("margin_first", p.margin_first, -kMaxLength) ||
        !b.length("margin_broken", p.margin_broken, -kMaxLength) || !b.length("margin_bottom", p.margin_bottom) ||
        !s.length("left", p.left) || !s.length("right", p.right) || !s.length("bottom", p.bottom) ||
        !s.length("glow", p.glow)) {
        return false;
    }
    Element* element = r.child(*drawn, at + ".node");
    if (element == nullptr) return false;
    next_.bar = dynamic_cast<ScannerBar*>(element);
    return next_.bar != nullptr || r.fail(at + ".node is no scanner");
}

void Transcript::commit() {
    spec_ = std::move(next_);
    motion_->commit();
    goal_.commit();
}

// ---- The entries ------------------------------------------------------------------------------------------------------

Transcript::Entries Transcript::entries_of(Frame& f, std::uint64_t session) const {
    static const std::vector<Entry> kNone;
    const auto facts = f.facts().transcript(session);
    Entries out;
    out.all = facts && facts->entries != nullptr ? facts->entries : &kNone;
    out.revision = facts ? facts->revision : 0;
    out.sealed_revision = facts ? facts->sealed_revision : 0;
    out.busy = facts && facts->open_turn_id != 0;
    const bool open = !out.all->empty() && out.all->back().kind == EntryKind::Ai && !out.all->back().sealed;
    out.whole = out.all->size() - (open ? 1 : 0);
    if (open && !out.all->back().text.empty()) out.growing = &out.all->back();
    return out;
}

// The entries grouped so far stand as long as they are the ones there were, with more after them. Otherwise they are
// grouped again: /clear, an earlier entry changed, or more of them came between (what the server sends of another AI's
// messages goes with hide mode). True when they were.
bool Transcript::take(Held& held, const Entries& now) {
    if (held.revision == now.revision) return false;
    held.revision = now.revision;
    auto& signs = held.signs;
    // A reply that grew changed no whole entry: a chunk of it costs nothing here, however long the conversation is.
    if (now.sealed_revision != 0 && held.sealed_revision == now.sealed_revision && signs.size() == now.whole) return false;
    held.sealed_revision = now.sealed_revision;
    const auto sign = [&](std::size_t i) { return window::entry_sign((*now.all)[i]); };
    bool same = signs.size() <= now.whole, stand = same;
    for (std::size_t i = 0; stand && i < signs.size(); ++i) {
        const auto now_is = sign(i);
        same = same && signs[i] == now_is;
        stand = signs[i].same_entry(now_is);
    }
    same = same && stand;
    if (!same) {
        // What still reads as it did keeps the height it had; an entry whose text changed is laid out again.
        const auto seqs = window::unchanged_entries(signs, *now.all, now.whole);
        held.all.clear_for(seqs, spec_.sizes);
        held.hidden.clear_for(seqs, spec_.sizes);
        signs.clear();
        ++held.generation;
        if (!stand) ++held.places;
        if (&held == held_) declared_.clear();
    }
    for (std::size_t i = signs.size(); i < now.whole; ++i) signs.push_back(sign(i));
    return !same;
}

// A session scrolled up stands again on the entry that was at the top of its view, as far into it; where that entry does
// not show now, on the first after it that does; with none after it, at the end (v1: toggleHideMode, View::hideAnchors).
void Transcript::stand_again(std::uint64_t session, Held& held, const Entries& now) {
    if (!held.at || !motion_->scrolled(session)) return;
    const auto found = std::lower_bound(held.signs.begin(), held.signs.end(), held.at->seq,
                                        [](const window::EntrySign& s, std::uint64_t seq) { return s.seq < seq; });
    TranscriptItems::Anchor anchor;
    anchor.entry = static_cast<std::size_t>(found - held.signs.begin());
    if (found != held.signs.end() && found->seq == held.at->seq) anchor.into = held.at->into;
    const ItemSource source = source_of(now, spec_.hide);
    auto& items = held.shown(spec_.hide);
    items.group(source, &held.shown(!spec_.hide));
    if (closed_under_end(held)) {
        motion_->follow_end(session);
    } else if (held.at->below && found == held.signs.end() && !held.signs.empty()) {
        motion_->stand(session, items.end(source, kept_->inset) + held.at->into);
    } else {
        motion_->stand(session, items.offset_of(source, anchor, kept_->inset));
    }
    held.stood_again = true;
}

void Transcript::refresh(Frame& f) {
    kept_ = f.kept<Kept>("transcript.items");
    motion_->take_up(f);
    // Another rule groups the entries again; another look lays them out again.
    if (kept_->rules != spec_.rules) {
        for (auto& [id, held] : kept_->sessions) {
            held.all.clear();
            held.hidden.clear();
            ++held.generation;
            ++held.places;
        }
        declared_.clear();
        kept_->rules = spec_.rules;
    } else if (kept_->drawn_with != spec_.drawn_with) {
        for (auto& [id, held] : kept_->sessions) {
            held.all.forget_heights();
            held.hidden.forget_heights();
        }
        declared_.clear();
    }
    if (kept_->drawn_with != spec_.drawn_with) kept_->drawn_with = spec_.drawn_with;
    // Hide mode is every session's at once.
    const bool toggled = kept_->hide && *kept_->hide != spec_.hide;
    kept_->hide = spec_.hide;
    if (toggled) {
        declared_.clear();   // laid out in the mode it was: neither measures it again
        for (auto& [id, held] : kept_->sessions) {
            assume_width(f, held);
            const Entries now = entries_of(f, id);
            (void)take(held, now);
            stand_again(id, held, now);
        }
    }
    open_details_ = f.kept<OpenDetails>("transcript.details");
    if (column_session_ != spec_.session) {
        // Another session comes to show: the ones the window no longer holds are let go.
        std::erase_if(kept_->sessions, [&](const auto& kept) {
            return kept.first != spec_.session && !f.facts().transcript(kept.first);
        });
    }
    held_ = &kept_->sessions[spec_.session];
    assume_width(f, *held_);
    now_ = entries_of(f, spec_.session);
    if (take(*held_, now_) || closed_under_end(*held_)) stand_again(spec_.session, *held_, now_);
    entries_ = now_.all;
    whole_ = now_.whole;
    growing_ = now_.growing;
}

// What the last layout gave the items it held, and the place the view stands at in it.
void Transcript::measure(Frame& f) {
    if (column_ == kPrLayoutNodeNone || column_session_ != spec_.session || column_hide_ != spec_.hide) return;
    const auto extent = [&](PrLayoutNode node) {
        return prLayoutRectToPx(prLayoutNodeBounds(f.tree, node, PrLayoutCoordinates_Layout));
    };
    const PrRect at = extent(column_);
    std::vector<std::pair<std::size_t, float>> heights;
    heights.reserve(declared_.size());
    for (const auto& [item, node] : declared_) {
        const PrRect box = extent(node);
        heights.emplace_back(item, box.bottom - box.top);
    }
    held_->shown(spec_.hide).laid_out(at.right - at.left, heights, spec_.sizes);
}

void Transcript::laid_out(Frame& f) {
    if (held_ == nullptr) return;
    motion_->laid_out(f, *this);
    measure(f);
    held_->at.reset();
    if (const auto offset = motion_->laid_at()) {
        if (const auto top = items().anchor(source(), *offset, kept_->inset)) {
            held_->at = Held::At{held_->signs[top->entry].seq, top->into};
        } else if (growing_ != nullptr || !held_->signs.empty()) {
            const std::uint64_t next = held_->signs.empty() ? 1 : held_->signs.back().seq + 1;
            held_->at = Held::At{growing_ != nullptr ? std::max(growing_->entry_seq, next) : next,
                                 *offset - items().end(source(), kept_->inset), true};
        }
        if (held_->at && growing_ != nullptr && !motion_->scrolled(spec_.session)) held_->at->growing = growing_->entry_seq;
    }
}

std::string Transcript::joined(std::size_t item, bool with_growing,
                               std::vector<std::pair<std::size_t, std::size_t>>* starts) const {
    const Item& i = items()[item];
    std::string text;
    for (std::size_t j = i.first; j < std::min<std::size_t>(i.first + i.count, whole_); ++j) {
        const Entry& e = (*entries_)[j];
        if (e.kind != EntryKind::Ai) continue;   // hidden between them
        if (starts != nullptr) starts->push_back({j, text.size()});
        text += e.text;
    }
    if (with_growing && growing_ != nullptr) {
        const std::size_t closed = text.size();
        if (starts != nullptr) starts->push_back({whole_, closed});
        text += growing_->text;
        // A link still arriving at the growing end waits; what closed before stays.
        text.resize(std::max(chat_shown_while_growing(text), closed));
    }
    return text;
}

std::string Transcript::text_of(std::size_t item) const {
    const Item& i = items()[item];
    const Entry& e = (*entries_)[i.first];
    if (e.kind == EntryKind::Tool) {
        std::string whole;
        for (std::uint32_t t = 0; t < i.count; ++t) {
            if (t != 0) whole += '\n';
            whole += tool_label((*entries_)[i.first + t].text);
        }
        return whole;
    }
    if (e.kind == EntryKind::Bus) return std::string(window::bus_line(e.text).body);
    return i.count > 1 ? joined(item, false, nullptr) : e.text;
}

bool Transcript::entry_shown(std::size_t index) const {
    const Entry& e = (*entries_)[index];
    if (spec_.hide && spec_.rules.folds_peer_talk && e.peer) {
        return window::peer_talk(*entries_, whole_, index, now_.busy, growing_ != nullptr && growing_->peer) ==
               window::PeerTalk::Ask;
    }
    return !window::entry_hidden(e, spec_.rules, spec_.hide);
}

std::vector<std::string> Transcript::find_units(std::size_t index) const {
    std::vector<std::string> units;
    if (!entry_shown(index)) return units;
    const Entry& e = (*entries_)[index];
    std::string_view source = e.text;
    if (e.kind == EntryKind::Bus) {
        const auto line = window::bus_line(e.text);
        if (!line.sender.empty()) units.push_back(fill_words(spec_.bus_label, {{"sender", line.sender}}));
        source = line.body;
    }
    if (e.kind == EntryKind::Tool || !spec_.ai.text.markdown) {
        units.emplace_back(source);
        return units;
    }
    // Parsed here and not through the drawer's cache of what it draws: a count over thousands of entries would push
    // every message in sight out of it.
    paragraph_units(parse_chat_markdown(source, e.kind != EntryKind::Ai), EntryPiece{}, units);
    return units;
}

std::vector<std::string> Transcript::item_find_units(std::size_t item) const {
    const Item& i = items()[item];
    std::vector<std::string> units;
    if (i.piece.count > 1) {
        paragraph_units(drawer_.markdown((*entries_)[i.first].text, false), i.piece, units);
        return units;
    }
    for (std::size_t e = i.first; e < i.first + i.count; ++e) {
        for (auto& unit : find_units(e)) units.push_back(std::move(unit));
    }
    return units;
}

std::string Transcript::block_text(const TextBlock& block) const {
    std::string source;
    if (block.entry == whole_) {
        if (growing_ == nullptr) return {};
        source = growing_->text.substr(0, chat_shown_while_growing(growing_->text));
    } else if (block.entry < whole_ && is_ai(block.entry)) {
        source = (*entries_)[block.entry].text;
        // An item that draws more than its first entry: the text it draws, so the blocks are its blocks.
        const auto& all = items().all();
        const auto at = std::lower_bound(all.begin(), all.end(), block.entry,
                                         [](const Item& i, std::size_t entry) { return i.first < entry; });
        if (at != all.end() && at->first == block.entry) {
            const auto item = static_cast<std::size_t>(at - all.begin());
            const bool with_growing = growing_joins_ && item + 1 == all.size();
            if (at->count > 1 || with_growing) source = joined(item, with_growing, nullptr);
        }
    }
    if (source.empty()) return {};
    if (!spec_.ai.text.markdown) return block.part == 0 ? source : std::string();
    const bool card = usage_answer(block.entry, source);
    const ChatMarkdown blocks = card ? card_blocks(source) : drawer_.markdown(source, false);
    std::size_t part = 0;
    for (const auto& paragraph : blocks) {
        if (!paragraph.image.empty()) continue;   // an image is a block of its own, which the image menu copies
        if (part++ != block.part) continue;
        std::string text = paragraph.table_rows.empty() ? std::string() : chat_table_markdown(paragraph);
        for (const auto& run : paragraph.runs) text += run.text;
        if (paragraph.code_block) {
            while (text.ends_with('\n')) text.pop_back();
        }
        return text;
    }
    return {};
}

// ---- The column -------------------------------------------------------------------------------------------------------

void Transcript::declare(Frame& f, PrLayoutNode parent) {
    refresh(f);
    take_sent(f);
    drawer_.begin(f);
    buttons_.clear();
    const ColumnLook& look = spec_.column;

    BoxStyles s;
    s.box.boxSizing = PrLayoutBoxSizing_BorderBox;
    s.box.display = PrLayoutDisplay_Flex;
    s.box.minHeight = prLayoutLengthPx(0);
    s.box.overflowX = PrLayoutOverflow_Hidden;
    s.box.overflowY = PrLayoutOverflow_Scroll;
    s.box.scrollbarWidth = PrLayoutScrollbarWidth_None;
    s.box.overflowAnchor = PrLayoutOverflowAnchor_Auto;
    if (look.panel) {
        s.box.width = prLayoutLengthPercent(look.width_percent);
        s.box.margin[PrRectSide_Left] = s.box.margin[PrRectSide_Right] = prLayoutLengthAuto();
    }
    s.flex.direction = PrLayoutFlexDirection_Column;
    s.flex.grow = 1;
    s.flex.basis = prLayoutLengthPx(0);
    if (look.fill) s.fill(*look.fill);
    s.outline(look.outline_width, look.outline_ink);
    s.box.margin[PrRectSide_Top] = prLayoutLengthPx(look.margin_top);
    s.round(look.radius);
    const auto scroller = s.declare(f, parent, ui_key() != 0 ? ui_key() : key_of("transcript"), PrUiFlag_Scrollable);
    f.remember(given_key(), scroller);

    BoxStyles c;
    c.box.boxSizing = PrLayoutBoxSizing_BorderBox;
    c.box.position = PrLayoutPosition_Relative;
    c.box.display = PrLayoutDisplay_Flex;
    c.box.width = prLayoutLengthPercent(look.panel ? 100 : look.width_percent);
    c.box.minHeight = prLayoutLengthPercent(100);
    c.box.margin[PrRectSide_Left] = c.box.margin[PrRectSide_Right] = prLayoutLengthAuto();
    if (!look.panel) c.box.padding[PrRectSide_Top] = prLayoutLengthPx(look.inset_top);
    c.flex.direction = PrLayoutFlexDirection_Column;
    c.flex.justifyContent = PrLayoutAlignment_FlexEnd;
    c.flex.rowGap = prLayoutLengthPx(spec_.sizes.entry_gap);
    c.flex.shrink = 0;
    auto column = c.declare(f, scroller);

    // A conversation taller than its area meets the strip's line: the panel's top corners go square and its gap from the
    // strip moves inside the scrolling column, which keeps the threshold where it was.
    bool flush = false;
    if (look.panel) {
        PrVec2 content{}, viewport{};
        const bool laid = prUiExtent(f.ui, column, PrUiAxisFlag_Y, &content) &&
                          prUiExtent(f.ui, scroller, PrUiAxisFlag_Y, &viewport);
        // Before there is a layout, as it was when the session last showed: a view is stood on its entry in this round.
        flush = laid ? content.y > viewport.y : held_->flush;
        held_->flush = flush;
        if (flush) {
            f.restyle_box(scroller, [&](PrLayoutBoxStyle& box) {
                box.margin[PrRectSide_Top] = prLayoutLengthPx(-look.outline_width);
            });
            f.restyle_decoration(scroller, [&](PrLayoutDecorationStyle& d) {
                std::fill_n(d.radii, 4, prLayoutLengthPx(0));   // both axes of the two upper corners
            });
            f.restyle_box(column, [&](PrLayoutBoxStyle& box) {
                box.padding[PrRectSide_Top] = prLayoutLengthPx(look.flush_top);
            });
        }
        BoxStyles inner;
        inner.box.boxSizing = PrLayoutBoxSizing_BorderBox;
        inner.box.position = PrLayoutPosition_Relative;
        inner.box.display = PrLayoutDisplay_Flex;
        inner.padding(look.padding_top, look.padding_right, look.padding_bottom, look.padding_left);
        inner.flex = c.flex;
        inner.flex.grow = 1;
        column = inner.declare(f, column);
    }
    kept_->inset = look.panel ? (flush ? look.flush_top : 0) : look.inset_top;

    // The heights the last round's items took, then the entries that came since.
    auto& items = held_->shown(spec_.hide);
    measure(f);
    items.group(source(), &held_->shown(!spec_.hide));
    column_ = column;
    column_session_ = spec_.session;
    column_hide_ = spec_.hide;
    declared_.clear();

    // The growing text's light, before the items, since the last of them may draw it.
    if (trail_session_ != spec_.session || trail_places_ != held_->places) {
        trail_ = {};
        trail_session_ = spec_.session;
        trail_places_ = held_->places;
        trail_entry_ = whole_;
        trail_bytes_ = growing_ != nullptr ? growing_->text.size() : 0;
    }
    expire_light(spec_.ai.text.glyph, trail_, f.time_s);
    if (growing_ != nullptr) {
        if (trail_entry_ != whole_ || growing_->text.size() < trail_bytes_) {
            trail_entry_ = whole_;
            trail_bytes_ = 0;
            trail_.ranges.clear();
        }
        if (growing_->text.size() > trail_bytes_) {
            light_new_text(f, spec_.ai.text.glyph, trail_, growing_->text, trail_bytes_, growing_->text.size());
            trail_bytes_ = growing_->text.size();
        }
    }

    const float viewport = std::max(f.height, 1.0f);
    const TranscriptPlace place = motion_->place(f, *this, scroller, viewport);
    const bool stood_again = std::exchange(held_->stood_again, false);
    if (place.at_end || stood_again) {
        // It follows its end, and the items slide as entries arrive: anchoring would hold the view on what showed. And
        // where the view was just stood on an entry, anchoring would move it by the same change a second time.
        f.restyle_box(scroller, [](PrLayoutBoxStyle& box) { box.overflowAnchor = PrLayoutOverflowAnchor_None; });
    }
    // Growing text that goes on the AI's block before it, with nothing shown between, draws in that block's item, as one
    // text with it: nothing moves when it closes and joins that item as its entry.
    const bool after_ai = !items.empty() && (*entries_)[items.all().back().first].kind == EntryKind::Ai;
    growing_joins_ = growing_ != nullptr && growing_->continues && after_ai && items.entries() == whole_ &&
                     items.all().back().piece.count == 1;
    const auto cut = [&](std::size_t index) {
        std::vector<window::PieceSpan> spans;
        const std::string& text = (*entries_)[index].text;
        if (usage_answer(index, text)) return spans;
        for (const auto& span : drawer_.pieces(text, spec_.ai.text)) {
            spans.push_back({{{span.piece.from.paragraph, span.piece.from.at}, {span.piece.to.paragraph, span.piece.to.at},
                              span.piece.index, span.piece.count},
                             span.lines, span.chars, gap_of(span.join)});
        }
        return spans;
    };
    const auto sight = items.in_sight(source(), place.at_end, place.offset, viewport, kept_->inset, f.serial, cut,
                                      stood_again && !place.at_end);
    const auto spacer = [&](std::string_view name, float height) {
        BoxStyles room;
        room.box.boxSizing = PrLayoutBoxSizing_BorderBox;
        room.box.height = prLayoutLengthPx(std::max(height, 0.0f));
        room.flex.shrink = 0;
        (void)room.declare(f, column, prHashMixKeys(key_of(name), spec_.session));
    };
    // The column puts its own gap after a spacer, as after an item: a spacer's height leaves that out.
    if (sight.first != 0) spacer("above", sight.above - items.gap_below(sight.first - 1, spec_.sizes));
    for (std::size_t i = sight.first; i < sight.end; ++i) declared_.emplace_back(i, declare_item(f, column, i));
    if (sight.end != items.size()) spacer("below", sight.below - items.gap_below(sight.end - 1, spec_.sizes));

    bool after = false;   // something stands under the entries, on the AI's side
    const bool drawn_in_item = growing_joins_ && !declared_.empty() && declared_.back().first + 1 == items.size();
    if (growing_ != nullptr && !drawn_in_item && !(spec_.hide && spec_.rules.folds_peer_talk && growing_->peer)) {
        const std::size_t shown = chat_shown_while_growing(growing_->text);
        if (shown != 0) {
            after = true;
            // Under the AI's last text with nothing shown between, it reads on as one reply.
            const auto row = declare_entry_row(f, column, spec_.ai, 0,
                                               after_ai ? spec_.sizes.line_pitch - spec_.sizes.entry_gap : 0.0f);
            ReplyMessage message;
            message.source = std::string_view(growing_->text).substr(0, shown);
            message.growing = true;
            message.trail = &trail_;
            const auto box = drawer_.box(f, row, spec_.ai.text);
            if (usage_answer(whole_, message.source)) {
                draw_card(f, box, spec_.ai, message.source, whole_);
            } else {
                draw(f, box, spec_.ai, message, whole_);
            }
        }
    }
    // A compaction running is one bubble: the last entry's own, when that is a compaction (declare_notice), else this.
    const bool last_compacted = !items.empty() && (*entries_)[items.all().back().first].compaction;
    if (spec_.compacting && !(last_compacted && growing_ == nullptr)) {
        after = true;
        const auto bubble = declare_bubble(f, declare_entry_row(f, column, spec_.compaction, 0), spec_.compaction);
        (void)declare_line(f, bubble, spec_.running, spec_.compaction.role, spec_.compaction.ink);
    }
    declare_all(f, column, spec_.children);
    declare_bar(f, column, after || !spec_.children.empty());
    motion_->declared(f, *this);
    goal_.declare(f, parent, scroller, flush, spec_.bar != nullptr ? spec_.bar->clock(f) : f.time_s);
}

void Transcript::declare_all(Frame& f, PrLayoutNode column, const std::vector<Element*>& nodes) {
    for (Element* child : nodes) {
        if (auto* bubble = dynamic_cast<BubbleElement*>(child)) {
            marks_.entry.reset();
            bubble->lend({&drawer_, &marks_, &widths_, column_width(f)});
        }
        f.declare(*child, column);
    }
}

// The state's lights and the person's bubbles that are no entries yet (v1: the end of transcript()). The lights' row is
// reserved: it leaves the flow to share its line only with the person's bubbles on the right, so only when the last thing
// above it is the person's own. `after`: the AI's side has something under the entries.
void Transcript::declare_bar(Frame& f, PrLayoutNode column, bool after) {
    if (spec_.bar == nullptr) {
        declare_all(f, column, spec_.waiting);
        return;
    }
    using Look = sync::CursorLook;
    const auto shown = spec_.bar->take(f);
    const bool strip = shown.look != Look::None && shown.look != Look::Red;
    const bool pending = !spec_.waiting.empty();
    const bool last_is_person = whole_ != 0 && (*entries_)[whole_ - 1].kind == EntryKind::Person && !after;
    const bool own_line = strip && ((pending && after) || (shown.above && (pending || last_is_person)));
    if (own_line) declare_all(f, column, spec_.waiting);
    const bool follows = !declared_.empty() || after || own_line;
    f.declare(*spec_.bar, column);
    if (const auto row = spec_.bar->row(); row != kPrLayoutNodeNone) {
        const BarPlace& p = spec_.bar_place;
        f.restyle_box(row, [&](PrLayoutBoxStyle& box) {
            const float top = !strip ? p.margin_broken : follows ? p.margin_top : p.margin_first;
            box.margin[PrRectSide_Top] = prLayoutLengthPx(top);
            box.margin[PrRectSide_Bottom] = prLayoutLengthPx(strip ? p.margin_bottom : 0.0f);
            if (!strip || own_line || !(pending || last_is_person)) return;
            box.position = PrLayoutPosition_Absolute;
            // Its left edge stands out by the glow's room and its padding takes it back, so the lamps stand where they did
            // and the cut leaves the first one's glow whole. It is cut across only: the glow above and below stays.
            box.inset[PrRectSide_Left] = prLayoutLengthPx(p.left - p.glow);
            box.padding[PrRectSide_Left] = prLayoutLengthPx(p.glow);
            box.inset[PrRectSide_Right] = prLayoutLengthPx(p.right);
            box.margin[PrRectSide_Bottom] = prLayoutLengthPx(0);
            box.inset[PrRectSide_Bottom] = prLayoutLengthPx(p.bottom);
            box.overflowX = PrLayoutOverflow_Clip;
            box.overflowY = PrLayoutOverflow_Visible;
        });
    }
    if (!own_line) declare_all(f, column, spec_.waiting);
}

void Transcript::draw(Frame& f, PrLayoutNode bubble, const BubbleLook& look, ReplyMessage message,
                      std::optional<std::size_t> entry) {
    message.session = spec_.session;
    message.column_width = column_width(f);
    marks_.entry = entry;
    drawer_.draw(f, bubble, look.text, message, &marks_);
}

void Transcript::draw_card(Frame& f, PrLayoutNode box, const BubbleLook& look, std::string_view text,
                           std::optional<std::size_t> entry) {
    spec_.cards.dress(f, box);
    const ChatMarkdown blocks = card_blocks(text);
    ReplyMessage message;
    message.source = text;
    if (look.text.markdown) message.blocks = &blocks;
    message.blocks_gap = spec_.cards.gap;
    draw(f, box, look, message, entry);
}

PrLayoutNode Transcript::declare_item(Frame& f, PrLayoutNode column, std::size_t i) {
    const auto& items = this->items();
    const Item& item = items[i];
    const Entry& e = (*entries_)[item.first];
    // Keyed by its session and entry, so it keeps its node and its set text as the items in sight change. A long entry's
    // first piece has the key the whole entry has.
    PrUiKey key = prHashMixKeys(prHashMixKeys(key_of("entry"), spec_.session), e.entry_seq);
    if (item.piece.index != 0) key = prHashMixKeys(key, item.piece.index);
    const bool last = i + 1 == items.size();
    switch (e.kind) {
        case EntryKind::Bus: {
            const auto row = declare_entry_row(f, column, spec_.bus, key);
            const auto bubble = declare_bubble(f, row, spec_.bus);
            const auto line = window::bus_line(e.text);
            if (line.body.size() != e.text.size()) {
                const auto sender = declare_line(f, bubble, fill_words(spec_.bus_label, {{"sender", line.sender}}),
                                                 spec_.bus_label_role, spec_.bus.ink);
                motion_->paragraph(sender, std::nullopt);
            }
            draw(f, bubble, spec_.bus, {.source = line.body}, std::nullopt);
            return row;
        }
        case EntryKind::Person: {
            const auto row = declare_entry_row(f, column, spec_.person, key);
            const std::string said = declare_sent_pictures(f, drawer_, row, spec_.person, spec_.session, e.text, column_width(f));
            if (said.empty() && !e.text.empty()) return row;   // its images are all of it
            const bool whole = said == f.facts().sent_message(spec_.session, e.text);
            const float width =
                spec_.person.balanced && whole ? widths_.of(f, drawer_, spec_.person, said, column_width(f)) : 0.0f;
            const auto bubble = declare_bubble(f, row, spec_.person, width);
            const double gain = flashes_.empty() ? 1.0 : flash_of(f, item.first, e.text);
            if (const auto ink = spec_.message_inks.find(e.text); ink != spec_.message_inks.end()) {
                BubbleLook inked = spec_.person;
                inked.text.ink = ink->second;
                draw(f, bubble, inked, {.source = said, .gain = gain}, std::nullopt);
            } else {
                draw(f, bubble, spec_.person, {.source = said, .gain = gain}, std::nullopt);
            }
            return row;
        }
        case EntryKind::CommandNotice: {
            const bool switched = !window::switch_line(e).empty();
            const auto row = declare_entry_row(
                f, column, e.compaction ? spec_.compaction : switched ? spec_.switched : spec_.notice, key);
            declare_notice(f, row, i);
            return row;
        }
        case EntryKind::Ai: {
            const float closer = item.gap == ItemGap::Entry ? 0.0f : items.gap_above(i, spec_.sizes) - spec_.sizes.entry_gap;
            const auto row = declare_entry_row(f, column, spec_.ai, key, closer);
            const auto box = drawer_.box(f, row, spec_.ai.text);
            const bool with_growing = growing_joins_ && last;
            if (item.count == 1 && !with_growing) {
                if (usage_answer(item.first, e.text)) {
                    draw_card(f, box, spec_.ai, e.text, item.first);
                    return row;
                }
                const ReplyPiece piece = reply_piece(item.piece);
                ReplyMessage message;
                message.source = e.text;
                if (item.piece.count > 1) message.piece = &piece;
                if (item.first == trail_entry_ && !trail_.ranges.empty()) message.trail = &trail_;
                draw(f, box, spec_.ai, message, item.first);
                return row;
            }
            std::vector<std::pair<std::size_t, std::size_t>> starts;
            const std::string whole = joined(i, with_growing, &starts);
            if (usage_answer(item.first, whole)) {
                draw_card(f, box, spec_.ai, whole, item.first);
                return row;
            }
            // The light of the text that just came, placed where its entry starts in the joined text.
            GlyphTrail shifted;
            for (const auto& [entry, at] : starts) {
                if (entry != trail_entry_) continue;
                for (auto range : trail_.ranges) shifted.ranges.push_back({range.start + at, range.end + at, range.birth});
            }
            ReplyMessage message;
            message.source = whole;
            message.growing = with_growing;
            if (!shifted.ranges.empty()) message.trail = &shifted;
            draw(f, box, spec_.ai, message, item.first);
            return row;
        }
        case EntryKind::Tool: break;
    }
    return declare_tools(f, column, i, key);
}

void Transcript::declare_notice(Frame& f, PrLayoutNode row, std::size_t i) {
    const Item& item = items()[i];
    const Entry& e = (*entries_)[item.first];
    if (e.compaction) {
        // A merged session's marker reads the same for good. The last compaction shown, while the harness compacts again
        // with nothing after it, reads as running in its place: two in a row are one bubble whose words change.
        const auto marker = window::merge_marker(e.text);
        const bool again = spec_.compacting && i + 1 == items().size() && growing_ == nullptr;
        const std::string& words = marker == window::MergeMarker::ClosedAll ? spec_.closed_all
                                   : marker == window::MergeMarker::Merging ? spec_.merging
                                   : again                                  ? spec_.running
                                                                            : spec_.done;
        (void)declare_line(f, declare_bubble(f, row, spec_.compaction), words, spec_.compaction.role, spec_.compaction.ink);
        return;
    }
    if (const auto line = window::switch_line(e); !line.empty()) {
        (void)declare_line(f, declare_bubble(f, row, spec_.switched), line, spec_.switched.role, spec_.switched.ink);
        return;
    }
    const auto bubble = declare_bubble(f, row, spec_.notice);
    if (e.account_email_end != 0) {
        (void)declare_line(f, bubble, e.text, PrKitTextRole_Body, spec_.mark_ink);
        return;
    }
    const auto message = [&](std::string_view text) {
        if (is_usage_notice(text) || window::is_cost_report(text)) {
            if (spec_.notice.text.markdown && text.starts_with("**Usage**\n")) {
                spec_.cards.dress(f, bubble);
                if (draw_usage_grid(f, bubble, text, spec_.cards, marks_)) return;
            }
            draw_card(f, bubble, spec_.notice, text, std::nullopt);
            return;
        }
        if (spec_.notice.text.markdown &&
            draw_session_info(f, bubble, text, spec_.cards, drawer_, column_width(f), marks_)) {
            return;
        }
        draw(f, bubble, spec_.notice, {.source = text}, std::nullopt);
    };
    marks_.entry.reset();
    const std::size_t start = e.detail_start;
    const bool inside = start < e.text.size() && (static_cast<unsigned char>(e.text[start]) & 0xC0) == 0x80;
    if (start == 0 || start > e.text.size() || inside) {
        message(e.text);
        return;
    }
    // Plain words, and their technical detail behind a button.
    const std::pair<std::uint64_t, std::uint64_t> id{spec_.session, e.entry_seq};
    const bool open = open_details_->contains(id);
    std::string_view plain = std::string_view(e.text).substr(0, start);
    while (!plain.empty() && (plain.back() == '\n' || plain.back() == ' ')) plain.remove_suffix(1);
    message(open ? std::string_view(e.text) : plain);
    PrKitButton button{};
    button.key = prHashMixKeys(prHashMixKeys(key_of("details"), spec_.session), e.entry_seq);
    button.text = view_of(open ? spec_.hide_details : spec_.show_details);
    const auto toggle = prKitButton(f.kit, bubble, button, PrKitButtonStyle{});
    motion_->aside(toggle);
    buttons_.push_back(toggle);
    if (prKitActivated(f.kit, toggle)) {
        if (open) open_details_->erase(id);
        else open_details_->insert(id);
        prUiRequestFrame(f.ui);
    }
}

// ---- Tool lines -------------------------------------------------------------------------------------------------------

// A run of tool lines is one work group: its latest lines, each cut at the last whole character that fits. A double-click
// on any of them quotes the whole group.
PrLayoutNode Transcript::declare_tools(Frame& f, PrLayoutNode column, std::size_t i, PrUiKey key) {
    const Item& item = items()[i];
    const BubbleLook& look = spec_.tool;
    const ToolLook& tool = spec_.tools;
    const float chevron = tool.chevron_size ? *tool.chevron_size + tool.chevron_gap : 0.0f;
    BoxStyles s;
    s.box.boxSizing = PrLayoutBoxSizing_BorderBox;
    s.box.position = PrLayoutPosition_Relative;
    s.box.display = PrLayoutDisplay_Flex;
    s.box.maxWidth = prLayoutLengthPercent(look.max_width_percent);
    s.box.minWidth = prLayoutLengthPx(0);
    s.box.overflowX = PrLayoutOverflow_Hidden;
    s.padding(look.padding_y, look.padding_x, look.padding_y, look.padding_x + chevron);
    s.flex.alignSelf = PrLayoutAlignment_FlexStart;
    s.flex.direction = PrLayoutFlexDirection_Column;
    s.flex.rowGap = prLayoutLengthPx(tool.gap);
    s.flex.shrink = 0;
    if (look.fill) s.fill(*look.fill);
    s.round(look.radius);
    s.outline(look.outline_width, look.outline_ink);
    const auto tools = s.declare(f, column, key);
    if (tool.chevron_size) {
        PrKitPathIcon arrow{};
        arrow.key = key_of("tool-chevron");
        arrow.path = prKitIconPath(f.kit, PrStudioIconKind_ChevronRight);
        arrow.color = tool.chevron_ink;
        arrow.stroked = true;
        PrKitIconStyle size{};
        size.size = *tool.chevron_size;
        const auto icon = prKitPathIcon(f.kit, tools, arrow, size);
        f.restyle_box(icon, [&](PrLayoutBoxStyle& box) {
            box.position = PrLayoutPosition_Absolute;
            box.inset[PrRectSide_Left] = prLayoutLengthPx(look.padding_x);
            box.inset[PrRectSide_Top] = prLayoutLengthPx(look.padding_y);
        });
    }
    const float room = std::max(0.0f, (column_width(f) - look.room_inset) * look.max_width_percent / 100 -
                                          2 * look.padding_x - chevron - 2);
    const std::string whole = text_of(i);
    for (std::uint32_t t = item.count - std::min(item.count, tool.lines); t < item.count; ++t) {
        declare_tool_line(f, tools, (*entries_)[item.first + t].text, room, whole);
    }
    return tools;
}

void Transcript::declare_tool_line(Frame& f, PrLayoutNode tools, std::string_view text, float room,
                                   const std::string& whole) {
    const ToolLook& tool = spec_.tools;
    const std::string full = tool_label(text);
    const std::string shown = cut_to_fit(full, room, [&](std::string_view s) { return f.advance(s, spec_.tool.role); });
    const auto line = window::tool_line(text);
    std::optional<PrColor> ink = spec_.tool.ink;
    if (line.named && tool.prompt_ink && tool.prompts.find(line.tool) != tool.prompts.end()) ink = tool.prompt_ink;
    if (const auto own = tool.inks.find(line.tool); own != tool.inks.end()) ink = own->second;

    PrKitTextStyle style{};
    style.role = spec_.tool.role;
    style.wrap = PrKitWrap_Clip;
    style.preserve = true;
    static const std::vector<ChatLink> kNoLinks;
    const std::vector<ChatLink>* links = &kNoLinks;
    if (tool.links) {
        auto found = tool_links_.find(full);
        if (found == tool_links_.end()) {
            if (tool_links_.size() >= 512) tool_links_.clear();
            found = tool_links_.emplace(full, chat_links(full, true)).first;
        }
        links = &found->second;
    }
    PrLayoutNode node = kPrLayoutNodeNone;
    if (links->empty()) {
        node = prKitLabel(f.kit, tools, PrKitLabel{.key = 0, .text = view_of(shown)}, style);
        if (ink) f.set_ink(node, *ink);
    } else {
        // Each link in the link's ink, opening its whole address, cut or not.
        node = prKitText(f.kit, tools, PrKitText{}, style);
        if (ink) f.set_ink(node, *ink);
        const std::string_view all = shown;
        std::size_t at = 0;
        for (const auto& link : *links) {
            if (link.start >= shown.size()) break;
            if (link.start > at) prLayoutTreeFrameText(f.tree, node, 0, view_of(all.substr(at, link.start - at)));
            const auto end = std::min(link.end, shown.size());
            const auto span = prKitText(f.kit, node, PrKitText{}, style);
            f.restyle(span, [&](PrLayoutStyle& record) {
                record.groups[PrLayoutGroup_Box] = prLayoutStyleDefault().groups[PrLayoutGroup_Box];
            });
            if (tool.link_ink) f.set_ink(span, *tool.link_ink);
            const auto leaf = prLayoutTreeFrameText(f.tree, span, 0, view_of(all.substr(link.start, end - link.start)));
            drawer_.link(leaf, link.href);
            motion_->link(leaf, link.href);
            at = end;
        }
        if (at < all.size()) prLayoutTreeFrameText(f.tree, node, 0, view_of(all.substr(at)));
    }
    motion_->paragraph(node, std::nullopt);
    motion_->quote_as(node, whole);
}

}  // namespace

std::unique_ptr<Element> make_transcript() { return std::make_unique<Transcript>(); }

}  // namespace nexus::app::window_prax
