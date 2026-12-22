// The Prax window's engine half (prax_window.h). Each node kind of the game's kit tree is one Prax kit call, done the
// way v1.0.80's view does it (src/view.cpp: strip, windowTheme; src/offscreen.cpp: the headless frame). The values
// (sizes, colours, words, roles, order) all come from the tree; a value the tree leaves out is Prax's own default,
// never one of ours.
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
#include "pr/texture_cache.h"
#include "pr/ui.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::window_prax {

namespace {

namespace jl = nexus::starlark::detail;

// ---- reading the game's JSON -------------------------------------------------------------------------------------

const jl::JsonValue* field(const jl::JsonValue& node, const char* name) {
    const auto* object = node.as_object();
    if (object == nullptr) return nullptr;
    const auto found = object->find(name);
    return found == object->end() ? nullptr : &found->second;
}

std::optional<double> number(const jl::JsonValue& node, const char* name) {
    const auto* value = field(node, name);
    if (value == nullptr) return std::nullopt;
    if (const auto* d = std::get_if<double>(&value->data)) return *d;
    if (const auto* i = std::get_if<std::int64_t>(&value->data)) return static_cast<double>(*i);
    return std::nullopt;
}

std::string text(const jl::JsonValue& node, const char* name) {
    const auto* value = field(node, name);
    const auto* s = value != nullptr ? value->as_string() : nullptr;
    return s != nullptr ? *s : std::string();
}

std::optional<bool> flag(const jl::JsonValue& node, const char* name) {
    const auto* value = field(node, name);
    if (value == nullptr) return std::nullopt;
    if (const auto* b = std::get_if<bool>(&value->data)) return *b;
    return std::nullopt;
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// "#rrggbb" or "#rrggbbaa", sRGB, straight alpha.
std::optional<PrColor> color(std::string_view hex) {
    if ((hex.size() != 7 && hex.size() != 9) || hex[0] != '#') return std::nullopt;
    std::uint32_t value = 0;
    for (std::size_t i = 1; i < hex.size(); ++i) {
        const int d = hex_digit(hex[i]);
        if (d < 0) return std::nullopt;
        value = (value << 4) | static_cast<std::uint32_t>(d);
    }
    return hex.size() == 7 ? prColorFromHex(value) : prColorFromHexAlpha(value);
}

std::optional<PrColor> color_field(const jl::JsonValue& node, const char* name) {
    const auto* value = field(node, name);
    const auto* s = value != nullptr ? value->as_string() : nullptr;
    return s != nullptr ? color(*s) : std::nullopt;
}

// The kit's text roles by the names the game uses (pr/kit_theme.h PrKitTextRole).
std::optional<PrKitTextRole> role_named(std::string_view name) {
    static const std::pair<std::string_view, PrKitTextRole> kRoles[] = {
        {"body", PrKitTextRole_Body},
        {"body_small", PrKitTextRole_BodySmall},
        {"strong", PrKitTextRole_Strong},
        {"body_italic", PrKitTextRole_BodyItalic},
        {"heading", PrKitTextRole_Heading},
        {"title", PrKitTextRole_Title},
        {"display", PrKitTextRole_Display},
        {"caption", PrKitTextRole_Caption},
        {"meta", PrKitTextRole_Meta},
        {"mono", PrKitTextRole_Mono},
        {"mono_strong", PrKitTextRole_MonoStrong},
        {"mono_num", PrKitTextRole_MonoNum},
    };
    for (const auto& [n, role] : kRoles) {
        if (n == name) return role;
    }
    return std::nullopt;
}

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

PrUiKey key_of(std::string_view key) {
    return prHashString(PrStringView(key.data(), key.size()), 0);
}

// A kit tab's id: nonzero, from the game's id for it.
std::uint64_t tab_id(std::string_view id) {
    const std::uint64_t h = prHashString(PrStringView(id.data(), id.size()), 0x4e78546162u);
    return h == 0 ? 1 : h;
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
    PrAppDisplay display{};
    PrVec2 extent{0, 0};
    std::string ui_family;      // the theme's families name these (PrFontFamily holds a view)
    std::string mono_family;
    std::map<std::string, PrKitTabs*> strips;   // a tab strip's tabs, by the strip's key, across frames
    std::map<std::string, std::map<std::uint64_t, std::string>> strip_ids;  // kit tab id to the game's, by strip
    std::map<std::string, std::string> chosen;  // a tab the kit selected on input, by strip, until the next tree
    float width = 0.0f;                         // the last frame's logical size
    float height = 0.0f;
    jl::JsonValue view;                         // the tree this frame declares
    struct Keyed {
        std::string key;
        PrLayoutNode node;
        std::string text;
    };
    std::vector<Keyed> keyed;                   // the last round's keyed nodes

    ~Impl() {
        for (auto& [key, tabs] : strips) prKitTabsDestroy(tabs);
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

    void remember(const jl::JsonValue& node, PrLayoutNode at, std::string drawn = {}) {
        const std::string key = text(node, "key");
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

    PrLayoutNode label(PrLayoutNode parent, const jl::JsonValue& node) {
        const std::string words = text(node, "text");
        const auto role = role_named(text(node, "role")).value_or(PrKitTextRole_Body);
        const PrKitTextStyle style{.role = role, .tone = PrKitTone_Primary, .wrap = PrKitWrap_Nowrap,
                                   .align = PrKitTextAlign_Start, .preserve = false};
        const PrLayoutNode at = prKitLabel(kit, parent, PrKitLabel{.key = key_of(text(node, "key")),
                                           .text = PrStringView(words.data(), words.size())}, style);
        if (const auto ink = color_field(node, "ink")) set_ink(at, *ink);
        remember(node, at, words);
        return at;
    }

    // The strip's kit tabs hold exactly `ids`, in that order, with `selected` chosen (v1: src/view.cpp syncTabs).
    PrKitTabs* sync_tabs(const std::string& strip_key, const std::vector<std::uint64_t>& ids, std::uint64_t selected) {
        auto& tabs = strips[strip_key];
        if (tabs == nullptr) tabs = prKitTabsCreate();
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
        if (selected != 0) prKitTabsSelect(tabs, selected);
        return tabs;
    }

    void tab_strip(PrLayoutNode parent, const jl::JsonValue& node) {
        const auto* list = field(node, "tabs");
        const auto* tabs_json = list != nullptr ? list->as_array() : nullptr;
        std::vector<std::uint64_t> ids;
        std::uint64_t selected = 0;
        if (tabs_json != nullptr) {
            for (const auto& tab : *tabs_json) {
                ids.push_back(tab_id(text(tab, "id")));
                if (flag(tab, "selected").value_or(false)) selected = ids.back();
            }
        }
        const std::string strip_key = text(node, "key");
        auto& names = strip_ids[strip_key];
        names.clear();
        if (tabs_json != nullptr) {
            for (std::size_t i = 0; i < tabs_json->size(); ++i) names[ids[i]] = text((*tabs_json)[i], "id");
        }
        PrKitTabs* tabs = sync_tabs(strip_key, ids, selected);
        const PrLayoutNode strip = prKitTabStrip(kit, parent,
            PrKitTabStrip{.key = key_of(strip_key), .tabs = tabs, .group = 0, .reorderable = false,
                          .collapsesSingle = false, .disabled = false},
            PrKitChoiceStyle{.size = PrKitControlSize_Lg, .direction = PrKitDirection_Row});
        PrKitPlace place{};
        if (const auto h = number(node, "height")) place.height = prKitPx(static_cast<float>(*h));
        place.flex = PrKitFlex_Fixed;
        prKitPlace(kit, strip, place);
        if (flag(node, "grow").value_or(false)) set_grow(strip);
        remember(node, strip);
        if (tabs_json == nullptr) return;
        for (std::size_t i = 0; i < tabs_json->size(); ++i) {
            const auto& spec = (*tabs_json)[i];
            const PrLayoutNode tab = prKitTab(kit, strip, PrKitTab{.id = ids[i], .disabled = false});
            const auto background = color_field(spec, "background");
            const auto radius = number(spec, "radius");
            const bool rule = flag(spec, "bottom_rule").value_or(true);
            if (background || radius || !rule) {
                restyle(tab, [&](PrLayoutStyle& record) {
                    auto& group = record.groups[PrLayoutGroup_Decoration];
                    auto decoration = prLayoutDecorationStyleRecord(tree, group);
                    if (background) decoration.background = prColor16FromColor(*background);
                    if (radius) {
                        for (auto& corner : decoration.radii) corner = px_length(static_cast<float>(*radius));
                    }
                    if (!rule) decoration.borderStyle[PrRectSide_Bottom] = PrDrawBorderStyle_None;
                    group = prLayoutDecorationStyleIntern(tree, &decoration);
                });
            }
            PrKitPlace tab_place{};
            if (const auto h = number(spec, "height")) tab_place.height = prKitPx(static_cast<float>(*h));
            if (const auto m = number(spec, "margin_left")) tab_place.margin.left = static_cast<float>(*m);
            if (text(spec, "align") == "center") tab_place.align = PrKitAlign_Center;
            prKitPlace(kit, tab, tab_place);
            keyed.push_back(Keyed{"tab:" + text(spec, "id"), tab, {}});
            if (const auto* l = field(spec, "label")) {
                const std::string words = text(*l, "text");
                const auto role = role_named(text(*l, "role")).value_or(PrKitTextRole_Body);
                const PrKitTextStyle style{.role = role, .tone = PrKitTone_Primary, .wrap = PrKitWrap_Nowrap,
                                           .align = PrKitTextAlign_Start, .preserve = false};
                const PrLayoutNode at = prKitLabel(kit, tab, PrKitLabel{.key = key_of("label:" + text(spec, "id")),
                                                   .text = PrStringView(words.data(), words.size())}, style);
                if (const auto ink = color_field(*l, "ink")) set_ink(at, *ink);
                keyed.push_back(Keyed{"tab:" + text(spec, "id") + ":label", at, words});
            }
        }
        // A click on a tab, or Left or Right on a focused one, selects it in the kit as the strip is declared; the
        // choice goes to the engine, which makes it the window's (v1: src/view.cpp strip, "made through the model's
        // select_tab"). The next round puts the game's selection back until the game's next tree has the choice.
        const std::uint64_t now = prKitTabsSelected(tabs);
        if (now != 0 && now != selected) {
            const auto name = names.find(now);
            if (name != names.end()) chosen[strip_key] = name->second;
        }
    }

    void children(PrLayoutNode parent, const jl::JsonValue& node) {
        const auto* list = field(node, "children");
        const auto* items = list != nullptr ? list->as_array() : nullptr;
        if (items == nullptr) return;
        for (const auto& child : *items) declare(parent, child);
    }

    void declare(PrLayoutNode parent, const jl::JsonValue& node) {
        const std::string kind = text(node, "kind");
        if (kind == "row" || kind == "column") {
            PrKitBoxStyle style{};
            style.direction = kind == "row" ? PrKitDirection_Row : PrKitDirection_Column;
            if (const auto g = number(node, "gap")) style.gap = static_cast<float>(*g);
            if (const auto p = number(node, "padding")) style.padding = prKitEdgesAll(static_cast<float>(*p));
            const PrLayoutNode box = prKitBox(kit, parent, PrKitBox{.key = key_of(text(node, "key")), .disabled = false},
                                              style);
            remember(node, box);
            children(box, node);
        } else if (kind == "tab_strip") {
            tab_strip(parent, node);
        } else if (kind == "label") {
            label(parent, node);
        }
        // A kind this engine does not know draws nothing: a newer script over an older engine shows what it can.
    }

    void build() {
        keyed.clear();
        PrKitPanelStyle style{};
        style.box.overflow = PrKitOverflow_Clip;
        style.box.place.width = prKitPercent(100);
        style.box.place.height = prKitPercent(100);
        style.background = text(view, "background") == "app" ? PrKitBackground_App : PrKitBackground_None;
        const PrLayoutNode root = prKitPanel(kit, kPrLayoutNodeNone, PrKitBox{.key = key_of(text(view, "key")),
                                             .disabled = false}, style);
        remember(view, root);
        children(root, view);
    }
};

PraxWindow::PraxWindow(float pixel_ratio) : impl_(std::make_unique<Impl>()) {
    Impl& w = *impl_;
    w.ratio = pixel_ratio > 0.0f ? pixel_ratio : 1.0f;
    w.system = prFontSystemCreate(PrFontSystemBackend_Default);
    w.fonts = prFontSetCreate(nullptr);
    if (w.fonts != nullptr) {
        prFontSetSetSystem(w.fonts, w.system);
        prFontSetSetDefaultFamily(w.fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
    }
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
        const PrKitTheme theme = prKitThemeStudio(PrKitThemeVariant_Dark, w.fonts);
        w.kit = prKitCreate(w.ui, &theme);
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
    jl::JsonValue spec;
    if (!jl::parse_json(theme_json, spec, error)) return false;
    if (spec.as_object() == nullptr) {
        error = "a kit theme is an object";
        return false;
    }
    const auto variant = text(spec, "variant") == "light" ? PrKitThemeVariant_Light : PrKitThemeVariant_Dark;
    PrKitTheme theme = prKitThemeStudio(variant, w.fonts);
    if (const auto* palette = field(spec, "palette"); palette != nullptr && palette->as_object() != nullptr) {
        for (const auto& [name, value] : *palette->as_object()) {
            PrColor* slot = palette_slot(theme.palette, name);
            const auto* hex = value.as_string();
            const auto parsed = hex != nullptr ? color(*hex) : std::nullopt;
            if (slot == nullptr || !parsed) {
                error = "palette." + name + " is not a kit slot with a #rrggbb[aa] colour";
                return false;
            }
            *slot = *parsed;
        }
    }
    if (const auto* types = field(spec, "types"); types != nullptr && types->as_object() != nullptr) {
        for (const auto& [name, value] : *types->as_object()) {
            const auto role = role_named(name);
            if (!role) {
                error = "types." + name + " is not a kit text role";
                return false;
            }
            PrKitType& type = theme.types[*role];
            if (const auto v = number(value, "size")) type.size = static_cast<float>(*v);
            if (const auto v = number(value, "line_height")) type.lineHeight = static_cast<float>(*v);
            if (const auto v = number(value, "weight")) type.weight = static_cast<float>(*v);
            if (const auto v = number(value, "letter_spacing")) type.letterSpacing = static_cast<float>(*v);
            if (const auto v = flag(value, "mono")) type.mono = *v;
            if (const auto v = flag(value, "italic")) type.italic = *v;
        }
    }
    w.ui_family = text(spec, "ui_family");
    w.mono_family = text(spec, "mono_family");
    if (!w.ui_family.empty()) theme.ui = prFontFamilyFromName(PrStringView(w.ui_family.data(), w.ui_family.size()));
    if (!w.mono_family.empty()) {
        theme.mono = prFontFamilyFromName(PrStringView(w.mono_family.data(), w.mono_family.size()));
    }
    prKitSetTheme(w.kit, &theme);
    return true;
}

bool PraxWindow::frame(std::string_view view_json, double time_s, float width, float height, std::string& error) {
    Impl& w = *impl_;
    if (!ready()) {
        error = "Prax gave no font system, shaper, layout tree, UI context, kit or renderer";
        return false;
    }
    jl::JsonValue view;
    if (!jl::parse_json(view_json, view, error)) return false;
    if (view.as_object() == nullptr) {
        error = "a kit tree is an object";
        return false;
    }
    w.view = std::move(view);
    w.chosen.clear();
    w.width = width;
    w.height = height;
    return refresh(time_s, error);
}

bool PraxWindow::refresh(double time_s, std::string& error) {
    Impl& w = *impl_;
    if (!ready() || w.view.as_object() == nullptr) {
        error = "no kit tree to draw";
        return false;
    }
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
    return true;
}

void PraxWindow::pointer(Pointer kind, float x, float y) {
    Impl& w = *impl_;
    if (w.ui == nullptr) return;
    PrAppEvent e{};
    switch (kind) {
    case Pointer::Move: e.kind = PrAppEventKind_PointerMove; break;
    case Pointer::Down: e.kind = PrAppEventKind_PointerDown; break;
    case Pointer::Up: e.kind = PrAppEventKind_PointerUp; break;
    case Pointer::Cancel: e.kind = PrAppEventKind_PointerCancel; break;
    }
    e.pointer.position = PrVec2{x, y};
    e.pointer.primary = true;
    e.pointer.type = PrAppPointerType_Mouse;
    e.pointer.clicks = kind == Pointer::Down ? 1u : 0u;
    prUiPushEvent(w.ui, kPrUiViewportMain, &e);
}

std::optional<std::string> PraxWindow::chosen_tab(std::string_view strip_key) const {
    const Impl& w = *impl_;
    const auto found = w.chosen.find(std::string(strip_key));
    if (found == w.chosen.end()) return std::nullopt;
    return found->second;
}

bool PraxWindow::render(Pixels& out, std::string& error, std::uint32_t max_rows) {
    Impl& w = *impl_;
    if (!ready()) {
        error = "Prax gave no renderer";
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
