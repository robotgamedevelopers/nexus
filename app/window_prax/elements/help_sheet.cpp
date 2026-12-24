#include "help_sheet.h"

#include "help_plan.h"

#include "pr/color_space.h"
#include "pr/kit_text.h"
#include "pr/layout_query.h"
#include "pr/text_font.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <functional>
#include <utility>

namespace nexus::app::window_prax {

namespace {

// "oklch(L C H)", L from 0 to 1 (or a percentage), C from 0, H in degrees; or "#rrggbb" (v1 readHelpColor).
bool read_ink(std::string_view text, PrColor& out) {
    if (!text.empty() && text.front() == '#') {
        const auto color = parse_color(text);
        if (color) out = *color;
        return color.has_value();
    }
    constexpr std::string_view open = "oklch(";
    if (text.substr(0, open.size()) != open || text.back() != ')') return false;
    text = text.substr(open.size(), text.size() - open.size() - 1);
    double in[3] = {};
    std::size_t words = 0;
    while (true) {
        const auto start = text.find_first_not_of(' ');
        if (start == text.npos) break;
        text.remove_prefix(start);
        const auto end = std::min(text.find(' '), text.size());
        std::string_view word = text.substr(0, end);
        text.remove_prefix(end);
        const bool percent = word.back() == '%';
        if (percent) word.remove_suffix(1);
        float v = 0;
        const auto r = std::from_chars(word.data(), word.data() + word.size(), v);
        if (words == 3 || r.ec != std::errc{} || r.ptr != word.data() + word.size() || !std::isfinite(v)) return false;
        in[words++] = static_cast<double>(percent ? v / 100 : v);
    }
    if (words != 3 || in[0] < 0 || in[0] > 1 || in[1] < 0 || in[1] > 0.5) return false;
    double rgb[3] = {};
    prColorConvert(PrColorSpace_Oklch, PrColorSpace_Srgb, in, rgb);
    const auto channel = [](double v) { return static_cast<float>(std::clamp(v, 0.0, 1.0)); };
    out = PrColor{channel(rgb[0]), channel(rgb[1]), channel(rgb[2]), 1.0f};
    return true;
}

bool read_strings(Reader& r, const JsonValue& node, const char* name, std::vector<std::string>& out, const std::string& at) {
    const auto* value = Reader::field(node, name);
    if (value == nullptr) return true;
    const auto* list = value->as_array();
    if (list == nullptr) return r.fail(at + "." + name + " is not a list");
    for (const auto& one : *list) {
        const auto* s = one.as_string();
        if (s == nullptr) return r.fail(at + "." + name + " holds something other than text");
        out.push_back(*s);
    }
    return true;
}

// Each object of the list `name`, given to `one`.
template <typename One>
bool each(Reader& r, const JsonValue& node, const char* name, const std::string& at, One&& one) {
    const auto* value = Reader::field(node, name);
    const auto* list = value != nullptr ? value->as_array() : nullptr;
    if (list == nullptr) return r.fail(at + "." + name + " is not a list");
    for (std::size_t i = 0; i < list->size(); ++i) {
        const std::string where = at + "." + name + "[" + std::to_string(i) + "]";
        if ((*list)[i].as_object() == nullptr) return r.fail(where + " is not an object");
        if (!one((*list)[i], where)) return false;
    }
    return true;
}

bool read_layout(Reader& r, const JsonValue& node, HelpLayoutStyle& s, const std::string& at) {
    // The ranges v1 refused a value outside of (src/help_sheet.cpp readHelpSheet).
    const struct { const char* name; float* value; double min, max; } numbers[] = {
        {"reference_width", &s.referenceWidth, 200, 20000}, {"reference_height", &s.referenceHeight, 200, 20000},
        {"min_scale", &s.minScale, 0.25, 4}, {"max_scale", &s.maxScale, 0.25, 4},
        {"title_size", &s.titleSize, 4, 400}, {"intro_size", &s.introSize, 4, 400},
        {"section_size", &s.sectionSize, 4, 400}, {"heading_size", &s.headingSize, 4, 400},
        {"key_size", &s.keySize, 4, 400}, {"text_size", &s.textSize, 4, 400},
        {"title_weight", &s.titleWeight, 100, 1000}, {"section_weight", &s.sectionWeight, 100, 1000},
        {"heading_weight", &s.headingWeight, 100, 1000}, {"key_weight", &s.keyWeight, 100, 1000},
        {"text_weight", &s.textWeight, 100, 1000}, {"line_height", &s.lineHeight, 1, 3},
        {"row_gap", &s.rowGap, 0, 10}, {"heading_gap", &s.headingGap, 0, 10}, {"group_gap", &s.groupGap, 0, 20},
        {"section_gap", &s.sectionGap, 0, 20}, {"intro_gap", &s.introGap, 0, 20}, {"margin", &s.margin, 0, 20},
        {"column_gap", &s.columnGap, 0, 20}, {"key_gap", &s.keyGap, 0, 20}, {"max_columns", &s.maxColumns, 1, 8},
        {"pill_padding_x", &s.pillPaddingX, 0, 4}, {"pill_padding_y", &s.pillPaddingY, 0, 4},
        {"pill_radius", &s.pillRadius, 0, 4}, {"pill_gap", &s.pillGap, 0, 4},
    };
    for (const auto& n : numbers) {
        std::optional<float> value;
        if (!r.number(node, n.name, n.min, n.max, value, at)) return false;
        if (!value) return r.fail(at + " has no " + n.name);
        *n.value = *value;
    }
    return s.minScale <= s.maxScale ? true : r.fail(at + ".min_scale must not be above max_scale");
}

bool read_colors(Reader& r, const JsonValue& node, HelpColors& c, const std::string& at) {
    const struct { const char* name; PrColor* value; } colors[] = {
        {"background", &c.background}, {"title", &c.title}, {"intro", &c.intro}, {"section", &c.section},
        {"heading", &c.heading}, {"key", &c.key}, {"key_fill", &c.keyFill}, {"text", &c.text}, {"rule", &c.rule},
    };
    for (const auto& color : colors) {
        const auto* value = Reader::field(node, color.name);
        const auto* text = value != nullptr ? value->as_string() : nullptr;
        if (text == nullptr || !read_ink(*text, *color.value)) {
            return r.fail(at + "." + color.name + " must be \"oklch(L C H)\" or \"#rrggbb\"");
        }
    }
    return true;
}

bool read_sheet(Reader& r, const JsonValue& node, HelpSheet& out, const std::string& at) {
    if (!r.text(node, "title", out.title, at) || !r.text(node, "intro", out.intro, at)) return false;
    if (const auto* close = Reader::field(node, "close")) {
        if (!read_strings(r, *close, "keys", out.closeKeys, at + ".close") ||
            !r.text(*close, "text", out.closeText, at + ".close")) {
            return false;
        }
    }
    const auto* layout = Reader::field(node, "layout");
    const auto* colors = Reader::field(node, "colors");
    if (layout == nullptr || colors == nullptr) return r.fail(at + " needs a layout and colors");
    return read_layout(r, *layout, out.layout, at + ".layout") && read_colors(r, *colors, out.colors, at + ".colors") &&
           each(r, node, "sections", at, [&](const JsonValue& s, const std::string& in) {
               auto& section = out.sections.emplace_back();
               return r.text(s, "title", section.title, in) &&
                      each(r, s, "groups", in, [&](const JsonValue& g, const std::string& of) {
                          auto& group = section.groups.emplace_back();
                          return r.text(g, "title", group.title, of) &&
                                 each(r, g, "rows", of, [&](const JsonValue& line, const std::string& here) {
                                     auto& row = group.rows.emplace_back();
                                     return read_strings(r, line, "keys", row.keys, here) &&
                                            r.text(line, "text", row.text, here);
                                 });
                      });
           });
}

class HelpSheetElement final : public Element {
public:
    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        next_scale_.reset();
        if (given_key().empty()) return r.fail(where + " has no key");
        const auto* sheet = Reader::field(node, "sheet");
        if (sheet == nullptr) return r.fail(where + " has no sheet");
        next_radius_.reset();
        return r.number(node, "scale", 0.1, 10, next_scale_, where) && r.length(node, "radius", next_radius_, where) && read_sheet(r, *sheet, next_, where + ".sheet");
    }

    void commit() override {
        sheet_ = std::move(next_);
        scale_ = next_scale_.value_or(1.0f);
        radius_ = next_radius_.value_or(0.0f);
        planned_ = {};
    }

    void declare(Frame& f, PrLayoutNode parent) override {
        plan_for(f);
        const auto& s = sheet_.layout;
        const auto& c = sheet_.colors;
        const float em = plan_.type.em;
        const float wide = std::max(1.0f, std::min(plan_.width + 2 * plan_.margin, f.width - 2 * plan_.margin));
        scroller_ = box(f, parent, part("scroller"), [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle& d) {
            d.background = prColor16FromColor(c.background);
            for (auto& corner : d.radii) corner = prLayoutLengthPx(radius_);
            b.width = prLayoutLengthPx(wide);
            b.maxHeight = prLayoutLengthPx(std::max(1.0f, f.height - 2 * plan_.margin));
            b.overflowX = PrLayoutOverflow_Hidden;
            b.overflowY = PrLayoutOverflow_Scroll;
            b.scrollbarWidth = PrLayoutScrollbarWidth_None;
            flex.direction = PrLayoutFlexDirection_Column;
            flex.shrink = 1;
        });
        f.remember(given_key(), scroller_);
        const PrLayoutNode content = box(f, scroller_, 0, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            b.width = prLayoutLengthPx(wide);
            for (auto& side : b.padding) side = prLayoutLengthPx(plan_.margin);
            flex.direction = PrLayoutFlexDirection_Column;
            flex.shrink = 0;
        });
        const PrLayoutNode header = box(f, content, 0, [&](PrLayoutBoxStyle&, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            flex.direction = PrLayoutFlexDirection_Row;
            flex.alignItems = PrLayoutAlignment_Center;
            flex.justifyContent = PrLayoutAlignment_SpaceBetween;
            flex.columnGap = prLayoutLengthPx(plan_.columnGap);
        });
        f.remember(given_key() + "/title", label(f, header, sheet_.title, plan_.type.title, s.titleWeight, c.title, true),
                   sheet_.title);
        if (!sheet_.closeKeys.empty() || !sheet_.closeText.empty()) {
            const PrLayoutNode close = box(f, header, 0, [&](PrLayoutBoxStyle&, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
                flex.direction = PrLayoutFlexDirection_Row;
                flex.alignItems = PrLayoutAlignment_Center;
                flex.columnGap = prLayoutLengthPx(s.pillGap * em * 1.5f);
                flex.shrink = 0;
            });
            for (const auto& name : sheet_.closeKeys) key(f, close, name);
            (void)label(f, close, sheet_.closeText, plan_.type.text, s.textWeight, c.text, false);
        }
        const PrLayoutNode intro = label(f, content, sheet_.intro, plan_.type.intro, s.textWeight, c.intro, true);
        f.restyle_box(intro, [&](PrLayoutBoxStyle& b) { b.margin[PrRectSide_Bottom] = prLayoutLengthPx(s.introGap * em); });
        const PrLayoutNode sections = box(f, content, 0, [&](PrLayoutBoxStyle&, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            flex.direction = plan_.stacked ? PrLayoutFlexDirection_Column : PrLayoutFlexDirection_Row;
            flex.alignItems = PrLayoutAlignment_FlexStart;
            flex.columnGap = prLayoutLengthPx(plan_.columnGap);
            flex.rowGap = prLayoutLengthPx(2 * s.groupGap * em);
        });
        for (std::size_t i = 0; i < sheet_.sections.size(); ++i) section(f, sections, i);
    }

    engine::KeyHolder key_part() const override { return engine::KeyHolder::Card; }
    bool keys_open(const Frame&) const override { return true; }

    bool event(Frame& f, const PrAppEvent& e) override {
        const float line = plan_.type.line(std::max(plan_.type.text, plan_.type.key), sheet_.layout) +
                           sheet_.layout.rowGap * plan_.type.em;
        if (e.kind == PrAppEventKind_Scroll) {
            scroll(f, prAppEventScrollPixels(&e, line).y);
            return true;
        }
        if (e.kind != PrAppEventKind_KeyDown) return false;
        const auto held = PrAppModifierFlags(e.modifiers & ~PrAppModifierFlag_CapsLock);
        const auto pressed = e.keyboard.key;
#if defined(__APPLE__)
        const bool command = held == PrAppModifierFlag_Super;
#else
        const bool command = held == PrAppModifierFlag_Alt;     // v1 src/style.h kCommand: the key left of the space bar
#endif
        const bool plain = held == 0;
        const float page = page_of(f, line);
        if (plain && pressed == PrAppKey_Up) scroll(f, -line);
        else if (plain && pressed == PrAppKey_Down) scroll(f, line);
        else if (plain && pressed == PrAppKey_PageUp) scroll(f, -page);
        else if (plain && (pressed == PrAppKey_PageDown || pressed == PrAppKey(' '))) scroll(f, page);
        else if (held == PrAppModifierFlag_Shift && pressed == PrAppKey(' ')) scroll(f, -page);
        else if ((plain && pressed == PrAppKey_Home) || (command && pressed == PrAppKey_Up)) scroll(f, 0, -1);
        else if ((plain && pressed == PrAppKey_End) || (command && pressed == PrAppKey_Down)) scroll(f, 0, 1);
        else return false;
        return true;
    }

private:
    struct FontRelease { void operator()(PrTextFont* font) const { prTextFontRelease(font); } };
    struct LayoutRelease { void operator()(PrTextLayout* layout) const { prTextLayoutDestroy(layout); } };
    struct Planned {
        float width = -1, height = -1;
        std::uint64_t theme = 0;
        bool operator==(const Planned& o) const { return width == o.width && height == o.height && theme == o.theme; }
    };

    PrUiKey part(std::string_view name) const { return prHashString(view_of(name), ui_key()); }

    // The kit's body font at `size` px and `weight`, made once and kept while the theme stays.
    PrTextFont* font(Frame& f, float size, float weight) {
        if (font_theme_ != f.theme) {
            fonts_.clear();
            font_theme_ = f.theme;
        }
        const std::pair<int, int> at{static_cast<int>(std::lround(size * 16)), static_cast<int>(std::lround(weight))};
        auto found = fonts_.find(at);
        if (found == fonts_.end()) {
            const PrTextFont* base = f.kit->fonts[PrKitTextRole_Body];
            PrFontStyle face = prTextFontStyle(base);
            face.size = static_cast<float>(at.first) / 16;
            face.weight = static_cast<float>(at.second);
            PrTextFontDesc desc{};
            desc.set = f.kit->theme.fonts;
            desc.families = &f.kit->theme.ui;
            desc.familyCount = 1;
            desc.style = face;
            desc.locale = prTextFontLocale(base);
            found = fonts_.emplace(at, std::unique_ptr<PrTextFont, FontRelease>(prTextFontCreate(&desc))).first;
        }
        return found->second.get();
    }

    float width_of(Frame& f, std::string_view text, float size, float weight) {
        if (f.shaper == nullptr) return static_cast<float>(text.size()) * size * 0.6f;
        if (!measure_) measure_.reset(prTextLayoutCreate());
        PrTextLayoutDesc desc{};
        desc.text = view_of(text);
        desc.font = font(f, size, weight);
        desc.shaper = f.shaper;
        prTextLayoutSet(measure_.get(), &desc);
        return std::ceil(prTextLayoutExtent(measure_.get()).x);
    }

    // The plan for this window's size, measured again only when the size, the fonts or the sheet changed. While it is
    // taller than the window the type shrinks to fit, never below min_scale of the reference type; past that it scrolls.
    void plan_for(Frame& f) {
        const Planned now{f.width, f.height, f.theme};
        if (planned_ == now) return;
        const auto& s = sheet_.layout;
        const PrVec2 extent{f.width, f.height};
        const float least = std::min(1.0f, s.minScale / std::max(0.01f, helpType(s, extent, scale_).scale * scale_));
        float fit = 1;
        for (int step = 0; step < 4; ++step) {
            plan_at(f, extent, scale_ * fit);
            const float room = f.height - 2 * plan_.margin;
            if (plan_.height <= room + 0.5f || fit <= least + 0.001f) break;
            fit = std::max(least, fit * (room / plan_.height) * 0.995f);
        }
        planned_ = now;
    }

    void plan_at(Frame& f, PrVec2 extent, float k) {
        const auto& s = sheet_.layout;
        const HelpType type = helpType(s, extent, k);
        const float em = type.em;
        HelpMeasure measured;
        for (const auto& of : sheet_.sections) {
            float texts = 0, headings = 0, pills = 0;
            std::vector<float> cells;
            auto& group_keys = measured.groupKeyWidth.emplace_back();
            auto& group_texts = measured.groupTextWidth.emplace_back();
            for (const auto& group : of.groups) {
                float widest = 0, pill_most = 0;
                std::vector<float> own;
                for (const auto& row : group.rows) {
                    float cell = 0;
                    for (std::size_t i = 0; i < row.keys.size(); ++i) {
                        const float pill = width_of(f, row.keys[i], type.key, s.keyWeight) + 2 * s.pillPaddingX * em;
                        pill_most = std::max(pill_most, pill);
                        cell += pill + (i > 0 ? s.pillGap * em : 0);
                    }
                    own.push_back(cell);
                    cells.push_back(cell);
                    widest = std::max(widest, width_of(f, row.text, type.text, s.textWeight));
                }
                // A row's keys may wrap, but one key never breaks: the column holds the widest. A heading spans its
                // column: the description's room makes up what the key cell leaves of it.
                const float keys = std::max(helpKeyColumn(std::move(own)), pill_most);
                const float heading = width_of(f, group.title, type.heading, s.headingWeight);
                group_keys.push_back(keys);
                group_texts.push_back(std::max(widest, heading - keys - s.keyGap * em));
                texts = std::max(texts, widest);
                headings = std::max(headings, heading);
                pills = std::max(pills, pill_most);
            }
            const float keys = std::max(helpKeyColumn(std::move(cells)), pills);
            const float title = width_of(f, of.title, type.section, s.sectionWeight);
            measured.keyWidth.push_back(keys);
            measured.textWidth.push_back(std::max({texts, headings - keys - s.keyGap * em, title - keys - s.keyGap * em}));
        }
        plan_ = planHelp(sheet_, measured, extent, k);
    }

    template <typename Make>
    PrLayoutNode box(Frame& f, PrLayoutNode parent, PrUiKey named, Make&& make) const {
        auto b = prLayoutBoxStyleDefault();
        b.boxSizing = PrLayoutBoxSizing_BorderBox;
        b.display = PrLayoutDisplay_Flex;
        auto flex = prLayoutFlexStyleDefault();
        auto decoration = prLayoutDecorationStyleDefault();
        make(b, flex, decoration);
        auto record = prLayoutStyleDefault();
        record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(f.tree, &b);
        record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(f.tree, &flex);
        record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(f.tree, &decoration);
        return prUiElement(f.ui, parent, named, prLayoutStyleIntern(f.tree, &record), 0);
    }

    PrLayoutNode label(Frame& f, PrLayoutNode parent, std::string_view text, float size, float weight, PrColor color,
                       bool wrap) {
        PrKitTextStyle style{};
        style.role = PrKitTextRole_Body;
        style.wrap = wrap ? PrKitWrap_Wrap : PrKitWrap_Nowrap;
        const PrLayoutNode node = prKitLabel(f.kit, parent, PrKitLabel{.key = 0, .text = view_of(text)}, style);
        f.restyle(node, [&](PrLayoutStyle& record) {
            auto own = prLayoutFontStyleRecord(f.tree, record.groups[PrLayoutGroup_Font]);
            own.font = font(f, size, weight);
            own.letterSpacing = 0;
            own.lineHeight = prLayoutLineHeightPx(size * sheet_.layout.lineHeight);
            record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(f.tree, &own);
            auto colors = prLayoutColorStyleRecord(f.tree, record.groups[PrLayoutGroup_Color]);
            colors.color = prColor16FromColor(color);
            record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(f.tree, &colors);
        });
        return node;
    }

    // One key, drawn as the transcript draws code: its text on the key fill, in a rounded box.
    void key(Frame& f, PrLayoutNode parent, std::string_view text) {
        const auto& s = sheet_.layout;
        const float em = plan_.type.em;
        const PrLayoutNode pill = box(f, parent, 0, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle& d) {
            b.padding[PrRectSide_Top] = b.padding[PrRectSide_Bottom] = prLayoutLengthPx(s.pillPaddingY * em);
            b.padding[PrRectSide_Left] = b.padding[PrRectSide_Right] = prLayoutLengthPx(s.pillPaddingX * em);
            flex.shrink = 0;
            flex.alignItems = PrLayoutAlignment_Center;
            d.background = prColor16FromColor(sheet_.colors.keyFill);
            for (auto& corner : d.radii) corner = prLayoutLengthPx(s.pillRadius * em);
        });
        (void)label(f, pill, text, plan_.type.key, s.keyWeight, sheet_.colors.key, false);
    }

    // A group: its heading, then a row for each key or command, every description at the key column's right.
    void group(Frame& f, PrLayoutNode parent, const HelpGroup& of, float key_column) {
        const auto& s = sheet_.layout;
        const auto& c = sheet_.colors;
        const float em = plan_.type.em;
        const PrLayoutNode holder = box(f, parent, 0, [&](PrLayoutBoxStyle&, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            flex.direction = PrLayoutFlexDirection_Column;
            flex.rowGap = prLayoutLengthPx(s.rowGap * em);
            flex.shrink = 0;
        });
        const PrLayoutNode heading = label(f, holder, of.title, plan_.type.heading, s.headingWeight, c.heading, true);
        f.restyle_box(heading, [&](PrLayoutBoxStyle& b) {
            // The heading's gap is its own less the row gap the column puts after every child.
            b.margin[PrRectSide_Bottom] = prLayoutLengthPx(std::max(0.0f, (s.headingGap - s.rowGap) * em));
        });
        const float tall = plan_.type.line(std::max(plan_.type.text, plan_.type.key), s);
        for (const auto& row : of.rows) {
            const PrLayoutNode line = box(f, holder, 0, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
                b.minHeight = prLayoutLengthPx(tall);
                flex.direction = PrLayoutFlexDirection_Row;
                flex.alignItems = PrLayoutAlignment_Center;
                flex.shrink = 0;
            });
            const PrLayoutNode keys = box(f, line, 0, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
                b.width = b.minWidth = prLayoutLengthPx(key_column);
                b.margin[PrRectSide_Right] = prLayoutLengthPx(plan_.keyGap);
                flex.direction = PrLayoutFlexDirection_Row;
                flex.wrap = PrLayoutFlexWrap_Wrap;
                flex.alignItems = PrLayoutAlignment_Center;
                flex.columnGap = flex.rowGap = prLayoutLengthPx(s.pillGap * em);
                flex.shrink = 0;
            });
            for (const auto& name : row.keys) key(f, keys, name);
            const PrLayoutNode text = label(f, line, row.text, plan_.type.text, s.textWeight, c.text, true);
            PrKitPlace place{};
            place.flex = PrKitFlex_Fill;
            prKitPlace(f.kit, text, place);
        }
    }

    // A section: its title over a rule (none without a title), then its groups flowing down the columns it was given.
    void section(Frame& f, PrLayoutNode parent, std::size_t index) {
        const auto& s = sheet_.layout;
        const auto& c = sheet_.colors;
        const float em = plan_.type.em;
        const auto& of = sheet_.sections[index];
        const int columns = plan_.stacked ? 1 : plan_.sectionColumns[index];
        const float wide = static_cast<float>(columns) * plan_.column + static_cast<float>(columns - 1) * plan_.columnGap;
        const PrLayoutNode holder = box(f, parent, 0, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            b.width = prLayoutLengthPx(wide);
            flex.direction = PrLayoutFlexDirection_Column;
            flex.shrink = 0;
        });
        if (!of.title.empty()) {
            const PrLayoutNode head = box(f, holder, 0, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle& d) {
                b.margin[PrRectSide_Bottom] = prLayoutLengthPx(s.sectionGap * em);
                b.border[PrRectSide_Bottom] = prLayoutUnitFromPx(1);
                d.borderStyle[PrRectSide_Bottom] = PrDrawBorderStyle_Solid;
                d.borderColor[PrRectSide_Bottom] = prColor16FromColor(c.rule);
                flex.direction = PrLayoutFlexDirection_Column;
            });
            (void)label(f, head, of.title, plan_.type.section, s.sectionWeight, c.section, true);
        }
        const PrLayoutNode row = box(f, holder, 0, [&](PrLayoutBoxStyle&, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
            flex.direction = PrLayoutFlexDirection_Row;
            flex.alignItems = PrLayoutAlignment_FlexStart;
            flex.columnGap = prLayoutLengthPx(plan_.columnGap);
        });
        const auto& where = plan_.groupColumn[index];
        const auto& own = plan_.groupKeyColumn[index];
        for (int column = 0; column < columns; ++column) {
            const PrLayoutNode down = box(f, row, 0, [&](PrLayoutBoxStyle& b, PrLayoutFlexStyle& flex, PrLayoutDecorationStyle&) {
                b.width = prLayoutLengthPx(plan_.column);
                flex.direction = PrLayoutFlexDirection_Column;
                flex.rowGap = prLayoutLengthPx(s.groupGap * em);
                flex.shrink = 0;
            });
            for (std::size_t g = 0; g < of.groups.size(); ++g) {
                if (where[g] == column) group(f, down, of.groups[g], own[g]);
            }
        }
    }

    // A page less a line, as Safari.
    float page_of(Frame& f, float line) const {
        PrLayoutScrollInfo info{};
        if (scroller_ == kPrLayoutNodeNone || !prLayoutNodeIsValid(f.tree, scroller_) ||
            !prLayoutNodeScrollInfo(f.tree, scroller_, &info)) {
            return line;
        }
        return std::max(line, prLayoutUnitToPx(info.portExtent.y) - line);
    }

    // Moved by `dy` px, or to an end, within its range.
    void scroll(Frame& f, float dy, int end = 0) const {
        PrLayoutScrollInfo info{};
        if (scroller_ == kPrLayoutNodeNone || !prLayoutNodeIsValid(f.tree, scroller_) ||
            !prLayoutNodeScrollInfo(f.tree, scroller_, &info)) {
            return;
        }
        const float top = prLayoutUnitToPx(info.range.top), bottom = prLayoutUnitToPx(info.range.bottom);
        const float to = end < 0 ? top : end > 0 ? bottom : std::clamp(prLayoutUnitToPx(info.offset.y) + dy, top, bottom);
        auto target = info.offset;
        target.y = prLayoutUnitFromPx(to);
        prLayoutNodeSetScroll(f.tree, scroller_, target);
        prUiRequestFrame(f.ui);
    }

    HelpSheet sheet_, next_;
    float scale_ = 1.0f, radius_ = 0.0f;
    std::optional<float> next_scale_, next_radius_;
    HelpPlan plan_;
    Planned planned_;
    std::uint64_t font_theme_ = 0;
    std::map<std::pair<int, int>, std::unique_ptr<PrTextFont, FontRelease>> fonts_;
    std::unique_ptr<PrTextLayout, LayoutRelease> measure_;
    PrLayoutNode scroller_ = kPrLayoutNodeNone;
};

}  // namespace

std::unique_ptr<Element> make_help_sheet() { return std::make_unique<HelpSheetElement>(); }

}  // namespace nexus::app::window_prax
