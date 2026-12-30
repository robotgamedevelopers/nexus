#include "reply.h"

#include "place.h"
#include "reply_draw.h"
#include "reply_orphan.h"

#include "pr/color_space.h"
#include "pr/kit_image.h"
#include "pr/ui.h"
#include "pr/unicode_grapheme.h"

#include <cmath>
#include <utility>

namespace nexus::app::window_prax {

namespace {

// What the pictures a transcript keeps may hold, bytes (v1: ReplyImages::kMaxHeldBytes).
constexpr std::size_t kHeldImageBytes = 64 * 1024 * 1024;
// How many paragraphs' breaks and tables' columns are kept before they are forgotten and made again.
constexpr std::size_t kKeptBreaks = 4096;

template <typename F>
void text_leaves(PrLayoutTree* tree, PrLayoutNode root, const F& each) {
    if (prLayoutNodeKind(tree, root) == PrLayoutNodeKind_Text) {
        each(root);
        return;
    }
    for (auto c = prLayoutNodeFirstChild(tree, root); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(tree, c)) {
        text_leaves(tree, c, each);
    }
}

PrColor linear_gain(PrColor color, double gain) {
    const auto lit = [&](float channel) {
        return static_cast<float>(prColorTransferEncodeDouble(
            PrColorTransfer_Srgb, gain * prColorTransferDecodeDouble(PrColorTransfer_Srgb, channel)));
    };
    return {lit(color.r), lit(color.g), lit(color.b), color.a};
}

std::string image_key(std::uint64_t session, const std::string& path) { return std::to_string(session) + ':' + path; }

PrLayoutStyleIndex style_of(PrLayoutTree* tree, const PrLayoutBoxStyle& box) {
    auto style = prLayoutStyleDefault();
    style.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(tree, &box);
    return prLayoutStyleIntern(tree, &style);
}

// The refusal's words: its own, whole; or a code with any detail's, whose key ends in a space; or the code's; or those of
// any other (scripts/views/reply_images.star reply_image_refusal_text, the same rule).
std::string refusal_words(const ReplyLook::Image& look, const std::string& refusal, const std::string& path) {
    const auto space = refusal.find(' ');
    const std::string code = refusal.substr(0, space);
    const std::string detail = space == std::string::npos ? std::string() : refusal.substr(space + 1);
    const auto x = detail.find('x');
    auto found = look.refusals.find(refusal);
    if (found == look.refusals.end() && !detail.empty()) found = look.refusals.find(code + " ");
    if (found == look.refusals.end()) found = look.refusals.find(code);
    if (found == look.refusals.end()) found = look.refusals.find("");
    return found == look.refusals.end() ? refusal
                                        : fill_words(found->second, {{"path", path}, {"detail", detail},
                                                                  {"width", std::string_view(detail).substr(0, x)},
                                                                  {"height", x == std::string::npos ? std::string_view()
                                                                                 : std::string_view(detail).substr(x + 1)}});
}

}  // namespace

std::string fill_words(std::string_view pattern,
                       std::initializer_list<std::pair<std::string_view, std::string_view>> fields) {
    std::string out;
    for (std::size_t at = 0; at < pattern.size();) {
        if (pattern[at] == '{') {
            const auto end = pattern.find('}', at + 1);
            bool found = false;
            for (const auto& [name, value] : fields) {
                if (end != pattern.npos && pattern.substr(at + 1, end - at - 1) == name) {
                    out += value;
                    at = end + 1;
                    found = true;
                    break;
                }
            }
            if (found) continue;
        }
        out += pattern[at++];
    }
    return out;
}

// ---- Text -----------------------------------------------------------------------------------------------------------

PrLayoutNode ReplyDrawer::Draw::label(PrLayoutNode parent, std::string_view text, PrKitTextStyle style) {
    return prKitLabel(f.kit, parent, PrKitLabel{.key = 0, .text = view_of(text)}, style);
}

PrLayoutNode ReplyDrawer::Draw::span(PrLayoutNode parent, PrKitTextRole role, PrKitWrap wrap) {
    auto style = text_style(role);
    style.wrap = wrap;
    return prKitText(f.kit, parent, {}, style);
}

void ReplyDrawer::Draw::ink(PrLayoutNode node, PrColor color, bool inline_box) {
    f.restyle(node, [&](PrLayoutStyle& record) {
        if (inline_box) record.groups[PrLayoutGroup_Box] = prLayoutStyleDefault().groups[PrLayoutGroup_Box];
        auto colors = prLayoutColorStyleRecord(f.tree, record.groups[PrLayoutGroup_Color]);
        colors.color = prColor16FromColor(m.gain == 1 ? color : linear_gain(color, m.gain));
        record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &colors);
    });
}

void ReplyDrawer::Draw::make_inline(PrLayoutNode node) {
    f.restyle(node, [](PrLayoutStyle& record) {
        record.groups[PrLayoutGroup_Box] = prLayoutStyleDefault().groups[PrLayoutGroup_Box];
    });
}

void ReplyDrawer::Draw::line_break(PrLayoutNode paragraph) {
    const auto style = prLayoutStyleDefault();
    prLayoutTreeFrameLineBreak(f.tree, paragraph, 0, prLayoutStyleIntern(f.tree, &style));
}

// Inline code: the mono face a little larger than its role, at its own line height, padded at its sides and on a round
// fill. The span is of the Mono role.
void ReplyDrawer::Draw::inline_code(PrLayoutNode node) {
    float size = 0;
    restyle_font(f, node, [&](PrLayoutFontStyle& font) {
        if (font.font == nullptr) return;
        const auto face = prTextFontStyle(font.font);
        size = face.size + look.code.size_offset;
        font.font = d.face(f, font.font, true, size, face.weight, false);
        font.lineHeight = prLayoutLineHeightPx(size * look.code.line_height);
    });
    if (size == 0) return;
    f.restyle_box(node, [&](PrLayoutBoxStyle& box) { set_padding(box, 0, look.code.padding, 0, look.code.padding); });
    if (!look.code.chip) return;
    f.restyle_decoration(node, [&](PrLayoutDecorationStyle& decoration) {
        decoration.background = prColor16FromColor(look.code.fill);
        set_radius(decoration, look.code.radius);
    });
}

void ReplyDrawer::Draw::quote_pitch(PrLayoutNode node) {
    restyle_font(f, node, [&](PrLayoutFontStyle& font) {
        if (font.font != nullptr) font.lineHeight = prLayoutLineHeightPx(look.quote.line_height);
    });
}

// v1: src/view.cpp glyphLight :3227.
void ReplyDrawer::Draw::light(PrLayoutNode leaf, std::size_t start, PrColor color) {
    const auto end = start + prLayoutNodeText(f.tree, leaf).size;
    const double peak = std::clamp(prUiDisplay(f.ui).headroom, 1.0f, look.glyph.peak);
    if (peak <= 1 || look.glyph.seconds <= 0 || prUiUserPreferences(f.ui).reducedMotion) return;
    std::vector<PrLayoutHighlight> highlights;
    for (const auto& range : m.trail->ranges) {
        if (range.start >= end || range.end <= start) continue;
        const double t = std::clamp(1 - (f.time_s - range.birth) / look.glyph.seconds, 0.0, 1.0);
        if (t == 0) continue;
        const double gain = std::round(128 * (1 + (peak - 1) * t * t)) / 128;
        PrLayoutHighlight h{};
        h.start = static_cast<std::uint32_t>(std::max(range.start, start) - start);
        h.end = static_cast<std::uint32_t>(std::min(range.end, end) - start);
        h.color = prColor16FromColor(linear_gain(color, gain));
        highlights.push_back(h);
        d.lit_until_ = std::max(d.lit_until_, range.birth + look.glyph.seconds);
    }
    if (highlights.empty()) return;
    const std::size_t n = highlights.size();
    highlights.resize(n + prLayoutNodeHighlights(f.tree, leaf, nullptr, 0));
    if (highlights.size() > n) {
        prLayoutNodeHighlights(f.tree, leaf, highlights.data() + n, static_cast<std::uint32_t>(highlights.size() - n));
    }
    // A leaf kept from the last frame may still hold that frame's light: only a selection's marks stay.
    highlights.erase(std::remove_if(highlights.begin() + static_cast<std::ptrdiff_t>(n), highlights.end(),
                                    [](const auto& h) { return h.background.a == 0 && h.underline.a == 0; }),
                     highlights.end());
    prLayoutTreeFrameSetHighlights(f.tree, leaf, highlights.data(), static_cast<std::uint32_t>(highlights.size()));
}

void ReplyDrawer::Draw::light_all(PrLayoutNode node, std::size_t start) {
    if (m.trail == nullptr) return;
    text_leaves(f.tree, node, [&](PrLayoutNode leaf) {
        light(leaf, start, own_ink);
        start += prLayoutNodeText(f.tree, leaf).size;
    });
}

void ReplyDrawer::Draw::link(PrLayoutNode leaf, const std::string& url) {
    d.links_.push_back({leaf, url});
    sink.link(leaf, url);
}

// ---- Widths ---------------------------------------------------------------------------------------------------------

float ReplyDrawer::Draw::room() const { return (m.column_width - look.column_inset) * look.width_percent / 100; }

// The measure narrows a long line; it never widens a reply past its share of the column.
float ReplyDrawer::Draw::measure(float indent) const {
    return std::min(look.measure, std::max(1.0f, room() - indent));
}

// From a message's left edge to a paragraph's text: a list item's indent and gutter, a quote's bar and gap.
float ReplyDrawer::Draw::indent_of(const ChatParagraph& p, bool quoted) const {
    float indent = quoted ? look.quote.width + look.quote.gap : 0;
    if (p.depth) {
        indent += look.list_column * static_cast<float>(p.ancestor_columns + p.marker_columns) +
                  look.list_gap * static_cast<float>(p.depth);
    }
    return indent;
}

void ReplyDrawer::Draw::place_measure(PrLayoutNode text, float indent) {
    const float width = measure(indent);
    PrKitPlace place{};
    place.width = place.minWidth = place.maxWidth = prKitPx(width);
    place.flex = PrKitFlex_Fixed;
    prKitPlace(f.kit, text, place);
}

PrTextFont* ReplyDrawer::Draw::run_font(PrKitTextRole role, bool inline_code, bool emphasized) {
    PrTextFont* font = f.kit->fonts[role];
    if (font == nullptr) return nullptr;
    const auto face = prTextFontStyle(font);
    if (inline_code) return d.face(f, font, true, face.size + look.code.size_offset, face.weight, false);
    if (emphasized) return d.face(f, font, false, face.size, f.kit->theme.types[PrKitTextRole_Strong].weight, true);
    return font;
}

PrTextFont* ReplyDrawer::face(Frame& f, const PrTextFont* like, bool mono, float size, float weight, bool italic) {
    auto style = prTextFontStyle(like);
    style.size = size;
    style.weight = weight;
    style.slope = static_cast<PrFontSlope>(italic ? PrFontSlope_Italic : PrFontSlope_Normal);
    for (const auto& held : faces_) {
        const auto have = prTextFontStyle(held.font.get());
        if (held.mono == mono && have.size == style.size && have.weight == style.weight && have.slope == style.slope) {
            return held.font.get();
        }
    }
    PrTextFontDesc desc{};
    desc.set = f.kit->theme.fonts;
    desc.families = mono ? &f.kit->theme.mono : &f.kit->theme.ui;
    desc.familyCount = 1;
    desc.style = style;
    desc.locale = prTextFontLocale(like);
    faces_.push_back(Face{mono, std::unique_ptr<PrTextFont, FontFree>(prTextFontCreate(&desc))});
    return faces_.back().font.get();
}

float ReplyDrawer::shaped(Frame& f, std::string_view text, PrTextFont* font) {
    if (text.empty()) return 0;
    if (f.shaper == nullptr || font == nullptr) {
        return static_cast<float>(text.size()) * f.kit->theme.types[PrKitTextRole_Body].size * 0.6f;
    }
    if (!measure_) measure_.reset(prTextLayoutCreate());
    PrTextLayoutDesc desc{};
    desc.text = view_of(text);
    desc.font = font;
    desc.shaper = f.shaper;
    prTextLayoutSet(measure_.get(), &desc);
    ++shapings_;
    return prTextLayoutExtent(measure_.get()).x;
}

// The byte to break `drawn` at so its last line is not one short word alone (reply_orphan.h), wrapped at `width` with
// each piece in its own face; npos keeps the greedy wrap. Each piece is shaped once, on one line with a letter after it,
// and a stretch of it measures as the distance between the carets at its ends (v1: src/view.cpp orphanBreak :4580).
std::size_t ReplyDrawer::Draw::orphan_break(std::string_view drawn, const std::vector<Piece>& pieces, float width) {
    if (!(width >= 1) || drawn.empty() || pieces.empty()) return std::string_view::npos;
    std::string key;
    key.reserve(drawn.size() + sizeof width + pieces.size() * (2 * sizeof(std::size_t) + sizeof(void*) + 8));
    const auto put = [&](const auto& value) { key.append(reinterpret_cast<const char*>(&value), sizeof value); };
    put(width);
    put(pieces.size());
    for (const auto& piece : pieces) {
        put(piece.begin);
        put(piece.end);
        put(piece.font);
        put(piece.inset);
    }
    key.append(drawn);
    if (const auto found = d.breaks_.find(key); found != d.breaks_.end()) return found->second;

    struct Carets {
        std::unique_ptr<PrTextLayout, LayoutFree> layout;
        std::string text;
        bool made = false;
    };
    std::vector<Carets> carets(pieces.size());
    const auto between = [&](Carets& c, std::string_view text, PrTextFont* font, std::size_t from,
                             std::size_t to) -> std::optional<float> {
        if (!c.made) {
            c.made = true;
            if (f.shaper != nullptr && font != nullptr && !text.empty()) {
                c.text.assign(text);
                c.text += 'x';
                c.layout.reset(prTextLayoutCreate());
                PrTextLayoutDesc desc{};
                desc.text = view_of(c.text);
                desc.font = font;
                desc.shaper = f.shaper;
                prTextLayoutSet(c.layout.get(), &desc);
                ++d.shapings_;
                if (prTextLayoutLineCount(c.layout.get()) != 1) c.layout.reset();
            }
        }
        if (!c.layout || from > to || to >= c.text.size()) return std::nullopt;
        const auto inside = [&](std::size_t at) { return (static_cast<unsigned char>(c.text[at]) & 0xC0) == 0x80; };
        if (inside(from) || inside(to)) return std::nullopt;
        const float left = prTextLayoutCaret(c.layout.get(), static_cast<std::uint32_t>(from)).x;
        const float right = prTextLayoutCaret(c.layout.get(), static_cast<std::uint32_t>(to)).x;
        if (!(right >= left)) return std::nullopt;   // the carets run right to left
        return right - left;
    };
    // A layout's extent leaves out the white space that ends its text, which a piece the line goes on past takes on it:
    // then its width is measured with a letter after it, less the letter.
    const auto alone = [&](std::string_view text, PrTextFont* font, bool goes_on) {
        if (!goes_on || text.empty() || (text.back() != ' ' && text.back() != '\t')) return d.shaped(f, text, font);
        return d.shaped(f, std::string(text) + 'x', font) - d.shaped(f, "x", font);
    };
    const std::size_t at = reply_orphan_break(drawn, width, [&](std::string_view slice) {
        const std::size_t from = static_cast<std::size_t>(slice.data() - drawn.data());
        const std::size_t to = from + slice.size();
        float advance = 0;
        for (std::size_t p = 0; p < pieces.size(); ++p) {
            const auto& piece = pieces[p];
            if (piece.end <= from || piece.begin >= to) continue;
            const std::size_t a = std::max(piece.begin, from), b = std::min(piece.end, to);
            const auto measured = between(carets[p], drawn.substr(piece.begin, piece.end - piece.begin), piece.font,
                                          a - piece.begin, b - piece.begin);
            advance += (measured ? *measured : alone(drawn.substr(a, b - a), piece.font, b < to)) + piece.inset;
        }
        return advance;
    });
    if (d.breaks_.size() >= kKeptBreaks) d.breaks_.clear();
    d.breaks_.emplace(std::move(key), at);
    return at;
}

// ---- The first line's seat ------------------------------------------------------------------------------------------

// The band above a line's text: a line box keeps half of (line height - ascent - descent) above the face's content area,
// floored to a target pixel, which is where the layout puts that area (v1: firstLineClearance).
float ReplyDrawer::Draw::first_line_clearance(PrKitTextRole role, float line_height) const {
    float ratio = prLayoutTreeTargetPixelRatio(f.tree);
    if (!(ratio > 0)) ratio = 1;
    PrTextFont* font = f.kit->fonts[role];
    const float size = font != nullptr ? prTextFontStyle(font).size : f.kit->theme.types[role].size;
    float ascent = size * 0.8f, descent = size * 0.2f;
    if (font != nullptr) {
        if (const auto first = prTextFontFirst(font); first != kPrTextMatchNone) {
            const PrFontMetrics metrics = prFontMetrics(prTextFontMatchedFont(font, first));
            ascent = metrics.ascent * size;
            descent = metrics.descent * size;
        }
    }
    const auto snapped = [&](float v) {
        return prLayoutUnitFromPxFloorDouble(std::round(double(v) * double(ratio)) / double(ratio));
    };
    const PrLayoutUnit content = snapped(ascent) + snapped(descent);
    const PrLayoutUnit height = prLayoutUnitFromPx(line_height);
    if (height.raw <= content.raw) return 0;
    PrLayoutUnit half{(height.raw - content.raw) / 2};
    const float units = static_cast<float>(kPrLayoutUnitsPerPx) / ratio;
    const std::int32_t step = units == std::floor(units) && units >= 1 ? static_cast<std::int32_t>(units) : 0;
    if (step != 0) {
        std::int32_t below = half.raw % step;
        if (below < 0) below += step;
        half.raw -= below;
    } else {
        half = prLayoutUnitFromPxFloorDouble(std::floor(prLayoutUnitToPxDouble(half) * double(ratio)) / double(ratio));
    }
    return half.raw > 0 ? prLayoutUnitToPx(half) : 0;
}

void ReplyDrawer::Draw::seat_by(PrLayoutNode block, float band) {
    if (band > 0) f.restyle_box(block, [&](PrLayoutBoxStyle& box) { box.margin[PrRectSide_Top] = px(-band); });
}

// A quote's line pitch replaces the body's strut; any other first line is the taller of its own face and the strut the
// paragraph is set on (v1: seatReply).
void ReplyDrawer::Draw::seat(PrLayoutNode block, const ChatMarkdown& paragraphs) {
    if (paragraphs.empty() || !paragraphs.front().image.empty() || !paragraphs.front().table_rows.empty()) return;
    const auto& runs = paragraphs.front().runs;
    if (runs.empty()) return;
    if (runs.front().text.starts_with(kQuoteMark)) {
        seat_by(block, first_line_clearance(PrKitTextRole_Body, look.quote.line_height));
        return;
    }
    PrKitTextRole role = PrKitTextRole_Body;
    for (const auto& run : runs) {
        if (run.decoration || run.text.empty()) continue;
        role = run.role;
        break;
    }
    const auto& types = f.kit->theme.types;
    seat_by(block, std::max(first_line_clearance(role, types[role].lineHeight),
                            first_line_clearance(PrKitTextRole_Body, types[PrKitTextRole_Body].lineHeight)));
}

// ---- Blocks ---------------------------------------------------------------------------------------------------------

// Blocks one under another, `gap` apart, a label a paragraph, so that as a reply grows only its last is set again
// (v1: Part::Paragraphs).
PrLayoutNode ReplyDrawer::Draw::column(PrLayoutNode parent, float gap) {
    auto style = prLayoutStyleDefault();
    auto box = prLayoutBoxStyleDefault();
    box.display = PrLayoutDisplay_Flex;
    box.minWidth = px(0);
    style.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &box);
    auto flex = prLayoutFlexStyleDefault();
    flex.direction = PrLayoutFlexDirection_Column;
    flex.rowGap = px(gap);
    flex.shrink = 0;
    style.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, &flex);
    return prUiElement(f.ui, parent, 0, prLayoutStyleIntern(f.tree, &style), 0);
}

// A quote: a row of a thin bar and the quoted paragraphs beside it, the bar as tall as they are. It stands
// look.quote.margin from what is above and below it, not a paragraph's whole blank line, and look.quote.edge from the
// message's own top or bottom edge. Returns the box its paragraphs go in.
PrLayoutNode ReplyDrawer::Draw::quote_bar(PrLayoutNode parent, bool above, bool below) {
    const auto& q = look.quote;
    PrKitBoxStyle style{};
    style.direction = PrKitDirection_Row;
    style.align = PrKitAlign_Stretch;
    style.gap = q.gap;
    const auto row = prKitBox(f.kit, parent, {}, style);
    PrKitBoxStyle bar_style{};
    bar_style.place.width = prKitPx(q.width);
    bar_style.place.flex = PrKitFlex_Fixed;
    const auto bar = prKitBox(f.kit, row, {}, bar_style);
    f.restyle_decoration(bar, [&](PrLayoutDecorationStyle& decoration) {
        decoration.background = prColor16FromColor(q.bar);
        set_radius(decoration, q.width / 2);
    });
    const float back = std::min(0.0f, q.margin - look.paragraph_gap);
    const float top = above ? back : q.edge, bottom = below ? back : q.edge;
    if (top != 0 || bottom != 0) {
        f.restyle_box(row, [&](PrLayoutBoxStyle& box) {
            if (top != 0) box.margin[PrRectSide_Top] = px(top);
            if (bottom != 0) box.margin[PrRectSide_Bottom] = px(bottom);
        });
    }
    if (!q.open.empty()) {
        const auto mark = span(row, PrKitTextRole_Heading, PrKitWrap_Auto);
        ink(mark, look.quote.bar, true);
        prLayoutTreeFrameText(f.tree, mark, 0, view_of(q.open));
        PrKitPlace place{};
        place.flex = PrKitFlex_Fixed;
        place.align = PrKitAlign_Start;
        prKitPlace(f.kit, mark, place);
    }
    PrKitBoxStyle inside{};
    inside.gap = look.item_gap;
    inside.place.minWidth = prKitPx(0);
    inside.place.flex = PrKitFlex_Fill;
    return prKitBox(f.kit, row, {}, inside);
}

// A message with no Markdown in it is one label. An AI's wraps at the measure, broken before its last line's orphan, its
// first line seated on the top edge.
void ReplyDrawer::Draw::plain(PrLayoutNode parent) {
    const auto role = look.bold ? PrKitTextRole_Strong : PrKitTextRole_Body;
    const std::string_view text = m.source;
    std::size_t at = std::string_view::npos;
    if (look.prose && !m.growing) {
        at = orphan_break(text, {Piece{0, text.size(), f.kit->fonts[role]}}, measure(0));
    }
    PrLayoutNode node = kPrLayoutNodeNone;
    if (at == std::string_view::npos) {
        node = label(parent, text, text_style(role));
    } else {
        // Two inline halves. Byte `at` starts the second, so the space before it stays on the first.
        node = span(parent, role, PrKitWrap_Wrap);
        const auto half = [&](std::string_view part_text) {
            if (part_text.empty()) return;
            const auto s = span(node, role, PrKitWrap_Wrap);
            ink(s, own_ink, true);
            prLayoutTreeFrameText(f.tree, s, 0, view_of(part_text));
        };
        half(text.substr(0, at));
        line_break(node);
        half(text.substr(at));
    }
    if (look.prose) place_measure(node, 0);
    light_all(node, 0);
    ink(node, own_ink, false);
    if (look.prose) {
        seat_by(node, first_line_clearance(PrKitTextRole_Body, f.kit->theme.types[PrKitTextRole_Body].lineHeight));
    }
    select(node);
}

// The runs of one paragraph into `text`: of a piece, the bytes [from, to) of its drawn runs. `source_at` is where in the
// message's source the next run is looked for, for its light.
void ReplyDrawer::Draw::paragraph_text(PrLayoutNode text, const ChatParagraph& p, bool quoted, bool last,
                                       std::size_t from, std::size_t to, std::size_t& source_at) {
    const bool sliced = from > 0 || to != std::string_view::npos;
    // A code block cut between pieces ends this one at the line feed before the cut, which the next piece's first line
    // stands below.
    if (to != std::string_view::npos && p.code_block) {
        std::size_t at = 0;
        for (const auto& run : p.runs) {
            if (to > at && to <= at + run.text.size()) {
                if (run.text[to - at - 1] == '\n') --to;
                break;
            }
            at += run.text.size();
        }
    }
    // A run's text as drawn, of the piece's part; `at` moves past the run.
    const auto clipped = [&](const ChatRun& run, std::size_t& at) {
        std::string_view content = run.text;
        if (quoted && &run == &p.runs.front() && content.starts_with(kQuoteMark)) content.remove_prefix(kQuoteMark.size());
        const std::size_t start = at;
        at += content.size();
        if (!sliced) return content;
        const std::size_t a = std::max(start, from), b = std::min(at, to);
        return a < b ? content.substr(a - start, b - a) : std::string_view{};
    };
    const auto role_of = [&](const ChatRun& run) {
        return static_cast<PrKitTextRole>(quoted ? PrKitTextRole_Body :
                                          look.bold && run.role == PrKitTextRole_Body ? PrKitTextRole_Strong : run.role);
    };
    // Strong emphasis is bold italic; emphasis in a bold message keeps its weight.
    const auto emphasized = [&](const ChatRun& run) {
        return !quoted && (run.emphasized || (look.bold && run.role == PrKitTextRole_BodyItalic));
    };

    std::size_t orphan_at = std::string_view::npos;
    if (look.prose && !p.code_block && !(m.growing && last) && to == std::string_view::npos) {
        std::string drawn;
        std::vector<Piece> pieces;
        std::size_t at = 0;
        for (const auto& run : p.runs) {
            const auto content = clipped(run, at);
            if (content.empty()) continue;
            const std::size_t begin = drawn.size();
            drawn.append(content);
            const bool code = run.inline_code && !quoted;
            pieces.push_back(Piece{begin, drawn.size(), run_font(role_of(run), code, emphasized(run)),
                                   code ? 2 * look.code.padding : 0.0f});
        }
        orphan_at = orphan_break(drawn, pieces, measure(indent_of(p, quoted)));
    }

    std::size_t drawn_at = 0, run_at = 0;
    bool line_start = true;   // a code block's next run starts a line; a piece is cut at a line feed
    for (const auto& run : p.runs) {
        const auto content = clipped(run, run_at);
        if (content.empty()) continue;
        const auto emit = [&](std::string_view piece, bool kept = false) {
            if (piece.empty()) return;
            const auto node = span(text, role_of(run), static_cast<PrKitWrap>(kept ? PrKitWrap_Nowrap : PrKitWrap_Wrap));
            const PrColor own = run.inline_code ? look.code_ink.value_or(own_ink) : own_ink;
            const PrColor color = run.href.empty() ? own : look.link_ink.value_or(own_ink);
            ink(node, color, true);
            if (quoted) {
                f.set_ink(node, look.quote.ink);
                quote_pitch(node);
            } else if (run.inline_code) {
                inline_code(node);
            } else if (emphasized(run)) {
                restyle_font(f, node, [&](PrLayoutFontStyle& font) {
                    if (font.font == nullptr) return;
                    font.font = d.face(f, font.font, false, prTextFontStyle(font.font).size,
                                       f.kit->theme.types[PrKitTextRole_Strong].weight, true);
                });
            }
            const auto leaf = prLayoutTreeFrameText(f.tree, node, 0, view_of(piece));
            if (m.trail != nullptr) {
                if (const auto offset = m.source.find(piece, source_at); offset != m.source.npos) {
                    if (!quoted) light(leaf, offset, color);
                    source_at = offset + piece.size();
                }
            }
            if (!run.href.empty()) link(leaf, run.href);
        };
        // A code block's lines, each line's indent its own span that does not wrap: a line too long for the width wraps
        // inside its code, never after its indent, which would leave a line of spaces alone and the code at the left
        // edge. Lines with no indent stay in one span with the lines round them.
        const auto code_lines = [&](std::string_view piece) {
            std::string_view pending = piece.substr(0, 0);
            while (!piece.empty()) {
                if (line_start) {
                    const auto indent = std::min(piece.find_first_not_of(" \t"), piece.size());
                    const auto feed = piece.find('\n');
                    if (indent > 0 && !(feed != std::string_view::npos && feed < indent)) {
                        emit(pending);
                        emit(piece.substr(0, indent), true);
                        piece.remove_prefix(indent);
                        pending = piece.substr(0, 0);
                    }
                }
                const auto feed = piece.find('\n');
                const auto line = feed == std::string_view::npos ? piece.size() : feed + 1;
                pending = std::string_view(pending.empty() ? piece.data() : pending.data(), pending.size() + line);
                piece.remove_prefix(line);
                line_start = feed != std::string_view::npos;
            }
            emit(pending);
        };
        const std::size_t start = drawn_at;
        if (p.code_block) {
            code_lines(content);
            line_start = content.ends_with('\n');
        } else if (orphan_at != std::string_view::npos && orphan_at >= start && orphan_at < start + content.size()) {
            emit(content.substr(0, orphan_at - start));
            line_break(text);
            emit(content.substr(orphan_at - start));
        } else {
            emit(content);
        }
        drawn_at += content.size();
    }
    // A code line too long for the width goes on under a hanging indent, so its next line reads as its own.
    if (p.code_block) {
        restyle_font(f, text, [&](PrLayoutFontStyle& font) {
            font.textIndent = px(look.code.hanging);
            font.textIndentFlags = PrLayoutTextIndentFlag_Hanging | PrLayoutTextIndentFlag_EachLine;
        });
    }
}

// v1: src/view.cpp message :4826.
void ReplyDrawer::Draw::run(PrLayoutNode parent) {
    if (const auto tagged = look.message_inks.find(m.source); tagged != look.message_inks.end()) own_ink = tagged->second;
    if (!look.markdown && m.blocks == nullptr) {
        plain(parent);
        return;
    }
    const ChatMarkdown& parsed = m.blocks != nullptr ? *m.blocks : d.parses_.get(m.source, look.keep_breaks);
    const auto as_text = look.headings_as_text ? chat_as_prompt(parsed) : std::nullopt;
    const ChatMarkdown& paragraphs = as_text ? *as_text : parsed;
    if (paragraphs.size() == 1) {
        const auto& only = paragraphs.front();
        if (only.runs.size() == 1 && only.runs.front().href.empty() && only.depth == 0 &&
            only.runs.front().role == PrKitTextRole_Body && only.runs.front().text == m.source) {
            plain(parent);
            return;
        }
    }
    const bool report = m.blocks != nullptr;
    const auto prose = column(parent, report ? m.blocks_gap : look.paragraph_gap);

    // The parser puts the bar before each quoted paragraph. If the source holds literal bars too, those are told from the
    // parser's by a parse in which they are another character.
    std::vector<bool> quotes(paragraphs.size() + 1, false);
    if (!report && m.source.find('>') != m.source.npos) {
        const ChatMarkdown* marked = &paragraphs;
        if (m.source.find(kQuoteMark) != m.source.npos) {
            std::string literals(m.source);
            for (auto i = literals.find(kQuoteMark); i != literals.npos; i = literals.find(kQuoteMark, i + 1)) {
                literals.replace(i, kQuoteMark.size(), "\xE2\x94\x83 ");
            }
            // Kept as the other parse is (it stays where it was in the cache, behind this one).
            const auto& told = d.parses_.get(literals, look.keep_breaks);
            if (told.size() == paragraphs.size()) marked = &told;
        }
        for (std::size_t i = 0; i < paragraphs.size(); ++i) quotes[i] = drawn_quote((*marked)[i]);
    }

    PrLayoutNode quote = kPrLayoutNodeNone, list = kPrLayoutNodeNone;
    std::size_t source_at = 0, images = 0;
    // A piece's paragraphs; the images and the blocks before them are counted as the whole reply counts them.
    std::size_t first = 0, end = paragraphs.size();
    if (m.piece != nullptr) {
        first = std::min<std::size_t>(m.piece->from.paragraph, paragraphs.size());
        end = std::min<std::size_t>(paragraphs.size(), std::size_t(m.piece->to.paragraph) + (m.piece->to.at > 0 ? 1 : 0));
        for (std::size_t i = 0; i < first; ++i) {
            if (paragraphs[i].image.empty()) ++part;
            else if (look.images) ++images;
        }
    }
    // A block's distance from the one above it: the column puts a paragraph's blank line between every two; after a
    // heading, and from a paragraph into the list it leads into, the block takes back what is past its own gap. None for
    // a list's next item, which is in the list already there.
    const auto space_above = [&](std::size_t i, PrLayoutNode block) {
        if (report || i == first || block == kPrLayoutNodeNone || quotes[i] || quotes[i - 1]) return;
        const auto kind = chat_gap_above(paragraphs, i);
        const float gap = kind == ChatGap::AfterHeading ? look.heading_gap :
                          kind == ChatGap::LeadIn ? look.lead_gap : look.paragraph_gap;
        if (gap >= look.paragraph_gap) return;
        f.restyle_box(block, [&](PrLayoutBoxStyle& box) { box.margin[PrRectSide_Top] = px(gap - look.paragraph_gap); });
    };
    const auto body = text_style(look.bold ? PrKitTextRole_Strong : PrKitTextRole_Body);
    for (std::size_t i = first; i < end; ++i) {
        const auto& p = paragraphs[i];
        const std::size_t from = m.piece != nullptr && i == m.piece->from.paragraph ? m.piece->from.at : 0;
        const std::size_t to = m.piece != nullptr && i == m.piece->to.paragraph && m.piece->to.at > 0
                                   ? std::size_t(m.piece->to.at) : std::string_view::npos;
        if (!p.image.empty()) {
            list = quote = kPrLayoutNodeNone;
            if (look.images) {
                image(prose, p, images++);
            } else {
                const auto node = label(prose, p.alt.empty() ? "(" + p.image + ")" :
                                                   fill_words(look.image.named, {{"alt", p.alt}, {"path", p.image}}), body);
                ink(node, own_ink, false);
                select(node);
            }
            continue;
        }
        const bool quoted = quotes[i];
        if (quoted != (quote != kPrLayoutNodeNone)) {
            list = quote = kPrLayoutNodeNone;
            if (quoted) {
                std::size_t next = i + 1;
                while (quotes[next]) ++next;
                quote = quote_bar(prose, i > 0, next < paragraphs.size());
            }
        }
        const auto container = quoted ? quote : prose;
        if (!p.table_rows.empty()) {
            list = kPrLayoutNodeNone;
            if (const auto node = table(container, p, from, to); node != kPrLayoutNodeNone) {
                select(node);
                space_above(i, node);
            }
            continue;
        }
        PrLayoutNode block = kPrLayoutNodeNone;
        auto row = container;
        if (p.depth) {
            if (list == kPrLayoutNodeNone) {
                PrKitBoxStyle items{};
                items.gap = look.item_gap;
                block = list = prKitBox(f.kit, container, {}, items);
            }
            PrKitBoxStyle item{};
            item.direction = PrKitDirection_Row;
            item.align = PrKitAlign_Start;
            item.padding.left = look.list_column * static_cast<float>(p.ancestor_columns) +
                                look.list_gap * static_cast<float>(p.depth - 1);
            row = prKitBox(f.kit, list, {}, item);
            const auto marker = label(row, p.marker, body);
            if (m.trail != nullptr) light_all(marker, 0);
            ink(marker, own_ink, false);
            PrKitPlace gutter{};
            gutter.width = prKitPx(look.list_column * static_cast<float>(p.marker_columns) + look.list_gap);
            gutter.flex = PrKitFlex_Fixed;
            prKitPlace(f.kit, marker, gutter);
        } else {
            list = kPrLayoutNodeNone;
        }
        const auto text = prKitText(f.kit, row, {}, body);
        if (row == container) block = text;
        if (quoted) quote_pitch(text);
        paragraph_text(text, p, quoted, i + 1 == paragraphs.size(), from, to, source_at);
        if (quoted && !quotes[i + 1] && !look.quote.close.empty()) {
            const auto mark = span(text, PrKitTextRole_Heading, PrKitWrap_Auto);
            ink(mark, look.quote.bar, true);
            prLayoutTreeFrameText(f.tree, mark, 0, view_of(look.quote.close));
        }
        // A code block keeps the reply's whole width: its lines are not wrapped by the prose's measure.
        if (look.prose && !p.code_block) {
            place_measure(text, indent_of(p, quoted));
        } else if (p.depth) {
            PrKitPlace place{};
            place.minWidth = prKitPx(0);
            place.flex = PrKitFlex_Fill;
            prKitPlace(f.kit, text, place);
        }
        // A list item's marker and the space after it are the gutter's: a double-click, a drag and a copy leave them out.
        select(text);
        // The piece above ends with the space it was cut after, or, code, without its line feed (paragraph_text).
        if (from > 0) sink.goes_on(text, p.code_block ? "\n" : "");
        space_above(i, block);
    }
    if (look.prose && !report && (m.piece == nullptr || m.piece->index == 0)) seat(prose, paragraphs);
}

// ---- Images ---------------------------------------------------------------------------------------------------------

void ReplyDrawer::Draw::place_line(PrLayoutNode parent, const std::string& text, PrColor color) {
    auto style = text_style(PrKitTextRole_BodySmall);
    style.wrap = PrKitWrap_Wrap;
    const auto node = label(parent, text, style);
    ink(node, color, false);
    sink.paragraph(node, std::nullopt);
}

// The picture the server sent, or one line that says what it waits for or why it is not shown; never nothing
// (v1: src/view.cpp replyImage :3282).
void ReplyDrawer::Draw::image(PrLayoutNode parent, const ChatParagraph& p, std::size_t index) {
    const auto& at = look.image;
    if (index >= at.most) {
        if (index == at.most) place_line(parent, fill_words(at.more, {{"count", std::to_string(at.most)}}), at.notice_ink);
        return;
    }
    const std::string named = p.alt.empty() ? p.image : fill_words(at.named, {{"alt", p.alt}, {"path", p.image}});
    if (m.session == 0) {
        place_line(parent, fill_words(at.no_session, {{"image", named}}), at.notice_ink);
        return;
    }
    const auto facts = f.facts().reply_image(m.session, p.image, p.alt);
    using State = engine::ReplyImageHeld::State;
    if (facts.state == State::Asking || (facts.state == State::Shown && (facts.data == nullptr || facts.height_px == 0))) {
        d.asking_ = true;
        place_line(parent, fill_words(at.waiting, {{"image", named}}), at.waiting_ink);
        return;
    }
    if (facts.state == State::Refused) {
        place_line(parent, fill_words(at.not_shown, {{"image", named}, {"reason", refusal_words(at, facts.refusal, p.image)}}),
                   at.notice_ink);
        return;
    }
    auto& held = d.images_[image_key(m.session, p.image)];
    held.drawn = f.serial;
    if (!held.bytes || held.version != facts.version) {
        held.version = facts.version;
        held.bytes = std::make_shared<const std::string>(reinterpret_cast<const char*>(facts.data), facts.size);
        held.picture.reset();
    }
    if (!held.picture) held.picture = d.loads_.want(held.bytes, f.images, f.textures);
    d.loads_.poll();   // a load that ended at once (a test's runner)
    // The place in the key: the same image named twice shows twice, as v1.0.80 shows it. v1 keyed both alike; here two
    // boxes under one key drew neither picture.
    PrLayoutNode box = kPrLayoutNodeNone;
    if (!draw_picture(f, parent, held.picture.get(), facts.width_px, facts.height_px, room(), at,
                      prHashMixKeys(prHashMixKeys(key_of(p.image), m.session), index), &box)) {
        const auto why = fill_words(at.undecodable, {{"status", held.picture ? held.picture->error : std::string()}});
        place_line(parent, fill_words(at.not_shown, {{"image", named}, {"reason", why}}), at.notice_ink);
        return;
    }
    if (box == kPrLayoutNodeNone) return;
    const auto marks = sink.image(box, ReplyImageDrawn{p.image, p.alt, held.bytes, facts.width_px, facts.height_px});
    if (!marks.selected && marks.flash <= 0) return;
    // The marks stand on the image's frame, which holds them; nothing outside it changes and nothing moves.
    f.restyle_box(box, [](PrLayoutBoxStyle& style) { style.position = PrLayoutPosition_Relative; });
    const auto mark = [&](std::string_view name, PrColor color) {
        auto style = prLayoutBoxStyleDefault();
        style.position = PrLayoutPosition_Absolute;
        for (auto& inset : style.inset) inset = px(0);
        const auto node = prUiElement(f.ui, box, key_of(name), style_of(f.tree, style), 0);
        f.restyle_decoration(node, [&](PrLayoutDecorationStyle& decoration) {
            decoration.background = prColor16FromColor(color);
        });
    };
    if (marks.selected) mark("image-selected", at.selected);
    if (marks.flash > 0) {
        PrColor flash = at.flash;
        flash.a *= std::min(marks.flash, 1.0f);
        mark("image-copy-flash", flash);
    }
}

bool draw_picture(Frame& f, PrLayoutNode parent, const PictureLoads::Picture* picture, std::uint32_t width_px,
                  std::uint32_t height_px, float room, const ReplyLook::Image& look, PrUiKey key, PrLayoutNode* box) {
    if (picture == nullptr || (picture->done && picture->source == nullptr) || width_px == 0 || height_px == 0) return false;
    const float ratio = std::max(1.0f, prUiDisplay(f.ui).pixelRatio);
    const float across = static_cast<float>(width_px), down = static_cast<float>(height_px);
    float w = std::min(across / ratio, std::max(room, 1.0f));
    float h = w * down / across;
    if (h > look.max_height) {
        h = look.max_height;
        w = h * across / down;
    }
    w = std::max(w, 1.0f);
    h = std::max(h, 1.0f);
    PrKitBoxStyle frame{};
    frame.overflow = PrKitOverflow_Clip;
    frame.place.width = prKitPx(w);
    frame.place.height = prKitPx(h);
    frame.place.maxWidth = prKitPercent(100);
    frame.place.flex = PrKitFlex_Fixed;
    const auto node = prKitBox(f.kit, parent, PrKitBox{.key = key, .disabled = false}, frame);
    f.restyle_decoration(node, [&](PrLayoutDecorationStyle& decoration) {
        set_radius(decoration, std::min(look.radius, std::min(w, h) * look.corner_share));
    });
    if (!picture->done) return true;
    if (box != nullptr) *box = node;
    PrKitImageStyle style{};
    style.fit = PrKitImageFit_Contain;
    style.alignX = PrKitAlign_Start;
    style.place.width = prKitPercent(100);
    style.place.height = prKitPercent(100);
    style.place.flex = PrKitFlex_Fixed;
    prKitImage(f.kit, node, PrKitImage{.key = prHashMixKeys(key, 1), .image = picture->source}, style);
    return true;
}

PictureLoads::Handle ReplyDrawer::sent_picture(Frame& f, const std::shared_ptr<const std::string>& bytes) {
    auto& held = sent_[bytes.get()];
    if (!held.picture) held = {bytes, loads_.want(bytes, f.images, f.textures)};
    loads_.poll();
    return held.picture;
}

// ---- The drawer -----------------------------------------------------------------------------------------------------

ReplyDrawer::ReplyDrawer() = default;
ReplyDrawer::~ReplyDrawer() = default;

void ReplyDrawer::begin(Frame& f) {
    // A sent image's picture is kept as long as the window keeps the image: this and the picture alone have its bytes then.
    std::erase_if(sent_, [](const auto& held) { return held.second.bytes.use_count() <= 2; });
    links_.clear();
    asking_ = false;
    loads_.poll();
    if (theme_ != f.theme) {
        // Other fonts: what was measured in the last ones, and the faces made like them, are not these.
        theme_ = f.theme;
        faces_.clear();
        breaks_.clear();
        whole_words_.clear();
        sizings_.clear();
    }
    if (serial_ == f.serial) return;
    const std::uint64_t last = std::exchange(serial_, f.serial);
    std::size_t held = 0;
    for (const auto& [key, image] : images_) held += image.bytes ? image.bytes->size() : 0;
    while (held > kHeldImageBytes) {
        auto oldest = images_.end();
        for (auto it = images_.begin(); it != images_.end(); ++it) {
            if (it->second.drawn < last && (oldest == images_.end() || it->second.drawn < oldest->second.drawn)) oldest = it;
        }
        if (oldest == images_.end()) break;
        held -= oldest->second.bytes ? oldest->second.bytes->size() : 0;
        images_.erase(oldest);
    }
}

PrLayoutNode ReplyDrawer::box(Frame& f, PrLayoutNode parent, const ReplyLook& look, PrUiKey key) {
    auto style = prLayoutBoxStyleDefault();
    style.display = PrLayoutDisplay_FlowRoot;
    style.width = prLayoutLengthPercent(look.width_percent);
    return prUiElement(f.ui, parent, key, style_of(f.tree, style), 0);
}

void ReplyDrawer::draw(Frame& f, PrLayoutNode parent, const ReplyLook& look, const ReplyMessage& message, ReplySink* sink) {
    ReplySink nobody;
    Draw{*this, f, look, message, sink != nullptr ? *sink : nobody}.run(parent);
}

// v1: src/view.cpp piecesOf :2918.
std::vector<ReplySpan> ReplyDrawer::pieces(std::string_view source, const ReplyLook& look) {
    std::vector<ReplySpan> spans(1);
    if (source.size() <= kReplyPieceEntryBytes || !look.markdown) return spans;
    const ChatMarkdown& paragraphs = parses_.get(source, look.keep_breaks);
    if (paragraphs.size() == 1 && paragraphs.front().runs.size() == 1 && paragraphs.front().table_rows.empty() &&
        paragraphs.front().runs.front().text == source) {
        return spans;
    }
    std::uint32_t bytes = 0;   // in the piece being made
    const auto cut = [&](ReplyCut at, ReplyJoin join) {
        spans.back().piece.to = at;
        spans.back().chars = bytes;
        spans.emplace_back();
        spans.back().piece.from = at;
        spans.back().join = join;
        bytes = 0;
    };
    const auto bytes_of = [](const ChatParagraph& p) {
        std::size_t n = p.marker.size();
        for (const auto& run : p.runs) n += run.text.size();
        for (const auto& row : p.table_rows) {
            for (const auto& cell : row) {
                for (const auto& run : cell.runs) n += run.text.size();
            }
        }
        return static_cast<std::uint32_t>(n);
    };
    // Never under a heading or between a paragraph and the list it leads into: the whole reply sets those closer than a
    // paragraph's gap, which a piece's gap is.
    const auto breakable = [&](std::size_t p) {
        const auto& a = paragraphs[p - 1];
        const auto& b = paragraphs[p];
        return a.image.empty() && b.image.empty() && !drawn_quote(a) && !drawn_quote(b) &&
               chat_gap_above(paragraphs, p) == ChatGap::Paragraph;
    };
    for (std::size_t p = 0; p < paragraphs.size(); ++p) {
        const auto& paragraph = paragraphs[p];
        const auto here = static_cast<std::uint32_t>(p);
        const std::uint32_t size = bytes_of(paragraph);
        if (p > 0 && bytes > 0 && bytes + size > kReplyPieceBytes && breakable(p)) {
            cut({here, 0}, paragraph.depth && paragraphs[p - 1].depth ? ReplyJoin::ListItem : ReplyJoin::Paragraph);
        }
        ++spans.back().lines;
        if (size <= kReplyPieceBytes || !paragraph.image.empty() || drawn_quote(paragraph) ||
            (paragraph.depth && paragraph.table_rows.empty())) {
            bytes += size;
            continue;
        }
        if (!paragraph.table_rows.empty()) {
            // Between rows, the header row in the first piece.
            for (std::size_t r = 0; r < paragraph.table_rows.size(); ++r) {
                std::uint32_t row = 0;
                for (const auto& cell : paragraph.table_rows[r]) {
                    for (const auto& run : cell.runs) row += static_cast<std::uint32_t>(run.text.size());
                }
                if (r > 1 && bytes + row > kReplyPieceBytes) cut({here, static_cast<std::uint32_t>(r)}, ReplyJoin::Flush);
                bytes += row;
                ++spans.back().lines;
            }
            continue;
        }
        // A code block after a line feed; prose after a space, in a run that is plain text (no code, no link).
        std::uint32_t at = 0;
        for (const auto& run : paragraph.runs) {
            const bool plain = paragraph.code_block || (!run.inline_code && run.href.empty());
            for (std::size_t c = 0; c < run.text.size(); ++c) {
                ++bytes;
                const char ch = run.text[c];
                if (paragraph.code_block && ch == '\n') ++spans.back().lines;
                const bool edge = paragraph.code_block ? ch == '\n' : ch == ' ';
                const auto after = at + static_cast<std::uint32_t>(c) + 1;
                // Not the paragraph's last byte, so no piece is empty.
                if (plain && edge && bytes >= kReplyPieceBytes && after < size) cut({here, after}, ReplyJoin::Flush);
            }
            at += static_cast<std::uint32_t>(run.text.size());
        }
    }
    spans.back().chars = bytes;
    for (std::size_t n = 0; n < spans.size(); ++n) {
        spans[n].piece.index = static_cast<std::uint32_t>(n);
        spans[n].piece.count = static_cast<std::uint32_t>(spans.size());
    }
    return spans;
}

// The link whose text is the topmost thing at `point`: the empty space after a wrapped link is the paragraph's.
std::string ReplyDrawer::link_at(Frame& f, PrVec2 point) const {
    if (links_.empty()) return {};
    const PrLayoutNode top = f.topmost(point);
    for (const auto& link : links_) {
        if (link.leaf == top) return link.url;
    }
    return {};
}

void ReplyDrawer::event(Frame& f, const PrAppEvent& e, bool selected, float slop) {
    if (e.kind == PrAppEventKind_PointerCancel) pressed_link_.clear();
    if (e.kind == PrAppEventKind_PointerDown) {
        // The second press of a double-click quotes: it opens nothing. A third is a press again (v1: chat_selection.cpp).
        pressed_link_ = e.pointer.button == 0 && e.pointer.clicks != 2 ? link_at(f, e.pointer.position) : std::string();
        pressed_at_ = e.pointer.position;
        return;
    }
    if (pressed_link_.empty() || (e.kind != PrAppEventKind_PointerMove && e.kind != PrAppEventKind_PointerUp)) return;
    if (std::abs(e.pointer.position.x - pressed_at_.x) > slop || std::abs(e.pointer.position.y - pressed_at_.y) > slop) {
        pressed_link_.clear();
        return;
    }
    if (e.kind != PrAppEventKind_PointerUp || e.pointer.button != 0) return;
    const std::string url = std::exchange(pressed_link_, {});
    if (!selected && link_at(f, e.pointer.position) == url) {
        f.emit("{\"kind\":\"link\",\"url\":" + jl::json_escape(url) + "}");
    }
}

bool ReplyDrawer::wants_frame(double now_s) const { return asking_ || loads_.loading() || now_s < lit_until_; }

// ---- The light of text that just came -------------------------------------------------------------------------------

void light_new_text(Frame& f, const ReplyLook::Glyph& look, GlyphTrail& trail, std::string_view text, std::size_t start,
                    std::size_t end) {
    if (start >= end || look.peak <= 1 || prUiDisplay(f.ui).headroom <= 1 || prUiUserPreferences(f.ui).reducedMotion) return;
    // Bounded for a large paste or packet, whole characters kept.
    const std::size_t stride = (end - start + 15) / 16;
    for (std::size_t at = start; at < end;) {
        const std::size_t first = at;
        do {
            at = prUnicodeGraphemeNext(view_of(text), at);
        } while (at < end && at - first < stride);
        const double age = std::min<double>(look.stagger, static_cast<double>(first - start) * look.spacing);
        trail.ranges.push_back({first, at, f.time_s + age});
    }
}

void expire_light(const ReplyLook::Glyph& look, GlyphTrail& trail, double now_s) {
    std::erase_if(trail.ranges, [&](const auto& range) { return now_s - range.birth >= look.seconds; });
}

// ---- The `reply` node -----------------------------------------------------------------------------------------------

namespace {

// The reply alone is its own sink: each part of it can be asked for by "<key>/<part>", an image by "<key>/image", a link
// by "<key>/<url>", and what was shaped and parsed so far by "<key>/shapings".
class Reply final : public Element, private ReplySink {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        std::string session;
        std::optional<bool> growing, pieces;
        std::optional<float> slop;
        const auto* look = Reader::field(node, "look");
        if (look == nullptr) return r.fail(where + " has no look");
        if (!r.text(node, "text", next_.text, where) || !r.text(node, "session", session, where) ||
            !r.flag(node, "growing", growing, where) || !r.flag(node, "pieces", pieces, where) || !r.length(node, "link_slop", slop, where) ||
            !next_.place.read(r, node, where) || !next_.look.read(r, *look, where + ".look")) {
            return false;
        }
        for (const char c : session) {
            if (c < '0' || c > '9' || session.size() > 19) return r.fail(where + ".session is not a session's number");
            next_.session = next_.session * 10 + static_cast<std::uint64_t>(c - '0');
        }
        next_.growing = growing.value_or(false);
        next_.pieces = pieces.value_or(false);
        next_.slop = slop.value_or(0.0f);
        return true;
    }

    void commit() override { spec_ = std::move(next_); }

    void declare(Frame& f, PrLayoutNode parent) override {
        parts_.clear();
        drawer_.begin(f);
        PrKitBoxStyle style{};
        style.align = PrKitAlign_Start;
        style.place = spec_.place.kit;
        node_ = prKitBox(f.kit, parent, PrKitBox{.key = ui_key(), .disabled = false}, style);
        f.remember(given_key(), node_, spec_.text);
        ReplyMessage message;
        message.source = spec_.text;
        if (spec_.growing) message.source = message.source.substr(0, chat_shown_while_growing(message.source));
        message.session = spec_.session;
        message.growing = spec_.growing;
        message.column_width = width_ > 0 ? width_ : f.width;
        const auto under = [&](PrLayoutNode at) { return spec_.look.prose ? drawer_.box(f, at, spec_.look) : at; };
        if (!spec_.pieces) {
            drawer_.draw(f, under(node_), spec_.look, message, this);
            return;
        }
        for (const auto& span : drawer_.pieces(message.source, spec_.look)) {
            PrKitBoxStyle item{};
            item.place.margin.top = span.join == ReplyJoin::Paragraph ? spec_.look.paragraph_gap :
                                    span.join == ReplyJoin::ListItem ? spec_.look.item_gap : 0.0f;
            item.place.width = prKitPercent(100);
            message.piece = &span.piece;
            drawer_.draw(f, under(prKitBox(f.kit, node_, {}, item)), spec_.look, message, this);
        }
    }

    void laid_out(Frame& f) override {
        // The parts' words are read once they are laid out: until then a node may still hold the last tree's children.
        for (const auto& [name, node] : parts_) {
            std::string shown;
            text_leaves(f.tree, node, [&](PrLayoutNode leaf) {
                const auto text = prLayoutNodeText(f.tree, leaf);
                shown.append(text.data, text.size);
            });
            f.remember(given_key() + "/" + name, node, std::move(shown));
        }
        f.remember(given_key().empty() ? std::string() : given_key() + "/shapings", node_,
                   std::to_string(drawer_.shapings()) + " shaped, " + std::to_string(drawer_.parses()) + " parsed");
        const PrRect r = f.bounds(node_);
        const float width = r.right - r.left;
        if (width < 1 || width == width_) return;
        width_ = width;
        f.again();   // its text wraps by the width it came to have
    }

    bool event(Frame& f, const PrAppEvent& e) override {
        drawer_.event(f, e, false, spec_.slop);
        return false;
    }

    bool wants_frame(double now_s) const override { return drawer_.wants_frame(now_s); }

private:
    void remember(PrLayoutNode node, std::string name) {
        if (!given_key().empty()) parts_.emplace_back(std::move(name), node);
    }
    void paragraph(PrLayoutNode node, std::optional<std::size_t> part) override {
        remember(node, part ? std::to_string(*part) : "image");
    }
    void link(PrLayoutNode leaf, const std::string& url) override { remember(leaf, url); }
    ImageMarks image(PrLayoutNode box, const ReplyImageDrawn&) override {
        remember(box, "image");
        return {};
    }

    struct Spec {
        std::string text;
        std::uint64_t session = 0;
        bool growing = false, pieces = false;
        float slop = 0.0f;
        PlaceSpec place;
        ReplyLook look;
    };
    Spec spec_, next_;
    ReplyDrawer drawer_;
    std::vector<std::pair<std::string, PrLayoutNode>> parts_;   // the last round's
    PrLayoutNode node_ = kPrLayoutNodeNone;
    float width_ = 0.0f;
};

}  // namespace

std::unique_ptr<Element> make_reply() { return std::make_unique<Reply>(); }

}  // namespace nexus::app::window_prax
