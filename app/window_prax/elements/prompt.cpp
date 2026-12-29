#include "prompt.h"

#include "bubble.h"
#include "app/engine/window_clip.h"
#include "kit_names.h"
#include "reply_look.h"
#include "reply_markdown.h"

#include "prompt_quotes.h"
#include "quote_text.h"
#include "scanner_glow.h"

#include "pr/color.h"
#include "pr/color_space.h"
#include "pr/kit_input.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/layout_value.h"
#include "pr/text_edit.h"
#include "pr/ui_text_edit.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <utility>

namespace nexus::app::window_prax {

namespace {

using window::MotionCurve;
using window::Motion;
using window::PromptQuote;
using window::PromptShown;

// The kit's text area pads its text 4 px above and below and has a 1 px border, neither of which scales (kit_input.cpp
// kAreaPadding); Prax has no query for them.
constexpr float kAreaPadding = 2 * 4 + 2;

constexpr std::pair<std::string_view, Motion> kMotions[] = {{"ease", Motion::Ease}, {"linear", Motion::Linear}};

PrLayoutLength px(float v) { return prLayoutLengthPx(v); }

template <typename Edit>
void restyle_font(Frame& f, PrLayoutNode node, Edit&& edit) {
    f.restyle(node, [&](PrLayoutStyle& record) {
        auto font = prLayoutFontStyleRecord(f.tree, record.groups[PrLayoutGroup_Font]);
        edit(font);
        record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(f.tree, &font);
    });
}

PrLayoutShadow shadow(float blur, float spread, PrColor16 color, bool inset) {
    PrLayoutShadow out{};
    out.blur = blur;
    out.spread = spread;
    out.color = color;
    out.inset = inset;
    return out;
}

PrColor faded(PrColor c, float alpha) {
    c.a = alpha;
    return c;
}

PrColor linear_gain(PrColor color, double gain) {
    const auto lit = [&](float channel) {
        return static_cast<float>(prColorTransferEncodeDouble(
            PrColorTransfer_Srgb, gain * prColorTransferDecodeDouble(PrColorTransfer_Srgb, channel)));
    };
    return {lit(color.r), lit(color.g), lit(color.b), color.a};
}

// Whether a text node shows `text`: the area adds a space after a last line feed, so that line has a height.
bool shows(std::string_view leaf, std::string_view text) {
    return leaf == text ||
           (leaf.size() == text.size() + 1 && leaf.starts_with(text) && leaf.back() == ' ' && text.ends_with('\n'));
}

template <typename Visit>
void text_nodes(PrLayoutTree* tree, PrLayoutNode root, const Visit& visit) {
    for (PrLayoutNode n = prLayoutNodeFirstChild(tree, root); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n)) {
        if (prLayoutNodeKind(tree, n) == PrLayoutNodeKind_Text) visit(n);
        else text_nodes(tree, n, visit);
    }
}

// `text`'s first bytes, at most `room`, cut before a character.
std::size_t cut_to(std::string_view text, std::size_t room) {
    if (text.size() <= room) return text.size();
    while (room > 0 && (static_cast<unsigned char>(text[room]) & 0xC0) == 0x80) --room;
    return room;
}

struct Pulse {
    MotionCurve curve;
    Motion motion = Motion::Ease;
    double seconds = 1.0;

    bool read(Reader& r, const JsonValue& node, const std::string& where) {
        std::optional<double> s;
        std::optional<Motion> m;
        if (!r.number(node, "seconds", 0.05, 3600, s, where) || !r.choice(node, "motion", kMotions, m, where)) return false;
        if (s) seconds = *s;
        if (m) motion = *m;
        const auto* points = Reader::field(node, "curve");
        const auto* list = points != nullptr ? points->as_array() : nullptr;
        if (list == nullptr || list->size() < 2 || list->size() > 64) return r.fail(where + ".curve is a list of 2 to 64 points");
        for (const auto& point : *list) {
            const auto* pair = point.as_array();
            const auto number = [](const JsonValue& v) {
                if (const auto* d = std::get_if<double>(&v.data)) return *d;
                if (const auto* i = std::get_if<std::int64_t>(&v.data)) return static_cast<double>(*i);
                return -1.0;
            };
            const double at = pair != nullptr && pair->size() == 2 ? number((*pair)[0]) : -1;
            const double level = at >= 0 ? number((*pair)[1]) : -1;
            if (!(at >= 0 && at <= 1 && level >= 0 && level <= 1) || (!curve.empty() && at < curve.back().first)) {
                return r.fail(where + ".curve has points [0 to 1, 0 to 1], in order");
            }
            curve.emplace_back(at, level);
        }
        if (curve.front().first != 0 || curve.back().first != 1) return r.fail(where + ".curve goes from 0 to 1");
        return true;
    }
};

struct CaretLook {
    PrColor ink{}, off{};
    float height = 0, width = 0, radius = 0, offset_y = 0, gap = 0, thin = 0, thin_min = 0;
    float dim = 0, core = 0, peak = 1, glow_radius = 0, glow_strength = 0;
    float floor = 0;
    Pulse pulse;
};

struct SelectionLook {
    float opacity = 0, floor = 0, amplitude = 0, peak = 1;
    Pulse pulse;
};

struct Spec {
    std::uint64_t session = 0;
    bool active = true, focus = true, animate = true, bold = false;
    double battery_idle_seconds = 0;    // Frame::idle_animation
    std::size_t limit = 0;
    std::size_t spans = 0;
    float width_percent = 100, height = 0, padding_x = 0, line_pitch = 1, max_lines = 1, border_width = 0, radius = 0;
    PrColor fill{}, border{}, ink{};
    float bold_weight = 700, strong_weight = 700, normal_weight = 400, markup_opacity = 1, text_peak = 1;
    ReplyLook text;
    CaretLook caret;
    SelectionLook selection;
    std::vector<std::string> copy, cut;
    // A paste of this many bytes or more is a file that goes with the message, 0 for none; a shorter one is a quote; and a
    // link alone is that link, without the space around it.
    std::size_t paste_file_bytes = 0;
    bool paste_quote = false, paste_link = false;
    std::vector<std::string> select_start, select_end;     // chords: the selection goes on to an end of the text
};

// The kit's styles of the area's text, by PrTextEditStyle: its own, a quote's lines, and the faces of the person's
// Markdown as the bubble draws them. A finished span's markers stay characters of the text, out of sight.
enum Style : PrTextEditStyle {
    kText, kQuote, kEmphasis, kStrong, kStrongEmphasis, kCode, kHidden, kStyles
};

class Prompt final : public Element {
public:
    ~Prompt() override {
        prTextEditBufferDestroy(buffer_);
        for (auto& face : faces_) prTextFontRelease(face.font);
    }

    bool read(Reader& r, const JsonValue& node, const std::string& where) override;
    void commit() override {
        spec_ = std::move(next_);
        next_ = {};
    }
    void declare(Frame& f, PrLayoutNode parent) override;
    bool event(Frame& f, const PrAppEvent& e) override;
    bool paste(Frame& f, const PrAppEvent& e);
    std::size_t room(const Frame& f) const;
    // Text, and the keys that edit it: the keys that move, delete and break a line, with whatever is held; the letters of
    // the edits with Command or Control; a character with nothing but Shift. Every other key is the window's.
    bool keyboard(const Frame& f, const PrAppEvent& e) const override {
        if (!spec_.active || !f.has_keyboard(edit_)) return false;
        if (e.kind != PrAppEventKind_KeyDown && e.kind != PrAppEventKind_KeyUp) return true;
        const bool held = (e.modifiers & ~(PrAppModifierFlag_CapsLock | PrAppModifierFlag_Shift)) != 0;
        switch (e.keyboard.key) {
        case PrAppKey_Left: case PrAppKey_Right: case PrAppKey_Up: case PrAppKey_Down: case PrAppKey_Home: case PrAppKey_End:
        case PrAppKey_Backspace: case PrAppKey_Delete: case PrAppKey_Enter: return true;
        case PrAppKey('A'): case PrAppKey('C'): case PrAppKey('V'): case PrAppKey('X'): case PrAppKey('Y'): case PrAppKey('Z'):
            return !held || (e.modifiers & (PrAppModifierFlag_Super | PrAppModifierFlag_Control)) != 0;
        default: return !held && e.keyboard.key >= PrAppKey(32) && e.keyboard.key < PrAppKey(127);
        }
    }
    bool wants_frame(double) const override { return pulsing_; }
    // The window's draft is not the one shown: a prompt recalled, sent or quoted into since the last frame.
    bool behind(const Frame& f) const override {
        if (!entered_) return false;
        engine::WindowDraft held;
        (void)f.facts().draft(spec_.session, held);
        return of_ != spec_.session || held.text != draft_;
    }

private:
    struct Leaf {
        PrLayoutNode node;
        std::uint32_t base, size;
    };
    struct Leaves {
        std::vector<Leaf> parts;
        std::string text;
    };
    struct Face {
        bool mono;
        PrTextFont* font;
    };

    bool node_known(const Frame& f, PrLayoutNode node) const {
        return node != kPrLayoutNodeNone && prLayoutNodeIsValid(f.tree, node);
    }
    void take_draft(Frame& f);
    void give_draft(Frame& f, std::uint32_t anchor, std::uint32_t caret);
    const PromptShown& shown() const { return shown_; }
    void set_draft(std::string draft) {
        draft_ = std::move(draft);
        shown_ = window::showPrompt(draft_);
    }

    std::uint32_t rows(Frame& f) const;
    void area_height(Frame& f, PrLayoutNode area) const;
    void frameless(Frame& f, PrLayoutNode area) const;
    void another_round(Frame& f, PrLayoutNode box);

    void parse(std::string_view text);
    std::vector<PrTextEditStyleRun> style_runs(Frame& f, std::string_view text);
    std::vector<PrTextEditStyleRun> held_runs() const;
    void styled_buffer(Frame& f, PrKitTextArea& area);
    void restyle_round(Frame& f, PrLayoutNode box);
    void style_leaves(Frame& f, PrLayoutNode box, PrLayoutNode edit, PrLayoutNode value);
    PrTextFont* face(Frame& f, const PrTextFont* like, bool mono, float weight, bool italic, float size);
    void set_face(Frame& f, PrLayoutNode node, float weight, bool italic);
    void code_look(Frame& f, PrLayoutNode node);
    void hidden_look(Frame& f, PrLayoutNode node);

    Leaves leaves(Frame& f, PrLayoutNode edit) const;
    void highlight(Frame& f, PrLayoutNode edit, PrColor selection_fill);
    void quote_bars(Frame& f, PrLayoutNode box, PrLayoutNode edit) const;
    void caret(Frame& f, PrLayoutNode box, PrLayoutNode edit);
    float headroom(Frame& f) const { return std::max(1.0f, prUiDisplay(f.ui).headroom); }

    Spec spec_, next_;
    std::string draft_;          // the session's draft as this node last had it
    PromptShown shown_;
    std::uint64_t of_ = 0;       // the session draft_ is of
    std::uint64_t serial_ = 0;   // the frame draft_ was last asked for in
    std::uint64_t yield_ = 0;    // the frame up to which a press elsewhere has the keyboard
    bool entered_ = false;       // the shown draft's caret has been placed

    PrLayoutNode box_ = kPrLayoutNodeNone, edit_ = kPrLayoutNodeNone;
    PrTextEditBuffer* buffer_ = nullptr;   // the text with its style runs, while something in it takes a style
    std::uint64_t buffer_made_ = 0;        // the frame that made it (Frame::serial)
    std::string styled_;                   // the text and runs the style boxes last took their faces for
    std::optional<std::uint32_t> anchor_next_;      // and the selection's other end, where it is not the caret
    std::optional<std::uint32_t> caret_next_;       // where an edit of ours leaves the caret, in what shows
    std::optional<std::uint32_t> settled_;          // the caret just after typing: the span it closed hides its markers
    std::uint32_t anchor_before_ = 0, caret_before_ = 0;
    PrUiTextSelection given_{0, 0};
    std::uint64_t restyles_ = 0;
    bool pulsing_ = false;

    std::string parsed_;
    bool parsed_any_ = false;
    std::vector<ChatSourceRun> runs_;
    std::vector<ChatInlineSpan> spans_;
    std::size_t styled_to_ = 0;

    std::uint64_t pastes_ = 0;
    bool dragging_ = false;
    std::uint32_t drag_anchor_ = 0;
    std::vector<Face> faces_;
};

// ---- The node -------------------------------------------------------------------------------------------------------

bool read_chords(Reader& r, const JsonValue& node, const char* name, std::vector<std::string>& out, const std::string& where) {
    const auto* value = Reader::field(node, name);
    if (value == nullptr) return true;
    const auto* list = value->as_array();
    if (list == nullptr) return r.fail(where + "." + name + " is not a list");
    for (const auto& item : *list) {
        const auto* text = item.as_string();
        if (text == nullptr) return r.fail(where + "." + name + " is a list of chords");
        out.push_back(*text);
    }
    return true;
}

bool Prompt::read(Reader& r, const JsonValue& node, const std::string& where) {
    next_ = {};
    Spec& s = next_;
    std::string session;
    if (!r.text(node, "session", session, where)) return false;
    if (session.empty() || session.size() > 20 || session.find_first_not_of("0123456789") != session.npos) {
        return r.fail(where + ".session is not a session's id");
    }
    s.session = std::strtoull(session.c_str(), nullptr, 10);
    const auto flag = [&](const char* name, bool& out) {
        std::optional<bool> v;
        if (!r.flag(node, name, v, where)) return false;
        if (v) out = *v;
        return true;
    };
    const auto length = [&](const JsonValue& at, const char* name, float& out, const std::string& in, double lo = 0.0) {
        std::optional<float> v;
        if (!r.length(at, name, v, in, lo)) return false;
        if (v) out = *v;
        return true;
    };
    const auto number = [&](const JsonValue& at, const char* name, double lo, double hi, float& out, const std::string& in) {
        std::optional<float> v;
        if (!r.number(at, name, lo, hi, v, in)) return false;
        if (v) out = *v;
        return true;
    };
    const auto color = [&](const JsonValue& at, const char* name, PrColor& out, const std::string& in) {
        std::optional<PrColor> v;
        if (!r.color(at, name, v, in)) return false;
        if (!v) return r.fail(in + "." + name + " is missing");
        out = *v;
        return true;
    };
    std::optional<double> limit, spans;
    std::optional<double> battery;
    if (!r.number(node, "battery_idle_seconds", 0, 3600, battery, where)) return false;
    s.battery_idle_seconds = battery.value_or(0);
    if (!flag("active", s.active) || !flag("focus", s.focus) || !flag("animate", s.animate) || !flag("bold", s.bold) ||
        !r.number(node, "limit", 1, 1024.0 * 1024.0, limit, where) || !r.number(node, "spans", 0, 4096, spans, where) ||
        !number(node, "width_percent", 1, 100, s.width_percent, where) || !length(node, "height", s.height, where) ||
        !length(node, "padding_x", s.padding_x, where) || !length(node, "line_pitch", s.line_pitch, where, 1) ||
        !number(node, "max_lines", 1, 1000, s.max_lines, where) || !length(node, "border_width", s.border_width, where) ||
        !length(node, "radius", s.radius, where) || !color(node, "fill", s.fill, where) ||
        !color(node, "border", s.border, where) || !color(node, "ink", s.ink, where) ||
        !number(node, "bold_weight", 1, 1000, s.bold_weight, where) ||
        !number(node, "strong_weight", 1, 1000, s.strong_weight, where) ||
        !number(node, "normal_weight", 1, 1000, s.normal_weight, where) ||
        !number(node, "markup_opacity", 0, 1, s.markup_opacity, where) ||
        !number(node, "text_peak", 1, 100, s.text_peak, where) || !read_chords(r, node, "copy", s.copy, where) ||
        !read_chords(r, node, "cut", s.cut, where) || !read_chords(r, node, "select_start", s.select_start, where) ||
        !read_chords(r, node, "select_end", s.select_end, where)) {
        return false;
    }
    if (!limit) return r.fail(where + ".limit is missing");
    s.limit = static_cast<std::size_t>(*limit);
    if (const auto* paste = Reader::field(node, "paste")) {
        const std::string p = where + ".paste";
        std::optional<double> file;
        std::optional<bool> quote, link;
        if (!r.number(*paste, "file_bytes", 0, 1024.0 * 1024.0 * 1024.0, file, p) || !r.flag(*paste, "quote", quote, p) ||
            !r.flag(*paste, "link", link, p)) {
            return false;
        }
        s.paste_file_bytes = static_cast<std::size_t>(file.value_or(0.0));
        s.paste_quote = quote.value_or(false);
        s.paste_link = link.value_or(false);
    }
    s.spans = spans ? static_cast<std::size_t>(*spans) : 0;
    const auto* text = Reader::field(node, "text");
    const auto* caret = Reader::field(node, "caret");
    const auto* selection = Reader::field(node, "selection");
    if (text == nullptr || caret == nullptr || selection == nullptr) {
        return r.fail(where + " needs a text, a caret and a selection");
    }
    if (!s.text.read(r, *text, where + ".text")) return false;
    const std::string c = where + ".caret", x = where + ".selection";
    return color(*caret, "ink", s.caret.ink, c) && color(*caret, "off", s.caret.off, c) &&
           length(*caret, "height", s.caret.height, c) && length(*caret, "width", s.caret.width, c) &&
           length(*caret, "radius", s.caret.radius, c) && length(*caret, "offset_y", s.caret.offset_y, c, -kMaxLength) &&
           length(*caret, "gap", s.caret.gap, c) && length(*caret, "thin", s.caret.thin, c) &&
           length(*caret, "thin_min", s.caret.thin_min, c) && number(*caret, "dim", 0, 1, s.caret.dim, c) &&
           number(*caret, "core", 0, 1, s.caret.core, c) && number(*caret, "peak", 1, 100, s.caret.peak, c) &&
           number(*caret, "floor", 0, 1, s.caret.floor, c) && length(*caret, "glow_radius", s.caret.glow_radius, c) &&
           number(*caret, "glow_strength", 0, 1, s.caret.glow_strength, c) &&
           s.caret.pulse.read(r, *caret, c) && number(*selection, "opacity", 0, 1, s.selection.opacity, x) &&
           number(*selection, "floor", 0, 1, s.selection.floor, x) &&
           number(*selection, "amplitude", 0, 1, s.selection.amplitude, x) &&
           number(*selection, "peak", 1, 100, s.selection.peak, x) && s.selection.pulse.read(r, *selection, x);
}

// ---- The draft ------------------------------------------------------------------------------------------------------

// The draft as the window has it. One changed by another hand (sent, cleared, recalled, a quote put in, another session's)
// is shown with its own caret; one this node wrote is what it already shows.
void Prompt::take_draft(Frame& f) {
    if (serial_ == f.serial) return;
    serial_ = f.serial;
    engine::WindowDraft held;
    (void)f.facts().draft(spec_.session, held);
    if (of_ == spec_.session && entered_ && held.text == draft_) return;
    const bool another = of_ != spec_.session && entered_;
    of_ = spec_.session;
    entered_ = true;
    set_draft(std::move(held.text));
    settled_.reset();
    // Another session puts the caret at its draft's end. A prompt that a menu or a card had taken away has the caret and
    // the selection it had.
    const auto shown = [&](std::size_t at) { return static_cast<std::uint32_t>(shown_.toShown(std::min(at, draft_.size()))); };
    caret_next_ = another ? static_cast<std::uint32_t>(shown_.text.size()) : shown(held.caret);
    if (!another && held.anchor != held.caret) anchor_next_ = shown(held.anchor);
    given_ = PrUiTextSelection{UINT32_MAX, UINT32_MAX};     // the window has yet to be told where they stand
}

// The draft, and the selection in its bytes: a quote selected whole is its own Markdown, not the blank line before it.
void Prompt::give_draft(Frame& f, std::uint32_t anchor, std::uint32_t caret) {
    engine::WindowDraft out;
    out.text = draft_;
    const auto place = [&](std::uint32_t at, bool first) {
        if (first && anchor != caret) {
            for (const auto& q : shown_.quotes)
                if (q.shownFrom == at) return q.from;
        }
        return shown_.toDraft(at);
    };
    out.anchor = place(anchor, anchor < caret);
    out.caret = place(caret, caret < anchor);
    (void)f.edits().set_draft(spec_.session, out);
    given_ = PrUiTextSelection{anchor, caret};
}

// ---- Its size -------------------------------------------------------------------------------------------------------

// The kit's area has a fixed number of rows; the prompt grows with its text up to max_lines, so the rows come from how
// tall the text was at the last layout.
std::uint32_t Prompt::rows(Frame& f) const {
    if (!node_known(f, edit_)) return 1;
    const PrLayoutNode text = prLayoutNodeFirstChild(f.tree, edit_);
    if (text == kPrLayoutNodeNone) return 1;
    const PrLayoutRect box = prLayoutNodeBounds(f.tree, text, PrLayoutCoordinates_Layout);
    const float lines = std::round(prLayoutUnitToPx(box.bottom - box.top) / spec_.line_pitch);
    return static_cast<std::uint32_t>(std::clamp(lines, 1.0f, spec_.max_lines));
}

// While it shows a quote the area is exactly as tall as its text, up to the same limit: a quote's closer lines and its
// gaps are not whole rows.
void Prompt::area_height(Frame& f, PrLayoutNode area) const {
    if (shown_.quotes.empty() || !node_known(f, edit_)) return;
    const PrLayoutNode text = prLayoutNodeFirstChild(f.tree, edit_);
    if (text == kPrLayoutNodeNone) return;
    const PrLayoutRect box = prLayoutNodeBounds(f.tree, text, PrLayoutCoordinates_Layout);
    const float height = std::clamp(prLayoutUnitToPx(box.bottom - box.top), spec_.line_pitch, spec_.max_lines * spec_.line_pitch);
    f.restyle_box(area, [&](PrLayoutBoxStyle& style) { style.height = px(height + kAreaPadding); });
}

// The rounded box is the only frame: the area's own fill, border, ring and left padding are taken off.
void Prompt::frameless(Frame& f, PrLayoutNode area) const {
    f.restyle(area, [&](PrLayoutStyle& record) {
        record.groups[PrLayoutGroup_Decoration] = 0;
        auto box = prLayoutBoxStyleRecord(f.tree, record.groups[PrLayoutGroup_Box]);
        box.padding[PrRectSide_Left] = px(0);
        box.border[PrRectSide_Left] = prLayoutUnitFromPx(0);
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    });
}

// One more round in this frame: a point of a fresh key, in no flow and drawing nothing, read before its first layout.
void Prompt::another_round(Frame& f, PrLayoutNode box) {
    BoxStyles point;
    point.box.position = PrLayoutPosition_Absolute;
    point.box.width = point.box.height = px(1);
    const PrLayoutNode node = point.declare(f, box, key_of("prompt-restyle-" + std::to_string(++restyles_)));
    f.restyle_color(node, [](PrLayoutColorStyle& c) { c.pointerEvents = PrLayoutPointerEvents_None; });
    PrVec2 extent{};
    (void)prUiExtent(f.ui, node, PrUiAxisFlag_Both, &extent);
}

// ---- Its faces ------------------------------------------------------------------------------------------------------

// The draft's Markdown as its bubble will parse it, again only when the text changed.
void Prompt::parse(std::string_view text) {
    if (parsed_any_ && text == parsed_) return;
    parsed_.assign(text);
    parsed_any_ = true;
    runs_ = chat_source_runs(parsed_, true);
    spans_ = chat_inline_spans(runs_, parsed_);
}

Style style_of(const ChatSourceRun& run) {
    if (run.inline_code) return kCode;
    if (run.role == PrKitTextRole_BodyItalic) return kEmphasis;
    if (run.role == PrKitTextRole_Strong) return run.emphasized ? kStrongEmphasis : kStrong;
    return kText;
}

// The style runs `text` asks for as it shows, their starts in order and the first at 0; none when nothing in it takes one.
std::vector<PrTextEditStyleRun> Prompt::style_runs(Frame& f, std::string_view text) {
    const bool quotes = !shown_.quotes.empty() && shown_.text == text;
    bool faces = false;
    if (spec_.text.markdown) {
        parse(text);
        faces = !spans_.empty() && spec_.spans > 0;
    }
    styled_to_ = 0;
    if (!quotes && !faces) return {};
    std::vector<PrTextEditStyle> at(text.size(), kText);
    const auto fill = [&](std::size_t from, std::size_t to, Style style) {
        from = std::min(from, at.size());
        to = std::min(to, at.size());
        if (from < to) std::fill(at.begin() + std::ptrdiff_t(from), at.begin() + std::ptrdiff_t(to), PrTextEditStyle(style));
    };
    if (faces) {
        // Each face is a text leaf of its own and the edit's line lookups walk every leaf, so only the first spans take
        // theirs; those after show as typed.
        const std::size_t spans = std::min(spans_.size(), spec_.spans);
        styled_to_ = spans_[spans - 1].to;
        for (const auto& run : runs_) {
            if (run.start >= styled_to_) break;
            fill(run.start, run.end, style_of(run));
        }
        // A span's markers are out of sight unless the person edits there: the caret in it or on its edge, or a selection
        // over it. The edge the caret stands on because he just typed the closing marker is the exception.
        const bool focused = spec_.active && node_known(f, edit_) && prUiFocus(f.ui) == edit_;
        const auto selection = focused ? prUiTextEditSelection(f.ui, edit_) : PrUiTextSelection{};
        const std::size_t from = std::min(selection.anchor, selection.caret), to = std::max(selection.anchor, selection.caret);
        for (std::size_t s = 0; s < spans; ++s) {
            const auto& span = spans_[s];
            bool editing = false;
            if (focused) {
                if (from != to) {
                    editing = from < span.to && to > span.from;
                } else {
                    editing = selection.caret >= span.from && selection.caret <= span.to &&
                              !(settled_ && *settled_ == selection.caret &&
                                (selection.caret == span.from || selection.caret == span.to));
                }
            }
            if (editing) continue;
            for (const auto& [mark_from, mark_to] : span.markers) fill(mark_from, mark_to, kHidden);
        }
    }
    if (quotes) {
        for (const auto& q : shown_.quotes) fill(q.lineFrom, q.lineTo, kQuote);
    }
    std::vector<PrTextEditStyleRun> want;
    for (std::size_t i = 0; i < at.size(); ++i) {
        if (i == 0 || at[i] != at[i - 1]) want.push_back({static_cast<std::uint32_t>(i), at[i]});
    }
    if (want.size() == 1 && want[0].style == kText) want.clear();
    if (want.empty() && quotes) want.push_back({0, kText});   // a quote alone still takes the buffer
    return want;
}

std::vector<PrTextEditStyleRun> Prompt::held_runs() const {
    if (buffer_ == nullptr) return {};
    const auto* have = prTextEditBufferStyleRuns(buffer_);
    return {have, have + prTextEditBufferStyleRunCount(buffer_)};
}

bool same_runs(const std::vector<PrTextEditStyleRun>& a, const std::vector<PrTextEditStyleRun>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const PrTextEditStyleRun& x, const PrTextEditStyleRun& y) {
        return x.start == y.start && x.style == y.style;
    });
}

// The text is in a buffer of this node's own while any of it takes a style; with none the area edits the value. While an
// input method composes, the form and the runs stay as they are: its marked text is in the edit, not yet in the draft.
void Prompt::styled_buffer(Frame& f, PrKitTextArea& area) {
    const std::string_view text(area.text.data, area.text.size);
    if (node_known(f, edit_) && prUiTextEditIsComposing(f.ui, edit_)) {
        if (buffer_ != nullptr) area.buffer = buffer_;
        return;
    }
    auto want = style_runs(f, text);
    if (want.empty()) {
        prTextEditBufferDestroy(std::exchange(buffer_, nullptr));
        return;
    }
    if (want.size() == 1 && want[0].style == kText) want.clear();
    if (buffer_ == nullptr) {
        buffer_ = prTextEditBufferCreate(area.text);
        buffer_made_ = f.serial;
    }
    const auto held = prTextEditBufferText(buffer_);
    if (std::string_view(held.data, held.size) != text) prTextEditBufferSetText(buffer_, area.text);
    if (!same_runs(held_runs(), want)) {
        const std::uint32_t size = prTextEditBufferSize(buffer_);
        prTextEditBufferSetStyle(buffer_, 0, size, 0);
        for (std::size_t i = 0; i < want.size(); ++i) {
            if (want[i].style != 0) {
                prTextEditBufferSetStyle(buffer_, want[i].start, i + 1 < want.size() ? want[i + 1].start : size, want[i].style);
            }
        }
        prUiRequestFrame(f.ui);
    }
    area.buffer = buffer_;
}

// A round whose text, caret or selection asks for other runs than the buffer holds has one more in this frame, so that no
// frame shows the text in the faces, or with the markers, it had before.
void Prompt::restyle_round(Frame& f, PrLayoutNode box) {
    auto want = style_runs(f, shown_.text);
    if (want.size() == 1 && want[0].style == kText && buffer_ != nullptr) want.clear();
    if (same_runs(want, held_runs()) && (want.empty() == (buffer_ == nullptr) || (want.empty() && !shown_.quotes.empty()))) return;
    another_round(f, box);
}

// A face like `like` at `weight`, made once.
PrTextFont* Prompt::face(Frame& f, const PrTextFont* like, bool mono, float weight, bool italic, float size) {
    const auto& theme = f.kit->theme;
    auto style = prTextFontStyle(like);
    if (size > 0) style.size = size;
    style.weight = weight;
    style.slope = static_cast<PrFontSlope>(italic ? PrFontSlope_Italic : PrFontSlope_Normal);
    std::erase_if(faces_, [&](const Face& kept) {
        if (prTextFontSet(kept.font) == theme.fonts) return false;
        prTextFontRelease(kept.font);
        return true;
    });
    for (const auto& kept : faces_) {
        const auto have = prTextFontStyle(kept.font);
        if (kept.mono == mono && have.size == style.size && have.weight == style.weight && have.slope == style.slope) return kept.font;
    }
    if (faces_.size() >= 32) {      // the sizes a zoom has been through
        for (auto& kept : faces_) prTextFontRelease(kept.font);
        faces_.clear();
    }
    PrTextFontDesc desc{};
    desc.set = theme.fonts;
    desc.families = mono ? &theme.mono : &theme.ui;
    desc.familyCount = 1;
    desc.style = style;
    desc.locale = prTextFontLocale(like);
    faces_.push_back({mono, prTextFontCreate(&desc)});
    return faces_.back().font;
}

void Prompt::set_face(Frame& f, PrLayoutNode node, float weight, bool italic) {
    restyle_font(f, node, [&](PrLayoutFontStyle& font) {
        if (font.font != nullptr) font.font = face(f, font.font, false, weight, italic, 0);
    });
}

void Prompt::code_look(Frame& f, PrLayoutNode node) {
    const auto& code = spec_.text.code;
    restyle_font(f, node, [&](PrLayoutFontStyle& font) {
        if (font.font == nullptr) return;
        const auto style = prTextFontStyle(font.font);
        const float size = style.size + code.size_offset;
        font.font = face(f, font.font, true, style.weight, false, size);
        font.lineHeight = prLayoutLineHeightPx(size * code.line_height);
    });
    f.restyle_box(node, [&](PrLayoutBoxStyle& box) { box.padding[PrRectSide_Left] = box.padding[PrRectSide_Right] = px(code.padding); });
    if (!code.chip) return;
    f.restyle_decoration(node, [&](PrLayoutDecorationStyle& d) {
        d.background = prColor16FromColor(code.fill);
        for (auto& corner : d.radii) corner = px(code.radius);
    });
}

// Still characters of the text, but a hundredth of a point tall with no line height, and in no ink.
void Prompt::hidden_look(Frame& f, PrLayoutNode node) {
    restyle_font(f, node, [&](PrLayoutFontStyle& font) {
        if (font.font == nullptr) return;
        font.font = face(f, font.font, false, spec_.normal_weight, false, 0.01f);
        font.lineHeight = prLayoutLineHeightPx(0);
    });
    f.restyle_color(node, [](PrLayoutColorStyle& c) { c.color = PrColor16{}; });
}

// The style boxes of the last layout, each in its face. Where they are not yet one for each run (the runs changed this
// round), the boxes this round makes are styled in one more round after the layout that makes them.
void Prompt::style_leaves(Frame& f, PrLayoutNode box, PrLayoutNode edit, PrLayoutNode value) {
    const auto plain_face = [&](PrLayoutNode node, PrTextEditStyle style) {
        if (style == kQuote) return;    // the quoted text keeps the regular weight
        const bool italic = style == kEmphasis || style == kStrongEmphasis;
        const bool strong = style == kStrong || style == kStrongEmphasis;
        if (spec_.bold) set_face(f, node, spec_.bold_weight, italic);
        else if (italic) set_face(f, node, strong ? spec_.strong_weight : spec_.normal_weight, true);
    };
    if (buffer_ == nullptr || prTextEditBufferStyleRunCount(buffer_) == 0) {
        if (spec_.bold) plain_face(value, kText);
        return;
    }
    const auto outer = prLayoutFontStyleRecord(
        f.tree, prLayoutStyleRecord(f.tree, prLayoutTreeFrameStyle(f.tree, value)).groups[PrLayoutGroup_Font]);
    std::uint32_t offset = 0;
    std::vector<std::uint32_t> starts;
    std::vector<PrLayoutNode> walked;
    text_nodes(f.tree, edit, [&](PrLayoutNode leaf) {
        const PrLayoutNode node = prLayoutNodeParent(f.tree, leaf);
        const auto size = static_cast<std::uint32_t>(prLayoutNodeText(f.tree, leaf).size);
        starts.push_back(offset);
        walked.push_back(leaf);
        // An edit this round can leave the text shorter than the last layout's leaves: one that starts past its end is
        // going away, and has no style to take (#2378: asking for one ended the window).
        if (prLayoutTreeFrameOrder(f.tree, node) == kPrLayoutFrameNotCreated || offset > prTextEditBufferSize(buffer_)) {
            offset += size;
            return;
        }
        restyle_font(f, node, [&](PrLayoutFontStyle& font) {
            font.whiteSpaceCollapse = outer.whiteSpaceCollapse;
            font.textWrapMode = outer.textWrapMode;
            font.overflowWrap = outer.overflowWrap;
            font.lineHeight = outer.lineHeight;
        });
        const PrTextEditStyle style = prTextEditBufferStyleAt(buffer_, offset);
        const auto& quote = spec_.text.quote;
        if (style == kQuote) {
            // A block of its own, in from the bar, which stands on the prompt's one left edge; a gap from the text above
            // it, if any, and from the line below, where the typing goes on.
            const bool under_quote = std::any_of(shown_.quotes.begin(), shown_.quotes.end(),
                                                 [&](const PromptQuote& q) { return q.lineTo + 1 == offset; });
            f.restyle_box(node, [&](PrLayoutBoxStyle& b) {
                b.display = PrLayoutDisplay_InlineBlock;
                b.margin[PrRectSide_Left] = px(quote.width + quote.gap);
                if (offset > 0 && !under_quote) b.margin[PrRectSide_Top] = px(quote.margin);
                b.margin[PrRectSide_Bottom] = px(quote.margin);
            });
        }
        if (style == kCode) code_look(f, node);
        else if (style == kHidden) hidden_look(f, node);
        else plain_face(node, style);
        if (style != kQuote && style != kHidden) f.set_ink(node, linear_gain(spec_.ink, std::min(headroom(f), spec_.text_peak)));
        if (style == kQuote) {
            restyle_font(f, node, [&](PrLayoutFontStyle& font) { font.lineHeight = prLayoutLineHeightPx(quote.line_height); });
        }
        offset += size;
    });
    const auto* runs = prTextEditBufferStyleRuns(buffer_);
    bool laid = starts.size() == prTextEditBufferStyleRunCount(buffer_);
    for (std::size_t i = 0; laid && i < starts.size(); ++i) laid = starts[i] == runs[i].start;
    // Not in the frame that made a quote's buffer: the prompt grows a frame after its quote comes.
    if (laid) {
        // Faces given for the first time move the text after them: the caret is read from the layout that has them.
        std::string now(prTextEditBufferText(buffer_).data, prTextEditBufferSize(buffer_));
        for (std::size_t i = 0; i < starts.size(); ++i) {
            now += '\0' + std::to_string(runs[i].start) + ':' + std::to_string(static_cast<int>(runs[i].style));
        }
        if (now != styled_) {
            styled_ = std::move(now);
            for (const auto leaf : walked) {
                PrVec2 extent{};
                (void)prUiExtent(f.ui, leaf, PrUiAxisFlag_Both, &extent);
            }
        }
        return;
    }
    if (buffer_made_ == f.serial && !shown_.quotes.empty()) return;
    for (const auto leaf : walked) {
        PrVec2 extent{};
        (void)prUiExtent(f.ui, leaf, PrUiAxisFlag_Both, &extent);
    }
    another_round(f, box);
}

// ---- Over its text --------------------------------------------------------------------------------------------------

Prompt::Leaves Prompt::leaves(Frame& f, PrLayoutNode edit) const {
    Leaves out;
    text_nodes(f.tree, edit, [&](PrLayoutNode node) {
        const auto text = prLayoutNodeText(f.tree, node);
        out.parts.push_back({node, static_cast<std::uint32_t>(out.text.size()), static_cast<std::uint32_t>(text.size)});
        out.text.append(text.data, text.size);
    });
    return out;
}

// The links in their ink, the markers in sight dimmed, a quote's text muted: colours alone, which change no layout.
void Prompt::highlight(Frame& f, PrLayoutNode edit, PrColor selection_fill) {
    if (draft_.empty()) return;
    const auto all = leaves(f, edit);
    if (all.parts.empty()) return;
    const std::string_view text(all.text);
    const bool quotes = shows(text, shown_.text) && !shown_.quotes.empty();
    const auto& look = spec_.text;
    if (!look.markdown && !quotes) return;
    if (look.markdown) parse(text);
    std::vector<PrLayoutHighlight> marks;
    const auto add = [&](std::size_t start, std::size_t end, PrColor16 color, PrColor16 background = {}) {
        PrLayoutHighlight h{};
        h.start = static_cast<std::uint32_t>(start);
        h.end = static_cast<std::uint32_t>(end);
        h.color = color;
        h.background = background;
        marks.push_back(h);
    };
    const PrColor16 markup = prColor16FromColor(faded(spec_.ink, spec_.markup_opacity));
    const auto between = [&](std::size_t from, std::size_t to) {
        const auto space = [&](std::size_t i) { return text[i] == ' ' || text[i] == '\n' || text[i] == '\t'; };
        to = std::min(to, text.size());
        for (std::size_t i = from; i < to; ++i) {
            if (space(i)) continue;
            std::size_t j = i;
            while (j < to && !space(j)) ++j;
            add(i, j, markup);
            i = j;
        }
    };
    if (look.markdown) {
        std::size_t at = 0;
        for (const auto& run : runs_) {
            between(at, run.start);
            at = std::max(at, run.end);
            if (!run.href.empty()) {
                add(run.start, run.end, prColor16FromColor(look.link_ink.value_or(spec_.ink)));
            } else if (run.inline_code) {
                const bool plain = look.code.chip && (buffer_ == nullptr || run.start >= styled_to_);
                add(run.start, run.end, look.code_ink ? prColor16FromColor(*look.code_ink) : PrColor16{},
                    plain ? prColor16FromColor(look.code.fill) : PrColor16{});
            }
        }
        between(at, text.size());
    }
    if (quotes) {
        std::erase_if(marks, [&](const PrLayoutHighlight& h) {
            return std::any_of(shown_.quotes.begin(), shown_.quotes.end(),
                               [&](const PromptQuote& q) { return h.start < q.shownTo && h.end > q.shownFrom; });
        });
        for (const auto& q : shown_.quotes)
            if (q.lineTo > q.lineFrom) add(q.lineFrom, q.lineTo, prColor16FromColor(look.quote.ink));
    }
    if (marks.empty()) return;
    // These replace the selection the edit set on the leaves this round, so it is set again over them.
    if (spec_.active && prUiFocus(f.ui) == edit) {
        const auto selection = prUiTextEditSelection(f.ui, edit);
        if (selection.anchor != selection.caret) {
            add(std::min(selection.anchor, selection.caret), std::max(selection.anchor, selection.caret), PrColor16{},
                prColor16FromColor(selection_fill));
        }
    }
    for (const auto& part : all.parts) {
        if (prLayoutTreeFrameOrder(f.tree, part.node) == kPrLayoutFrameNotCreated) continue;
        std::vector<PrLayoutHighlight> mine;
        for (auto h : marks) {
            const auto from = std::max(h.start, part.base), to = std::min(h.end, part.base + part.size);
            if (from >= to) continue;
            h.start = from - part.base;
            h.end = to - part.base;
            mine.push_back(h);
        }
        prLayoutTreeFrameSetHighlights(f.tree, part.node, mine.data(), static_cast<std::uint32_t>(mine.size()));
    }
}

// A bar down each quote's left, on the prompt's left edge, as tall as its lines as they wrap; read off the last layout.
void Prompt::quote_bars(Frame& f, PrLayoutNode box, PrLayoutNode edit) const {
    if (shown_.quotes.empty()) return;
    const auto all = leaves(f, edit);
    if (all.parts.empty() || !shows(all.text, shown_.text)) return;
    const auto leaf_at = [&](std::size_t offset) -> const Leaf& {
        for (const auto& part : all.parts)
            if (offset < part.base + part.size) return part;
        return all.parts.back();
    };
    constexpr auto coords = PrLayoutCoordinates_Viewport;
    const auto field = prLayoutRectToPx(prLayoutNodeBounds(f.tree, edit, coords));
    const auto origin = prLayoutRectToPx(prLayoutNodeBounds(f.tree, box, coords));
    if (field.right - field.left < 2 || field.bottom - field.top < 2) return;
    const auto& look = spec_.text.quote;
    std::size_t index = 0;
    for (const auto& quote : shown_.quotes) {
        ++index;
        PrLayoutRect boxes[64]{};
        const Leaf& part = leaf_at(quote.lineFrom);
        if (quote.lineFrom < part.base || quote.lineFrom > part.base + part.size) continue;
        const auto from = static_cast<std::uint32_t>(quote.lineFrom) - part.base;
        const auto to = static_cast<std::uint32_t>(std::min<std::size_t>(quote.lineTo, part.base + part.size)) - part.base;
        std::uint32_t count = to > from ? prLayoutNodeTextRangeBoxes(f.tree, part.node, from, to, coords, boxes, 64) : 0;
        if (count == 0 && !prLayoutNodeTextCaret(f.tree, part.node, from, PrLayoutTextAffinity_Downstream, coords, &boxes[0])) continue;
        count = std::clamp<std::uint32_t>(count, 1, 64);
        float top = prLayoutRectToPx(boxes[0]).top, bottom = prLayoutRectToPx(boxes[0]).bottom;
        for (std::uint32_t i = 1; i < count; ++i) {
            top = std::min(top, prLayoutRectToPx(boxes[i]).top);
            bottom = std::max(bottom, prLayoutRectToPx(boxes[i]).bottom);
        }
        top = std::max(top, field.top);
        bottom = std::min(bottom, field.bottom);
        if (bottom - top < 1) continue;
        BoxStyles bar;
        bar.box.position = PrLayoutPosition_Absolute;
        bar.box.width = px(look.width);
        bar.box.height = px(bottom - top);
        bar.box.inset[PrRectSide_Left] = px(field.left - origin.left - spec_.border_width);
        bar.box.inset[PrRectSide_Top] = px(top - origin.top - spec_.border_width);
        bar.fill(look.bar);
        bar.round(look.width / 2);
        const PrLayoutNode node = bar.declare(f, box, key_of("prompt-quote-bar-" + std::to_string(index)));
        f.restyle_color(node, [](PrLayoutColorStyle& c) { c.pointerEvents = PrLayoutPointerEvents_None; });
        f.remember(given_key() + ".quote" + std::to_string(index), node);
    }
}

// The caret: one lamp of the scanner in the prompt's orange, its light half a cycle from the working lamp's.
void Prompt::caret(Frame& f, PrLayoutNode box, PrLayoutNode edit) {
    const auto of_edit = [&](PrLayoutNode node) {
        while (node != edit && node != kPrLayoutNodeNone) node = prLayoutNodeParent(f.tree, node);
        return node == edit;
    };
    PrLayoutCaret at_text{};
    const bool have = prLayoutTreeCarets(f.tree, &at_text, 1) == 1 && of_edit(at_text.position.node);
    if (!spec_.active || prUiFocus(f.ui) != edit) {
        if (have) prLayoutTreeFrameSetCarets(f.tree, nullptr, 0);
        return;
    }
    const auto selection = prUiTextEditSelection(f.ui, edit);
    if (selection.anchor != selection.caret || !have) return;
    constexpr auto coords = PrLayoutCoordinates_Viewport;
    PrLayoutRect bounds{};
    if (!prLayoutNodeTextCaret(f.tree, at_text.position.node, at_text.position.offset, at_text.affinity, coords, &bounds)) return;
    auto at = prLayoutRectToPx(bounds);
    // At the end of a hidden closing marker the leaf has no height: the caret takes the line of the last one that has.
    if (at.bottom - at.top < 1) {
        PrRect line{};
        bool found = false, reached = false;
        text_nodes(f.tree, edit, [&](PrLayoutNode leaf) {
            reached = reached || leaf == at_text.position.node;
            PrLayoutRect end{};
            if (reached || !prLayoutNodeTextCaret(f.tree, leaf, static_cast<std::uint32_t>(prLayoutNodeText(f.tree, leaf).size),
                                                  PrLayoutTextAffinity_Downstream, coords, &end)) return;
            const auto r = prLayoutRectToPx(end);
            if (r.bottom - r.top < 1) return;
            line = r;
            found = true;
        });
        if (found) {
            at.top = line.top;
            at.bottom = line.bottom;
        }
    }
    const auto field = prLayoutRectToPx(prLayoutNodeBounds(f.tree, edit, coords));
    const auto origin = prLayoutRectToPx(prLayoutNodeBounds(f.tree, box, coords));
    prLayoutTreeFrameSetCarets(f.tree, nullptr, 0);
    const auto& look = spec_.caret;
    if (at.left < field.left || at.left > field.right || at.bottom <= field.top || at.top >= field.bottom ||
        look.height > field.bottom - field.top) return;
    const std::string& text = shown_.text;
    const bool after_text = !text.empty() && selection.caret == text.size() && text.back() != '\n';
    const bool inserting = selection.caret < text.size();
    const float ratio = std::max(1.0f, prUiDisplay(f.ui).pixelRatio);
    const float thin = std::round(std::max(look.thin_min, look.thin) * ratio) / ratio;
    const float width = inserting ? std::min(look.width, thin) : look.width;
    const float left = inserting ? std::round((at.left - width / 2) * ratio) / ratio : at.left + (after_text ? look.gap : 0);
    const float top = (at.top + at.bottom - look.height) / 2;

    // Its light (v1: promptLamp, scannerLamp, lampGlow, glowShadows).
    const window::PipPulse pulse{&look.pulse.curve, look.pulse.seconds, look.floor, look.pulse.motion};
    const bool moves = spec_.animate && f.idle_animation(spec_.battery_idle_seconds);
    pulsing_ = pulsing_ || moves;
    const double lit = moves ? pulse.opposite(f.scanner_strips.clock(window::ScannerStrips::session_key(spec_.session), f.time_s)) : 1.0;
    const auto level = static_cast<std::uint8_t>(std::lround(std::clamp(lit, 0.0, 1.0) * 255));
    const double peak = std::lround(std::clamp(headroom(f), 1.0f, look.peak) * 64) / 64.0;
    const double light = level / 255.0;
    const double gain = std::lerp(static_cast<double>(look.dim), peak, light * light);
    const double hot = static_cast<double>(look.core) * light * light * light;
    const auto lamp = [&](double white) {
        const auto channel = [&](float on) {
            return static_cast<float>(prColorTransferEncodeDouble(
                PrColorTransfer_Srgb,
                std::lerp(prColorTransferDecodeDouble(PrColorTransfer_Srgb, on), 1.0, white) * gain));
        };
        return PrColor{channel(look.ink.r), channel(look.ink.g), channel(look.ink.b), 1.0f};
    };
    const PrColor body = lamp(0), core = lamp(hot);
    PrLayoutShadow shadows[3]{};
    std::uint32_t count = 0;
    const double alpha = std::round(std::clamp(look.glow_strength * light * light, 0.0, 1.0) * 64) / 64;
    if (alpha > 0 && look.glow_radius > 0) {
        shadows[count++] = shadow(look.glow_radius * 0.45f, 0, prColor16FromColor(faded(body, static_cast<float>(alpha * 0.7))), false);
        shadows[count++] = shadow(look.glow_radius * 1.1f, 0, prColor16FromColor(faded(body, static_cast<float>(alpha * 0.55))), false);
    }
    const auto body16 = prColor16FromColor(body), core16 = prColor16FromColor(core);
    if (std::memcmp(&body16, &core16, sizeof body16) != 0) {
        shadows[count++] = shadow(width * 0.55f, width * 0.06f, body16, true);
    }
    BoxStyles block;
    block.box.position = PrLayoutPosition_Absolute;
    block.box.width = px(width);
    block.box.height = px(look.height);
    block.box.inset[PrRectSide_Left] =
        px(std::clamp(left, field.left, std::max(field.left, field.right - width)) - origin.left - spec_.border_width);
    block.box.inset[PrRectSide_Top] =
        px(std::clamp(top + look.offset_y, field.top, field.bottom - look.height) - origin.top - spec_.border_width);
    block.decoration.background = core16;
    block.round(look.radius);
    block.decoration.shadows = prLayoutShadowIntern(f.tree, shadows, count);
    const PrLayoutNode node = block.declare(f, box);
    f.restyle_color(node, [](PrLayoutColorStyle& c) { c.pointerEvents = PrLayoutPointerEvents_None; });
    f.remember(given_key() + ".caret", node);
}

// ---- A round --------------------------------------------------------------------------------------------------------

void Prompt::declare(Frame& f, PrLayoutNode parent) {
    take_draft(f);
    pulsing_ = false;
    if (!node_known(f, edit_)) edit_ = kPrLayoutNodeNone;
    const float pad_y = std::max(0.0f, (spec_.height - (spec_.line_pitch + kAreaPadding)) / 2 - 1);
    BoxStyles look;
    look.box.position = PrLayoutPosition_Relative;
    look.box.display = PrLayoutDisplay_Flex;
    look.box.boxSizing = PrLayoutBoxSizing_BorderBox;
    look.box.width = prLayoutLengthPercent(spec_.width_percent);
    look.padding(pad_y, spec_.padding_x, pad_y, spec_.padding_x);
    for (PrLayoutUnit& b : look.box.border) b = prLayoutUnitFromPx(spec_.border_width);
    for (int side = 0; side < PrRectSide_Count; ++side) {
        look.decoration.borderColor[side] = prColor16FromColor(spec_.border);
        look.decoration.borderStyle[side] = PrDrawBorderStyle_Solid;
    }
    look.fill(spec_.fill);
    look.round(spec_.radius);
    look.flex.direction = PrLayoutFlexDirection_Row;
    look.flex.alignItems = PrLayoutAlignment_FlexEnd;
    look.flex.shrink = 0;
    const PrLayoutNode box = box_ = look.declare(f, parent, ui_key());

    PrKitTextArea area{};
    area.key = key_of("prompt");
    area.text = view_of(shown_.text);
    const PrKitTextAreaStyle styles[kStyles] = {
        {PrKitTextRole(spec_.bold ? PrKitTextRole_Strong : PrKitTextRole_Body), PrKitTone_Secondary},
        {PrKitTextRole_Body, PrKitTone_Secondary},
        {PrKitTextRole_BodyItalic, PrKitTone_Secondary},
        {PrKitTextRole_Strong, PrKitTone_Secondary},
        {PrKitTextRole_Strong, PrKitTone_Secondary},
        {PrKitTextRole_Mono, PrKitTone_Secondary},
        {PrKitTextRole_Body, PrKitTone_Secondary}};
    area.styles = styles;
    area.styleCount = kStyles;
    // A press elsewhere keeps the keyboard for the frame that hands it on: a dashboard's tab, clicked, keeps it for good.
    const bool want_focus = spec_.active && spec_.focus && f.serial > yield_;
    if (want_focus && edit_ != kPrLayoutNodeNone && prUiFocus(f.ui) != edit_) prUiSetFocus(f.ui, edit_);
    const bool had_buffer = buffer_ != nullptr;
    const auto prior = edit_ != kPrLayoutNodeNone ? prUiTextEditSelection(f.ui, edit_) : PrUiTextSelection{};
    styled_buffer(f, area);
    // The edit takes the buffer or the value afresh, so a change of form keeps the selection it had.
    const bool form_changed = had_buffer != (buffer_ != nullptr);
    area.rows = rows(f);
    // The selection, in the caret's ink, pulsing.
    const bool focused = spec_.active && edit_ != kPrLayoutNodeNone && prUiFocus(f.ui) == edit_;
    PrColor selection_fill{};
    if (focused) {
        const auto& s = spec_.selection;
        const bool selected = prior.anchor != prior.caret;
        const bool moves = spec_.animate && f.idle_animation(spec_.battery_idle_seconds);
        pulsing_ = pulsing_ || (selected && moves);
        const double phase = std::fmod(f.time_s, s.pulse.seconds) / s.pulse.seconds;
        const double wave = moves ? window::sampleCurve(s.pulse.curve, phase, s.pulse.motion) : 1.0;
        const double top = std::clamp(headroom(f), 1.0f, s.peak);
        const double gain = std::round(64 * (s.floor + (top - s.floor) * (0.5 + s.amplitude * (wave - 0.5)))) / 64;
        selection_fill = faded(linear_gain(spec_.caret.ink, gain), s.opacity);
    }
    auto& highlight_slot = f.kit->theme.palette.textSelection;
    const PrColor saved = std::exchange(highlight_slot, selection_fill);
    const PrLayoutNode edit = prKitTextArea(f.kit, box, area, PrKitFieldStyle{});
    highlight_slot = saved;
    if (form_changed && edit_ != kPrLayoutNodeNone && !prUiTextEditIsComposing(f.ui, edit)) {
        const auto end = static_cast<std::uint32_t>(area.text.size);
        prUiTextEditSetSelection(f.ui, edit, PrUiTextSelection{std::min(prior.anchor, end), std::min(prior.caret, end)});
    }
    if (!spec_.active || prUiFocus(f.ui) != edit) {
        text_nodes(f.tree, edit, [&](PrLayoutNode leaf) {
            if (prLayoutTreeFrameOrder(f.tree, leaf) != kPrLayoutFrameNotCreated)
                prLayoutTreeFrameSetHighlights(f.tree, leaf, nullptr, 0);
        });
    }
    PrKitPlace fill{};
    fill.flex = PrKitFlex_Fill;
    prKitPlace(f.kit, edit, fill);
    frameless(f, edit);
    area_height(f, edit);
    // The area's text is read off the last layout, so a round that makes the area finds none: one more is asked for.
    const PrLayoutNode value = prLayoutNodeFirstChild(f.tree, edit);
    PrVec2 extent{};
    if (value == kPrLayoutNodeNone) (void)prUiExtent(f.ui, edit, PrUiAxisFlag_Both, &extent);
    else style_leaves(f, box, edit, value);
    if (buffer_ != nullptr && buffer_made_ != f.serial) {
        (void)prUiExtent(f.ui, edit, PrUiAxisFlag_Both, &extent);
        if (value != kPrLayoutNodeNone) (void)prUiExtent(f.ui, value, PrUiAxisFlag_Y, &extent);
    }
    edit_ = edit;
    if (want_focus && prUiFocus(f.ui) != edit) prUiSetFocus(f.ui, edit);

    // A caret left for this round, once the area shows the new text.
    if (caret_next_) {
        const auto at = std::min(*caret_next_, static_cast<std::uint32_t>(shown_.text.size()));
        const auto anchor = std::min(anchor_next_.value_or(at), static_cast<std::uint32_t>(shown_.text.size()));
        prUiTextEditSetSelection(f.ui, edit, PrUiTextSelection{anchor, at});
        caret_next_.reset();
        anchor_next_.reset();
        anchor_before_ = anchor;
        caret_before_ = at;
        another_round(f, box);
    }
    PrStringView changed{};
    bool edited = false;
    if (spec_.active && prKitTextChanged(f.kit, edit, &changed)) {
        // What the area changed in what shows, as a change of the draft: a quote it touched goes whole.
        const std::string_view now(changed.data, changed.size);
        const auto selection = prUiTextEditSelection(f.ui, edit);
        auto change = window::editPrompt(draft_, shown_, now, selection.caret, spec_.limit,
                                         {std::min(anchor_before_, caret_before_), std::max(anchor_before_, caret_before_)});
        if (const auto kept = change.draft.size(); change.omitted != 0) {
            f.emit("{\"kind\":\"prompt_cut\",\"given\":" + std::to_string(kept + change.omitted) + ",\"kept\":" + std::to_string(kept) + "}");
        }
        const std::string typed(now);       // the change is Prax's until the edit's next call
        set_draft(std::move(change.draft));
        const auto caret = static_cast<std::uint32_t>(shown_.toShown(change.caret));
        if (shown_.text != typed) caret_next_ = caret;
        else if (caret != selection.caret || selection.anchor != selection.caret)
            prUiTextEditSetSelection(f.ui, edit, PrUiTextSelection{caret, caret});
        anchor_before_ = caret_before_ = caret;
        settled_ = caret;
        edited = true;
        give_draft(f, caret, caret);
        another_round(f, box);      // the caret, and what an edit of a quote left, stand by the new text in this same frame
    }
    // The caret and the ends of a selection step over a quote as over one character.
    if (spec_.active && !edited && !caret_next_ && !prUiTextEditIsComposing(f.ui, edit)) {
        const auto selection = prUiTextEditSelection(f.ui, edit);
        const auto anchor = static_cast<std::uint32_t>(window::snapPromptOffset(shown_, anchor_before_, selection.anchor));
        const auto caret = static_cast<std::uint32_t>(window::snapPromptOffset(shown_, caret_before_, selection.caret));
        if (anchor != selection.anchor || caret != selection.caret)
            prUiTextEditSetSelection(f.ui, edit, PrUiTextSelection{anchor, caret});
        anchor_before_ = anchor;
        caret_before_ = caret;
        if (settled_ && (anchor != caret || caret != *settled_)) settled_.reset();
        if (given_.anchor != anchor || given_.caret != caret) give_draft(f, anchor, caret);
    }
    if (!prUiTextEditIsComposing(f.ui, edit)) restyle_round(f, box);
    if (value != kPrLayoutNodeNone) f.set_ink(value, linear_gain(spec_.ink, std::min(headroom(f), spec_.text_peak)));
    highlight(f, edit, selection_fill);
    quote_bars(f, box, edit);
    caret(f, box, edit);
    f.remember(given_key(), box, shown_.text);
}

// ---- The pointer in its margins, and copying ------------------------------------------------------------------------

// The chord of a letter key, as the game writes it; off macOS Command is the key beside the space bar.
std::string letter_chord(const PrAppEvent& e) {
    if (e.keyboard.key < 'A' || e.keyboard.key > 'Z') return {};
#if defined(__APPLE__)
    constexpr unsigned command = PrAppModifierFlag_Super, option = PrAppModifierFlag_Alt;
#else
    constexpr unsigned command = PrAppModifierFlag_Alt, option = PrAppModifierFlag_Super;
#endif
    std::string out;
    if ((e.modifiers & command) != 0) out += "Command+";
    if ((e.modifiers & option) != 0) out += "Option+";
    if ((e.modifiers & PrAppModifierFlag_Control) != 0) out += "Control+";
    if ((e.modifiers & PrAppModifierFlag_Shift) != 0) out += "Shift+";
    return out + static_cast<char>(e.keyboard.key);
}

// The link `text` is, with the space around it; empty when it is anything else (v1: src/view.cpp plainPastedLink).
std::string_view lone_link(std::string_view text) {
    constexpr std::string_view kSpace = " \t\r\n";
    const auto first = text.find_first_not_of(kSpace);
    if (first == text.npos) return {};
    const auto link = text.substr(first, text.find_last_not_of(kSpace) - first + 1);
    if (link.find_first_of("\r\n") != link.npos) return {};
    const auto links = chat_links(link, false);
    return links.size() == 1 && links.front().start == 0 && links.front().end == link.size() ? link : std::string_view();
}

// The bytes the draft has room for, those of the selection a text replaces counted.
std::size_t Prompt::room(const Frame& f) const {
    const auto at = prUiTextEditSelection(f.ui, edit_);
    const std::size_t from = std::min(shown_.toDraft(std::min(at.anchor, at.caret)), draft_.size());
    const std::size_t to = std::min(shown_.toDraft(std::max(at.anchor, at.caret)), draft_.size());
    const std::size_t used = draft_.size() - (to - from);
    return used < spec_.limit ? spec_.limit - used : 0;
}

// What a paste is, before the text's own rules (v1: src/frame_host.cpp, the prompt's paste). False: text at the caret.
bool Prompt::paste(Frame& f, const PrAppEvent& e) {
    const std::string_view text(e.input.text.data, e.input.text.size);
    if (spec_.paste_file_bytes != 0 && text.size() >= spec_.paste_file_bytes) {
        const std::string id = "paste-" + std::to_string(++pastes_);
        engine::WindowClip clip;
        clip.text.assign(text);
        if (f.edits().hand_over(id, std::move(clip))) {
            f.emit("{\"kind\":\"prompt_pasted\",\"clip\":\"" + id + "\",\"bytes\":" + std::to_string(text.size()) + "}");
        }
        return true;
    }
    const auto link = spec_.paste_link ? lone_link(text) : std::string_view();
    const auto words = text.find_first_not_of("\r\n");
    if (spec_.paste_quote && link.empty() && words != text.npos && text[words] != '>') {
        // Where an edit of ours not yet laid out leaves the caret, else where it is.
        const auto caret_at = caret_next_ ? *caret_next_ : prUiTextEditSelection(f.ui, edit_).caret;
        const std::size_t at = std::min(shown_.toDraft(caret_at), draft_.size());
        const std::string quote = window::quoteForPrompt(text, std::string_view(draft_).substr(0, at));
        if (quote.empty()) return false;
        const std::size_t kept = cut_to(quote, draft_.size() < spec_.limit ? spec_.limit - draft_.size() : 0);
        std::string draft = draft_;
        draft.insert(at, quote, 0, kept);
        set_draft(std::move(draft));
        const auto caret = static_cast<std::uint32_t>(shown_.toShown(at + kept));
        caret_next_ = caret;
        settled_.reset();
        give_draft(f, caret, caret);
        if (kept != quote.size()) {
            f.emit("{\"kind\":\"prompt_cut\",\"given\":" + std::to_string(quote.size()) + ",\"kept\":" + std::to_string(kept) + "}");
        }
        prUiRequestFrame(f.ui);
        return true;
    }
    if (link.empty() || link.size() == text.size() || link.size() > room(f)) return false;
    PrAppEvent plain = e;       // the space around it goes, and it comes again as itself
    plain.input.text = PrStringView{link.data(), link.size()};
    prUiPushEvent(f.ui, kPrUiViewportMain, &plain);
    return true;
}

bool Prompt::event(Frame& f, const PrAppEvent& e) {
    if (!spec_.active || !node_known(f, edit_) || !node_known(f, box_)) return false;
    if (e.kind == PrAppEventKind_KeyDown && f.has_keyboard(edit_) && !prUiTextEditIsComposing(f.ui, edit_)) {
        const auto names = [&](const std::vector<std::string>& chords) {
            return !f.chord.empty() && std::find(chords.begin(), chords.end(), f.chord) != chords.end();
        };
        if (const bool start = names(spec_.select_start); start || names(spec_.select_end)) {
            auto to = prUiTextEditSelection(f.ui, edit_);
            to.caret = start ? 0 : static_cast<std::uint32_t>(shown_.text.size());
            prUiTextEditSetSelection(f.ui, edit_, to);
            prUiRequestFrame(f.ui);
            return true;
        }
        const auto chord = letter_chord(e);
        const bool copy = !chord.empty() && std::find(spec_.copy.begin(), spec_.copy.end(), chord) != spec_.copy.end();
        const bool cut = !copy && !chord.empty() && std::find(spec_.cut.begin(), spec_.cut.end(), chord) != spec_.cut.end();
        if (!copy && !cut) return false;
        const auto at = prUiTextEditSelection(f.ui, edit_);
        const std::size_t from = std::min(at.anchor, at.caret), to = std::max(at.anchor, at.caret);
        if (from == to) return false;       // nothing of the prompt's to copy: another part's key
        if (e.keyboard.repeat || !f.edits().copy_text(shown_.draftText(draft_, from, to))) return true;
        if (shown_.holdsQuote(from, to)) f.emit("{\"kind\":\"prompt_copied\"}");
        if (cut) {
            std::string left = shown_.text;
            left.erase(std::min(from, left.size()), to - from);
            auto change = window::editPrompt(draft_, shown_, left, from);
            set_draft(std::move(change.draft));
            const auto caret = static_cast<std::uint32_t>(shown_.toShown(change.caret));
            caret_next_ = caret;
            give_draft(f, caret, caret);
        }
        return true;
    }
    if (e.kind == PrAppEventKind_Paste && f.has_keyboard(edit_) && !prUiTextEditIsComposing(f.ui, edit_) && paste(f, e)) return true;
    // Text past the room left, the selection it replaces counted, is cut to fit before the area has it: what the person
    // had stays.
    if ((e.kind == PrAppEventKind_Text || e.kind == PrAppEventKind_Paste) && f.has_keyboard(edit_)) {
        const std::size_t left = room(f);
        const std::string_view text(e.input.text.data, e.input.text.size);
        if (text.size() <= left) return false;
        const std::size_t kept = cut_to(text, left);
        f.emit("{\"kind\":\"prompt_cut\",\"given\":" + std::to_string(text.size()) + ",\"kept\":" + std::to_string(kept) + "}");
        if (kept != 0) {
            PrAppEvent cut = e;
            cut.input.text = PrStringView{text.data(), kept};
            prUiPushEvent(f.ui, kPrUiViewportMain, &cut);
        }
        return true;
    }
    // A press anywhere leaves the caret alone of a selection, unless it goes on with it.
    if (e.kind == PrAppEventKind_PointerDown && e.pointer.button == 0 && (e.modifiers & PrAppModifierFlag_Shift) == 0) {
        if (const auto at = prUiTextEditSelection(f.ui, edit_); at.anchor != at.caret)
            prUiTextEditSetSelection(f.ui, edit_, PrUiTextSelection{at.caret, at.caret});
    }
    const bool pressed = e.kind == PrAppEventKind_PointerDown || e.kind == PrAppEventKind_PointerUp;
    if (pressed && !dragging_ && !f.over(box_, e.pointer.position)) yield_ = f.serial + 1;
    // A press beside the text, in the box's padding, stands for the nearest place in it, and so does its drag.
    const bool down = e.kind == PrAppEventKind_PointerDown && e.pointer.button == 0;
    if (e.kind == PrAppEventKind_PointerCancel) dragging_ = false;
    if (!down && !(dragging_ && (e.kind == PrAppEventKind_PointerMove || e.kind == PrAppEventKind_PointerUp))) return false;
    if (down) dragging_ = false;
    const PrVec2 p = e.pointer.position;
    if (down && !f.over(box_, p)) return false;
    constexpr auto coords = PrLayoutCoordinates_Viewport;
    const auto field = prLayoutRectToPx(prLayoutNodeBounds(f.tree, edit_, coords));
    const auto all = leaves(f, edit_);
    if (field.right - field.left < 2 || field.bottom - field.top < 2 || all.parts.empty() ||
        prUiTextEditIsComposing(f.ui, edit_)) return false;
    PrLayoutRect first{}, last{};
    if (!prLayoutNodeTextCaret(f.tree, all.parts.front().node, 0, PrLayoutTextAffinity_Downstream, coords, &first) ||
        !prLayoutNodeTextCaret(f.tree, all.parts.back().node, all.parts.back().size, PrLayoutTextAffinity_Upstream, coords, &last)) {
        return false;
    }
    const auto start = prLayoutRectToPx(first), end = prLayoutRectToPx(last);
    PrVec2 q{std::clamp(p.x, field.left + 0.5f, field.right - 0.5f), std::clamp(p.y, field.top + 0.5f, field.bottom - 0.5f)};
    const bool above = p.y < start.top, below = p.y >= std::max(end.bottom, start.bottom);
    if (down && !above && !below && q.x == p.x && q.y == p.y) return false;     // in the text: the kit's
    const auto size = static_cast<std::uint32_t>(shown_.text.size());
    std::uint32_t offset = below ? size : 0;
    if (!above && !below) {
        PrLayoutTextPosition hit{};
        if (prLayoutTextPositionFromPoint(f.tree, edit_, {prLayoutUnitFromPx(q.x), prLayoutUnitFromPx(q.y)}, &hit)) {
            for (const auto& part : all.parts)
                if (part.node == hit.node) offset = std::min(size, part.base + hit.offset);
        }
    }
    if (down) {
        dragging_ = true;
        drag_anchor_ = (e.modifiers & PrAppModifierFlag_Shift) != 0 ? prUiTextEditSelection(f.ui, edit_).anchor : offset;
        prUiSetFocus(f.ui, edit_);
    }
    prUiTextEditSetSelection(f.ui, edit_, PrUiTextSelection{drag_anchor_, offset});
    if (e.kind == PrAppEventKind_PointerUp) dragging_ = false;
    prUiRequestFrame(f.ui);
    return true;
}

}  // namespace

std::unique_ptr<Element> make_prompt() { return std::make_unique<Prompt>(); }

}  // namespace nexus::app::window_prax
