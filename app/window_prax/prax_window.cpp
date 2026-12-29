// The Prax window's engine half (prax_window.h): the game's tree, held as elements (elements/element.h), run through
// Prax's rounds and drawn on its CPU renderer, the way v1.0.80 draws a frame that no window presents
// (src/offscreen.cpp, src/ui_compositor.h; the theme: src/view.cpp windowTheme).
//
// The engine chooses nothing: every value is a field of the game's tree or theme, and one the game leaves out is Prax's
// own default. The game's JSON is not trusted: a tree or theme with a value that is not known, not finite or out of its
// range is refused whole, with the reason, and the last good one stays drawn.
//
// No count of nodes or tabs is capped here (no cap but 1,024 children, the work's rule 8): the tree is the output of
// the game's own Starlark, whose evaluation is bounded by its limits (StarlarkHost EvalLimits: steps and heap), and its
// depth by the JSON reader's.
#include "prax_window.h"

#include "elements/element.h"
#include "elements/kit_names.h"
#include "input_events.h"

#include "app/engine/window_keys.h"

#include "pr/app_display.h"
#include "pr/app_user_preferences.h"
#include "pr/app_window.h"
#include "pr/compress_select.h"
#include "pr/draw.h"
#include "pr/draw_glyph.h"
#include "pr/draw_list.h"
#include "pr/draw_renderer.h"
#include "pr/draw_select.h"
#include "pr/geom.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/image_select.h"
#include "pr/layout_compositor.h"
#include "pr/layout_query.h"
#include "pr/svg_glyph.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include "gpu_frame.h"
#endif

namespace nexus::app::window_prax {

namespace {

const engine::WindowFacts kNoFacts;

// Whether Command, by key position (app/engine/window_keys.h), is held with a key event: not with its own press or
// release (v1: src/view.cpp routeSessionMenu, isCommandKey).
bool command_held(const core::interface::Input& input) {
    namespace mod = core::interface::mod;
#if defined(__APPLE__)
    const bool own = input.key_sym == 0xFFEBu || input.key_sym == 0xFFECu;   // as core names it (X11's Super)
    return !own && (input.modifiers & mod::super) != 0;
#elif defined(_WIN32)
    const bool own = input.key_sym == 0x12u || input.key_sym == 0xA4u || input.key_sym == 0xA5u;   // VK_MENU
    return !own && (input.modifiers & mod::alt) != 0;
#else
    const bool own = input.key_sym == 0xFFE9u || input.key_sym == 0xFFEAu;   // Alt
    return !own && (input.modifiers & mod::alt) != 0;
#endif
}
engine::WindowEdits g_no_edits;   // holds nothing and does nothing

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

}  // namespace

struct PraxWindow::Impl {
    float ratio = 1.0f;
    PrFontSystem* system = nullptr;
    PrFontSet* fonts = nullptr;
    PrTextShaper* shaper = nullptr;
    PrLayoutTree* tree = nullptr;
    PrLayoutCompositor* compositor = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    PrCompressCodecSet* compress = nullptr;
    PrImageCodecSet* images = nullptr;
    PrGpuDevice* device = nullptr;
    PrTextureCache* textures = nullptr;
    PrDrawGlyphDecoder* glyphs = nullptr;
    PrDrawRenderer* renderer = nullptr;
#if defined(__APPLE__)
    std::unique_ptr<GpuFrame> gpu;                       // the window is drawn by the GPU: `device` is its device
    bool warmed[2] = {false, false};                     // its pipelines are made, for 8 bits a channel and for half floats
#endif
    PrAppDisplay display{};
    PrAppUserPreferences preferences = prAppUserPreferencesDefault();
    PrVec2 extent{0, 0};
    double time_s = 0.0;
    bool themed = false;                                 // a theme has been set: no frame is drawn before one
    bool ran = false;                                    // a tree has been laid out
    Element* captured = nullptr;                         // the element whose event() took the press being held
    std::optional<engine::KeyHolder> told_keys;          // who has the keys, as the host says; none told: the first of what is open here
    engine::KeyHolder keys = engine::KeyHolder::Window;  // for the input being offered
    std::string field;                                   // the name of the field that has, or last had, the keyboard
    std::string kept_field;                              // the name of the field that had the keyboard before something came over it
    bool stale = false;                                  // the tree in force is newer than the one laid out
    std::string theme_json;                              // the theme in force, as the game wrote it
    std::string ui_family, mono_family, default_family;  // the theme's families name these (PrFontFamily holds a view)
    std::unique_ptr<Frame> frame = std::make_unique<Frame>();
    // The element that takes this key or text for a node of its that has the keyboard, or null.
    const Element* key_taker(const core::interface::Input& input) const;
    std::unique_ptr<ElementTree> elements = std::make_unique<ElementTree>();

    ~Impl() {
        elements.reset();   // what they hold of the kit's and the cache's goes first
        frame.reset();
#if defined(__APPLE__)
        if (gpu) gpu->stop();
#endif
        prDrawRendererDestroy(renderer);
        prKitDestroy(kit);
        prUiDestroy(ui);
        prLayoutCompositorDestroy(compositor);
        prLayoutTreeDestroy(tree);
        prDrawGlyphDecoderDestroy(glyphs);
        prTextureCacheDestroy(textures);
#if defined(__APPLE__)
        if (gpu) device = nullptr;   // its own to destroy
#endif
        prGpuDeviceDestroy(device);
        prImageCodecSetDestroy(images);
        prCompressCodecSetDestroy(compress);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }

    // The texts Prax shaped in the layout of the round just over: its own counts are of the last layout alone.
    void count_layout() {
        if (laid_out) inlines_shaped += prLayoutTreeStats(tree).inlinesShaped;
        laid_out = false;
    }
    std::uint64_t inlines_shaped = 0;
    bool laid_out = false;

    // Whether an element is told of this input: a key, text or paste, only what hears it now.
    bool hears(const Element& element, const core::interface::Input& input) const {
        using core::interface::InputKind;
        const bool key = input.kind == InputKind::key_down || input.kind == InputKind::key_up ||
                         input.kind == InputKind::text || input.kind == InputKind::paste;
        return !key || engine::hears_keys(element.key_part(), keys);
    }

    void build() {
        frame->keyed_.clear();
        frame->legacy_nodes.clear();
        if (Element* root = elements->root()) root->declare(*frame, kPrLayoutNodeNone);
    }
};

PraxWindow::PraxWindow(float pixel_ratio, bool gpu) : impl_(std::make_unique<Impl>()) {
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
#if defined(__APPLE__)
    if (gpu) {
        std::string why;
        w.gpu = GpuFrame::create(why);
        if (w.gpu) w.device = w.gpu->device();
        else std::fprintf(stderr, "nexus window: drawn on the CPU: %s\n", why.c_str());
    }
#else
    (void)gpu;
#endif
    if (w.device == nullptr) w.device = prGpuDeviceCreate(PrGpuBackend_Memory, nullptr);
    if (w.device != nullptr) {
        const PrTextureCacheDesc cache = prTextureCacheDescDefault(w.device);
        w.textures = prTextureCacheCreate(&cache);
        if (w.tree != nullptr) prLayoutTreeSetTextures(w.tree, w.textures);
        // An image's decoder, and the one that draws a glyph that is a picture (v1: src/offscreen.cpp).
        w.compress = prCompressCodecSetCreateDefault();
        w.images = w.compress != nullptr ? prImageCodecSetCreateDefault(w.compress) : nullptr;
        w.glyphs = w.images != nullptr ? prSvgGlyphDecoderCreate(w.images, w.compress, w.textures) : nullptr;
        PrDrawRendererOptions options = prDrawRendererOptionsDefault();
        options.glyphDecoder = w.glyphs;
#if defined(__APPLE__)
        std::string why;
        if (w.gpu && !w.gpu->start(w.glyphs, why)) std::fprintf(stderr, "nexus window: %s\n", why.c_str());
        if (!w.gpu)
#endif
        if (prDrawRendererCreate(PrDrawRendererBackend_Cpu, w.device, &options, &w.renderer) != PrStatus_Ok) {
            w.renderer = nullptr;
        }
    }
    if (w.tree != nullptr) {
        // A compositor of the window's own, with no thread and nothing presented: render() records its frame
        // (v1: src/ui_compositor.h createUi).
        PrLayoutCompositorDesc compositor{};
        compositor.context = &w;
        compositor.now = +[](void* self) { return static_cast<Impl*>(self)->time_s * 1000.0; };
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
    Frame& f = *w.frame;
    f.kit = w.kit;
    f.ui = w.ui;
    f.tree = w.tree;
    f.fonts = w.fonts;
    f.shaper = w.shaper;
    f.textures = w.textures;
    f.images = w.images;
    f.scale = w.ratio;
    f.facts_ = &kNoFacts;
    f.edits_ = &g_no_edits;
}

PraxWindow::~PraxWindow() = default;

bool PraxWindow::ready() const noexcept {
    const Impl& w = *impl_;
    return w.system != nullptr && w.fonts != nullptr && w.shaper != nullptr && w.tree != nullptr && w.ui != nullptr &&
           w.kit != nullptr && (w.renderer != nullptr || on_gpu());
}

bool PraxWindow::on_gpu() const noexcept {
#if defined(__APPLE__)
    return impl_->gpu != nullptr && impl_->gpu->started();
#else
    return false;
#endif
}

void PraxWindow::set_display(float headroom, float potential_headroom) {
    // As Prax's app reports a display: 1 for one that shows nothing brighter than white.
    impl_->display.headroom = headroom > 1.0f ? headroom : 1.0f;
    impl_->display.potentialHeadroom = potential_headroom > 1.0f ? potential_headroom : 1.0f;
}

bool PraxWindow::set_theme(std::string_view theme_json, std::string& error) {
    Impl& w = *impl_;
    if (w.kit == nullptr) {
        error = "no kit";
        return false;
    }
    // The same theme again changes nothing: setting it would make the kit's fonts and looks again every frame.
    if (w.themed && theme_json == w.theme_json) return true;
    JsonValue spec;
    if (!jl::parse_json(theme_json, spec, error)) return false;
    if (spec.as_object() == nullptr) {
        error = "a kit theme is an object";
        return false;
    }
    ElementTree none;
    Reader r(none);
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
    if (const auto* palette = Reader::field(spec, "palette")) {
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
    if (const auto* types = Reader::field(spec, "types")) {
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
    w.ui_family.clear();
    w.mono_family.clear();
    w.default_family.clear();
    if (!r.text(spec, "ui_family", w.ui_family, "theme") || !r.text(spec, "mono_family", w.mono_family, "theme") ||
        !r.text(spec, "default_family", w.default_family, "theme")) {
        error = r.error;
        return false;
    }
    if (!w.ui_family.empty()) theme.ui = family(w.ui_family);
    if (!w.mono_family.empty()) theme.mono = family(w.mono_family);
    if (!w.default_family.empty() && w.fonts != nullptr) prFontSetSetDefaultFamily(w.fonts, family(w.default_family));
    prKitSetTheme(w.kit, &theme);
    w.theme_json.assign(theme_json.data(), theme_json.size());
    w.themed = true;
    ++w.frame->theme;
    return true;
}

bool PraxWindow::set_tree(std::string_view view_json, std::string& error) {
    if (!read_tree(view_json, error)) return false;
    commit_tree();
    return true;
}

bool PraxWindow::read_tree(std::string_view view_json, std::string& error) {
    return impl_->elements->read(view_json, error);
}

void PraxWindow::commit_tree() {
    Impl& w = *impl_;
    w.elements->commit();
    w.stale = true;
    // An element no longer in the tree holds no press.
    const auto& live = w.elements->elements();
    if (std::find(live.begin(), live.end(), w.captured) == live.end()) w.captured = nullptr;
}

void PraxWindow::set_comfort(const engine::WindowComfort& comfort, double last_input_s) {
    auto& p = impl_->preferences;
    p.reducedMotion = comfort.reduced_motion;
    // As Prax's app reports them for macOS: one setting decides both.
    const PrAppUserPreferences own = comfort.offscreen ? PrAppUserPreferences{} : prAppUserPreferencesDefault();
    p.scrollbarsTakeSpace = comfort.overlay_scrollbars ? !*comfort.overlay_scrollbars : own.scrollbarsTakeSpace;
    p.scrollbarVisibility = !comfort.overlay_scrollbars  ? own.scrollbarVisibility
                            : *comfort.overlay_scrollbars ? PrAppScrollbarVisibility_WhileActive
                                                          : PrAppScrollbarVisibility_Always;
    impl_->frame->saving_power = comfort.saving_power;
    impl_->frame->last_input_s = last_input_s;
}

void PraxWindow::set_scale(float pixel_ratio) {
    Impl& w = *impl_;
    if (!(pixel_ratio > 0.0f) || pixel_ratio == w.ratio) return;
    w.ratio = pixel_ratio;
    w.display.pixelRatio = pixel_ratio;
    w.frame->scale = pixel_ratio;
}

void PraxWindow::set_edits(engine::WindowEdits* edits) { impl_->frame->edits_ = edits != nullptr ? edits : &g_no_edits; }

void PraxWindow::set_facts(const engine::WindowFacts* facts) {
    impl_->frame->facts_ = facts != nullptr ? facts : &kNoFacts;
}

void PraxWindow::set_page_host(const PageHost* host) { impl_->frame->page_host = host; }

void PraxWindow::set_legacy(const engine::LegacyPicture& picture) { impl_->frame->legacy = picture; }

bool PraxWindow::run(double time_s, float width, float height, std::string& error) {
    Impl& w = *impl_;
    if (!ready()) {
        error = "Prax gave no font system, shaper, layout tree, UI context, kit or renderer";
        return false;
    }
    if (!w.themed) {
        error = "no kit theme yet: the game's theme comes first (set_theme)";
        return false;
    }
    if (w.elements->root() == nullptr) {
        error = "no kit tree to draw";
        return false;
    }
    if (!std::isfinite(width) || !std::isfinite(height) || width < 0.0f || height < 0.0f || width > kMaxLength ||
        height > kMaxLength) {
        error = "the frame's size is not finite or out of its range";
        return false;
    }
    Frame& f = *w.frame;
    w.time_s = f.time_s = time_s;
    w.extent = PrVec2{width, height};
    f.width = width;
    f.height = height;
    ++f.serial;
    for (int pass = 0; pass < 2; ++pass) {
        f.again_ = false;
        PrUiFrameDesc desc{};
        desc.time = time_s;
        desc.delta = 0.0;
        desc.extent = w.extent;
        desc.display = w.display;
        desc.preferences = w.preferences;
#if defined(NEXUS_PRAX_UPSTREAM)
        prUiSetRoundLimit(w.ui, 4);
#else
        desc.maxRounds = 4;
#endif
        w.laid_out = false;
        prUiFrame(w.ui, &desc, [](void* context, PrUi*, const PrUiRound*) {
            auto& impl = *static_cast<Impl*>(context);
            impl.count_layout();
            impl.build();
            impl.laid_out = true;   // Prax lays it out once this returns
        }, &w);
        w.count_layout();
        for (Element* element : w.elements->elements()) element->laid_out(f);
        if (!f.again_) break;
    }
    w.elements->release();
    w.ran = true;
    w.stale = false;
    settle_keys();
    for (const Element* element : w.elements->elements()) {
        if (element->key_part() == engine::KeyHolder::FindBar && element->keys_open(f)) w.field = element->given_key();
    }
    return true;
}

bool PraxWindow::frame(std::string_view view_json, double time_s, float width, float height, std::string& error) {
    if (!impl_->themed) {
        error = "no kit theme yet: the game's theme comes first (set_theme)";
        return false;
    }
    return set_tree(view_json, error) && run(time_s, width, height, error);
}

bool PraxWindow::refresh(double time_s, std::string& error) {
    impl_->frame->settling = true;
    const bool ran = run(time_s, impl_->extent.x, impl_->extent.y, error);
    impl_->frame->settling = false;
    return ran;
}

bool PraxWindow::offer(const core::interface::Input& input) {
    Impl& w = *impl_;
    if (!w.ran) return false;
    // A tree put in force since is laid out first: what an element knows of its nodes is of the tree it draws.
    std::string error;
    const auto& live = w.elements->elements();
    const bool behind = std::any_of(live.begin(), live.end(), [&](const Element* e) { return e->behind(*w.frame); });
    if ((w.stale || behind) && !refresh(w.time_s, error)) return false;
    PrAppEvent event{};
    if (!prax_event(input, event)) return false;
    if (event.kind == PrAppEventKind_KeyDown) w.frame->keys_last = true;
    if (event.kind == PrAppEventKind_PointerMove || event.kind == PrAppEventKind_PointerDown) w.frame->keys_last = false;
    using core::interface::InputKind;
    const bool key = input.kind == InputKind::key_down || input.kind == InputKind::key_up;
    w.frame->chord = key ? engine::key_chord(input) : std::string();
    w.frame->command_held = command_held(input);
    if (w.captured != nullptr && input.kind == InputKind::pointer_down && input.button == 0) {
        // Its release never came: the press it held is over before this one begins.
        PrAppEvent over{};
        over.kind = PrAppEventKind_PointerCancel;
        over.pointer = event.pointer;
        (void)std::exchange(w.captured, nullptr)->event(*w.frame, over);
    }
    const bool ends = (input.kind == InputKind::pointer_up && input.button == 0) || input.kind == InputKind::pointer_cancel;
    if (w.captured != nullptr && (ends || input.kind == InputKind::pointer_move)) {
        Element* const holder = ends ? std::exchange(w.captured, nullptr) : w.captured;
        (void)holder->event(*w.frame, event);
        if (w.frame->press_to_kit) w.captured = nullptr;
        return true;
    }
    settle_keys();
    const auto& elements = w.elements->elements();
    for (std::size_t i = elements.size(); i-- > 0;) {
        if (!w.hears(*elements[i], input) || !elements[i]->event(*w.frame, event)) continue;
        if (input.kind == InputKind::pointer_down && input.button == 0) w.captured = elements[i];
        return true;
    }
    return false;
}

void PraxWindow::let_go() {
    if (!impl_->ran) return;
    for (Element* element : impl_->elements->elements()) element->let_go(*impl_->frame);
}

// A window with no host to say who has the keys (a test's) goes by its own parts, in the same order.
void PraxWindow::settle_keys() {
    impl_->keys = impl_->told_keys ? *impl_->told_keys : keys_open().holder();
}

engine::KeysOpen PraxWindow::keys_open() {
    Impl& w = *impl_;
    engine::KeysOpen open;
    std::string error;
    if (!w.ran || (w.stale && !refresh(w.time_s, error))) return open;
    for (const Element* element : w.elements->elements()) {
        if (element->keys_open(*w.frame)) open.set(element->key_part());
    }
    return open;
}

void PraxWindow::keys_go_to(engine::KeyHolder holder) {
    Impl& w = *impl_;
    if (w.told_keys == holder) return;
    const auto before = std::exchange(w.told_keys, holder).value_or(engine::KeyHolder::Window);
    w.keys = holder;
    if (!w.ran) return;
    for (Element* element : w.elements->elements()) {
        if (element->key_part() == before) element->let_go(*w.frame);
    }
    // The field that had the keyboard when something came over it has it again after: by its name, for what stood over it
    // may have taken it out of the tree meanwhile. Unless the person has gone somewhere else.
    if (engine::tab_has_keys(before)) {
        w.kept_field = before == engine::KeyHolder::FindBar && !engine::tab_has_keys(holder) ? w.field : std::string();
    } else if (engine::tab_has_keys(holder) && !w.kept_field.empty()) {
        const PrLayoutNode kept = w.frame->find(std::exchange(w.kept_field, {}));
        const PrLayoutNode now = prUiFocus(w.ui);
        const bool gone = now == kPrLayoutNodeNone || !prLayoutNodeIsValid(w.tree, now);
        if (gone && kept != kPrLayoutNodeNone && prLayoutNodeIsValid(w.tree, kept)) {
            prUiSetFocus(w.ui, kept);
            std::string error;
            (void)refresh(w.time_s, error);
        }
    }
}

bool PraxWindow::typed(const core::interface::Input& input) {
    Impl& w = *impl_;
    PrAppEvent event{};
    if (!w.ran || !prax_event(input, event)) return false;
    settle_keys();
    const auto& elements = w.elements->elements();
    for (std::size_t i = elements.size(); i-- > 0;) {
        if (w.hears(*elements[i], input) && elements[i]->typed(*w.frame, event)) return true;
    }
    return false;
}

void PraxWindow::push(const core::interface::Input& input) {
    PrAppEvent event{};
    if (impl_->ui == nullptr || !prax_event(input, event)) return;
    event.time = impl_->time_s;   // what tells one turn of a wheel from the next
    prUiPushEvent(impl_->ui, kPrUiViewportMain, &event);
}

void PraxWindow::set_time(double time_s) { impl_->time_s = impl_->frame->time_s = time_s; }

void PraxWindow::leave() {
    PrAppEvent event{};
    event.kind = PrAppEventKind_PointerLeave;
    event.pointer.position = PrVec2{-1.0f, -1.0f};
    event.pointer.primary = true;
    event.pointer.type = PrAppPointerType_Mouse;
    if (impl_->ui != nullptr) prUiPushEvent(impl_->ui, kPrUiViewportMain, &event);
}

bool PraxWindow::take_press_to_kit() { return std::exchange(impl_->frame->press_to_kit, false); }

std::vector<std::string> PraxWindow::take_events() { return std::exchange(impl_->frame->events_, {}); }

const Element* PraxWindow::Impl::key_taker(const core::interface::Input& input) const {
    PrAppEvent event{};
    if (!ran || prUiFocus(ui) == kPrLayoutNodeNone || !prax_event(input, event)) return nullptr;
    for (const Element* element : elements->elements()) {
        if (hears(*element, input) && element->keyboard(*frame, event)) return element;
    }
    return nullptr;
}

bool PraxWindow::keyboard(const core::interface::Input& input) const { return impl_->key_taker(input) != nullptr; }

bool PraxWindow::keeps_text(const core::interface::Input& input) const {
    const Element* const taker = impl_->key_taker(input);
    return taker != nullptr && taker->keeps_text();
}

engine::WindowOutput PraxWindow::output() const {
    const Impl& w = *impl_;
    engine::WindowOutput out;
    if (!w.ran) return out;
    const PrAppOutput said = prUiOutput(w.ui);
    out.cursor = static_cast<std::uint8_t>(said.cursor);
    out.has_caret = said.hasTextInput;
    if (out.has_caret) {
        out.secret = said.textInputKind == PrAppTextInputKind_Password;
        out.caret_x = said.textInput.left;
        out.caret_y = said.textInput.top;
        out.caret_w = said.textInput.right - said.textInput.left;
        out.caret_h = said.textInput.bottom - said.textInput.top;
    }
    return out;
}

void PraxWindow::blur() {
    if (impl_->ui != nullptr) prUiSetFocus(impl_->ui, kPrLayoutNodeNone);
}

bool PraxWindow::wants_frame(double time_s) const {
    const Impl& w = *impl_;
    if (!w.ran) return false;
    for (const Element* element : w.elements->elements()) {
        if (element->wants_frame(time_s)) return true;
    }
    // Prax's own: a frame at once, or one at a time it names, for what changes by itself then.
    const auto out = prUiOutput(w.ui);
    return out.wantsFrame || (out.frameTime != 0.0 && time_s >= out.frameTime);
}

bool PraxWindow::on_legacy(float x, float y) const {
    const Impl& w = *impl_;
    if (!w.ran) return false;
    const PrLayoutNode top = w.frame->topmost(PrVec2{x, y});
    for (const PrLayoutNode page : w.frame->legacy_nodes) {
        if (w.frame->inside(top, page)) return true;
    }
    return false;
}

std::uint64_t PraxWindow::shapings() const {
    std::uint64_t made = impl_->frame->advances() + impl_->inlines_shaped;
    for (const Element* element : impl_->elements->elements()) made += element->shapings();
    return made;
}

std::size_t PraxWindow::count(std::string_view kind) const { return impl_->elements->count(kind); }

namespace {
// The last frame's picture, released by the caller. The last frame committed the tree's scene to the compositor, whose
// frame records it in the target's pixels (v1: src/offscreen.cpp render).
PrDrawList* picture_of(PrUi* ui) {
    PrDrawList* list = prDrawListCreate();
#if defined(NEXUS_PRAX_UPSTREAM)
    prLayoutCompositorPlay(prUiCompositor(ui), 0, prAffine2Identity(), list);
#else
    prLayoutCompositorPlay(prUiCompositor(ui), 0, list);
#endif
    return list;
}
}  // namespace

bool PraxWindow::render_to(const engine::FrameSurface& surface, std::string& error) {
#if defined(__APPLE__)
    Impl& w = *impl_;
    if (!on_gpu() || !w.ran) {
        error = "nothing drawn yet, or no GPU to draw it";
        return false;
    }
    // The pipelines first, once for each depth of surface: before the first frame, not in one a person waits for.
    if (!std::exchange(w.warmed[surface.half_float ? 1 : 0], true) && !w.gpu->warm(surface.half_float, error)) return false;
    PrDrawList* list = picture_of(w.ui);
    const bool drawn = w.gpu->draw(list, GpuTarget{surface.slot, surface.io_surface, surface.generation, surface.half_float}, error);
    prDrawListRelease(list);
    prTextureCacheTrim(w.textures);
    return drawn;
#else
    (void)surface;
    error = "no GPU surfaces here";
    return false;
#endif
}

bool PraxWindow::render(Pixels& out, std::string& error) {
    Impl& w = *impl_;
    if (!ready() || !w.ran || w.renderer == nullptr) {
        error = "nothing drawn yet";
        return false;
    }
    PrDrawList* list = picture_of(w.ui);
    out.width_px = static_cast<std::uint32_t>(std::lround(w.extent.x * w.ratio));
    out.height_px = static_cast<std::uint32_t>(std::lround(w.extent.y * w.ratio));
    out.rgba.assign(static_cast<std::size_t>(out.width_px) * out.height_px * 4u, 0);
    PrPixels pixels{out.rgba.data(), static_cast<std::size_t>(out.width_px) * 4u, PrUVec2{out.width_px, out.height_px}};
    const PrStatus status = prDrawRendererRenderPixels(w.renderer, list, pixels, PrPixelFormat_Rgba8);
    prDrawListRelease(list);
    prTextureCacheTrim(w.textures);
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
    const Impl& w = *impl_;
    std::vector<NodeBox> out;
    for (const auto& k : w.frame->keyed_) {
        const PrRect r = w.frame->bounds(k.node);
        out.push_back(NodeBox{k.key, r.left, r.top, r.right - r.left, r.bottom - r.top, k.shown});
    }
    return out;
}

}  // namespace nexus::app::window_prax
