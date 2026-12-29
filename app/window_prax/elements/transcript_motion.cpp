// The transcript's moving part (piece W2): where the view stands, the selection and its copy, find's matches, and the
// image menu. v1.0.80 src/view.cpp keepScroll and leaveTranscript, transcript()'s placing, findUnits' use, lightMatches,
// routeImageMenu and imageDropMenu; src/frame_host.cpp's routing of the transcript's input.
//
// A scroll is the person's alone. No scroll event is ever taken here: Prax's own scrolling moves the view, as in v1.
// This part sets the scroll only when it is asked to (a page key, a session coming back, a match stepped to), once, and
// a scroll by the person drops whatever it still meant to bring into view. (v1.0.80 kept a match it could not light, one
// in a later entry of a joined reply, as still to be revealed, and pulled the view back to it on every frame.)
//
// Every colour, size, word and key is a field of the node's "motion" object, which scripts/views/window_find.star fills.
#include "transcript_motion.h"

#include "clip_pixels.h"
#include "kit_names.h"
#include "text_selection.h"

#include "app/engine/window_clip.h"
#include "clip_content.h"
#include "image_menu.h"
#include "session_cursor.h"
#include "transcript_find.h"

#include "pr/layout_query.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <map>
#include <utility>

namespace nexus::app::window_prax {

namespace {

using window::FindEntry;
using window::ImageMenuGesture;
using window::TranscriptFind;

// The bytes of entries whose searchable text a frame makes (v1: src/view.h kFindUnitBytes): about 1.5 ms of Markdown.
constexpr std::size_t kFindUnitBytes = 48 * 1024;

// The sessions scrolled up, and where; one at its end is not in it. Kept with the window, past a tree with no transcript
// (a dashboard in front). Numbers alone: nothing of the conversation.
struct ScrollPlaces {
    std::map<std::uint64_t, float> offsets;
};

struct ImageMenuLook {
    std::string text;
    PrColor fill{}, ink{}, lit{};
    float row_height = 0, padding = 0, radius = 0;
    PrKitTextRole role = PrKitTextRole_Body;
    std::string previous, next, confirm, dismiss;   // the keys, as the window's chords are spelled

    bool read(Reader& r, const JsonValue& node, const std::string& at) {
        std::optional<PrColor> f, i, l;
        std::optional<float> h, p, c;
        std::string font;
        if (!r.text(node, "text", text, at) || !r.color(node, "fill", f, at) || !r.color(node, "ink", i, at) ||
            !r.color(node, "lit", l, at) || !r.length(node, "row_height", h, at) ||
            !r.length(node, "padding", p, at) || !r.length(node, "radius", c, at) ||
            !r.text(node, "previous", previous, at) || !r.text(node, "next", next, at) ||
            !r.text(node, "confirm", confirm, at) || !r.text(node, "dismiss", dismiss, at) ||
            !r.text(node, "role", font, at)) {
            return false;
        }
        if (!f || !i || !l || !h || !p || !c) return r.fail(at + " needs fill, ink, lit, row_height, padding and radius");
        bool known = false;
        for (const auto& [name, value] : kRoles) {
            if (name != font) continue;
            role = value;
            known = true;
        }
        if (!known) return r.fail(at + ".role is not a kit text role");
        fill = *f;
        ink = *i;
        lit = *l;
        row_height = *h;
        padding = *p;
        radius = *c;
        return true;
    }
};

struct Settings {
    std::optional<std::uint64_t> asked;   // the serial of the last request
    std::uint64_t asked_session = 0;
    std::string what;
    bool find_open = false;
    bool find_loading = false;            // older entries are still coming
    std::string query;
    std::string find_of;                  // what decides which text shows: another, and it is read again
    PrColor match{}, current{}, selection{};
    double page_fraction = 0;
    std::string image_words;              // an image in a copy of text, with {image}
    bool rich = false;                    // a copy across an image writes HTML too
    bool quote_images = false;
    std::optional<ImageMenuLook> menu;    // none: a right press on an image opens nothing
    double flash_seconds = 0, flash_opacity = 0;
};

// The key's chord as the window's bindings spell it (app/engine/window_keys.h key_chord: Command is the key left of the
// space bar, Alt on a PC keyboard); empty for a key a menu has no use for.
std::string chord_of(const PrAppEvent& e) {
    std::string key;
    switch (e.keyboard.key) {
    case PrAppKey_Up: key = "ArrowUp"; break;
    case PrAppKey_Down: key = "ArrowDown"; break;
    case PrAppKey_Left: key = "ArrowLeft"; break;
    case PrAppKey_Right: key = "ArrowRight"; break;
    case PrAppKey_Enter: key = "Enter"; break;
    case PrAppKey_Escape: key = "Escape"; break;
    case PrAppKey_Tab: key = "Tab"; break;
    default:
        if (e.keyboard.key > PrAppKey(32) && e.keyboard.key < PrAppKey(127)) key = std::string(1, char(e.keyboard.key));
    }
    if (key.empty()) return key;
#if defined(__APPLE__)
    constexpr auto kCommand = PrAppModifierFlag_Super, kOption = PrAppModifierFlag_Alt;
#else
    constexpr auto kCommand = PrAppModifierFlag_Alt, kOption = PrAppModifierFlag_Super;
#endif
    std::string chord;
    if ((e.modifiers & kCommand) != 0) chord += "Command+";
    if ((e.modifiers & kOption) != 0) chord += "Option+";
    if ((e.modifiers & PrAppModifierFlag_Control) != 0) chord += "Control+";
    if ((e.modifiers & PrAppModifierFlag_Shift) != 0) chord += "Shift+";
    return chord + key;
}

const PrLayoutVec kPastTheEnd{prLayoutUnitFromPx(0), PrLayoutUnit{INT32_MAX}};

class Motion final : public TranscriptMotion {
public:
    // ---- The node ----

    bool read(Reader& r, const JsonValue* node, const std::string& at) override {
        next_ = {};
        if (node == nullptr) return true;
        if (node->as_object() == nullptr) return r.fail(at + " is not an object");
        const JsonValue none{};
        const auto part = [&](const char* name) -> const JsonValue& {
            const auto* found = Reader::field(*node, name);
            return found != nullptr ? *found : none;
        };
        std::optional<double> serial, fraction, seconds, opacity;
        std::optional<bool> open, loading, rich, quote;
        std::optional<PrColor> match, current, selection;
        std::string session;
        const auto& request = part("request");
        const auto& find = part("find");
        const auto& copy = part("copy");
        const auto& flash = part("flash");
        if (!r.number(request, "serial", 0, 9e15, serial, at + ".request") ||
            !r.text(request, "session", session, at + ".request") || !r.text(request, "what", next_.what, at + ".request") ||
            !r.flag(find, "open", open, at + ".find") || !r.flag(find, "loading", loading, at + ".find") || !r.text(find, "query", next_.query, at + ".find") ||
            !r.text(find, "of", next_.find_of, at + ".find") ||
            !r.color(find, "match", match, at + ".find") || !r.color(find, "current", current, at + ".find") ||
            !r.color(*node, "selection", selection, at) ||
            !r.number(*node, "page_fraction", 0, 10, fraction, at) ||
            !r.text(copy, "image_words", next_.image_words, at + ".copy") || !r.flag(copy, "rich", rich, at + ".copy") ||
            !r.flag(copy, "quote_images", quote, at + ".copy") ||
            !r.number(flash, "seconds", 0, 60, seconds, at + ".flash") ||
            !r.number(flash, "opacity", 0, 1, opacity, at + ".flash")) {
            return false;
        }
        if (const auto* menu = Reader::field(*node, "image_menu")) {
            if (!next_.menu.emplace().read(r, *menu, at + ".image_menu")) return false;
        }
        if (serial) next_.asked = static_cast<std::uint64_t>(*serial);
        for (const char c : session) {
            if (c < '0' || c > '9') return r.fail(at + ".request.session is not a session's id");
            next_.asked_session = next_.asked_session * 10 + static_cast<std::uint64_t>(c - '0');
        }
        next_.find_open = open.value_or(false);
        next_.find_loading = loading.value_or(false);
        if (next_.find_open && (!match || !current)) return r.fail(at + ".find needs match and current colours");
        next_.match = match.value_or(PrColor{});
        next_.current = current.value_or(PrColor{});
        next_.selection = selection.value_or(PrColor{});
        next_.page_fraction = fraction.value_or(0.0);
        next_.rich = rich.value_or(false);
        next_.quote_images = quote.value_or(false);
        next_.flash_seconds = seconds.value_or(0.0);
        next_.flash_opacity = opacity.value_or(0.0);
        return true;
    }

    void commit() override {
        set_ = std::move(next_);
        next_ = {};
        if (!set_.menu) menu_.cancel();   // it does not come back once what covered it goes
        if (!set_.asked) return;
        // The first tree's request was carried out before this element was made (or never was one).
        if (last_asked_ && *last_asked_ != *set_.asked) requests_.push_back({set_.asked_session, set_.what});
        last_asked_ = set_.asked;
    }

    // ---- What was drawn ----

    void paragraph(PrLayoutNode node, std::optional<TextBlock> block) override {
        selection_.paragraph(node, prColor16FromColor(set_.selection), block);
    }
    void goes_on(PrLayoutNode node, std::string_view between) override { selection_.goes_on(node, between); }
    void quote_as(PrLayoutNode node, std::string text) override { selection_.quote_as(node, std::move(text)); }
    ReplySink::ImageMarks image(PrLayoutNode box, const ReplyImageDrawn& image) override {
        ReplySink::ImageMarks marks;
        marks.selected = selection_.image(box, window::ClipImage{image.path, image.alt, image.bytes});
        if (box == flash_box_ && flash_box_ != kPrLayoutNodeNone) {
            marks.flash = window::imageFlashOpacity(now_ - flash_start_, set_.flash_seconds,
                                                    static_cast<float>(set_.flash_opacity));
        }
        return marks;
    }
    void aside(PrLayoutNode node) override {
        asides_.push_back(node);
        selection_.aside(node);
    }
    bool selected() const override { return !selection_.pieces().empty(); }

    // ---- A round ----

    void take_up(Frame& f) override {
        keep_places(f);
        read_place(f, shown_);
        // A wheel's turn off the end has moved nothing yet, nor has a page key: it has left the end all the same.
        PrLayoutScrollInfo info{};
        PrLayoutVec target{};
        leaving_ = false;
        if (laid_at_ && prLayoutNodeScrollInfo(f.tree, scroller_, &info) && info.scrollContainer) {
            prUiScrollTarget(f.ui, scroller_, &target);
            leaving_ = target.y.raw < info.range.bottom.raw ||
                       std::any_of(requests_.begin(), requests_.end(), [&](const Request& asked) {
                           return asked.session == shown_ && (asked.what == "page_up" || asked.what == "page_down");
                       });
        }
    }

    void keep_places(Frame& f) {
        const auto kept = f.kept<ScrollPlaces>("transcript.places");
        if (places_ == kept) return;
        for (const auto& [id, offset] : places_->offsets) kept->offsets.insert_or_assign(id, offset);
        places_ = kept;
    }

    TranscriptPlace place(Frame& f, const TranscriptColumn& column, PrLayoutNode scroller, float viewport) override {
        const std::uint64_t session = column.session();
        now_ = f.time_s;
        keep_places(f);
        const bool came = session != shown_;
        if (came) {
            menu_.cancel();
            reveal_ = false;
            find_stale_ = true;
            told_.reset();
        }
        scroller_ = scroller;
        shown_ = session;
        if (glide_frame_ != f.serial) glance(f);
        const bool stood = std::exchange(moved_, false) && !came;
        shift_ = 0;
        asides_.clear();
        selection_.begin(f.tree, session, column.places());

        TranscriptPlace at = stood ? stand_again(f, session) : keep_scroll(f, session, came);
        for (const auto& request : std::exchange(requests_, {})) {
            if (request.session == session) carry_out(f, column, request.what, at);
        }
        if (set_.find_open) at = find(f, column, viewport, at);
        tell_selection(f);
        return at;
    }

    void declared(Frame& f, const TranscriptColumn& column) override {
        light(f, column);
        draw_menu(f);
    }

    void laid_out(Frame& f, const TranscriptColumn&) override {
        // One frame brings a match into view; if it did not, or there is none, the view is the person's again: one that
        // arrives later pulls nothing. While older entries are coming a match may be among them, and is waited for.
        if (reveal_ && (find_.current() != nullptr || !(find_.pending() || set_.find_loading))) reveal_ = false;
        // The place the column takes its anchor at (scrolled), and what the person scrolls before the next round is
        // measured from.
        read_place(f, shown_);
        const float left = std::exchange(glide_left_, 0.0f), moved = std::exchange(travelled_, 0.0f);
        PrLayoutScrollInfo info{};
        laid_at_.reset();
        if (scroller_ != kPrLayoutNodeNone && prLayoutNodeScrollInfo(f.tree, scroller_, &info) && info.scrollContainer) {
            laid_at_ = prLayoutUnitToPx(info.offset.y);
            if (moved < 0) {
                // What the person had scrolled off the end, at once: a glide would be cut short by their next movement.
                laid_at_ = std::max(*laid_at_ + moved, prLayoutUnitToPx(info.range.top));
                const PrLayoutVec to{info.offset.x, prLayoutUnitFromPx(*laid_at_)};
                prUiScrollTo(f.ui, scroller_, to, PrUiScrollBehavior_Instant);
                places_->offsets[shown_] = *laid_at_;
            }
            // What was laid out moved under a glide: a reply above it was not as tall as guessed, or the end it leaves
            // went on. The glide goes as far from there as it had left to go; it would stop at a place that has moved.
            const float rest = std::exchange(glide_rest_, 0.0f);
            if (rest != 0 && left == 0 && std::fabs(*laid_at_ - glide_from_) > 0.5f) {
                const PrLayoutVec to{info.offset.x, prLayoutUnitFromPx(*laid_at_ + rest)};
                prUiScrollTo(f.ui, scroller_, to, PrUiScrollBehavior_Smooth);
            }
            if (left != 0) {
                // The rest of the glide, from where the view was laid out: what was set may be past the end.
                const PrLayoutVec to{info.offset.x, prLayoutUnitFromPx(*laid_at_ + left)};
                prUiScrollTo(f.ui, scroller_, to, PrUiScrollBehavior_Smooth);
            }
        }
        leaving_ = false;
        now_ = f.time_s;
    }

    bool wants_frame(double now) const override {
        return !requests_.empty() || (set_.find_open && find_.pending()) ||
               (flash_box_ != kPrLayoutNodeNone && now - flash_start_ < set_.flash_seconds);
    }

    std::optional<float> scrolled(std::uint64_t session) const override {
        const auto kept = places_->offsets.find(session);
        if (kept != places_->offsets.end()) return kept->second;
        return session == shown_ && leaving_ ? laid_at_ : std::nullopt;
    }
    std::optional<float> laid_at() const override { return laid_at_; }

    void stand(std::uint64_t session, std::optional<float> offset) override {
        if (offset) {
            places_->offsets[session] = *offset;
        } else {
            places_->offsets.erase(session);
        }
        if (session != shown_) return;
        moved_ = true;
        find_stale_ = true;   // hide mode changed what is drawn, and so what is searched
    }

    // ---- An input ----

    bool menu_open() const override { return menu_.open(); }

    bool event(Frame& f, const TranscriptColumn& column, const PrAppEvent& e) override {
        if (e.kind == PrAppEventKind_Scroll) {
            menu_.cancel();
            reveal_ = false;
            return false;
        }
        if (menu_event(f, e)) return true;
        const bool taken = selection_.event(f, e, scroller_);
        if (auto quote = selection_.take_quote()) quote_it(f, column, std::move(*quote));
        tell_selection(f);
        return taken;
    }

private:
    struct Request {
        std::uint64_t session;
        std::string what;
    };

    // Each session keeps its place while another shows: one at its newest entry, or never shown, comes back there, one
    // scrolled up at the same offset, where the same entries show, since entries only arrive at the end.
    TranscriptPlace keep_scroll(Frame& f, std::uint64_t session, bool came) {
        auto& offsets = places_->offsets;
        if (!came) {
            read_place(f, session);
            prUiFollowEnd(f.ui, scroller_);
        }
        const auto kept = offsets.find(session);
        if (kept == offsets.end()) {
            if (came) {
                // Past the end, which layout clamps to the end of what this round makes: prUiFollowEnd reads the last
                // layout, which was another session's.
                to_end(f);
                prUiFollowEnd(f.ui, scroller_);
            }
            return {};
        }
        if (came) scroll_to(f, kept->second);
        return {false, kept->second};
    }

    // Where the view is now, in the last layout: the person's scroll since is in it.
    void read_place(Frame& f, std::uint64_t session) {
        PrLayoutScrollInfo info{};
        if (scroller_ == kPrLayoutNodeNone || !prLayoutNodeScrollInfo(f.tree, scroller_, &info) || !info.scrollContainer) return;
        if (info.offset.y.raw < info.range.bottom.raw) {
            places_->offsets[session] = prLayoutUnitToPx(info.offset.y);
        } else {
            places_->offsets.erase(session);
        }
    }

    // Where a glide under way is as the frame begins, and how far it has to go.
    void glance(Frame& f) {
        glide_frame_ = f.serial;
        glide_rest_ = 0;
        PrLayoutScrollInfo info{};
        if (scroller_ == kPrLayoutNodeNone || !prLayoutNodeScrollInfo(f.tree, scroller_, &info) || !info.scrollContainer) return;
        PrLayoutVec target{};
        prUiScrollTarget(f.ui, scroller_, &target);
        const std::int32_t to = std::clamp(target.y.raw, info.range.top.raw, std::max(info.range.top.raw, info.range.bottom.raw));
        glide_from_ = prLayoutUnitToPx(info.offset.y);
        glide_rest_ = prLayoutUnitToPx(PrLayoutUnit{to}) - glide_from_;
    }

    // The column stood the session somewhere else (stand): the same entry's place, now that entries came before it or
    // hide mode changed. What the person scrolled since the last layout, and what is left of a wheel's glide, go on from
    // there: neither is lost.
    TranscriptPlace stand_again(Frame& f, std::uint64_t session) {
        const auto kept = places_->offsets.find(session);
        float travelled = 0, left = 0;
        PrLayoutScrollInfo info{};
        if (laid_at_ && prLayoutNodeScrollInfo(f.tree, scroller_, &info) && info.scrollContainer) {
            const float live = prLayoutUnitToPx(info.offset.y);
            PrLayoutVec target{};
            prUiScrollTarget(f.ui, scroller_, &target);
            travelled = live - *laid_at_;
            left = std::clamp(prLayoutUnitToPx(target.y), prLayoutUnitToPx(info.range.top), prLayoutUnitToPx(info.range.bottom)) - live;
        }
        if (kept == places_->offsets.end()) {
            // Where the end is, only the layout says: what was scrolled goes on from there after it.
            to_end(f);
            prUiFollowEnd(f.ui, scroller_);
            travelled_ = std::min(travelled, 0.0f);
            glide_left_ = left < -0.5f ? left : 0.0f;
            return {};
        }
        if (laid_at_) shift_ = kept->second - *laid_at_;
        kept->second = std::max(0.0f, kept->second + travelled);
        scroll_to(f, kept->second);
        glide_left_ = std::fabs(left) > 0.5f ? left : 0.0f;
        return {false, kept->second};
    }

    // At once, and any glide under way ends: what is asked for last is where the view goes. The offset is of what this
    // round makes, so it goes to the layout as it is: prUiScrollTo would hold it within the last layout's range.
    void set_scroll(Frame& f, PrLayoutVec offset) {
        prUiScrollTo(f.ui, scroller_, prLayoutNodeScroll(f.tree, scroller_), PrUiScrollBehavior_Instant);
        glide_left_ = travelled_ = glide_rest_ = 0;
        prLayoutNodeSetScroll(f.tree, scroller_, offset);
    }
    void scroll_to(Frame& f, float offset) {
        set_scroll(f, PrLayoutVec{prLayoutUnitFromPx(0), prLayoutUnitFromPx(offset)});
    }
    void to_end(Frame& f) { set_scroll(f, kPastTheEnd); }

    void carry_out(Frame& f, const TranscriptColumn& column, const std::string& what, TranscriptPlace& at) {
        if (what == "page_up" || what == "page_down" || what == "top" || what == "bottom") {
            PrLayoutScrollInfo info{};
            if (!prLayoutNodeScrollInfo(f.tree, scroller_, &info) || !info.scrollContainer) return;
            // The range is the last layout's: what came above the view since makes it as much longer.
            const std::int64_t end = std::int64_t(info.range.bottom.raw) + prLayoutUnitFromPx(shift_).raw;
            const std::int64_t from = at.at_end ? end : prLayoutUnitFromPx(at.offset).raw;
            const auto page = static_cast<std::int64_t>(info.portExtent.y.raw * set_.page_fraction);
            const std::int64_t to = what == "top"       ? info.range.top.raw
                                    : what == "bottom"  ? end
                                    : what == "page_up" ? from - page
                                                        : from + page;
            const auto raw = static_cast<std::int32_t>(
                std::clamp<std::int64_t>(to, info.range.top.raw, std::max<std::int64_t>(end, info.range.top.raw)));
            reveal_ = false;
            at.at_end = raw >= end;
            at.offset = at.at_end ? 0 : prLayoutUnitToPx(PrLayoutUnit{raw});
            // The end is past what the last layout had: more may stand there by the time this round is laid out.
            if (at.at_end) {
                to_end(f);
            } else {
                scroll_to(f, at.offset);
            }
        } else if (what == "find_open") {
            find_.refresh({}, ~std::uint64_t(0), {}, true);   // the cursor starts again, on the newest match
            told_.reset();
            reveal_matches(column);
            selection_.clear();
        } else if (what == "find_next" || what == "find_previous") {
            what == "find_next" ? find_.next() : find_.previous();
            reveal_matches(column);   // with none to step to, as a search that begins
            if (find_.current() != nullptr) reveal_upto_ = ~std::uint64_t(0);
        } else if (what == "copy_selection") {
            if (selection_.pieces().empty()) return;
            auto clip = window::clipOfPieces(selection_.pieces(), set_.image_words);
            if (!set_.rich) clip.html.clear();
            // Refused, it stays selected, to be copied again.
            if (copy(f, "copied", {std::move(clip.text), std::move(clip.html), nullptr, {}, {}, {}, nullptr})) selection_.clear();
        } else if (what == "copy_message") {
            // The newest of the AI's messages, as its Markdown source.
            for (std::size_t i = column.entry_count(); i-- > 0;) {
                if (!column.is_ai(i)) continue;
                (void)copy(f, "copied", {column.entry(i).text, {}, nullptr, {}, {}, {}, nullptr});
                break;
            }
        }
    }

    // The newest match among the entries there are now, or among the older ones still coming, is to be brought into view.
    void reveal_matches(const TranscriptColumn& column) {
        reveal_ = true;
        reveal_upto_ = column.entry_count() != 0 ? column.entry(column.entry_count() - 1).entry_seq : ~std::uint64_t(0);
    }

    // Counts the matches, and where the current one is to be brought into view and its item is outside it, stands the
    // view so that the item's top is a third of it down; its very line is revealed once it is lit (light).
    TranscriptPlace find(Frame& f, const TranscriptColumn& column, float viewport, TranscriptPlace at) {
        const bool stale = std::exchange(find_stale_, false) || find_of_ != set_.find_of;
        find_of_ = set_.find_of;
        if (stale) find_.forget();
        const bool new_query = find_.query() != std::string_view(set_.query).substr(0, TranscriptFind::kMaxQueryBytes);
        if (new_query) {
            find_.setQuery(set_.query);
            if (!stale) reveal_matches(column);   // typed; a bar that came back with its session moves nothing
        }
        if (stale || entries_.size() != column.entry_count() || generation_ != column.generation()) {
            generation_ = column.generation();
            entries_.clear();
            entries_.reserve(column.entry_count());
            for (std::size_t i = 0; i < column.entry_count(); ++i) {
                const auto& e = column.entry(i);
                entries_.push_back(FindEntry{static_cast<std::uint8_t>(e.kind), e.text.size(), e.entry_seq});
            }
        }
        const std::size_t budget = find_frame_ != f.serial ? kFindUnitBytes : 0;
        find_frame_ = f.serial;
        find_.refresh(entries_, generation_, [&](std::size_t i) { return column.find_units(i); }, stale || new_query,
                      budget);
        tell_count(f);

        const auto* current = find_.current();
        if (!reveal_ || current == nullptr) return at;
        if (current->origin > reveal_upto_) {   // said since the search began: it is counted, and pulls nothing
            reveal_ = false;
            return at;
        }
        float top = column.inset(), bottom = top;
        std::uint32_t seen = 0;   // the matches in the entry's pieces so far
        for (std::size_t i = 0; i < column.item_count(); ++i) {
            const auto item = column.place_of(i);
            if (item.entry > current->entry) break;
            const bool piece = item.entry == current->entry && item.pieces > 1;
            if (piece) {
                if (seen > current->ordinal) break;
                seen += matches_in(column, i);
            }
            top = bottom;
            bottom += column.height_of(i);
            if (piece && seen > current->ordinal) break;
        }
        float shown = at.offset;
        PrLayoutScrollInfo info{};
        if (at.at_end && prLayoutNodeScrollInfo(f.tree, scroller_, &info) && info.scrollContainer) {
            shown = prLayoutUnitToPx(info.offset.y);
        }
        if (top >= shown && bottom <= shown + viewport) return at;
        const float offset = std::max(0.0f, top - viewport / 3);
        scroll_to(f, offset);
        return {false, offset};
    }

    std::uint32_t matches_in(const TranscriptColumn& column, std::size_t item) const {
        std::uint32_t n = 0;
        for (const auto& unit : column.item_find_units(item)) {
            n += static_cast<std::uint32_t>(TranscriptFind::find(unit, find_.query()).size());
        }
        return n;
    }

    // Lights the matches in the items declared this round, the current one in its own colour.
    void light(Frame& f, const TranscriptColumn& column) {
        if (!set_.find_open || find_.query().empty()) return;
        const auto* current = find_.current();
        const auto match = prColor16FromColor(set_.match), now = prColor16FromColor(set_.current);
        PrLayoutNode reveal = kPrLayoutNodeNone;
        for (std::size_t i = 0; i < column.item_count(); ++i) {
            const PrLayoutNode node = column.node_of(i);
            if (node == kPrLayoutNodeNone) continue;
            const auto item = column.place_of(i);
            if (find_.matchesIn(item.entry) == 0 && item.entries == 1) continue;
            // Which of the item's matches, counted from its first entry, is the current one.
            std::optional<std::uint32_t> lit;
            if (current != nullptr && current->entry >= item.entry && current->entry < item.entry + item.entries) {
                lit = current->ordinal;
                for (std::size_t e = item.entry; e < current->entry; ++e) *lit += find_.matchesIn(e);
            }
            std::uint32_t ordinal = 0;
            for (std::uint32_t back = item.piece; back > 0; --back) ordinal += matches_in(column, i - back);
            const std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
                if (std::find(asides_.begin(), asides_.end(), n) != asides_.end()) return;
                if (prLayoutNodeKind(f.tree, n) != PrLayoutNodeKind_Text) {
                    for (auto c = prLayoutNodeFirstChild(f.tree, n); c != kPrLayoutNodeNone;
                         c = prLayoutNodeNextSibling(f.tree, c)) {
                        walk(c);
                    }
                    return;
                }
                const auto text = prLayoutNodeText(f.tree, n);
                const auto found = TranscriptFind::find({text.data, text.size}, find_.query());
                if (found.empty()) return;
                std::vector<PrLayoutHighlight> lights;
                for (const auto offset : found) {
                    PrLayoutHighlight h{};
                    h.start = static_cast<std::uint32_t>(offset);
                    h.end = static_cast<std::uint32_t>(offset + find_.query().size());
                    const bool is_current = lit && *lit == ordinal;
                    h.background = is_current ? now : match;
                    if (is_current) reveal = n;
                    lights.push_back(h);
                    ++ordinal;
                }
                prLayoutTreeFrameSetHighlights(f.tree, n, lights.data(), static_cast<std::uint32_t>(lights.size()));
            };
            walk(node);
        }
        if (reveal_ && reveal != kPrLayoutNodeNone) prUiReveal(f.ui, reveal, PrUiScrollBehavior_Instant);
    }

    // ---- What the game hears ----

    void tell_count(Frame& f) {
        const std::string count = "{\"kind\":\"find_count\",\"session\":\"" + std::to_string(shown_) +
                                  "\",\"current\":" + std::to_string(find_.position() ? *find_.position() + 1 : 0) +
                                  ",\"total\":" + std::to_string(find_.count()) +
                                  ",\"capped\":" + (find_.capped() ? "true}" : "false}");
        if (told_ == count) return;
        told_ = count;
        f.emit(count);
    }

    void tell_selection(Frame& f) {
        // Said once by a new element too: the selection of the one before it went with it.
        if (told_selected_ == selected()) return;
        told_selected_ = selected();
        f.emit(std::string("{\"kind\":\"transcript_selection\",\"selected\":") + (*told_selected_ ? "true}" : "false}"));
    }

    // The game hears of a copy the system took: it is what sounds.
    static bool copy(Frame& f, const char* kind, const engine::WindowClip& clip) {
        const bool plain = clip.html.empty() && clip.image == nullptr;
        if (!(plain ? f.edits().copy_text(clip.text) : f.edits().copy(clip))) return false;
        f.emit(std::string("{\"kind\":\"") + kind + "\"}");
        return true;
    }

    void hand_over(Frame& f, const char* kind, engine::WindowClip clip) {
        const std::string id = "transcript-" + std::to_string(++clips_);
        if (!f.edits().hand_over(id, std::move(clip))) return;
        f.emit(std::string("{\"kind\":\"") + kind + "\",\"clip\":\"" + id + "\"}");
    }

    static engine::WindowClip clip_of(const window::ClipImage& image, std::string_view words) {
        auto content = window::clipOfImage(image, words);
        const auto type = window::imageMediaType(window::sniffImage(*image.bytes));
        return {std::move(content.text), std::move(content.html), image.bytes, std::string(type), image.path, image.alt,
                [bytes = image.bytes](engine::ClipPixels& out) { return decode_for_clip(*bytes, out); }};
    }

    void quote_it(Frame& f, const TranscriptColumn& column, TextSelection::Quote quote) {
        // The prompt is where the person goes on: nothing here keeps the keyboard, the find field least of all.
        prUiSetFocus(f.ui, kPrLayoutNodeNone);
        if (quote.image) {
            if (set_.quote_images && quote.image->bytes) {
                hand_over(f, "image_quoted", clip_of(*quote.image, set_.image_words));
            }
            return;
        }
        std::string text = quote.block ? column.block_text(*quote.block) : std::move(quote.text);
        hand_over(f, "quoted", engine::WindowClip{std::move(text), {}, nullptr, {}, {}, {}, nullptr});
    }

    // ---- The image menu ----

    void lay_menu(const Frame& f) {
        const float widest = menu_width_;
        menu_layout_ = window::layoutImageMenu(menu_at_.x, menu_at_.y, 1, widest, f.width, f.height,
                                               set_.menu->row_height, set_.menu->padding);
    }

    void pick(Frame& f, const ImageMenuGesture::Step& step) {
        if (!step.chosen) return;
        if (!copy(f, "image_copied", clip_of(menu_image_, set_.image_words))) {
            f.emit("{\"kind\":\"image_not_copied\",\"image\":" + jl::json_escape(menu_image_.path) + "}");
            return;
        }
        flash_box_ = menu_box_;
        flash_start_ = f.time_s;
    }

    bool menu_event(Frame& f, const PrAppEvent& e) {
        if (!set_.menu) menu_.cancel();
        const PrVec2 p = e.pointer.position;
        const auto before = menu_.lit();
        ImageMenuGesture::Step step;
        switch (e.kind) {
        case PrAppEventKind_PointerDown: {
            const bool secondary = e.pointer.button == 1;
            std::optional<window::ClipImage> image;
            PrLayoutNode box = kPrLayoutNodeNone;
            if (secondary && set_.menu && f.over(scroller_, p)) image = selection_.image_at(f, p, &box);
            if (image && !image->bytes) image.reset();
            if (!menu_.open() && !image) return false;
            step = menu_.down(p.x, p.y, secondary, image.has_value(), menu_layout_);
            if (step.opened) {
                menu_image_ = std::move(*image);
                menu_box_ = box;
                menu_at_ = p;
                menu_width_ = f.advance(set_.menu->text, set_.menu->role);
                lay_menu(f);
            }
            break;
        }
        case PrAppEventKind_PointerMove: step = menu_.move(p.x, p.y, menu_layout_); break;
        case PrAppEventKind_PointerUp: step = menu_.up(p.x, p.y, menu_layout_); break;
        case PrAppEventKind_PointerCancel: step = menu_.cancel(); break;
        case PrAppEventKind_Text:
        case PrAppEventKind_Paste:
        case PrAppEventKind_CompositionUpdate:
        case PrAppEventKind_CompositionEnd: return menu_.phase() == ImageMenuGesture::Phase::Open;
        case PrAppEventKind_KeyDown:
        case PrAppEventKind_KeyUp: {
            if (menu_.phase() != ImageMenuGesture::Phase::Open || e.keyboard.key == PrAppKey_Unknown) return false;
            if (e.kind == PrAppEventKind_KeyUp || e.keyboard.repeat) return true;
            const std::string chord = chord_of(e);
            const auto is = [&](const std::string& name) { return !name.empty() && chord == name; };
            auto key = ImageMenuGesture::Key::Other;
            if (is(set_.menu->previous)) key = ImageMenuGesture::Key::Up;
            if (is(set_.menu->next)) key = ImageMenuGesture::Key::Down;
            if (is(set_.menu->confirm)) key = ImageMenuGesture::Key::Enter;
            if (is(set_.menu->dismiss)) key = ImageMenuGesture::Key::Escape;
            step = menu_.key(key, 1);
            break;
        }
        default: return false;
        }
        if (menu_.lit() != before && menu_.lit()) f.emit("{\"kind\":\"image_menu_moved\"}");
        pick(f, step);
        return step.consumed;
    }

    void draw_menu(Frame& f) {
        if (!menu_.open() || !set_.menu) return;
        const auto& look = *set_.menu;
        menu_width_ = f.advance(look.text, look.role);
        lay_menu(f);
        const auto& at = menu_layout_.menu;
        const PrLayoutNode menu = prKitBox(f.kit, prUiOverlay(f.ui), PrKitBox{.key = key_of("image-menu"), .disabled = false}, PrKitBoxStyle{});
        f.restyle_box(menu, [&](PrLayoutBoxStyle& box) {
            box.position = PrLayoutPosition_Fixed;
            box.inset[PrRectSide_Left] = prLayoutLengthPx(at.left);
            box.inset[PrRectSide_Top] = prLayoutLengthPx(at.top);
            box.inset[PrRectSide_Right] = box.inset[PrRectSide_Bottom] = prLayoutLengthAuto();
            box.width = prLayoutLengthPx(at.width());
            box.height = prLayoutLengthPx(at.height());
        });
        const auto fill = [&](PrLayoutNode node, PrColor color) {
            f.restyle_decoration(node, [&](PrLayoutDecorationStyle& decoration) {
                decoration.background = prColor16FromColor(color);
                for (auto& corner : decoration.radii) corner = prLayoutLengthPx(look.radius);
            });
        };
        fill(menu, look.fill);
        PrKitBoxStyle style{};
        style.direction = PrKitDirection_Row;
        style.align = PrKitAlign_Center;
        style.padding.left = style.padding.right = look.padding;
        style.place.height = prKitPx(at.height());
        const PrLayoutNode row = prKitBox(f.kit, menu, PrKitBox{.key = key_of("image-menu-row"), .disabled = false}, style);
        if (menu_.lit()) fill(row, look.lit);
        PrKitTextStyle text{};
        text.role = look.role;
        text.wrap = PrKitWrap_Clip;
        const PrLayoutNode label = prKitLabel(f.kit, row, PrKitLabel{.key = 0, .text = view_of(look.text)}, text);
        f.set_ink(label, look.ink);
        f.remember("image-menu", menu, look.text);
    }

    Settings set_, next_;
    std::optional<std::uint64_t> last_asked_;
    std::vector<Request> requests_;

    std::shared_ptr<ScrollPlaces> places_ = std::make_shared<ScrollPlaces>();
    std::uint64_t shown_ = 0;
    bool moved_ = false;
    float shift_ = 0;                       // px the column moved the view this round, for what came above it
    float travelled_ = 0;                   // px scrolled off an end that only this frame's layout knows
    float glide_from_ = 0, glide_rest_ = 0; // a glide as the frame began (glance)
    std::uint64_t glide_frame_ = 0;
    std::uint64_t reveal_upto_ = ~std::uint64_t(0);   // the newest entry a match may be in and be brought into view
    float glide_left_ = 0;                  // px of a wheel's glide to go on with once this frame is laid out
    std::optional<float> laid_at_;          // where the last layout left the shown session, at its end too
    bool leaving_ = false;                  // at its end, with a glide or a page key off it that has moved nothing yet
    PrLayoutNode scroller_ = kPrLayoutNodeNone;
    double now_ = 0;

    TextSelection selection_;
    std::optional<bool> told_selected_;
    std::uint64_t clips_ = 0;

    TranscriptFind find_;
    std::vector<FindEntry> entries_;
    std::uint64_t generation_ = 0;
    std::uint64_t find_frame_ = 0;
    bool find_stale_ = true;
    std::string find_of_;
    bool reveal_ = false;
    std::optional<std::string> told_;       // the count the game was last told
    std::vector<PrLayoutNode> asides_;

    ImageMenuGesture menu_;
    window::ImageMenuLayout menu_layout_;
    window::ClipImage menu_image_;
    PrLayoutNode menu_box_ = kPrLayoutNodeNone;
    PrVec2 menu_at_{};
    float menu_width_ = 0;
    PrLayoutNode flash_box_ = kPrLayoutNodeNone;
    double flash_start_ = 0;
};

}  // namespace

std::unique_ptr<TranscriptMotion> make_transcript_motion() { return std::make_unique<Motion>(); }

}  // namespace nexus::app::window_prax
