// Unit test of a terminal tab whose shell runs on the server (src/remote_terminals.h), shown frame after frame with no
// input, as the iOS window draws it: the window's frame code (frame_host.h) over a kit with no window, the server's
// state through a fake link, and the on-screen keyboard as iOS gives it, shown while the last frame edited text and
// laid out above (FrameHost::buildAbove, main_ios.cpp). Nothing may move while nothing happens: the focus stays where
// it is, the keyboard stays up, the tab's title keeps its place, and no frame asks for another. The window built
// straight into its root while no keyboard showed, and above the keyboard while one did, so its nodes were new ones
// each time the keyboard came or went: the terminal lost the focus, took it back, and the keyboard went up and down
// every frame (FrameHost::buildAbove).
//
// No clock (the frames' time is made up), no process, no socket, no network: the screen is painted from the state.

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/kit_panel.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/terminal.h"
#include "pr/text.h"
#include "pr/ui.h"

#include "frame_host.h"
#include "model.h"
#include "remote_terminals.h"
#include "sync/sessions.h"
#include "sync/terminal_state.h"
#include "test_link_port.h"
#include "ui_compositor.h"
#include "view.h"

namespace nexus {

// Read Prax metrics directly so a wrong origin or cell conversion in the window cannot bless its own result.
struct RemoteTerminalFrameTest {
    static PrTerminal* screen(RemoteTerminals& terminals, std::size_t id) {
        return terminals.tabs_.at(id).view;
    }
};

} // namespace nexus

namespace {

using namespace nexus;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr std::uint64_t kEpoch = 7;
constexpr float kKeyboard = 320;    // the on-screen keyboard's height over the window's foot, points

sync::TerminalRef term(std::uint64_t n, std::string opener, std::string title, std::string modes) {
    auto v = std::make_shared<sync::TerminalView>();
    v->id = (kEpoch << 32) | n;
    v->opener = std::move(opener);
    v->title = std::move(title);
    v->modes = std::move(modes);
    v->columns = 80;
    v->rows = 24;
    v->lines.assign(24, std::make_shared<const std::string>());
    v->lines[0] = std::make_shared<const std::string>("demo$ ");
    return v;
}

struct Window {
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTree* tree = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    Look look;
    Model model{{}};
    View view;
    std::unique_ptr<RemoteTerminals> terminals;
    FrameHost host;
    test::FakeLink link;
    double time = 1000;
    PrVec2 extent;
    bool keyboard = false;      // the on-screen keyboard shows: the last frame edited text
    bool wantsFrame = false;    // the last frame asked for another

    explicit Window(PrVec2 size) : extent(size) {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
        PrLayoutTreeDesc desc{.shaper = shaper, .targetPixelRatio = 2};
        tree = prLayoutTreeCreate(&desc);
        ui = createUi(tree);
        PrKitTheme theme = windowTheme(fonts, false);
        kit = prKitCreate(ui, &theme);
        view.model = &model;
        view.look = &look;
        view.extent = extent;
        terminals = std::make_unique<RemoteTerminals>(nullptr, fonts, "tok");
        terminals->setLink(&link);
        terminals->setKit(kit);
        view.terminals = terminals.get();
        view.newTerminalButton = true;
        host.model = &model;
        host.view = &view;
        host.ui = ui;
        host.connect(&link, "server.test");
    }

    ~Window() {
        view.terminals = nullptr;
        terminals.reset();
        prKitDestroy(kit);
        destroyUi(ui);
        prLayoutTreeDestroy(tree);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }

    // The server's state: one terminal, opened by another window, which this window takes into a tab of its own.
    void serve(std::string modes = {}) {
        LinkState s;
        s.phase = sync::LinkPhase::Connected;
        s.sessions.setTerminals(true, kEpoch, {term(1, "ipad/1", "demo", std::move(modes))});
        s.sessions.setNextAction(1);
        link.state = std::move(s);
        link.changed = true;
    }

    // One frame as the iOS window makes it (main_ios.cpp): the host's frame start, then the rounds, each built above
    // the keyboard while it shows.
    void frame() {
        time += 1.0 / 120;
        host.beginFrame(kit, fonts, time, prAppDisplayDefault());
        const float cover = keyboard ? kKeyboard : 0;
        PrUiFrameDesc desc{.time = time, .delta = 1.0 / 120, .extent = extent, .maxRounds = 4,
            .display = prAppDisplayDefault(), .preferences = {}};
        struct Round { Window* w; float cover; } round{this, cover};
        prUiFrame(ui, &desc, [](void* context, PrUi*, const PrUiRound*) {
            Round& r = *static_cast<Round*>(context);
            Window& w = *r.w;
            const PrLayoutNode root = prKitPanel(w.kit, kPrLayoutNodeNone, {}, PrKitPanelStyle{
                .box = {.overflow = PrKitOverflow_Clip, .place = {.width = prKitPercent(100),
                    .height = prKitPercent(100)}},
                .background = PrKitBackground(PrKitBackground_App)});
            w.host.buildAbove(w.kit, root, PrVec2{w.extent.x, w.extent.y - r.cover});
        }, &round);
        presentUi(ui);
        const PrAppOutput out = prUiOutput(ui);
        keyboard = out.hasTextInput;
        wantsFrame = out.wantsFrame;
    }

    PrRect titleBounds() const {
        const std::size_t active = model.active();
        if (active >= view.tabNodes.size() || view.tabNodes[active] == kPrLayoutNodeNone) return {};
        return prLayoutRectToPx(prLayoutNodeBounds(tree, view.tabNodes[active], PrLayoutCoordinates_Viewport));
    }
};

bool same(PrRect a, PrRect b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

// A terminal tab shown with no input: after the frames that open it, the focus, the keyboard and the title stay put,
// and the window stops asking for frames.
void stillWithNoInput(PrVec2 size, const char* what) {
    Window w(size);
    w.serve();
    w.frame();
    for (std::size_t i = 0; i < w.model.tab_count(); ++i) {
        if (w.model.tab(i).kind == TabKind::Terminal) w.model.select_tab(i);
    }
    for (int i = 0; i < 30; ++i) w.frame();
    CHECK(w.model.tab_count() > 0 && w.model.tab(w.model.active()).kind == TabKind::Terminal);
    const PrLayoutNode focus = prUiFocus(w.ui);
    const bool keyboard = w.keyboard;
    const PrRect title = w.titleBounds();
    CHECK(focus != kPrLayoutNodeNone);
    CHECK(keyboard);                        // the terminal edits text: the keyboard is up
    CHECK(title.right > title.left);
    int moved = 0, refocused = 0, toggled = 0, asked = 0;
    for (int i = 0; i < 300; ++i) {
        w.frame();
        moved += !same(w.titleBounds(), title);
        refocused += prUiFocus(w.ui) != focus;
        toggled += w.keyboard != keyboard;
        asked += w.wantsFrame;
    }
    if (moved || refocused || toggled || asked) {
        std::fprintf(stderr, "%s: of 300 frames, title moved in %d, focus changed in %d, keyboard changed in %d, "
            "another frame asked in %d\n", what, moved, refocused, toggled, asked);
    }
    CHECK(moved == 0);
    CHECK(refocused == 0);
    CHECK(toggled == 0);
    CHECK(asked == 0);
}

// Events enter at the same gate as in main_ios.cpp. The fake link sees the terminal's encoded input only.
void mouseReports() {
    Window w({1032, 1376});
    w.serve("1002,1006");
    w.frame();
    for (std::size_t i = 0; i < w.model.tab_count(); ++i)
        if (w.model.tab(i).kind == TabKind::Terminal) w.model.select_tab(i);
    for (int i = 0; i < 8; ++i) w.frame();
    const PrRect box = prLayoutRectToPx(prLayoutNodeBounds(w.tree, prUiFocus(w.ui), PrLayoutCoordinates_Viewport));
    auto* screen = RemoteTerminalFrameTest::screen(*w.terminals, w.model.tab(w.model.active()).id);
    const PrVec2 cell = prTerminalCellExtent(screen);
    const PrVec2 origin = prTerminalScreenOrigin(screen);
    const PrVec2 at{box.left + origin.x + cell.x / 2, box.top + origin.y + cell.y / 2};
    // The fake server holds 80 by 24 even if the terminal just requested a larger screen.
    std::uint32_t columns = 0, rows = 0;
    for (const auto& action : w.link.sent) {
        if (action.kind != sync::ActionKind::TerminalResize) continue;
        columns = std::min<std::uint32_t>(action.columns, 80);
        rows = std::min<std::uint32_t>(action.rows, 24);
    }
    CHECK(columns > 1 && rows > 1);
    if (columns <= 1 || rows <= 1) return;
    const PrVec2 last{at.x + cell.x * (columns - 1), at.y + cell.y * (rows - 1)};
    const std::string edge = std::to_string(columns) + ";" + std::to_string(rows);
    w.link.sent.clear();
    auto pointer = [&](PrAppEventKind kind, PrVec2 point, PrAppModifierFlags modifiers = 0) {
        PrAppEvent e{};
        e.kind = kind;
        e.time = w.time;
        e.modifiers = modifiers;
        e.pointer.position = point;
        e.pointer.primary = true;
        e.pointer.type = PrAppPointerType_Mouse;
        return w.host.event(e);
    };
    auto report = [&](const std::string& expected) {
        CHECK(w.link.sent.size() == 1);
        if (w.link.sent.empty()) return;
        const auto& a = w.link.sent.front();
        CHECK(a.kind == sync::ActionKind::TerminalInput);
        CHECK(a.terminal == (kEpoch << 32 | 1));
        CHECK(a.secret.bytes() == expected);
        w.link.sent.clear();
    };
    CHECK(origin.x > 0);
    CHECK(!pointer(PrAppEventKind_PointerDown, {box.left + origin.x / 2, at.y}));  // command gutter
    pointer(PrAppEventKind_PointerUp, at);
    pointer(PrAppEventKind_PointerDown, {at.x, box.bottom + 5});
    pointer(PrAppEventKind_PointerUp, at);
    pointer(PrAppEventKind_PointerDown, at, PrAppModifierFlag_Shift);
    pointer(PrAppEventKind_PointerUp, at);
    CHECK(w.link.sent.empty());
    CHECK(pointer(PrAppEventKind_PointerDown, at));
    report("\x1b[<0;1;1M");
    const PrVec2 beyond{box.right + 10, box.bottom + 10};
    CHECK(pointer(PrAppEventKind_PointerMove, beyond));
    report("\x1b[<32;" + edge + "M");
    CHECK(pointer(PrAppEventKind_PointerUp, beyond));
    report("\x1b[<0;" + edge + "m");
    CHECK(pointer(PrAppEventKind_PointerDown, last));
    report("\x1b[<0;" + edge + "M");
    CHECK(pointer(PrAppEventKind_PointerUp, last));
    report("\x1b[<0;" + edge + "m");
    PrAppEvent wheel{};
    wheel.kind = PrAppEventKind_Scroll;
    wheel.scroll.position = at;
    wheel.scroll.unit = PrAppScrollUnit_Line;
    wheel.scroll.delta.y = -1;
    CHECK(w.host.event(wheel));
    report("\x1b[<64;1;1M");
    CHECK(pointer(PrAppEventKind_PointerDown, at));
    report("\x1b[<0;1;1M");
    w.terminals->update(w.model.tab(w.model.active()).id);  // hidden with a press outstanding
    report("\x1b[<0;1;1m");
    pointer(PrAppEventKind_PointerUp, at);
    CHECK(w.link.sent.empty());
    w.serve("1003,1006");
    w.frame();
    w.link.sent.clear();
    CHECK(pointer(PrAppEventKind_PointerMove, {at.x + cell.x, at.y}));
    report("\x1b[<35;2;1M");
    CHECK(pointer(PrAppEventKind_PointerDown, at));
    report("\x1b[<0;1;1M");
    CHECK(pointer(PrAppEventKind_PointerCancel, {}));
    report("\x1b[<0;1;1m");
    CHECK(pointer(PrAppEventKind_PointerDown, at));
    report("\x1b[<0;1;1M");
    w.terminals->received(w.link.state.sessions, false, w.model);
    report("\x1b[<0;1;1m");
    w.terminals->received(w.link.state.sessions, false, w.model);
    CHECK(!pointer(PrAppEventKind_PointerDown, at));
    w.terminals->received(w.link.state.sessions, true, w.model);
    pointer(PrAppEventKind_PointerUp, at);
    CHECK(w.link.sent.empty());
    w.serve();
    w.frame();
    w.link.sent.clear();
    CHECK(!pointer(PrAppEventKind_PointerDown, at));
    CHECK(!w.host.event(wheel));
    CHECK(w.link.sent.empty());
}

} // namespace

int main() {
    mouseReports();
    stillWithNoInput(PrVec2{1032, 1376}, "iPad 13-inch");
    stillWithNoInput(PrVec2{402, 874}, "iPhone 17 Pro");
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("terminal frames: ok");
    return 0;
}
