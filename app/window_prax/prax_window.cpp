// The Prax window's engine half (prax_window.h). Each node kind of the game's kit tree is one Prax kit call, done the
// way v1.0.80's view does it (src/view.cpp: strip, windowTheme; src/offscreen.cpp: the headless frame).
//
// The engine chooses nothing: every value (sizes, colours, words, roles, tones, wraps, the strip's size and direction,
// the root's overflow and extent, the theme's variant and families) is a field of the game's tree or theme. A field the
// game leaves out is Prax's own default (a zeroed kit struct), never one of ours. The game's JSON is not trusted: it is
// read into typed specs first, and a tree or theme with an unknown kind, role, tone, wrap, align, background or
// overflow, a size that is not finite or out of its range, or a tab id that is empty or repeated is refused whole,
// with the reason, and the last good one stays drawn.
//
// No count of nodes or tabs is capped here (no cap but 1,024 children, the work's rule 8): the tree is the output of
// the game's own Starlark, whose evaluation is bounded by its limits (StarlarkHost EvalLimits: steps and heap), and its
// depth by the JSON reader's.
#include "prax_window.h"

#include "json_lite.h"

#include "pr/app_display.h"
#include "pr/app_event.h"
#include "pr/color.h"
#include "pr/draw.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/font_set.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/hash.h"
#include "pr/kit.h"
#include "pr/kit_box.h"
#include "pr/kit_choice.h"
#include "pr/kit_panel.h"
#include "pr/kit_text.h"
#include "pr/kit_theme.h"
#include "pr/layout_compositor.h"
#include "pr/layout_query.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/layout_value.h"
#include "pr/text.h"
#include "pr/text_layout.h"
#include "pr/texture_cache.h"
#include "pr/ui.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

namespace {

namespace jl = nexus::starlark::detail;

// A held tab no tree declares, selected while the tree selects none, so the kit never keeps a choice of its own
// (v1: src/view.cpp kNoTab).
constexpr std::uint64_t kNoTab = ~std::uint64_t(0);

// The ranges a value must be in to be drawn: validity, not taste. A length is logical px.
constexpr double kMaxLength = 100000.0;
constexpr double kMaxTextSize = 1000.0;

// ---- reading the game's JSON -------------------------------------------------------------------------------------

const jl::JsonValue* field(const jl::JsonValue& node, const char* name) {
    const auto* object = node.as_object();
    if (object == nullptr) return nullptr;
    const auto found = object->find(name);
    return found == object->end() ? nullptr : &found->second;
}

std::string text_or(const jl::JsonValue& node, const char* name, std::string fallback = {}) {
    const auto* value = field(node, name);
    const auto* s = value != nullptr ? value->as_string() : nullptr;
    return s != nullptr ? *s : fallback;
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// "#rrggbb" or "#rrggbbaa", sRGB, straight alpha.
std::optional<PrColor> parse_color(std::string_view hex) {
    if ((hex.size() != 7 && hex.size() != 9) || hex[0] != '#') return std::nullopt;
    std::uint32_t value = 0;
    for (std::size_t i = 1; i < hex.size(); ++i) {
        const int d = hex_digit(hex[i]);
        if (d < 0) return std::nullopt;
        value = (value << 4) | static_cast<std::uint32_t>(d);
    }
    return hex.size() == 7 ? prColorFromHex(value) : prColorFromHexAlpha(value);
}

// Reads the game's values into typed ones, keeping the first error.
struct Reader {
    std::string error;
    std::set<std::string> strip_keys;   // a strip's key names its kit state: two strips may not share one

    bool fail(std::string why) {
        if (error.empty()) error = std::move(why);
        return false;
    }

    // An optional number in [lo, hi], finite.
    bool number(const jl::JsonValue& node, const char* name, double lo, double hi, std::optional<double>& out,
                const std::string& where) {
        const auto* value = field(node, name);
        if (value == nullptr) return true;
        double v = 0;
        if (const auto* d = std::get_if<double>(&value->data)) {
            v = *d;
        } else if (const auto* i = std::get_if<std::int64_t>(&value->data)) {
            v = static_cast<double>(*i);
        } else {
            return fail(where + "." + name + " is not a number");
        }
        if (!std::isfinite(v) || v < lo || v > hi) {
            return fail(where + "." + name + " is out of its range [" + std::to_string(lo) + ", " +
                        std::to_string(hi) + "]");
        }
        out = v;
        return true;
    }

    bool length(const jl::JsonValue& node, const char* name, std::optional<float>& out, const std::string& where,
                double lo = 0.0) {
        std::optional<double> v;
        if (!number(node, name, lo, kMaxLength, v, where)) return false;
        if (v) out = static_cast<float>(*v);
        return true;
    }

    bool flag(const jl::JsonValue& node, const char* name, std::optional<bool>& out, const std::string& where) {
        const auto* value = field(node, name);
        if (value == nullptr) return true;
        const auto* b = std::get_if<bool>(&value->data);
        if (b == nullptr) return fail(where + "." + name + " is not true or false");
        out = *b;
        return true;
    }

    bool color(const jl::JsonValue& node, const char* name, std::optional<PrColor>& out, const std::string& where) {
        const auto* value = field(node, name);
        if (value == nullptr) return true;
        const auto* s = value->as_string();
        const auto parsed = s != nullptr ? parse_color(*s) : std::nullopt;
        if (!parsed) return fail(where + "." + name + " is not a #rrggbb or #rrggbbaa colour");
        out = parsed;
        return true;
    }

    // An optional name from `table`; an unknown one is refused.
    template <typename T, std::size_t N>
    bool choice(const jl::JsonValue& node, const char* name, const std::pair<std::string_view, T> (&table)[N],
                std::optional<T>& out, const std::string& where) {
        const auto* value = field(node, name);
        if (value == nullptr) return true;
        const auto* s = value->as_string();
        if (s != nullptr) {
            for (const auto& [n, v] : table) {
                if (n == *s) {
                    out = v;
                    return true;
                }
            }
        }
        return fail(where + "." + name + " '" + (s != nullptr ? *s : std::string("?")) + "' is not one the kit has");
    }
};

const std::pair<std::string_view, PrKitTextRole> kRoles[] = {
    {"body", PrKitTextRole_Body}, {"body_small", PrKitTextRole_BodySmall}, {"strong", PrKitTextRole_Strong},
    {"body_italic", PrKitTextRole_BodyItalic}, {"heading", PrKitTextRole_Heading}, {"title", PrKitTextRole_Title},
    {"display", PrKitTextRole_Display}, {"caption", PrKitTextRole_Caption}, {"meta", PrKitTextRole_Meta},
    {"mono", PrKitTextRole_Mono}, {"mono_strong", PrKitTextRole_MonoStrong}, {"mono_num", PrKitTextRole_MonoNum},
};
const std::pair<std::string_view, PrKitTone> kTones[] = {
    {"auto", PrKitTone_Auto}, {"primary", PrKitTone_Primary}, {"secondary", PrKitTone_Secondary},
    {"muted", PrKitTone_Muted}, {"faint", PrKitTone_Faint}, {"accent", PrKitTone_Accent},
    {"success", PrKitTone_Success}, {"warning", PrKitTone_Warning}, {"danger", PrKitTone_Danger},
    {"inverse", PrKitTone_Inverse}, {"axis_x", PrKitTone_AxisX}, {"axis_y", PrKitTone_AxisY},
    {"axis_z", PrKitTone_AxisZ}, {"axis_w", PrKitTone_AxisW},
};
const std::pair<std::string_view, PrKitWrap> kWraps[] = {
    {"auto", PrKitWrap_Auto}, {"wrap", PrKitWrap_Wrap}, {"nowrap", PrKitWrap_Nowrap}, {"clip", PrKitWrap_Clip},
};
const std::pair<std::string_view, PrKitTextAlign> kTextAligns[] = {
    {"start", PrKitTextAlign_Start}, {"center", PrKitTextAlign_Center}, {"end", PrKitTextAlign_End},
};
const std::pair<std::string_view, PrKitAlign> kAligns[] = {
    {"auto", PrKitAlign_Auto}, {"stretch", PrKitAlign_Stretch}, {"start", PrKitAlign_Start},
    {"end", PrKitAlign_End}, {"center", PrKitAlign_Center}, {"baseline", PrKitAlign_Baseline},
};
const std::pair<std::string_view, PrKitBackground> kBackgrounds[] = {
    {"none", PrKitBackground_None}, {"app", PrKitBackground_App}, {"panel", PrKitBackground_Panel},
    {"header", PrKitBackground_Header}, {"raised", PrKitBackground_Raised}, {"select", PrKitBackground_Select},
    {"viewport", PrKitBackground_Viewport}, {"hud", PrKitBackground_Hud},
};
const std::pair<std::string_view, PrKitOverflow> kOverflows[] = {
    {"visible", PrKitOverflow_Visible}, {"clip", PrKitOverflow_Clip}, {"scroll", PrKitOverflow_Scroll},
    {"scroll_y", PrKitOverflow_ScrollY},
};
const std::pair<std::string_view, PrKitControlSize> kSizes[] = {
    {"xs", PrKitControlSize_Xs}, {"sm", PrKitControlSize_Sm}, {"md", PrKitControlSize_Md}, {"lg", PrKitControlSize_Lg},
};
const std::pair<std::string_view, PrKitDirection> kDirections[] = {
    {"row", PrKitDirection_Row}, {"column", PrKitDirection_Column},
};
const std::pair<std::string_view, PrKitFlex> kFlexes[] = {
    {"own", PrKitFlex_Own}, {"auto", PrKitFlex_Auto}, {"fixed", PrKitFlex_Fixed}, {"fill", PrKitFlex_Fill},
    {"grow", PrKitFlex_Grow},
};
const std::pair<std::string_view, PrKitThemeVariant> kVariants[] = {
    {"dark", PrKitThemeVariant_Dark}, {"light", PrKitThemeVariant_Light},
};
const std::pair<std::string_view, PrFontGeneric> kGenerics[] = {
    {"serif", PrFontGeneric_Serif}, {"sans-serif", PrFontGeneric_SansSerif}, {"monospace", PrFontGeneric_Monospace},
    {"system-ui", PrFontGeneric_SystemUi}, {"ui-monospace", PrFontGeneric_UiMonospace},
    {"ui-sans-serif", PrFontGeneric_UiSansSerif}, {"emoji", PrFontGeneric_Emoji},
};

// The kit's palette slots by their names in pr/kit_theme.h.
PrColor* palette_slot(PrKitPalette& p, std::string_view name) {
    const std::pair<std::string_view, PrColor*> slots[] = {
        {"accent", &p.accent}, {"accentWeak", &p.accentWeak}, {"textSelection", &p.textSelection},
        {"accentText", &p.accentText}, {"accentHover", &p.accentHover}, {"accentPress", &p.accentPress},
        {"success", &p.success}, {"warning", &p.warning}, {"danger", &p.danger},
        {"bg0", &p.bg0}, {"bg1", &p.bg1}, {"bg2", &p.bg2}, {"bg3", &p.bg3}, {"bg4", &p.bg4},
        {"bgViewport", &p.bgViewport}, {"line1", &p.line1}, {"line2", &p.line2}, {"line3", &p.line3},
        {"text1", &p.text1}, {"text2", &p.text2}, {"text3", &p.text3}, {"text4", &p.text4},
        {"textInverse", &p.textInverse}, {"hudFill", &p.hudFill}, {"hudBorder", &p.hudBorder},
        {"axisX", &p.axisX}, {"axisY", &p.axisY}, {"axisZ", &p.axisZ}, {"axisW", &p.axisW},
    };
    for (const auto& [n, slot] : slots) {
        if (n == name) return slot;
    }
    return nullptr;
}

PrUiKey key_of(std::string_view key) { return prHashString(PrStringView(key.data(), key.size()), 0); }

// A kit tab's id: nonzero and never the held empty tab, from the game's id for it.
std::uint64_t tab_id(std::string_view id) {
    std::uint64_t h = prHashString(PrStringView(id.data(), id.size()), 0x4e78546162u);
    if (h == 0 || h == kNoTab) h = 1;
    return h;
}

// ---- the typed tree ----------------------------------------------------------------------------------------------

struct LabelSpec {
    std::string key;
    std::string text;
    std::optional<PrKitTextRole> role;
    std::optional<PrKitTone> tone;
    std::optional<PrKitWrap> wrap;
    std::optional<PrKitTextAlign> align;
    std::optional<bool> preserve;
    std::optional<PrColor> ink;
};

// A fill that breathes and flashes as v1's selected tab does (src/view.cpp highlight, the SDR branch): its alpha is
// opacity * (1 + energy * (pulse * sin(2 pi t / period) + flash * exp(-age / flash_seconds))), at most 1, where age is
// the time since the tab was selected.
struct PulseSpec {
    PrColor color{};
    double opacity = 1, energy = 0, pulse = 0, flash = 0, period = 1, flash_seconds = 1;
};

// A dot after a tab's label: its size, colour, corner radius and gap from the label.
struct PipSpec {
    float size = 0, radius = 0, gap = 0;
    PrColor color{};
    std::optional<PrKitAlign> align;
    std::optional<PrKitFlex> flex;
};

struct TabSpec {
    std::string id;
    std::optional<PipSpec> pip;
    std::uint64_t kit_id = 0;
    bool selected = false;
    std::optional<float> height, margin_left, radius;
    std::optional<PrKitAlign> align;
    std::optional<PrColor> background;
    std::optional<PulseSpec> pulse;
    bool bottom_rule = true;
    std::optional<LabelSpec> label;
    std::vector<PrKitTextRole> reserve;  // measure the label in each of these roles; the tab is as wide as the widest
};

struct NodeSpec {
    enum class Kind : std::uint8_t { Panel, Row, Column, TabStrip, Label };
    Kind kind = Kind::Panel;
    std::string key;
    std::optional<PrKitBackground> background;
    std::optional<PrKitOverflow> overflow;
    std::optional<float> width_percent, height_percent, gap, padding, height;
    std::optional<PrKitControlSize> size;
    std::optional<PrKitDirection> direction;
    std::optional<PrKitFlex> flex;
    std::optional<bool> reorderable, grow;
    std::vector<TabSpec> tabs;
    LabelSpec label;
    std::vector<NodeSpec> children;
};

bool read_label(Reader& r, const jl::JsonValue& node, LabelSpec& out, const std::string& where) {
    out.key = text_or(node, "key");
    out.text = text_or(node, "text");
    return r.choice(node, "role", kRoles, out.role, where) && r.choice(node, "tone", kTones, out.tone, where) &&
           r.choice(node, "wrap", kWraps, out.wrap, where) && r.choice(node, "align", kTextAligns, out.align, where) &&
           r.flag(node, "preserve", out.preserve, where) && r.color(node, "ink", out.ink, where);
}

bool read_tab(Reader& r, const jl::JsonValue& node, TabSpec& out, const std::string& where) {
    out.id = text_or(node, "id");
    if (out.id.empty()) return r.fail(where + " has no id");
    out.kit_id = tab_id(out.id);
    std::optional<bool> selected, rule;
    if (!r.flag(node, "selected", selected, where) || !r.flag(node, "bottom_rule", rule, where) ||
        !r.length(node, "height", out.height, where) || !r.length(node, "margin_left", out.margin_left, where) ||
        !r.length(node, "radius", out.radius, where) || !r.choice(node, "align", kAligns, out.align, where) ||
        !r.color(node, "background", out.background, where)) {
        return false;
    }
    out.selected = selected.value_or(false);
    out.bottom_rule = rule.value_or(true);
    if (const auto* p = field(node, "pulse")) {
        PulseSpec pulse;
        std::optional<PrColor> color;
        std::optional<double> opacity, energy, sdr_pulse, sdr_flash, period, flash_seconds;
        const std::string at = where + ".pulse";
        if (!r.color(*p, "color", color, at) || !r.number(*p, "opacity", 0, 1, opacity, at) ||
            !r.number(*p, "energy", 0, 100, energy, at) || !r.number(*p, "pulse", -10, 10, sdr_pulse, at) ||
            !r.number(*p, "flash", -10, 10, sdr_flash, at) || !r.number(*p, "period", 0.001, 3600, period, at) ||
            !r.number(*p, "flash_seconds", 0.001, 3600, flash_seconds, at)) {
            return false;
        }
        if (!color || !opacity || !energy || !sdr_pulse || !sdr_flash || !period || !flash_seconds) {
            return r.fail(at + " needs color, opacity, energy, pulse, flash, period and flash_seconds");
        }
        pulse = PulseSpec{*color, *opacity, *energy, *sdr_pulse, *sdr_flash, *period, *flash_seconds};
        out.pulse = pulse;
    }
    if (const auto* p = field(node, "pip")) {
        const std::string at = where + ".pip";
        std::optional<float> size, radius, gap;
        std::optional<PrColor> color;
        std::optional<PrKitAlign> align;
        std::optional<PrKitFlex> flex;
        if (!r.length(*p, "size", size, at) || !r.length(*p, "radius", radius, at) || !r.length(*p, "gap", gap, at) ||
            !r.color(*p, "color", color, at) || !r.choice(*p, "align", kAligns, align, at) ||
            !r.choice(*p, "flex", kFlexes, flex, at)) {
            return false;
        }
        if (!size || !color) return r.fail(at + " needs size and color");
        out.pip = PipSpec{*size, radius.value_or(0.0f), gap.value_or(0.0f), *color, align, flex};
    }
    if (const auto* l = field(node, "label")) {
        LabelSpec label;
        if (!read_label(r, *l, label, where + ".label")) return false;
        out.label = std::move(label);
    }
    if (const auto* list = field(node, "reserve")) {
        const auto* roles = list->as_array();
        if (roles == nullptr) return r.fail(where + ".reserve is not a list of roles");
        for (const auto& name : *roles) {
            const auto* s = name.as_string();
            std::optional<PrKitTextRole> role;
            for (const auto& [n, v] : kRoles) {
                if (s != nullptr && n == *s) role = v;
            }
            if (!role) return r.fail(where + ".reserve names a role the kit does not have");
            out.reserve.push_back(*role);
        }
    }
    return true;
}

bool read_node(Reader& r, const jl::JsonValue& node, NodeSpec& out, const std::string& where) {
    if (node.as_object() == nullptr) return r.fail(where + " is not an object");
    const std::string kind = text_or(node, "kind");
    out.key = text_or(node, "key");
    const std::string at = where + "(" + (out.key.empty() ? kind : out.key) + ")";
    if (kind == "panel") {
        out.kind = NodeSpec::Kind::Panel;
        if (!r.choice(node, "background", kBackgrounds, out.background, at) ||
            !r.choice(node, "overflow", kOverflows, out.overflow, at)) {
            return false;
        }
        std::optional<double> w, h;
        if (!r.number(node, "width_percent", 0, 100, w, at) || !r.number(node, "height_percent", 0, 100, h, at)) {
            return false;
        }
        if (w) out.width_percent = static_cast<float>(*w);
        if (h) out.height_percent = static_cast<float>(*h);
    } else if (kind == "row" || kind == "column") {
        out.kind = kind == "row" ? NodeSpec::Kind::Row : NodeSpec::Kind::Column;
        if (!r.length(node, "gap", out.gap, at) || !r.length(node, "padding", out.padding, at)) return false;
    } else if (kind == "tab_strip") {
        out.kind = NodeSpec::Kind::TabStrip;
        if (out.key.empty()) return r.fail(at + " has no key");
        if (!r.strip_keys.insert(out.key).second) return r.fail(at + ": two strips have the key '" + out.key + "'");
        if (!r.choice(node, "size", kSizes, out.size, at) || !r.choice(node, "direction", kDirections, out.direction, at) ||
            !r.choice(node, "flex", kFlexes, out.flex, at) || !r.flag(node, "reorderable", out.reorderable, at) ||
            !r.flag(node, "grow", out.grow, at) || !r.length(node, "height", out.height, at)) {
            return false;
        }
        const auto* list = field(node, "tabs");
        const auto* tabs = list != nullptr ? list->as_array() : nullptr;
        if (list != nullptr && tabs == nullptr) return r.fail(at + ".tabs is not a list");
        std::set<std::uint64_t> seen;
        std::set<std::string> ids;
        if (tabs != nullptr) {
            for (std::size_t i = 0; i < tabs->size(); ++i) {
                TabSpec tab;
                if (!read_tab(r, (*tabs)[i], tab, at + ".tabs[" + std::to_string(i) + "]")) return false;
                if (!ids.insert(tab.id).second || !seen.insert(tab.kit_id).second) {
                    return r.fail(at + " holds the tab id '" + tab.id + "' twice");
                }
                out.tabs.push_back(std::move(tab));
            }
        }
        return true;
    } else if (kind == "label") {
        out.kind = NodeSpec::Kind::Label;
        return read_label(r, node, out.label, at);
    } else {
        return r.fail(at + " is of a kind the engine does not draw: '" + kind + "'");
    }
    if (const auto* list = field(node, "children")) {
        const auto* items = list->as_array();
        if (items == nullptr) return r.fail(at + ".children is not a list");
        for (std::size_t i = 0; i < items->size(); ++i) {
            NodeSpec child;
            if (!read_node(r, (*items)[i], child, at + ".children[" + std::to_string(i) + "]")) return false;
            out.children.push_back(std::move(child));
        }
    }
    return true;
}

PrLayoutLength px_length(float v) { return prLayoutLengthPx(v); }

}  // namespace

// ---- the window ------------------------------------------------------------------------------------------------------

struct PraxWindow::Impl {
    float ratio = 1.0f;
    PrFontSystem* system = nullptr;
    PrFontSet* fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrGpuDevice* device = nullptr;
    PrTextureCache* textures = nullptr;
    PrDrawRenderer* renderer = nullptr;
    PrTextLayout* measure = nullptr;
    PrAppDisplay display{};
    PrVec2 extent{0, 0};
    bool themed = false;                        // a theme has been set: no frame is drawn before one
    std::string theme_json;                     // the theme in force, as the game wrote it
    std::string ui_family, mono_family, default_family;  // the theme's families name these (PrFontFamily holds a view)
    std::map<std::string, PrKitTabs*> strips;   // a tab strip's tabs, by the strip's key, across frames
    std::map<std::string, std::map<std::uint64_t, std::string>> strip_ids;  // kit tab id to the game's, by strip
    std::map<std::string, std::pair<std::string, double>> selected_since;  // the selected tab and since when, by strip
    std::optional<std::string> chosen;          // a tab the kit selected on this round's input
    std::optional<std::pair<std::string, std::size_t>> moved;  // a tab the kit moved within its strip this round, and where
    std::set<std::string> declared;             // the strips this frame's tree declares
    float width = 0.0f;                         // the last frame's logical size
    float height = 0.0f;
    double time = 0.0;
    bool have_view = false;
    NodeSpec view;                              // the tree in force
    struct Keyed {
        std::string key;
        PrLayoutNode node;
        std::string text;
    };
    std::vector<Keyed> keyed;                   // the last round's keyed nodes
    std::vector<std::pair<PrLayoutNode, std::string>> tab_nodes;  // the last round's tabs, with the game's ids

    ~Impl() {
        for (auto& [key, tabs] : strips) prKitTabsDestroy(tabs);
        prTextLayoutDestroy(measure);
        prDrawRendererDestroy(renderer);
        prKitDestroy(kit);
        prUiDestroy(ui);
        prLayoutCompositorDestroy(compositor);
        prLayoutTreeDestroy(tree);
        prTextureCacheDestroy(textures);
        prGpuDeviceDestroy(device);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }

    void remember(const std::string& key, PrLayoutNode at, std::string drawn = {}) {
        if (!key.empty()) keyed.push_back(Keyed{key, at, std::move(drawn)});
    }

    // A node's style group, read, changed by `edit` and set again, as v1's view changes a kit node's decoration and
    // colour (src/view.cpp strip).
    template <typename Edit>
    void restyle(PrLayoutNode node, Edit&& edit) {
        auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        edit(record);
        prLayoutTreeFrameSetStyle(tree, node, prLayoutStyleIntern(tree, &record));
    }

    void set_ink(PrLayoutNode node, PrColor ink) {
        restyle(node, [&](PrLayoutStyle& record) {
            auto& group = record.groups[PrLayoutGroup_Color];
            auto colors = prLayoutColorStyleRecord(tree, group);
            colors.color = prColor16FromColor(ink);
            group = prLayoutColorStyleIntern(tree, &colors);
        });
    }

    void set_grow(PrLayoutNode node) {
        restyle(node, [&](PrLayoutStyle& record) {
            auto& group = record.groups[PrLayoutGroup_Flex];
            auto flex = prLayoutFlexStyleRecord(tree, group);
            flex.grow = 1;
            group = prLayoutFlexStyleIntern(tree, &flex);
        });
    }

    // The left and right padding and border of a node, in px (v1: src/view.cpp strip, `sides`).
    float sides(PrLayoutNode node) {
        const auto record = prLayoutStyleRecord(tree, prLayoutTreeFrameStyle(tree, node));
        const auto box = prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]);
        const auto inset = [&](PrRectSide side) {
            return prLayoutUnitToPx(prLayoutWordPxValue(box.padding[side].bits)) + prLayoutUnitToPx(box.border[side]);
        };
        return inset(PrRectSide_Left) + inset(PrRectSide_Right);
    }

    // The advance of `text` in the kit's font of `role` (v1: src/view.cpp tabAdvance).
    float advance(std::string_view text, PrKitTextRole role) {
        if (kit->fonts[role] == nullptr || shaper == nullptr) return 0.0f;
        if (measure == nullptr) measure = prTextLayoutCreate();
        PrTextLayoutDesc desc{};
        desc.text = PrStringView(text.data(), text.size());
        desc.font = kit->fonts[role];
        desc.shaper = shaper;
        prTextLayoutSet(measure, &desc);
        return std::ceil(prTextLayoutExtent(measure).x);
    }

    PrLayoutNode label(PrLayoutNode parent, const LabelSpec& spec, const std::string& key) {
        PrKitTextStyle style{};
        if (spec.role) style.role = *spec.role;
        if (spec.tone) style.tone = *spec.tone;
        if (spec.wrap) style.wrap = *spec.wrap;
        if (spec.align) style.align = *spec.align;
        if (spec.preserve) style.preserve = *spec.preserve;
        const PrLayoutNode at = prKitLabel(kit, parent, PrKitLabel{.key = key_of(key),
                                           .text = PrStringView(spec.text.data(), spec.text.size())}, style);
        if (spec.ink) set_ink(at, *spec.ink);
        remember(key, at, spec.text);
        return at;
    }

    // The strip's kit tabs hold exactly the tree's, in its order, then the empty tab; the tree's selected tab is
    // selected, or the empty tab when it selects none (v1: src/view.cpp syncTabs).
    PrKitTabs* sync_tabs(const std::string& strip_key, const std::vector<TabSpec>& specs, std::uint64_t selected) {
        auto& tabs = strips[strip_key];
        if (tabs == nullptr) tabs = prKitTabsCreate();
        std::vector<std::uint64_t> ids;
        for (const auto& t : specs) ids.push_back(t.kit_id);
        ids.push_back(kNoTab);
        for (std::uint32_t i = prKitTabsCount(tabs); i-- > 0;) {
            const std::uint64_t id = prKitTabsAt(tabs, i);
            if (std::find(ids.begin(), ids.end(), id) == ids.end()) prKitTabsRemove(tabs, id);
        }
        for (std::size_t i = 0; i < ids.size(); ++i) {
            const auto at = static_cast<std::uint32_t>(i);
            if (prKitTabsAt(tabs, at) == ids[i]) continue;
            if (prKitTabsIndex(tabs, ids[i]) == prKitTabsCount(tabs)) {
                prKitTabsInsert(tabs, ids[i], at);
            } else {
                prKitTabsMove(tabs, tabs, ids[i], at);
            }
        }
        prKitTabsSelect(tabs, selected != 0 ? selected : kNoTab);
        return tabs;
    }

    PrColor pulse_color(const PulseSpec& p, double since) const {
        PrColor fill = p.color;
        const double age = std::max(0.0, time - since);
        const double phase = time * 6.283185307179586 / p.period;
        const double flash = std::exp(-age / p.flash_seconds);
        fill.a = static_cast<float>(std::clamp(p.opacity * (1.0 + p.energy * (p.pulse * std::sin(phase) +
                                                                            p.flash * flash)), 0.0, 1.0));
        return fill;
    }

    void tab_strip(PrLayoutNode parent, const NodeSpec& node) {
        declared.insert(node.key);
        std::uint64_t selected = 0;
        std::string selected_id;
        auto& names = strip_ids[node.key];
        names.clear();
        for (const auto& tab : node.tabs) {
            names[tab.kit_id] = tab.id;
            if (tab.selected) {
                selected = tab.kit_id;
                selected_id = tab.id;
            }
        }
        auto& since = selected_since[node.key];
        if (since.first != selected_id) since = {selected_id, time};
        PrKitTabs* tabs = sync_tabs(node.key, node.tabs, selected);
        PrKitChoiceStyle choice{};
        if (node.size) choice.size = *node.size;
        if (node.direction) choice.direction = *node.direction;
        const PrLayoutNode strip = prKitTabStrip(kit, parent,
            PrKitTabStrip{.key = key_of(node.key), .tabs = tabs, .group = 0,
                          .reorderable = node.reorderable.value_or(false), .collapsesSingle = false,
                          .disabled = false},
            choice);
        // A drop within a reorderable strip is applied by the kit as the strip is declared and not reported: it is read
        // back from the kit's order and goes to the engine, which makes it the window's (v1: src/view.cpp mirrorMove).
        // The next round puts the tree's order back until the game's next tree has the move.
        std::vector<std::uint64_t> shown;
        for (std::uint32_t j = 0; j < prKitTabsCount(tabs); ++j) {
            if (prKitTabsAt(tabs, j) != kNoTab) shown.push_back(prKitTabsAt(tabs, j));
        }
        if (shown.size() == node.tabs.size()) {
            const std::size_t n = shown.size();
            std::size_t lo = 0;
            while (lo < n && shown[lo] == node.tabs[lo].kit_id) ++lo;
            if (lo < n) {
                std::size_t hi = n - 1;
                while (hi > lo && shown[hi] == node.tabs[hi].kit_id) --hi;
                // One tab moved: from the last differing place to the first, or from the first to the last.
                const bool down = shown[lo] != node.tabs[hi].kit_id;
                const std::size_t from = down ? lo : hi;
                const std::size_t to = down ? hi : lo;
                moved = std::make_pair(node.tabs[from].id, to);
            }
        }
        PrKitPlace place{};
        if (node.height) place.height = prKitPx(*node.height);
        if (node.flex) place.flex = *node.flex;
        prKitPlace(kit, strip, place);
        if (node.grow.value_or(false)) set_grow(strip);
        remember(node.key, strip);
        for (const auto& spec : node.tabs) {
            const PrLayoutNode tab = prKitTab(kit, strip, PrKitTab{.id = spec.kit_id, .disabled = false});
            std::optional<PrColor> fill = spec.background;
            if (spec.pulse) fill = pulse_color(*spec.pulse, since.second);
            if (fill || spec.radius || !spec.bottom_rule) {
                restyle(tab, [&](PrLayoutStyle& record) {
                    auto& group = record.groups[PrLayoutGroup_Decoration];
                    auto decoration = prLayoutDecorationStyleRecord(tree, group);
                    if (fill) decoration.background = prColor16FromColor(*fill);
                    if (spec.radius) {
                        for (auto& corner : decoration.radii) corner = px_length(*spec.radius);
                    }
                    if (!spec.bottom_rule) decoration.borderStyle[PrRectSide_Bottom] = PrDrawBorderStyle_None;
                    group = prLayoutDecorationStyleIntern(tree, &decoration);
                });
            }
            PrKitPlace tab_place{};
            if (spec.height) tab_place.height = prKitPx(*spec.height);
            if (spec.margin_left) tab_place.margin.left = *spec.margin_left;
            if (spec.align) tab_place.align = *spec.align;
            if (spec.label && !spec.reserve.empty()) {
                float widest = 0.0f;
                for (const auto role : spec.reserve) widest = std::max(widest, advance(spec.label->text, role));
                const float pip = spec.pip ? spec.pip->size + spec.pip->gap : 0.0f;
                tab_place.width = prKitPx(widest + pip + sides(tab));
            }
            prKitPlace(kit, tab, tab_place);
            remember("tab:" + spec.id, tab);
            tab_nodes.emplace_back(tab, spec.id);
            if (spec.label) label(tab, *spec.label, "tab:" + spec.id + ":label");
            if (spec.pip) {
                const auto& pip = *spec.pip;
                const PrLayoutNode dot = prKitBox(kit, tab, PrKitBox{.key = key_of("pip:" + spec.id), .disabled = false},
                                                  PrKitBoxStyle{});
                PrKitPlace dot_place{};
                dot_place.width = prKitPx(pip.size);
                dot_place.height = prKitPx(pip.size);
                dot_place.margin.left = pip.gap;
                if (pip.align) dot_place.align = *pip.align;
                if (pip.flex) dot_place.flex = *pip.flex;
                prKitPlace(kit, dot, dot_place);
                restyle(dot, [&](PrLayoutStyle& record) {
                    auto& group = record.groups[PrLayoutGroup_Decoration];
                    auto decoration = prLayoutDecorationStyleRecord(tree, group);
                    decoration.background = prColor16FromColor(pip.color);
                    for (auto& corner : decoration.radii) corner = px_length(pip.radius);
                    group = prLayoutDecorationStyleIntern(tree, &decoration);
                });
                remember("tab:" + spec.id + ":pip", dot);
            }
        }
        // A click on a tab, or Left or Right on a focused one, selects it in the kit as the strip is declared; the
        // choice goes to the engine, which makes it the window's (v1: src/view.cpp strip, "made through the model's
        // select_tab"). The next round puts the tree's selection back until the game's next tree has the choice.
        const std::uint64_t now = prKitTabsSelected(tabs);
        if (now != 0 && now != kNoTab && now != selected) {
            const auto name = names.find(now);
            if (name != names.end()) chosen = name->second;
        }
    }

    void declare(PrLayoutNode parent, const NodeSpec& node) {
        switch (node.kind) {
        case NodeSpec::Kind::Row:
        case NodeSpec::Kind::Column: {
            PrKitBoxStyle style{};
            style.direction = node.kind == NodeSpec::Kind::Row ? PrKitDirection_Row : PrKitDirection_Column;
            if (node.gap) style.gap = *node.gap;
            if (node.padding) style.padding = prKitEdgesAll(*node.padding);
            const PrLayoutNode box = prKitBox(kit, parent, PrKitBox{.key = key_of(node.key), .disabled = false}, style);
            remember(node.key, box);
            for (const auto& child : node.children) declare(box, child);
            break;
        }
        case NodeSpec::Kind::TabStrip: tab_strip(parent, node); break;
        case NodeSpec::Kind::Label: label(parent, node.label, node.label.key); break;
        case NodeSpec::Kind::Panel: {
            PrKitPanelStyle style{};
            if (node.overflow) style.box.overflow = *node.overflow;
            if (node.width_percent) style.box.place.width = prKitPercent(*node.width_percent);
            if (node.height_percent) style.box.place.height = prKitPercent(*node.height_percent);
            if (node.background) style.background = *node.background;
            const PrLayoutNode panel = prKitPanel(kit, parent, PrKitBox{.key = key_of(node.key), .disabled = false},
                                                  style);
            remember(node.key, panel);
            for (const auto& child : node.children) declare(panel, child);
            break;
        }
        }
    }

    void build() {
        keyed.clear();
        tab_nodes.clear();
        declared.clear();
        declare(kPrLayoutNodeNone, view);
    }
};

PraxWindow::PraxWindow(float pixel_ratio) : impl_(std::make_unique<Impl>()) {
    Impl& w = *impl_;
    w.ratio = pixel_ratio > 0.0f ? pixel_ratio : 1.0f;
    w.system = prFontSystemCreate(PrFontSystemBackend_Default);
    w.fonts = prFontSetCreate(nullptr);
    if (w.fonts != nullptr) prFontSetSetSystem(w.fonts, w.system);
    w.shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTreeDesc tree_desc{};
    tree_desc.shaper = w.shaper;
    tree_desc.targetPixelRatio = w.ratio;
    w.tree = prLayoutTreeCreate(&tree_desc);
    w.device = prGpuDeviceCreate(PrGpuBackend_Memory, nullptr);
    if (w.device != nullptr) {
        const PrTextureCacheDesc cache = prTextureCacheDescDefault(w.device);
        w.textures = prTextureCacheCreate(&cache);
        if (w.tree != nullptr) prLayoutTreeSetTextures(w.tree, w.textures);
        PrDrawRendererOptions options = prDrawRendererOptionsDefault();
        if (prDrawRendererCreate(PrDrawRendererBackend_Cpu, w.device, &options, &w.renderer) != PrStatus_Ok) {
            w.renderer = nullptr;
        }
    }
    if (w.tree != nullptr) {
        // A compositor of the window's own, with no thread and nothing presented: render() records its frame
        // (v1: src/ui_compositor.h createUi).
        PrLayoutCompositorDesc compositor{};
        compositor.now = +[](void*) { return 0.0; };
        w.compositor = prLayoutCompositorCreate(&compositor);
        PrUiDesc ui_desc{};
        ui_desc.tree = w.tree;
        ui_desc.compositor = w.compositor;
        w.ui = prUiCreate(&ui_desc);
    }
    if (w.ui != nullptr) {
        // The kit needs a theme to exist; no frame is drawn with this one: frame() waits for the game's (set_theme).
        const PrKitTheme placeholder = prKitThemeStudio(PrKitThemeVariant_Dark, w.fonts);
        w.kit = prKitCreate(w.ui, &placeholder);
        if (w.kit != nullptr && w.textures != nullptr) prKitSetTextures(w.kit, w.textures);
    }
    w.display = prAppDisplayDefault();
    w.display.pixelRatio = w.ratio;
}

PraxWindow::~PraxWindow() = default;

bool PraxWindow::ready() const noexcept {
    const Impl& w = *impl_;
    return w.system != nullptr && w.fonts != nullptr && w.shaper != nullptr && w.tree != nullptr && w.ui != nullptr &&
           w.kit != nullptr && w.renderer != nullptr;
}

bool PraxWindow::set_theme(std::string_view theme_json, std::string& error) {
    Impl& w = *impl_;
    if (w.kit == nullptr) {
        error = "no kit";
        return false;
    }
    // The same theme again changes nothing: setting it would make the kit's fonts and looks again every frame.
    if (w.themed && theme_json == w.theme_json) return true;
    jl::JsonValue spec;
    if (!jl::parse_json(theme_json, spec, error)) return false;
    if (spec.as_object() == nullptr) {
        error = "a kit theme is an object";
        return false;
    }
    Reader r;
    std::optional<PrKitThemeVariant> variant;
    if (!r.choice(spec, "variant", kVariants, variant, "theme")) {
        error = r.error;
        return false;
    }
    if (!variant) {
        error = "theme.variant is missing: dark or light";
        return false;
    }
    PrKitTheme theme = prKitThemeStudio(*variant, w.fonts);
    if (const auto* palette = field(spec, "palette")) {
        if (palette->as_object() == nullptr) {
            error = "theme.palette is not an object";
            return false;
        }
        for (const auto& [name, value] : *palette->as_object()) {
            PrColor* slot = palette_slot(theme.palette, name);
            const auto* hex = value.as_string();
            const auto parsed = hex != nullptr ? parse_color(*hex) : std::nullopt;
            if (slot == nullptr || !parsed) {
                error = "theme.palette." + name + " is not a kit slot with a #rrggbb[aa] colour";
                return false;
            }
            *slot = *parsed;
        }
    }
    if (const auto* types = field(spec, "types")) {
        if (types->as_object() == nullptr) {
            error = "theme.types is not an object";
            return false;
        }
        for (const auto& [name, value] : *types->as_object()) {
            std::optional<PrKitTextRole> role;
            for (const auto& [n, v] : kRoles) {
                if (n == name) role = v;
            }
            if (!role) {
                error = "theme.types." + name + " is not a kit text role";
                return false;
            }
            const std::string at = "theme.types." + name;
            std::optional<double> size, line_height, weight, spacing;
            std::optional<bool> mono, italic;
            if (!r.number(value, "size", 0.01, kMaxTextSize, size, at) ||
                !r.number(value, "line_height", 0.01, kMaxTextSize * 4, line_height, at) ||
                !r.number(value, "weight", 1, 1000, weight, at) ||
                !r.number(value, "letter_spacing", -100, 100, spacing, at) || !r.flag(value, "mono", mono, at) ||
                !r.flag(value, "italic", italic, at)) {
                error = r.error;
                return false;
            }
            PrKitType& type = theme.types[*role];
            if (size) type.size = static_cast<float>(*size);
            if (line_height) type.lineHeight = static_cast<float>(*line_height);
            if (weight) type.weight = static_cast<float>(*weight);
            if (spacing) type.letterSpacing = static_cast<float>(*spacing);
            if (mono) type.mono = *mono;
            if (italic) type.italic = *italic;
        }
    }
    const auto family = [&](const std::string& name) {
        for (const auto& [n, g] : kGenerics) {
            if (n == name) return prFontFamilyGeneric(g);
        }
        return prFontFamilyFromName(PrStringView(name.data(), name.size()));
    };
    w.ui_family = text_or(spec, "ui_family");
    w.mono_family = text_or(spec, "mono_family");
    w.default_family = text_or(spec, "default_family");
    if (!w.ui_family.empty()) theme.ui = family(w.ui_family);
    if (!w.mono_family.empty()) theme.mono = family(w.mono_family);
    if (!w.default_family.empty() && w.fonts != nullptr) prFontSetSetDefaultFamily(w.fonts, family(w.default_family));
    prKitSetTheme(w.kit, &theme);
    w.theme_json.assign(theme_json.data(), theme_json.size());
    w.themed = true;
    return true;
}

bool PraxWindow::frame(std::string_view view_json, double time_s, float width, float height, std::string& error) {
    Impl& w = *impl_;
    if (!ready()) {
        error = "Prax gave no font system, shaper, layout tree, UI context, kit or renderer";
        return false;
    }
    if (!w.themed) {
        error = "no kit theme yet: the game's theme comes first (set_theme)";
        return false;
    }
    if (!std::isfinite(width) || !std::isfinite(height) || width < 0.0f || height < 0.0f || width > kMaxLength ||
        height > kMaxLength) {
        error = "the frame's size is not finite or out of its range";
        return false;
    }
    jl::JsonValue json;
    if (!jl::parse_json(view_json, json, error)) return false;
    Reader r;
    NodeSpec view;
    if (!read_node(r, json, view, "tree")) {
        error = r.error;
        return false;
    }
    if (view.kind != NodeSpec::Kind::Panel) {
        error = "the tree's root is a panel";
        return false;
    }
    w.view = std::move(view);
    w.have_view = true;
    w.width = width;
    w.height = height;
    return refresh(time_s, error);
}

bool PraxWindow::refresh(double time_s, std::string& error) {
    Impl& w = *impl_;
    if (!ready() || !w.have_view) {
        error = "no kit tree to draw";
        return false;
    }
    // What the person did is this round's: a choice an earlier event made is not reported again.
    w.chosen.reset();
    w.moved.reset();
    w.time = time_s;
    w.extent = PrVec2{w.width, w.height};
    PrUiFrameDesc desc{};
    desc.time = time_s;
    desc.delta = 0.0;
    desc.extent = w.extent;
    desc.display = w.display;
#if defined(NEXUS_PRAX_UPSTREAM)
    prUiSetRoundLimit(w.ui, 4);
#else
    desc.maxRounds = 4;
#endif
    prUiFrame(w.ui, &desc, [](void* context, PrUi*, const PrUiRound*) { static_cast<Impl*>(context)->build(); },
              &w);
    // A strip the tree no longer declares is let go, with its kit tabs.
    for (auto it = w.strips.begin(); it != w.strips.end();) {
        if (w.declared.count(it->first) != 0) {
            ++it;
            continue;
        }
        prKitTabsDestroy(it->second);
        w.strip_ids.erase(it->first);
        w.selected_since.erase(it->first);
        it = w.strips.erase(it);
    }
    return true;
}

void PraxWindow::pointer(Pointer kind, float x, float y) {
    Impl& w = *impl_;
    if (w.ui == nullptr || !std::isfinite(x) || !std::isfinite(y)) return;
    PrAppEvent e{};
    switch (kind) {
    case Pointer::Move: e.kind = PrAppEventKind_PointerMove; break;
    case Pointer::Down: e.kind = PrAppEventKind_PointerDown; break;
    case Pointer::Up: e.kind = PrAppEventKind_PointerUp; break;
    case Pointer::Cancel: e.kind = PrAppEventKind_PointerCancel; break;
    case Pointer::Leave: e.kind = PrAppEventKind_PointerLeave; break;
    }
    e.pointer.position = PrVec2{x, y};
    e.pointer.primary = true;
    e.pointer.type = PrAppPointerType_Mouse;
    e.pointer.clicks = kind == Pointer::Down ? 1u : 0u;
    prUiPushEvent(w.ui, kPrUiViewportMain, &e);
}

void PraxWindow::key(Key k) {
    Impl& w = *impl_;
    if (w.ui == nullptr) return;
    PrAppEvent e{};
    switch (k) {
    case Key::Left: e.keyboard.key = PrAppKey_Left; break;
    case Key::Right: e.keyboard.key = PrAppKey_Right; break;
    case Key::Home: e.keyboard.key = PrAppKey_Home; break;
    case Key::End: e.keyboard.key = PrAppKey_End; break;
    }
    e.kind = PrAppEventKind_KeyDown;
    prUiPushEvent(w.ui, kPrUiViewportMain, &e);
    e.kind = PrAppEventKind_KeyUp;
    prUiPushEvent(w.ui, kPrUiViewportMain, &e);
}

std::optional<std::string> PraxWindow::focused_tab() const {
    const Impl& w = *impl_;
    if (w.ui == nullptr) return std::nullopt;
    const PrLayoutNode focus = prUiFocus(w.ui);
    for (const auto& [node, id] : w.tab_nodes) {
        if (node == focus) return id;
    }
    return std::nullopt;
}

void PraxWindow::blur() {
    Impl& w = *impl_;
    if (w.ui != nullptr && focused_tab()) prUiSetFocus(w.ui, kPrLayoutNodeNone);
}

std::optional<std::string> PraxWindow::chosen_tab() const { return impl_->chosen; }

std::optional<std::pair<std::string, std::size_t>> PraxWindow::moved_tab() const { return impl_->moved; }

std::size_t PraxWindow::strip_count() const noexcept { return impl_->strips.size(); }

bool PraxWindow::render(Pixels& out, std::string& error, std::uint32_t max_rows) {
    Impl& w = *impl_;
    if (!ready() || !w.have_view) {
        error = "nothing drawn yet";
        return false;
    }
    PrDrawList* list = prDrawListCreate();
    // The last frame committed the tree's scene to the compositor, whose frame records it in the target's pixels
    // (v1: src/offscreen.cpp render).
#if defined(NEXUS_PRAX_UPSTREAM)
    prLayoutCompositorPlay(prUiCompositor(w.ui), 0, prAffine2Identity(), list);
#else
    prLayoutCompositorPlay(prUiCompositor(w.ui), 0, list);
#endif
    out.width_px = static_cast<std::uint32_t>(std::lround(w.extent.x * w.ratio));
    out.height_px = static_cast<std::uint32_t>(std::lround(w.extent.y * w.ratio));
    if (max_rows != 0 && max_rows < out.height_px) out.height_px = max_rows;
    out.rgba.assign(static_cast<std::size_t>(out.width_px) * out.height_px * 4u, 0);
    PrPixels pixels{out.rgba.data(), static_cast<std::size_t>(out.width_px) * 4u, PrUVec2{out.width_px, out.height_px}};
    const PrStatus status = prDrawRendererRenderPixels(w.renderer, list, pixels, PrPixelFormat_Rgba8);
    prDrawListRelease(list);
    if (status != PrStatus_Ok) {
        error = "Prax's CPU renderer failed (status " + std::to_string(static_cast<int>(status)) + ")";
        return false;
    }
    return true;
}

std::optional<NodeBox> PraxWindow::box(std::string_view key) const {
    for (auto& b : boxes()) {
        if (b.key == key) return b;
    }
    return std::nullopt;
}

std::vector<NodeBox> PraxWindow::boxes() const {
    Impl& w = *impl_;
    std::vector<NodeBox> out;
    for (const auto& k : w.keyed) {
        const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(w.tree, k.node, PrLayoutCoordinates_Viewport));
        out.push_back(NodeBox{k.key, r.left, r.top, r.right - r.left, r.bottom - r.top, k.text});
    }
    return out;
}

}  // namespace nexus::app::window_prax
