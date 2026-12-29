#include "terminal.h"

#include "place.h"

#include "pr/kit_box.h"

#include "app/terminals/terminal_view.h"

#include "pr/process_backend.h"
#include "pr/raw_string.h"
#include "pr/terminal.h"
#include "pr/vterm.h"

#include <charconv>
#include <cstddef>
#include <utility>

namespace nexus::app::window_prax {

namespace {

namespace tm = nexus::app::terminals;

// The server's shell as the process Prax's terminal runs: a process of Prax's backend interface whose output is what the
// element feeds it, and whose input and size the element takes from it. One thread uses it, the window's.
struct ServerShell {
    PrProcess process;                  // first: Prax's pointer is to this
    PrProcessReceiveFn receive = nullptr;
    void* context = nullptr;
    std::string typed;                  // written by the view, not yet sent
    PrUVec2 extent{};
    bool resized = false;
    bool launched = false;
    bool destroyed = false;

    static ServerShell& of(PrProcess* p) { return *reinterpret_cast<ServerShell*>(p); }

    void feed(std::string_view bytes) {
        if (receive == nullptr || bytes.empty()) return;
        receive(context, &process, PrProcessStream_Output,
                PrByteView{reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()});
    }
};
static_assert(offsetof(ServerShell, process) == 0);

struct ServerLauncher {
    PrProcessLauncher launcher;         // first, as above
    ServerShell* shell = nullptr;
};

ServerShell make_shell() {
    ServerShell s{};
    s.process.destroyFn = [](PrProcess* p) { ServerShell::of(p).destroyed = true; };   // the element's own
    s.process.writeFn = [](PrProcess* p, PrByteView bytes) {
        ServerShell::of(p).typed.append(reinterpret_cast<const char*>(bytes.data), bytes.size);
    };
    s.process.closeInputFn = [](PrProcess*) {};
    s.process.readFn = [](PrProcess*, PrProcessStream, std::uint8_t*, std::size_t) { return std::size_t{0}; };
    s.process.stateFn = [](const PrProcess*) { return PrProcessState{}; };      // the server says when it ends
    s.process.killFn = [](PrProcess*) {};
    s.process.terminalResizeFn = [](PrProcess* p, PrUVec2 extent, PrUVec2) {
        ServerShell::of(p).extent = extent;
        ServerShell::of(p).resized = true;
    };
    s.process.idFn = [](const PrProcess*) { return std::uint32_t{0}; };
    s.process.terminalForegroundInfoFn = [](const PrProcess*, PrProcessInfoFlags, PrProcessInfo* out) -> PrStatus {
        *out = PrProcessInfo{};
        return PrStatus_NotSupported;
    };
    return s;
}

std::uint8_t byte_of(float v) {
    return static_cast<std::uint8_t>(std::lround(std::fmin(std::fmax(v, 0.0f), 1.0f) * 255.0f));
}

class Terminal final : public Element {
public:
    Terminal() : shell_(make_shell()) {
        launcher_.launcher.destroyFn = [](PrProcessLauncher*) {};
        launcher_.launcher.launchFn = [](PrProcessLauncher* l, const PrProcessDesc* desc, PrProcess** out) -> PrStatus {
            ServerShell& s = *reinterpret_cast<ServerLauncher*>(l)->shell;
            s.receive = desc->receive;
            s.context = desc->receiveContext;
            s.extent = desc->terminalExtent;
            s.resized = s.launched = true;
            *out = &s.process;
            return PrStatus_Ok;
        };
        launcher_.shell = &shell_;
    }
    ~Terminal() override { prTerminalDestroy(view_); }

    bool read(Reader& r, const JsonValue& node, const std::string& where) override {
        next_ = {};
        if (given_key().empty()) return r.fail(where + " has no key");
        std::string tab;
        if (!r.text(node, "tab", tab, where) || !r.flag(node, "shown", next_.shown, where) ||
            !r.flag(node, "focus", next_.focus, where) || !r.number(node, "size", 1.0, kMaxTextSize, next_.size, where) ||
            !r.text(node, "family", next_.family, where) || !r.color(node, "background", next_.background, where) ||
            !next_.place.read(r, node, where)) {
            return false;
        }
        const auto got = std::from_chars(tab.data(), tab.data() + tab.size(), next_.tab);
        if (got.ec != std::errc{} || got.ptr != tab.data() + tab.size() || next_.tab == 0) {
            return r.fail(where + ".tab is not a tab's id");
        }
        return true;
    }

    void commit() override {
        font_due_ = font_due_ || next_.size != spec_.size || next_.family != spec_.family;
        if (next_.tab != spec_.tab) {
            held_.reset();              // another terminal's: painted afresh
            told_ended_ = false;
        }
        spec_ = next_;
    }

    void declare(Frame& f, PrLayoutNode parent) override {
        const bool shown = spec_.shown.value_or(true);
        if (!shown || spec_.tab == 0) {
            node_ = kPrLayoutNodeNone;
            return;
        }
        if (view_ == nullptr || font_due_) set_font(f);
        PrKitBoxStyle box{};
        box.direction = PrKitDirection_Column;
        box.overflow = PrKitOverflow_Clip;
        box.place = spec_.place.kit;
        node_ = prKitBox(f.kit, parent, PrKitBox{.key = ui_key(), .disabled = false}, box);
        f.remember(given_key(), node_);
        if (serial_ != f.serial) {
            serial_ = f.serial;
            paint(f);
        }
        if (spec_.focus.value_or(false) && !prTerminalHasFocus(view_)) prTerminalFocus(view_);
        // The view takes its background from the kit's theme; the window's own is the game's (v1: src/terminals.cpp
        // applyBackground, which draws with the window's and puts it back when a palette change set the theme's).
        (void)apply_background();
        const PrLayoutStyleIndex before = prLayoutTreeFrameStyle(f.tree, node_);
        prTerminalFrame(view_, f.kit, node_, PrTerminalBackground_Parent);
        if (apply_background()) prLayoutTreeFrameSetStyle(f.tree, node_, before);
    }

    void laid_out(Frame& f) override {
        const auto view = f.facts().terminal(spec_.tab);
        if (view && !view->ended.empty() && !told_ended_) {
            told_ended_ = true;
            f.emit("{\"kind\":\"terminal_ended\",\"key\":" + jl::json_escape(given_key()) + ",\"tab\":\"" +
                   std::to_string(spec_.tab) + "\",\"ended\":" + jl::json_escape(view->ended) + "}");
        }
        if (view_ == nullptr) return;
        send(f);
        if (shell_.launched && !painted_) {
            painted_ = true;            // its first frame measured it: the screen can be painted now, in this frame
            paint(f);
            f.again();
        }
    }

    // A copy goes to the window's clipboard: Prax's view has no application of its own to give it to.
    bool event(Frame& f, const PrAppEvent& e) override {
        if (view_ == nullptr || node_ == kPrLayoutNodeNone || e.kind != PrAppEventKind_KeyDown || !f.has_keyboard(node_)) {
            return false;
        }
        const auto held = static_cast<PrAppModifierFlags>(e.modifiers & ~PrAppModifierFlag_CapsLock);
#if defined(__APPLE__)
        const bool copies = e.keyboard.key == 'C' && held == PrAppModifierFlag_Super;
#else
        const bool copies = (e.keyboard.key == 'C' && held == (PrAppModifierFlag_Control | PrAppModifierFlag_Shift)) ||
                            (e.keyboard.key == PrAppKey_Insert && held == PrAppModifierFlag_Control);
#endif
        if (!copies) return false;
        PrRawString text = prTerminalSelection(view_);
        const PrStringView selected = prRawStringView(&text);
        if (selected.size != 0) (void)f.edits().copy_text(std::string_view(selected.data, selected.size));
        prRawStringReset(&text);
        return true;
    }

    // Every key and text the game has no binding for is the program's; on a Mac, Command's are the window's but those the
    // view has a use for (docs/ui-spec/11-toolkit.md 11.14). Command-Up and Command-Down are the session menu's, and on a terminal they do nothing.
    bool keyboard(const Frame& f, const PrAppEvent& e) const override {
        if (view_ == nullptr || node_ == kPrLayoutNodeNone || !f.has_keyboard(node_)) return false;
        const auto held = static_cast<PrAppModifierFlags>(e.modifiers & ~PrAppModifierFlag_CapsLock);
        // Command is the key left of the space bar, as the rest of the window has it: Super on a Mac, Alt off it.
#if defined(__APPLE__)
        constexpr auto command = PrAppModifierFlag_Super;
#else
        constexpr auto command = PrAppModifierFlag_Alt;
#endif
        if (e.kind == PrAppEventKind_KeyDown && held == command &&
            (e.keyboard.key == PrAppKey_Up || e.keyboard.key == PrAppKey_Down)) {
            return false;
        }
#if defined(__APPLE__)
        if ((e.modifiers & PrAppModifierFlag_Super) != 0 && e.kind == PrAppEventKind_KeyDown) {
            const auto k = e.keyboard.key;
            return k == 'C' || k == 'V' || k == PrAppKey_Left || k == PrAppKey_Right || k == PrAppKey_Backspace;
        }
#endif
        return true;
    }

private:
    struct Spec {
        std::uint64_t tab = 0;
        std::optional<bool> shown, focus;
        std::optional<float> size;
        std::string family;
        std::optional<PrColor> background;
        PlaceSpec place;
    };

    void set_font(Frame& f) {
        font_due_ = false;
        PrFontFamily family{};
        family.name = view_of(spec_.family);
        family.generic = PrFontGeneric_Monospace;
        PrFontStyle style = prFontStyleDefault();
        if (spec_.size) style.size = *spec_.size;
        PrTextFontDesc font{};
        font.set = f.fonts;
        font.families = &family;
        font.familyCount = 1;
        font.style = style;
        if (view_ != nullptr) {
            prTerminalSetFont(view_, &font);
            return;
        }
        PrTerminalDesc desc{};
        desc.font = font;
        desc.launcher = &launcher_.launcher;
        desc.program = view_of("server");       // named, so that Prax looks for no shell of this machine's
        desc.scrollback = tm::kMaxTerminalHistory;
        view_ = prTerminalCreate(&desc);
    }

    bool apply_background() const {
        if (!spec_.background) return false;
        const PrColor& c = *spec_.background;
        const PrColor8 want{byte_of(c.r), byte_of(c.g), byte_of(c.b), byte_of(c.a)};
        PrVterm* vterm = prTerminalVtermLock(view_);
        const PrColor8 now = prVtermRoleColor(vterm, PrVtermColorRole_Background);
        const bool differs = now.r != want.r || now.g != want.g || now.b != want.b || now.a != want.a;
        if (differs) prVtermRoleSetColor(vterm, PrVtermColorRole_Background, want);
        prTerminalVtermUnlock(view_);
        return differs;
    }

    // Brings the view's own screen to the server's.
    void paint(Frame& f) {
        if (!shell_.launched) return;           // not measured yet
        const auto now = f.facts().terminal(spec_.tab);
        if (!now) return;
        PrVterm* vterm = prTerminalVtermLock(view_);
        const PrUVec2 extent = prVtermExtent(vterm);
        prTerminalVtermUnlock(view_);
        const bool whole = !held_ || extent.x != columns_ || extent.y != rows_;
        if (!whole && held_ == now) return;
        shell_.feed(tm::paint_terminal(whole ? nullptr : held_.get(), *now, extent.x, extent.y));
        held_ = now;
        columns_ = extent.x;
        rows_ = extent.y;
    }

    void send(Frame& f) {
        if (shell_.resized) {
            shell_.resized = false;
            (void)f.edits().terminal_resize(spec_.tab, shell_.extent.x, shell_.extent.y);
        }
        if (shell_.typed.empty()) return;
        (void)f.edits().terminal_input(spec_.tab, shell_.typed);
        std::fill(shell_.typed.begin(), shell_.typed.end(), '\0');
        shell_.typed.clear();
    }

    Spec spec_, next_;
    ServerShell shell_;
    ServerLauncher launcher_{};
    PrTerminal* view_ = nullptr;
    PrLayoutNode node_ = kPrLayoutNodeNone;
    std::shared_ptr<const tm::TerminalView> held_;      // the screen last painted
    std::uint32_t columns_ = 0, rows_ = 0;              // on a view of this extent
    std::uint64_t serial_ = 0;
    bool font_due_ = false, painted_ = false, told_ended_ = false;
};

}  // namespace

std::unique_ptr<Element> make_terminal() { return std::make_unique<Terminal>(); }

}  // namespace nexus::app::window_prax
