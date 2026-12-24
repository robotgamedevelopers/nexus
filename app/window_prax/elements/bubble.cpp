#include "bubble.h"

#include "kit_names.h"

#include "pending_dash.h"

#include "pr/color_space.h"
#include "pr/draw_list.h"
#include "pr/hash.h"
#include "pr/layout_frame.h"
#include "pr/layout_query.h"
#include "pr/layout_value.h"
#include "pr/text_shaping.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <limits>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

namespace {

constexpr std::pair<std::string_view, bool> kSides[] = {{"start", false}, {"end", true}};
constexpr std::string_view kQuoteBar = "\xE2\x94\x82 ";   // what the parser puts before a quoted paragraph

}  // namespace

// ---- Styles ---------------------------------------------------------------------------------------------------------

PrLayoutNode BoxStyles::declare(Frame& f, PrLayoutNode parent, PrUiKey key, PrUiFlags flags) const {
    auto record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, &flex);
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(f.tree, &decoration);
    if (level) {
        auto effect = prLayoutEffectStyleDefault();
        effect.zIndex = *level;
        record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(f.tree, &effect);
    }
    return prUiElement(f.ui, parent, key, prLayoutStyleIntern(f.tree, &record), flags);
}

void BoxStyles::round(float radius) {
    for (auto& corner : decoration.radii) corner = prLayoutLengthPx(radius);
}

void BoxStyles::outline(float width, PrColor ink) {
    if (!(width > 0)) return;
    decoration.outlineStyle = PrDrawBorderStyle_Solid;
    decoration.outlineColor = prColor16FromColor(ink);
    decoration.outlineWidth = prLayoutUnitFromPx(width);
    decoration.outlineOffset = -decoration.outlineWidth;
}

void BoxStyles::padding(float top, float right, float bottom, float left) {
    box.padding[PrRectSide_Top] = prLayoutLengthPx(top);
    box.padding[PrRectSide_Right] = prLayoutLengthPx(right);
    box.padding[PrRectSide_Bottom] = prLayoutLengthPx(bottom);
    box.padding[PrRectSide_Left] = prLayoutLengthPx(left);
}

bool BubbleLook::read(Reader& r, const JsonValue& node, const std::string& where) {
    *this = {};
    if (node.as_object() == nullptr) return r.fail(where + " is not an object");
    std::optional<bool> side, raise, even;
    std::optional<float> right, corner, line, pad_x, pad_y, most, inset, between;
    std::optional<PrColor> line_ink;
    std::optional<PrKitTextRole> text_role;
    if (!r.choice(node, "side", kSides, side, where) || !r.length(node, "margin_right", right, where, -kMaxLength) ||
        !r.flag(node, "raised", raise, where) || !r.color(node, "fill", fill, where) ||
        !r.length(node, "radius", corner, where) || !r.length(node, "outline_width", line, where) ||
        !r.color(node, "outline_ink", line_ink, where) || !r.length(node, "padding_x", pad_x, where) ||
        !r.length(node, "padding_y", pad_y, where) || !r.number(node, "max_width_percent", 0, 100, most, where) ||
        !r.flag(node, "balanced", even, where) || !r.length(node, "room_inset", inset, where) || !r.length(node, "image_gap", between, where) ||
        !r.choice(node, "role", kRoles, text_role, where) || !r.color(node, "ink", ink, where)) {
        return false;
    }
    at_end = side.value_or(false);
    margin_right = right.value_or(0.0f);
    raised = raise.value_or(false);
    radius = corner.value_or(0.0f);
    outline_width = line.value_or(0.0f);
    if (line_ink) outline_ink = *line_ink;
    padding_x = pad_x.value_or(0.0f);
    padding_y = pad_y.value_or(0.0f);
    max_width_percent = most.value_or(100.0f);
    balanced = even.value_or(false);
    room_inset = inset.value_or(0.0f);
    image_gap = between.value_or(0.0f);
    role = text_role.value_or(PrKitTextRole_Body);
    if (const auto* waits = Reader::field(node, "pending")) {
        const std::string at = where + ".pending";
        std::optional<float> width, dash, gap, seconds, breath, period;
        std::optional<bool> still;
        std::optional<PrColor> line;
        if (!r.length(*waits, "width", width, at) || !r.color(*waits, "ink", line, at) ||
            !r.length(*waits, "dash", dash, at) || !r.length(*waits, "gap", gap, at) ||
            !r.number(*waits, "seconds", 0, 3600, seconds, at) || !r.number(*waits, "breath", 0, 1, breath, at) ||
            !r.number(*waits, "breath_seconds", 0.05, 3600, period, at) || !r.flag(*waits, "still", still, at)) {
            return false;
        }
        pending = PendingLook{width.value_or(0.0f), line.value_or(PrColor{}), dash.value_or(0.0f), gap.value_or(0.0f),
                              seconds.value_or(0.0f), breath.value_or(0.0f), period.value_or(1.0f), still.value_or(false)};
    }
    const auto* drawn = Reader::field(node, "text");
    return drawn == nullptr || text.read(r, *drawn, where + ".text");
}

PrLayoutNode declare_entry_row(Frame& f, PrLayoutNode column, const BubbleLook& look, PrUiKey key, float margin_top) {
    BoxStyles s;
    s.box.boxSizing = PrLayoutBoxSizing_BorderBox;
    s.box.display = PrLayoutDisplay_Flex;
    s.box.margin[PrRectSide_Right] = prLayoutLengthPx(look.margin_right);
    s.box.margin[PrRectSide_Top] = prLayoutLengthPx(margin_top);
    s.flex.direction = PrLayoutFlexDirection_Column;
    s.flex.alignItems = look.at_end ? PrLayoutAlignment_FlexEnd : PrLayoutAlignment_FlexStart;
    return s.declare(f, column, key);
}

PrLayoutNode declare_bubble(Frame& f, PrLayoutNode row, const BubbleLook& look, float max_width) {
    BoxStyles s;
    s.box.boxSizing = PrLayoutBoxSizing_BorderBox;
    s.box.display = PrLayoutDisplay_Block;
    s.box.maxWidth = max_width > 0 ? prLayoutLengthPx(max_width) : prLayoutLengthPercent(look.max_width_percent);
    s.padding(look.padding_y, look.padding_x, look.padding_y, look.padding_x);
    if (look.raised) {
        s.box.position = PrLayoutPosition_Relative;
        s.box.zIndexed = 1;
        s.level = 1;
    }
    if (look.fill) s.fill(*look.fill);
    s.round(look.radius);
    s.outline(look.outline_width, look.outline_ink);
    return s.declare(f, row);
}

PrLayoutNode declare_line(Frame& f, PrLayoutNode parent, std::string_view text, PrKitTextRole role,
                          const std::optional<PrColor>& ink) {
    PrKitTextStyle style{};
    style.role = role;
    style.wrap = PrKitWrap_Auto;
    style.preserve = true;
    const auto node = prKitLabel(f.kit, parent, PrKitLabel{.key = 0, .text = view_of(text)}, style);
    if (ink) f.set_ink(node, *ink);
    return node;
}

std::string declare_sent_pictures(Frame& f, ReplyDrawer& drawer, PrLayoutNode row, const BubbleLook& look,
                                  std::uint64_t session, const std::string& text, float column_width) {
    const std::string shown(f.facts().sent_message(session, text));
    const auto split = [](const std::string& s) {
        std::vector<std::string_view> lines;
        for (std::size_t start = 0;;) {
            const auto end = s.find('\n', start);
            lines.push_back(std::string_view(s).substr(start, end == s.npos ? s.npos : end - start));
            if (end == s.npos) return lines;
            start = end + 1;
        }
    };
    const auto named = split(text), said = split(shown);
    if (named.size() != said.size()) return shown;
    const float room = (column_width - look.room_inset) * look.max_width_percent / 100;
    PrLayoutNode pictures = kPrLayoutNodeNone;
    std::string rest;
    bool first = true;
    for (std::size_t i = 0; i < named.size(); ++i) {
        const auto* sent = named[i].empty() ? nullptr : f.facts().sent_picture(session, named[i]);
        if (sent != nullptr && f.images != nullptr && f.textures != nullptr) {
            const auto picture = drawer.sent_picture(f, sent->bytes);
            if (picture && !(picture->done && picture->source == nullptr)) {
                if (pictures == kPrLayoutNodeNone) {
                    PrKitBoxStyle column{};
                    column.direction = PrKitDirection_Column;
                    column.align = PrKitAlign_End;
                    column.gap = look.image_gap;
                    pictures = prKitBox(f.kit, row, {}, column);
                }
                const PrUiKey key = prHashMixKeys(key_of(named[i]), session);
                PrLayoutNode box = kPrLayoutNodeNone;
                if (draw_picture(f, pictures, picture.get(), sent->width_px, sent->height_px, room, look.text.image, key, &box)) {
                    f.remember("sent_picture", box);
                    continue;
                }
            }
        }
        if (!first) rest += '\n';
        rest += said[i];
        first = false;
    }
    if (pictures != kPrLayoutNodeNone && !rest.empty()) {
        f.restyle_box(pictures, [&](PrLayoutBoxStyle& box) { box.margin[PrRectSide_Bottom] = prLayoutLengthPx(look.image_gap); });
    }
    return rest;
}

// ---- Balance --------------------------------------------------------------------------------------------------------

float BalancedWidths::of(Frame& f, ReplyDrawer& drawer, const BubbleLook& look, std::string_view text,
                         float column_width) {
    if (text.empty()) return 0;
    // Inside the bubble at its widest.
    const float inner_cap = (column_width - look.room_inset) * look.max_width_percent / 100 - 2 * look.padding_x;
    if (!(inner_cap > 1)) return 0;
    PrTextFont* font = f.kit->fonts[look.text.bold ? PrKitTextRole_Strong : PrKitTextRole_Body];
    PrTextFont* quote_font = f.kit->fonts[PrKitTextRole_Body];
    if (font == nullptr || quote_font == nullptr || f.shaper == nullptr) return 0;
    std::string key;
    key.reserve(text.size() + 48);
    const auto put = [&](const auto& value) { key.append(reinterpret_cast<const char*>(&value), sizeof value); };
    const auto face = prTextFontStyle(font);
    put(font);
    put(quote_font);
    put(face.size);
    put(face.weight);
    put(inner_cap);
    put(look.padding_x);
    put(look.text.quote.width);
    put(look.text.quote.gap);
    put(look.text.list_column);
    put(look.text.list_gap);
    key.append(text);
    if (const auto found = widths_.find(key); found != widths_.end()) return found->second;
    const float width = measure(f, drawer, look, text, font, quote_font, inner_cap);
    if (widths_.size() >= 512) widths_.clear();
    widths_.emplace(std::move(key), width);
    return width;
}

float BalancedWidths::measure(Frame& f, ReplyDrawer& drawer, const BubbleLook& look, std::string_view source,
                              PrTextFont* font, PrTextFont* quote_font, float inner_cap) {
    if (!layout_) layout_.reset(prTextLayoutCreate());
    // The paragraphs as the bubble draws them: a quote's text in the quote's face after its bar and gap, a list item's
    // after its gutter.
    struct Paragraph { std::string text; PrTextFont* font; float indent; };
    std::vector<Paragraph> paragraphs;
    for (const auto& p : drawer.markdown(source, true)) {
        if (!p.image.empty() || !p.table_rows.empty() || p.code_block) return 0;
        Paragraph out{{}, font, 0};
        bool quoted = false;
        for (const auto& run : p.runs) {
            std::string_view text = run.text;
            if (&run == &p.runs.front() && run.decoration && text.starts_with(kQuoteBar)) {
                quoted = true;
                text.remove_prefix(kQuoteBar.size());
            }
            out.text.append(text);
        }
        if (quoted) {
            out.font = quote_font;
            out.indent += look.text.quote.width + look.text.quote.gap;
        }
        if (p.depth != 0) {
            out.indent += look.text.list_column * static_cast<float>(p.ancestor_columns + p.marker_columns) +
                          static_cast<float>(p.depth) * look.text.list_gap;
        }
        while (!out.text.empty() && (out.text.back() == '\n' || out.text.back() == ' ')) out.text.pop_back();
        if (!out.text.empty()) paragraphs.push_back(std::move(out));
    }
    if (paragraphs.empty()) return 0;
    // Each paragraph is shaped once and broken at each width from that shaping, as a text layout breaks it.
    using Shaping = std::unique_ptr<PrTextShaping, decltype(&prTextShapingDestroy)>;
    std::vector<Shaping> shapings;
    {
        std::unique_ptr<PrTextShapingScratch, decltype(&prTextShapingScratchDestroy)> scratch{
            prTextShapingScratchCreate(), prTextShapingScratchDestroy};
        const PrTextFeatureSetDesc plain{};
        PrTextFeatureSet* features = prTextFeatureSetCreate(&plain);
        for (const auto& p : paragraphs) {
            shapings.emplace_back(prTextShapingCreate(), prTextShapingDestroy);
            PrTextPiece piece{};
            piece.kind = PrTextPieceKind_Text;
            piece.end = static_cast<std::uint32_t>(p.text.size());
            piece.font = p.font;
            piece.features = features;
            PrTextShapingDesc desc{};
            desc.text = view_of(p.text);
            desc.pieces = &piece;
            desc.pieceCount = 1;
            desc.shaper = f.shaper;
            prTextShapingSet(shapings.back().get(), &desc, scratch.get());
            ++shapings_;
        }
        prTextFeatureSetRelease(features);
    }
    // A line: its width from the bubble's text edge, and whether it ends a run of lines (a paragraph's last, or one a
    // line feed ends).
    struct Line { float width; bool last; };
    std::vector<Line> wrapped;
    const auto span = [](std::uint32_t start, std::uint32_t end) {
        PrTextShapingLine line{};
        line.start = start;
        line.end = end;
        return line;
    };
    const auto lines_at = [&](float width) {
        wrapped.clear();
        for (std::size_t n = 0; n < paragraphs.size(); ++n) {
            const auto& p = paragraphs[n];
            const std::string_view text = p.text;
            const auto bytes = static_cast<std::uint32_t>(text.size());
            const float room = width - p.indent;
            for (std::uint32_t first = 0;;) {
                const PrTextShapingLine line = span(first, bytes);
                const std::uint32_t end =
                    prTextShapingBreakLine(shapings[n].get(), view_of(text), &line,
                                           room > 0 ? room : std::numeric_limits<float>::infinity(), nullptr);
                std::uint32_t content = end;
                while (content > first && (text[content - 1] == '\n' || text[content - 1] == ' ')) --content;
                const PrTextShapingLine drawn = span(first, content);
                const bool last = end >= bytes || end == first || text[end - 1] == '\n';
                wrapped.push_back(Line{p.indent + prTextShapingLineWidth(shapings[n].get(), &drawn), last});
                if (end >= bytes || end == first) break;
                first = end;
            }
        }
        return static_cast<std::uint32_t>(wrapped.size());
    };
    // The line count at the widest, and each run's: a run of five lines or more there is a long one, weighed as below.
    const std::uint32_t lines = lines_at(inner_cap);
    std::uint32_t most = 0, run = 0;
    std::vector<bool> long_run;
    for (std::uint32_t i = 0; i < lines; ++i) {
        most = std::max(most, ++run);
        if (wrapped[i].last) {
            long_run.push_back(run > 4);
            run = 0;
        }
    }
    if (most < 2) return 0;
    // The widest word: no width narrower than it is tried.
    float longest = 0;
    for (const auto& p : paragraphs) {
        const std::string_view text = p.text;
        for (std::size_t i = 0; i < text.size();) {
            std::size_t j = i;
            while (j < text.size() && text[j] != ' ' && text[j] != '\n' && text[j] != '\t') ++j;
            if (j > i) {
                PrTextLayoutDesc desc{};
                desc.text = view_of(text.substr(i, j - i));
                desc.font = p.font;
                desc.shaper = f.shaper;
                prTextLayoutSet(layout_.get(), &desc);
                ++shapings_;
                longest = std::max(longest, p.indent + prTextLayoutExtent(layout_.get()).x);
            }
            i = j < text.size() ? j + 1 : j;
        }
    }
    if (longest > inner_cap + 0.5f) return 0;
    // The wraps the text can take, widest first: a wrap changes only when the width drops below its widest line, so each
    // step sets the text half a pixel under it, down to half the cap or a word that would split. Each is costed at its
    // own width over every line of every run that wraps: the room the line leaves as a share of that width, squared, the
    // last line's three times over, since a short tail is what looks worst. The cheapest wins; a tie goes to the wider.
    // Of a long run only the last line weighs in, and only for the part of its room past two fifths of the width, so that
    // a long message is not drawn in to make its lines even; its widths are tried in steps of a hundredth of the span.
    float best = inner_cap, best_tried = inner_cap, best_cost = std::numeric_limits<float>::max();
    float width = inner_cap;
    const float narrowest = std::max(longest - 0.5f, inner_cap / 2);
    const float stride = most > 4 ? (inner_cap - narrowest) / 100 : 0.0f;
    for (int step = 0; step < 128 && width >= narrowest; ++step) {
        const std::uint32_t count = lines_at(width);
        float widest = 0;
        for (const auto& line : wrapped) widest = std::max(widest, line.width);
        if (!(widest > 0)) break;
        float cost = 0;
        for (std::uint32_t i = 0, first = 0, r = 0; i < count; ++i) {
            if (!wrapped[i].last) continue;
            const bool is_long = r < long_run.size() && long_run[r];
            if (i > first) {
                for (std::uint32_t j = is_long ? i : first; j <= i; ++j) {
                    float room = (widest - wrapped[j].width) / widest;
                    if (is_long) room = std::max(0.0f, room - 0.4f);
                    cost += room * room * (j == i ? 3.0f : 1.0f);
                }
            }
            first = i + 1;
            ++r;
        }
        if (cost < best_cost) {
            best_cost = cost;
            best = widest;
            best_tried = width;
        }
        width = std::min(std::min(width, widest) - 0.5f, width - stride);
    }
    // A pixel to spare, so the line the measure fitted fits the layout too, but never past the width the chosen wrap was
    // broken at.
    const float inner = std::min({inner_cap, best_tried, std::ceil(best) + 1.0f});
    return inner >= inner_cap - 0.5f ? 0.0f : inner + 2 * look.padding_x;
}

// ---- The node -------------------------------------------------------------------------------------------------------

bool BubbleElement::read(Reader& r, const JsonValue& node, const std::string& where) {
    next_ = {};
    const auto* look = Reader::field(node, "look");
    if (look == nullptr) return r.fail(where + ".look is missing");
    std::string session;
    if (!next_.look.read(r, *look, where + ".look") || !r.text(node, "text", next_.text, where) ||
        !r.text(node, "session", session, where)) {
        return false;
    }
    const auto [end, bad] = std::from_chars(session.data(), session.data() + session.size(), next_.session);
    if (!session.empty() && (bad != std::errc{} || end != session.data() + session.size())) {
        return r.fail(where + ".session is no session's id");
    }
    const auto* lines = Reader::field(node, "lines");
    if (lines == nullptr) return true;
    const auto* items = lines->as_array();
    if (items == nullptr) return r.fail(where + ".lines is not a list");
    for (std::size_t i = 0; i < items->size(); ++i) {
        const std::string at = where + ".lines[" + std::to_string(i) + "]";
        if ((*items)[i].as_object() == nullptr) return r.fail(at + " is not an object");
        Line line;
        if (!r.text((*items)[i], "text", line.text, at) || !r.choice((*items)[i], "role", kRoles, line.role, at) ||
            !r.color((*items)[i], "ink", line.ink, at)) {
            return false;
        }
        next_.lines.push_back(std::move(line));
    }
    return true;
}

void BubbleElement::declare(Frame& f, PrLayoutNode parent) {
    BubbleHost host = host_;
    if (host.drawer == nullptr) {
        if (!own_drawer_) own_drawer_ = std::make_unique<ReplyDrawer>();
        own_drawer_->begin(f);
        host.drawer = own_drawer_.get();
        host.widths = &own_widths_;
        const PrRect at = f.bounds(parent);
        host.column_width = at.right - at.left >= 1 ? at.right - at.left : f.width;
    }
    const BubbleLook& look = spec_.look;
    const auto row = declare_entry_row(f, parent, look, ui_key());
    f.remember(given_key(), row, spec_.text);
    const bool sent = spec_.session != 0;
    const std::string said =
        sent ? declare_sent_pictures(f, *host.drawer, row, look, spec_.session, spec_.text, host.column_width) : spec_.text;
    if (sent && said.empty() && !spec_.text.empty()) return;
    const float width = look.balanced && (!sent || said == f.facts().sent_message(spec_.session, spec_.text))
        ? host.widths->of(f, *host.drawer, look, said, host.column_width) : 0.0f;
    const auto bubble = declare_bubble(f, row, look, width);
    for (const auto& line : spec_.lines) {
        (void)declare_line(f, bubble, line.text, line.role.value_or(look.role), line.ink ? line.ink : look.ink);
    }
    if (spec_.text.empty()) return;
    ReplyMessage message;
    message.source = said;
    message.column_width = host.column_width;
    if (look.pending && !look.pending->still && look.pending->breath > 0) {
        // The text breathes: a raised cosine from its full light down and back.
        const double wave = 0.5 - 0.5 * std::cos(f.time_s * 6.283185307179586 / look.pending->breath_seconds);
        const double gain = 1 - look.pending->breath * wave;
        ReplyLook dimmed = look.text;
        const auto lit = [gain](float channel) {
            return static_cast<float>(prColorTransferEncodeDouble(
                PrColorTransfer_Srgb, gain * prColorTransferDecodeDouble(PrColorTransfer_Srgb, channel)));
        };
        dimmed.ink = PrColor{lit(dimmed.ink.r), lit(dimmed.ink.g), lit(dimmed.ink.b), dimmed.ink.a};
        host.drawer->draw(f, bubble, dimmed, message, host.sink);
    } else {
        host.drawer->draw(f, bubble, look.text, message, host.sink);
    }
    if (look.pending && look.pending->width > 0) declare_outline(f, bubble);
}

// The dashes snapped to the bubble's own outline, so that no stub is left where it closes (app/window/pending_dash.h).
void BubbleElement::paint_outline(void* context, PrVec2 size, PrDrawList* list) {
    const Outline& o = *static_cast<const Outline*>(context);
    const auto dash = window::pending_dash_pattern(size.x, size.y, o.look.width, o.radius, o.look.dash, o.look.gap, o.step);
    if (!dash.draw) return;
    const float pattern[] = {dash.dash, dash.gap};
    auto stroke = prDrawStrokeDefault();
    stroke.shape.width = dash.width;
    if (dash.dashed) {
        stroke.shape.dashes = pattern;
        stroke.shape.dashCount = 2;
        stroke.shape.dashOffset = dash.dash_offset;
    }
    PrDrawPaint paint{};
    paint.color = prColor16FromColor(o.look.ink);
    paint.stroke = &stroke;
    prDrawListCornerRect(list, prCornerRectRound({dash.inset, dash.inset, size.x - dash.inset, size.y - dash.inset}, dash.radius),
                         paint);
}

void BubbleElement::declare_outline(Frame& f, PrLayoutNode bubble) {
    const auto& look = *spec_.look.pending;
    outline_.look = look;
    outline_.radius = spec_.look.radius;
    outline_.step = look.still || !(look.seconds > 0)
        ? 0u : static_cast<unsigned>(64 * std::fmod(f.time_s, static_cast<double>(look.seconds)) / look.seconds);
    BoxStyles s;
    s.box.position = PrLayoutPosition_Absolute;
    s.box.inset[PrRectSide_Left] = s.box.inset[PrRectSide_Top] = prLayoutLengthPx(0);
    s.box.width = s.box.height = prLayoutLengthPercent(100);
    auto record = prLayoutStyleDefault();
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &s.box);
    auto hit = prLayoutColorStyleDefault();
    hit.pointerEvents = PrLayoutPointerEvents_None;
    record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &hit);
    const auto border = prLayoutTreeFrameReplaced(f.tree, bubble, 0, prLayoutStyleIntern(f.tree, &record));
    PrLayoutContent content{};
    content.kind = PrLayoutContentKind_Painter;
    content.painter.context = &outline_;
    content.painter.paint = &BubbleElement::paint_outline;
    // What the drawing depends on besides the bubble's size.
    const auto mix = [](std::uint64_t h, float v) { return prHashMixKeys(h, std::hash<float>{}(v)); };
    std::uint64_t revision = prHashMixKeys(outline_.step + 1, std::hash<float>{}(look.width));
    for (const float v : {outline_.radius, look.dash, look.gap, look.ink.r, look.ink.g, look.ink.b, look.ink.a}) revision = mix(revision, v);
    content.revision = revision;
    prLayoutTreeFrameSetContent(f.tree, border, &content);
}

std::unique_ptr<Element> make_bubble() { return std::make_unique<BubbleElement>(); }

}  // namespace nexus::app::window_prax
