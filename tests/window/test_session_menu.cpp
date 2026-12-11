// Window tests of the menu of an AI's live sessions under its tab (view.cpp sessionDropMenu, routeSessionMenu;
// session_menu.h SessionMenuGesture; sync/tab_sessions.h; AGENTS.md "Sessions"), over a fake link and the real FrameHost,
// View and layout, as test_disconnected.cpp drives them:
//
//   - no column or list on the page at any size: the conversation has the window's width (Glenn, 2026-12-04: "I don't
//     want a sidebar for session selection");
//   - one session: a click on the selected tab opens nothing, and the tab shows the AI's name alone;
//   - the tab's text is the AI's name alone, whatever the number of its sessions and whichever session shows, and the
//     tab strip does not move or change when the session shown does (Glenn, 2026-12-04: "Please NEVER show any
//     details in the tab bar about the session name", "Always, only the AI name");
//   - two or more: one click on the tab when it is already selected opens the menu under it, newest first by creation, the shown one marked, a light per
//     row; it stays open, still, until a row is picked (a click, or the arrows and Enter), Escape, or a click off it;
//   - a press on a tab not selected only selects it, and a double-click on one selects it and opens nothing, in no
//     frame (Glenn, 2026-12-04: "remove the account selection double click on tab for AIs");
//   - a sideways drag from the tab is the tab's move, as ever;
//   - Command-N sends one create, and the new session, once the server holds it, is at the top and shown;
//   - Command-Up/Down open the menu under the tab in the frame of the press, the light one step from the shown session
//     (Down the next, Up the previous; the tick stays on the shown one; Glenn, 2026-12-05: "always go +1 or -1 from the
//     current session"), one session or
//     many; each press moves the light a row, wrapping at the ends (ui_flags session_menu_wrap_sessions, shipped true
//     since 2026-12-05, "let's add wrapping around"; false before:
//     "maybe it should not wrap. yes."; false stops), and
//     shows nothing, with no cue when the light stays; Enter shows the lit session, Escape closes
//     with no change and hides nothing; releasing Command does nothing; plain Up/Down move the light too; the open menu
//     is modal for keys; the pointer leaving the rows keeps a keyed menu's light (Glenn, 2026-12-04: "OK cmd-up/down
//     should show the menu under the AI, and select it there, so i know which session i'm using", "i then press enter
//     to select", "or esc to abort", "i want the up/down to wrap around, not clamp on sessions");
//   - plain Left and Right are no keys of the open menu: taken, nothing moves, nothing plays (Glenn, 2026-12-04: "skip
//     the left/right without cmd");
//   - Command-Left/Right and Command-1/2/3 select their tab as always, across every group, Command-Left/Right round
//     the row's ends (tab_navigation_wrap, shipped true since 2026-12-09); with the menu open, or
//     following since such a key found it open while Command stays held, the menu follows: under the AI's tab
//     selected, in the frame of the press, its shown session lit, the tab cue alone; none on a terminal's tab; nothing
//     of the menu left behind applied (Glenn, 2026-12-04: "holding cmd, if you go left/right, and you already have an ai
//     session menu open, for each AI tab you select, open its session menu too when selected. close when not
//     selected. stick with standard cmd-left/right behavior (all tab groups)"; "correct." to it lasting while Command
//     is held; "when i go cmd-1/2/3, if i have had a session menu up, and have not let go of cmd, and the tab selected
//     is an AI, open its session menu. thx"); ui_flags session_menu_follows_tab_step (shipped true) turns it off;
//   - with the menu open, the window bindings window.star _SESSION_MENU_PASSES lists still run and close it: Command-N
//     makes and shows a new session of the AI the menu is under, Command-W asks about the lit session
//     (Glenn, 2026-12-04: "even while I have the menu open for the AI session menu, cmd-N should work"); every other key
//     is the menu's;
//   - the lit first and last rows take the menu's rounded corners (Glenn, 2026-12-04: "Can you please make the AI tab
//     session menu rounded");
//   - Command-W asks before it archives a dirty session, and the neighbour shows after; with one session it clears, asking
//     first when it is dirty; /close does the same and never asks; /new and /terminal are Command-N and Command-T typed.
//   - every close, a terminal's tab by Command-W or a session archived by any yes, requests the close cue
//     (sounds.session_close) exactly once; backing out of the question requests none.
//
// No clock (the frames' time is made up), no process, no socket, no network. `nexus_session_menu_tests --step-shot
// FILE` draws three sessions after Command-Down to a PNG through the window's offscreen frame (src/offscreen.h).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <optional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/kit_panel.h"
#include "pr/layout_query.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/text.h"
#include "pr/text_font.h"
#include "pr/ui.h"

#include "frame_host.h"
#include "joined_shape.h"
#include "offscreen.h"
#include "ui_compositor.h"
#include "model.h"
#include "style.h"
#include "test_link_port.h"
#include "view.h"

namespace {

using namespace nexus;

// The keys that hold Command and Option on this keyboard, by key position (style.h): on a Mac, Command is Meta and
// Option is Alt; on a PC keyboard, Command is Alt and Option is the Windows (Super) key, which Prax names Meta.
constexpr PrAppKey kCommandKey = style::kCommand == PrAppModifierFlag_Alt ? PrAppKey_Alt : PrAppKey_Meta;
constexpr PrAppKeyCode kCommandCode = style::kCommand == PrAppModifierFlag_Alt ? PrAppKeyCode_AltLeft : PrAppKeyCode_MetaLeft;
constexpr PrAppKey kOptionKey = kCommandKey == PrAppKey_Alt ? PrAppKey_Meta : PrAppKey_Alt;
constexpr PrAppKeyCode kOptionCode = kCommandKey == PrAppKey_Alt ? PrAppKeyCode_MetaLeft : PrAppKeyCode_AltLeft;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr double kFrame = 1.0 / 120;
constexpr sync::SessionId kStella = 100;

// A terminal's tab with no shell: it records which terminals the window holds open.
struct FakeTerminals final : Terminals {
    std::set<std::size_t> running;
    bool open(std::size_t id) override { running.insert(id); return true; }
    void close(std::size_t id) override { running.erase(id); }
    void show(std::size_t, PrLayoutNode) override {}
    void update(std::size_t) override {}
    bool ended(std::size_t) override { return false; }
    std::string title(std::size_t) override { return {}; }
    void setTextScale(float) override {}
};

struct Window {
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTree* tree = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    Look look;
    Model model{std::vector<AIInfo>{}};
    View view;
    FrameHost host;
    test::FakeLink link;
    FakeTerminals terminals;
    double time = 1000;
    PrVec2 extent;
    // The server's sessions with rowan: id, the person's prompt in it; and stella's one session (kStella).
    std::vector<std::pair<sync::SessionId, std::string>> open;
    bool withClaude = false;    // a third AI, "claude", with as many sessions as stella
    int cues = 0;               // the cues the window asked to play (view.playChirp)
    std::vector<Chirp> heard;   // and which
    // and by name, the cue in the table it is: "close" is sounds.session_close, the close cue; "new" session_new.
    std::vector<std::string> names;
    std::set<sync::SessionId> clean;    // rowan's sessions with nothing in them but a notice
    // A session's whole transcript (the person's prompts), in place of its one prompt, and from which index the state
    // carries it (its tail, as the server sends a session it holds more of than the tail keeps; 0: all of it).
    std::map<sync::SessionId, std::vector<std::string>> history;
    std::map<sync::SessionId, std::uint64_t> tailFrom;
    std::size_t extra = 0;      // more sessions each of stella and claude holds, besides their first
    sync::Readiness readiness = sync::Readiness::Unknown;   // rowan's, as the server's health check last found it
    std::map<sync::SessionId, sync::Activity> activity;     // a session's AI's, where not idle
    std::map<sync::SessionId, std::uint32_t> agents;        // a session's agents at work, where any
    std::map<sync::SessionId, sync::Credits> credits;       // a session's, where out

    explicit Window(std::vector<std::pair<sync::SessionId, std::string>> sessions, PrVec2 size = {1600, 1000},
                    const char* idiom = "desktop")
        : extent(size), open(std::move(sessions)) {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
        PrLayoutTreeDesc desc{.shaper = shaper, .targetPixelRatio = 2};
        tree = prLayoutTreeCreate(&desc);
        ui = createUi(tree);
        PrKitTheme theme = windowTheme(fonts, false);
        kit = prKitCreate(ui, &theme);
        view.model = &model;
        view.terminals = &terminals;
        view.look = &look;
        view.extent = extent;
        view.idiom = idiom;
        view.terminals = &terminals;
        host.model = &model;
        host.view = &view;
        host.ui = ui;
        host.connect(&link, "server.test");
        view.playChirp = [this](const Chirp& cue) {
            ++cues;
            heard.push_back(cue);
            const auto& s = view.windowApp.surface;
            names.push_back(&cue == &s.sessionCloseChirp ? "close" : &cue == &s.cancelChirp ? "cancel" :
                            &cue == &s.confirmChirp ? "confirm" : &cue == &s.closeChirp ? "overlay close" :
                            &cue == &s.sessionNewChirp ? "new" : &cue == &s.tabChirp ? "tab" :
                            &cue == &s.selectChirp ? "select" : "other");
        };
        publish();
        for (int i = 0; i < 3; ++i) frame();
        model.select_tab(tabOf("rowan"));
        for (int i = 0; i < 3; ++i) frame();
    }

    ~Window() {
        prKitDestroy(kit);
        destroyUi(ui);
        prLayoutTreeDestroy(tree);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }

    void publish() {
        std::vector<sync::SessionRef> views;
        for (const auto& [id, prompt] : open) {
            auto v = std::make_shared<sync::SessionView>();
            v->id = id;
            v->info = {"rowan", "claude", "", "", ""};
            if (const auto a = activity.find(id); a != activity.end()) v->activity = a->second;
            if (const auto n = agents.find(id); n != agents.end()) v->activeAgents = n->second;
            if (const auto c = credits.find(id); c != credits.end()) v->credits = c->second;
            if (const auto whole = history.find(id); whole != history.end()) {
                v->first = tailFrom.contains(id) ? tailFrom[id] : 0;
                for (std::size_t k = v->first; k < whole->second.size(); ++k)
                    v->entries.push_back(std::make_shared<const sync::SessionEntry>(
                        sync::SessionEntry{EntryKind::Person, whole->second[k], true}));
                views.push_back(v);
                continue;
            }
            v->entries.push_back(std::make_shared<const sync::SessionEntry>(
                sync::SessionEntry{clean.contains(id) ? EntryKind::Notice : EntryKind::Person, prompt, true}));
            views.push_back(v);
        }
        for (const char* ai : {"stella", "claude"}) {
            if (std::string(ai) == "claude" && !withClaude) continue;
            for (std::size_t i = 0; i <= extra; ++i) {
                auto other = std::make_shared<sync::SessionView>();
                other->id = (std::string(ai) == "stella" ? kStella : kStella + 50) + i;
                other->info = {ai, "claude", "", "", ""};
                views.push_back(other);
            }
        }
        link.state.phase = sync::LinkPhase::Connected;
        link.state.heardMsAgo = 0;
        link.state.sessions = sync::Sessions(views);
        std::vector<sync::ServerAI> ais{{"rowan", {}}, {"stella", {}}};
        ais[0].readiness = readiness;
        if (withClaude) ais.push_back({"claude", {}});
        link.state.sessions.setAIs(std::move(ais));
        link.state.sessions.setNextAction(link.sent.size() + 1);
        link.changed = true;
    }

    void frame() {
        time += kFrame;
        host.beginFrame(kit, fonts, time, prAppDisplayDefault());
        PrUiFrameDesc desc{.time = time, .delta = kFrame, .extent = extent, .maxRounds = 4,
            .display = prAppDisplayDefault(), .preferences = {}};
        prUiFrame(ui, &desc, [](void* context, PrUi*, const PrUiRound*) {
            Window& w = *static_cast<Window*>(context);
            const PrLayoutNode root = prKitPanel(w.kit, kPrLayoutNodeNone, {}, PrKitPanelStyle{
                .box = {.overflow = PrKitOverflow_Clip, .place = {.width = prKitPercent(100),
                    .height = prKitPercent(100)}},
                .background = PrKitBackground(PrKitBackground_App)});
            w.host.build(w.kit, root);
        }, this);
    }
    void frames(int n) {
        for (int i = 0; i < n; ++i) frame();
    }

    PrRect bounds(PrLayoutNode node) const {
        if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, node)) return {};
        return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    }
    std::string textOf(PrLayoutNode node) const {
        if (node == kPrLayoutNodeNone) return {};
        if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
            const auto t = prLayoutNodeText(tree, node);
            return std::string(t.data, t.size);
        }
        std::string out;
        for (PrLayoutNode n = prLayoutNodeFirstChild(tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            out += textOf(n);
        return out;
    }
    // The menu's rows as drawn, top to bottom.
    std::vector<std::string> rows() const {
        std::vector<std::string> out;
        for (const auto node : view.sessionMenu.rowTexts) out.push_back(textOf(node));
        return out;
    }
    bool menuShows() const { return view.sessionMenu.node != kPrLayoutNodeNone; }
    std::size_t tabOf(const std::string& name) const {
        for (std::size_t i = 0; i < model.tab_count(); ++i)
            if (model.tab(i).kind == TabKind::AI && model.tab(i).name == name) return i;
        return model.tab_count();
    }
    PrLayoutNode tabNode(const std::string& name) const {
        const auto i = tabOf(name);
        return i < view.tabNodes.size() ? view.tabNodes[i] : kPrLayoutNodeNone;
    }
    std::string tabText(const std::string& name) const { return textOf(tabNode(name)); }
    PrVec2 centre(PrLayoutNode node) const {
        const PrRect b = bounds(node);
        return PrVec2{(b.left + b.right) / 2, (b.top + b.bottom) / 2};
    }
    bool input(PrAppEvent e) {
        e.time = time;
        const bool taken = host.event(e);
        if (!taken) prUiPushEvent(ui, kPrUiViewportMain, &e);
        return taken;
    }
    PrAppEvent pointer(PrAppEventKind kind, PrVec2 at, int clicks = 1) const {
        PrAppEvent e{};
        e.kind = kind;
        e.pointer.position = at;
        e.pointer.primary = true;
        e.pointer.clicks = clicks;
        return e;
    }
    void press(PrVec2 at, int clicks = 1) { input(pointer(PrAppEventKind_PointerDown, at, clicks)); frame(); }
    void slide(PrVec2 at) { input(pointer(PrAppEventKind_PointerMove, at)); frame(); }
    void lift(PrVec2 at, int clicks = 1) { input(pointer(PrAppEventKind_PointerUp, at, clicks)); frame(); }
    void click(PrVec2 at, int clicks = 1) {
        press(at, clicks);
        lift(at, clicks);
    }
    void click(PrLayoutNode node) { click(centre(node)); }
    void key(PrAppKey k, PrAppKeyCode code, PrAppModifierFlags modifiers = 0) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.modifiers = modifiers;
        e.keyboard.key = k;
        e.keyboard.code = code;
        input(e);
        e.kind = PrAppEventKind_KeyUp;
        input(e);
        frame();
    }
    void commandN() {
        pressN();
        frame();
    }
    // Command-N's key events alone, no frame after them.
    void pressN() {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.modifiers = style::kCommand;
        e.keyboard.key = PrAppKey('N');
        e.keyboard.code = PrAppKeyCode_KeyN;
        input(e);
        e.kind = PrAppEventKind_KeyUp;
        input(e);
    }
    // One key event of Command-Up (`up`) or Down, then a frame.
    void commandKey(PrAppEventKind kind, bool up, bool repeat = false, PrAppModifierFlags extra = 0) {
        PrAppEvent e{};
        e.kind = kind;
        e.modifiers = style::kCommand | extra;
        e.keyboard.key = up ? PrAppKey_Up : PrAppKey_Down;
        e.keyboard.code = up ? PrAppKeyCode_ArrowUp : PrAppKeyCode_ArrowDown;
        e.keyboard.repeat = repeat;
        input(e);
        frame();
    }
    // The Command key itself let go, then a frame.
    void releaseCommand() {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyUp;
        e.keyboard.key = kCommandKey;
        e.keyboard.code = kCommandCode;
        input(e);
        frame();
    }
    // A letter typed: its key, its text, its lift, then a frame.
    void type(char c) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.keyboard.key = PrAppKey(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
        e.keyboard.code = PrAppKeyCode_KeyA;
        input(e);
        const char text[2] = {c, 0};
        PrAppEvent t{};
        t.kind = PrAppEventKind_Text;
        t.input.text = PrStringView{text, 1};
        input(t);
        e.kind = PrAppEventKind_KeyUp;
        input(e);
        frame();
    }
    std::optional<std::size_t> lit() const { return view.sessionMenu.gesture.hovered(); }
    // An arrow key with `modifiers`, pressed (a frame) and released (a frame).
    void arrow(PrAppKey k, PrAppKeyCode code, PrAppModifierFlags modifiers = 0) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.modifiers = modifiers;
        e.keyboard.key = k;
        e.keyboard.code = code;
        input(e);
        frame();
        e.kind = PrAppEventKind_KeyUp;
        input(e);
        frame();
    }
    void right(PrAppModifierFlags modifiers = 0) { arrow(PrAppKey_Right, PrAppKeyCode_ArrowRight, modifiers); }
    void left(PrAppModifierFlags modifiers = 0) { arrow(PrAppKey_Left, PrAppKeyCode_ArrowLeft, modifiers); }
    std::string activeName() const { return model.tab_count() ? model.tab(model.active()).name : std::string(); }
    // The row the open menu marks as shown.
    std::optional<std::size_t> shownRow() const {
        const auto& rows = view.sessionMenu.rows;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].shown) return i;
        return std::nullopt;
    }
    // Command-Up (`up`) or Down, pressed and released; `repeats` key repeats while held before the release.
    void commandArrow(bool up, int repeats = 0, PrAppModifierFlags extra = 0) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.modifiers = style::kCommand | extra;
        e.keyboard.key = up ? PrAppKey_Up : PrAppKey_Down;
        e.keyboard.code = up ? PrAppKeyCode_ArrowUp : PrAppKeyCode_ArrowDown;
        input(e);
        frame();
        for (int i = 0; i < repeats; ++i) {
            e.keyboard.repeat = true;
            input(e);
            frame();
        }
        e.keyboard.repeat = false;
        e.kind = PrAppEventKind_KeyUp;
        input(e);
        frame();
    }
    void commandW() { key(PrAppKey('W'), PrAppKeyCode_KeyW, style::kCommand); frame(); }
    // A person's layer over the shipped settings, as `nexus_ui` set writes it (given as text: the bundle it names is
    // absent), live at the next frame.
    void layer(const std::string& settings) {
        std::string why;
        CHECK(view.application->adoptLayer("./session-menu-test.bundle.json",
                                           R"({"version":1,"settings":)" + settings + "}", why) != 0 && why.empty());
        if (!why.empty()) std::fprintf(stderr, "adoptLayer: %s\n", why.c_str());
        frames(2);
    }
    void wrapRows() { layer(R"({"ui_flags":{"session_menu_wrap_sessions":true}})"); }
    void stopRows() { layer(R"({"ui_flags":{"session_menu_wrap_sessions":false}})"); }
    // A key with Command held, as AppKit hands it over while Command stays down: its press (`repeat`: a held key's
    // repeat), a frame, and no lift (AppKit sends none for a Command chord).
    void held(PrAppKey k, PrAppKeyCode code, bool repeat = false) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.modifiers = style::kCommand;
        e.keyboard.key = k;
        e.keyboard.code = code;
        e.keyboard.repeat = repeat;
        input(e);
        frame();
    }
    // Command's own press (`down`) or lift, then a frame.
    void command(bool down) {
        PrAppEvent e{};
        e.kind = down ? PrAppEventKind_KeyDown : PrAppEventKind_KeyUp;
        e.modifiers = down ? style::kCommand : 0;
        e.keyboard.key = kCommandKey;
        e.keyboard.code = kCommandCode;
        input(e);
        frame();
    }
    // Option's own press (`down`) or lift with Command held, then a frame.
    void option(bool down) {
        PrAppEvent e{};
        e.kind = down ? PrAppEventKind_KeyDown : PrAppEventKind_KeyUp;
        e.modifiers = down ? style::kCommand | style::kOption : style::kCommand;
        e.keyboard.key = kOptionKey;
        e.keyboard.code = kOptionCode;
        input(e);
        frame();
    }
    std::size_t closesOf(std::size_t from, sync::SessionId id) const {
        std::size_t n = 0;
        for (std::size_t i = from; i < link.sent.size(); ++i)
            n += link.sent[i].kind == sync::ActionKind::Close && link.sent[i].session == id &&
                 link.sent[i].text == sync::kArchiveClose;
        return n;
    }
    // The menu opened by one click on rowan's tab, then a click on row i.
    void pick(std::size_t i) {
        click(tabNode("rowan"));
        if (i < view.sessionMenu.rowNodes.size()) click(view.sessionMenu.rowNodes[i]);
        frames(2);
    }
    const Tab& ai() const { return model.tab(tabOf("rowan")); }
    std::size_t heardOf(const std::string& name) const { return std::size_t(std::count(names.begin(), names.end(), name)); }
    sync::SessionId mirrorSession() const { return view.shownSession ? view.shownSession() : 0; }
    bool transcriptHas(const std::string& text) const {
        for (const auto& e : ai().transcript)
            if (e.kind == EntryKind::Person && e.text == text) return true;
        return false;
    }
};

// No column or list on the page at any size, one session or four: the conversation stands where it stands with one
// session. Plant: draw the old list at the page's left; the transcript moves right.
void noSidebarAtAnySize() {
    for (const PrVec2 size : {PrVec2{1600, 1000}, PrVec2{700, 900}}) {
        Window one({{1, "only"}}, size);
        Window four({{1, "first"}, {2, "second"}, {3, "third"}, {4, "fourth"}}, size);
        const PrRect a = one.bounds(one.view.transcript), b = four.bounds(four.view.transcript);
        CHECK(a.right > a.left && std::fabs(a.left - b.left) < 0.5f && std::fabs(a.right - b.right) < 0.5f);
        CHECK(!four.menuShows());
    }
}

// One session: a click on the selected tab opens nothing, and the tab shows the AI's name alone. Plant: open the menu
// for one row; the first check fails.
void oneSessionNoMenuNoName() {
    Window w({{1, "the only one"}});
    w.click(w.tabNode("rowan"));
    CHECK(!w.menuShows() && !w.view.sessionMenu.gesture.open());
    CHECK(w.tabText("rowan") == "Rowan");
    CHECK(w.transcriptHas("the only one"));
}

// The tab's text is the AI's name alone, for AIs with different names, with one, two and three sessions, and the strip
// (every tab's text and bounds) is the same in all three, and does not change on any frame when the session shown
// does. Plants: append the shown session's name to the tab text (the 2.5.0 behaviour, #940); the first check fails.
void theTabIsTheAINameAlone() {
    struct Strip {
        std::vector<std::string> texts;
        std::vector<PrRect> boxes;
    };
    // A phone has no tab strip: the AI's name is the title at the top of its page (view.cpp phoneBack).
    const auto strip = [](Window& w) {
        Strip s;
        if (w.view.phoneTitle != kPrLayoutNodeNone) {
            s.texts.push_back(w.textOf(w.view.phoneTitle));
            s.boxes.push_back(w.bounds(w.view.phoneTitle));
            return s;
        }
        for (std::size_t i = 0; i < w.model.tab_count(); ++i) {
            const auto node = i < w.view.tabNodes.size() ? w.view.tabNodes[i] : kPrLayoutNodeNone;
            s.texts.push_back(w.textOf(node));
            s.boxes.push_back(w.bounds(node));
        }
        return s;
    };
    const auto same = [](const Strip& a, const Strip& b) {
        return a.texts == b.texts && a.boxes.size() == b.boxes.size() &&
            (a.boxes.empty() || std::memcmp(a.boxes.data(), b.boxes.data(), a.boxes.size() * sizeof(PrRect)) == 0);
    };
    const std::string longName = "a long first line that the person wrote to start this session off";
    for (const auto* idiom : {"desktop", "tablet", "phone"}) {
        const PrVec2 size = std::string(idiom) == "phone" ? PrVec2{390, 844} : std::string(idiom) == "tablet" ?
            PrVec2{1024, 768} : PrVec2{1600, 1000};
        Window one({{1, longName}}, size, idiom);
        one.withClaude = true;
        one.publish();
        one.view.phoneMenu = false;     // a phone shows its menu first: go to the AI's page
        one.frames(3);
        const Strip base = strip(one);
        const bool phone = std::string(idiom) == "phone";
        const auto names = [&](Window& w) {
            if (phone) return base.texts == std::vector<std::string>{"Rowan"} && w.view.phoneTitleFull == "Rowan";
            return w.tabText("rowan") == "Rowan" && w.tabText("stella") == "Stella" && w.tabText("claude") == "Claude";
        };
        CHECK(names(one));
        for (const std::size_t count : {2, 3}) {
            std::vector<std::pair<sync::SessionId, std::string>> sessions{{1, longName}};
            for (std::size_t i = 1; i < count; ++i) sessions.push_back({sync::SessionId(1 + 3 * i), "session " + std::to_string(i)});
            Window w(sessions, size, idiom);
            w.withClaude = true;
            w.extra = count - 1;
            w.publish();
            w.view.phoneMenu = false;
            w.frames(3);
            const Strip first = strip(w);
            CHECK(names(w));
            for (const auto& text : first.texts) CHECK(text.find('\xC2') == std::string::npos && text.find("session") == std::string::npos);
            CHECK(same(first, base));
            // Switch among the sessions: each frame's strip is the one before, bit for bit.
            for (const auto& [id, prompt] : sessions) {
                w.view.showSession(id);
                for (int f = 0; f < 6; ++f) {
                    w.frame();
                    CHECK(same(strip(w), base));
                    if (failures) break;
                }
            }
        }
    }
}

// One click on the selected tab opens the menu under it: newest first by creation, the shown one marked, and it stays
// open, still, after the lift. Plants: open on the lift only when on a row (the old press-and-hold menu); sort the rows
// ascending.
void clickOnTheSelectedTabOpensTheMenu() {
    Window w({{1, "first"}, {4, "fourth"}, {6, "sixth"}});
    const PrRect tab = w.bounds(w.tabNode("rowan"));
    w.click(w.tabNode("rowan"));
    CHECK(w.menuShows());
    CHECK((w.rows() == std::vector<std::string>{"sixth", "fourth", "first"}));
    const auto& rows = w.view.sessionMenu.rows;
    CHECK(rows.size() == 3 && !rows[0].shown && !rows[1].shown && rows[2].shown);
    const PrRect menu = w.bounds(w.view.sessionMenu.node);
    CHECK(menu.top >= tab.bottom && menu.top - tab.bottom <= 8 && std::fabs(menu.left - tab.left) <= 0.5f);
    // Each row: its light, its label, and the mark on the shown one alone.
    const auto children = [&](PrLayoutNode n) {
        int count = 0;
        for (PrLayoutNode c = prLayoutNodeFirstChild(w.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(w.tree, c))
            ++count;
        return count;
    };
    if (w.view.sessionMenu.rowNodes.size() == 3) {
        CHECK(children(w.view.sessionMenu.rowNodes[0]) == 2 && children(w.view.sessionMenu.rowNodes[2]) == 3);
        for (const auto text : w.view.sessionMenu.rowTexts)
            CHECK(std::fabs(w.bounds(text).left - w.bounds(w.view.sessionMenu.rowTexts[0]).left) < 0.5f);
    }
    // Still: 120 frames with no input change nothing.
    const PrRect before = menu;
    for (int i = 0; i < 120; ++i) {
        w.frame();
        const PrRect now = w.bounds(w.view.sessionMenu.node);
        CHECK(w.menuShows() && std::memcmp(&before, &now, sizeof(PrRect)) == 0);
        if (failures) break;
    }
    CHECK(w.transcriptHas("first"));
}

// Each row's light is in the colour the AI's cursor is drawn in (Glenn, 2026-12-10: "the circle should correspond to the
// cursor color for the AI, blue, red or grey"): at work, busy or in its tools, the scanner's blue; down, the cursor's
// red; stopped, grey. Plant: colour a row in tools by cursor_working (the orange no cursor draws), and Working's light
// differs from Busy's.
void eachLightIsItsCursorsColour() {
    Window w({{1, "tools"}, {2, "busy"}, {3, "down"}, {4, "stopped"}});
    w.activity[1] = sync::Activity::Working;
    w.activity[2] = sync::Activity::Busy;
    w.activity[3] = sync::Activity::Down;
    w.publish();
    w.frames(2);
    w.click(w.tabNode("rowan"));
    CHECK((w.rows() == std::vector<std::string>{"stopped", "down", "busy", "tools"}));
    if (w.view.sessionMenu.rowNodes.size() != 4) return;
    const auto light = [&](std::size_t row) {
        const PrLayoutNode dot = prLayoutNodeFirstChild(w.tree, w.view.sessionMenu.rowNodes[row]);
        const auto record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, dot));
        return PrColor(prLayoutDecorationStyleRecord(w.tree, record.groups[PrLayoutGroup_Decoration]).background);
    };
    const auto same = [](PrColor a, PrColor b) {
        return std::fabs(a.r - b.r) < 0.01f && std::fabs(a.g - b.g) < 0.01f && std::fabs(a.b - b.b) < 0.01f;
    };
    const PrColor blue = PrColor(prColor16FromColor(style::rgb(w.look.transcriptStyle.scannerInk.value_or(w.look.tabs.selectedFill))));
    const PrColor grey = PrColor(prColor16FromColor(style::rgb(w.look.tabs.ink)));
    CHECK(same(light(3), blue));                        // in its tools: the scanner's blue, as the cursor draws it
    CHECK(same(light(2), blue));                        // busy: the same blue
    const PrColor red = light(1);
    CHECK(red.r > red.g + 0.2f && red.r > red.b + 0.2f); // down: the cursor's red
    CHECK(same(light(0), grey));                        // stopped: grey
}

// Out of credits is red (Glenn, 2026-12-10: "When an AI is out of credits, they should have a red prompt, and their
// circle in the menu should be red."; 2026-12-11: "when an AI is out of credits, I would like the cursor to be red.
// Thanks-! Also, the circle in their tab menu red as well."): at rest out of credits, the cursor is OutOfCredits, drawn
// Red, and the session's light in the menu is that red (ui_style cursor_credits_*, one source: cursorFill); a session
// out of credits that tries (Busy) stays blue; one not out stays grey; and when the credits come back, both are grey
// again. Plant: withCredits returning Idle while out (the grey of re-5627d95c), and the red checks fail.
void outOfCreditsIsRed() {
    Window w({{1, "out"}, {2, "normal"}, {3, "trying"}});
    w.credits[1] = sync::Credits{true, 1796090400, "work@example.test"};
    w.credits[3] = sync::Credits{true, 1796090400, "work@example.test"};
    w.activity[3] = sync::Activity::Busy;
    w.publish();
    w.frames(2);
    // The shown session (the first, "out"): its cursor under the transcript is red.
    const std::size_t tab = w.model.tab(w.tabOf("rowan")).id;
    CHECK(w.view.cursor && w.view.cursor(tab) == CursorState::OutOfCredits && cursorLook(w.view.cursor(tab)) == CursorLook::Red);
    w.click(w.tabNode("rowan"));
    CHECK((w.rows() == std::vector<std::string>{"trying", "normal", "out"}));
    if (w.view.sessionMenu.rowNodes.size() != 3) return;
    const auto light = [&](std::size_t row) {
        const PrLayoutNode dot = prLayoutNodeFirstChild(w.tree, w.view.sessionMenu.rowNodes[row]);
        const auto record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, dot));
        return PrColor(prLayoutDecorationStyleRecord(w.tree, record.groups[PrLayoutGroup_Decoration]).background);
    };
    const auto same = [](PrColor a, PrColor b) {
        return std::fabs(a.r - b.r) < 0.01f && std::fabs(a.g - b.g) < 0.01f && std::fabs(a.b - b.b) < 0.01f;
    };
    const PrColor blue = PrColor(prColor16FromColor(style::rgb(w.look.transcriptStyle.scannerInk.value_or(w.look.tabs.selectedFill))));
    const PrColor grey = PrColor(prColor16FromColor(style::rgb(w.look.tabs.ink)));
    CHECK(same(light(0), blue));                         // out of credits and trying: blue
    CHECK(same(light(1), grey));                         // not out: grey
    const PrColor red = light(2);
    CHECK(red.r > red.g + 0.2f && red.r > red.b + 0.2f); // out of credits at rest: red
    // The credits come back: grey again, the cursor and the light.
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.credits.clear();
    w.activity.erase(3);
    w.publish();
    w.frames(2);
    CHECK(w.view.cursor(tab) == CursorState::Idle && cursorLook(w.view.cursor(tab)) == CursorLook::Grey);
    w.click(w.tabNode("rowan"));
    if (w.view.sessionMenu.rowNodes.size() != 3) return;
    CHECK(same(light(2), grey) && same(light(1), grey));
}

// A click on a row shows that session, its transcript and its own draft; the menu closes; nothing is sent but the
// window's view of it. Plant: show the row under the press, not the lift (or drop swapDraft from Mirror::show).
void clickOnARowShowsIt() {
    Window w({{1, "first"}, {4, "fourth"}});
    w.model.set_draft(w.model.active(), "for the first");
    const auto sent = w.link.sent.size();
    w.click(w.tabNode("rowan"));
    CHECK(w.view.sessionMenu.rowNodes.size() == 2);
    if (w.view.sessionMenu.rowNodes.size() != 2) return;
    w.click(w.view.sessionMenu.rowNodes[0]);    // "fourth", the newest
    w.frames(2);
    CHECK(!w.menuShows());
    CHECK(w.transcriptHas("fourth") && !w.transcriptHas("first"));
    CHECK(w.ai().draft.empty());
    CHECK(w.tabText("rowan") == "Rowan");
    for (std::size_t i = sent; i < w.link.sent.size(); ++i)
        CHECK(w.link.sent[i].kind == sync::ActionKind::View && w.link.sent[i].session == 4);
    w.click(w.tabNode("rowan"));
    if (w.view.sessionMenu.rowNodes.size() != 2) return;
    w.click(w.view.sessionMenu.rowNodes[1]);    // back to "first"
    w.frames(2);
    CHECK(w.transcriptHas("first") && w.ai().draft == "for the first");
}

// The keys of the open menu with the wrap off (ui_flags session_menu_wrap_sessions false; shipped on since 2026-12-05,
// commandWrapsBothWays): Down lights the top row, then the next, and stops on the last; Up stops on the top; a step that stops plays no cue; Enter shows the lit row; Escape closes and changes nothing; the menu is modal
// for keys, so a letter typed while it is open reaches nothing and leaves it open (the draft is untouched). Plants: wrap
// the arrows at the ends (session_menu.h wrap); cue every step (view.cpp stepCue); let Escape pass the open menu; close
// the menu on any other key and pass it on.
void keysPickAndEscapeCloses() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.stopRows();
    w.model.set_draft(w.model.active(), "draft");
    w.click(w.tabNode("rowan"));
    CHECK(w.menuShows() && !w.view.sessionMenu.gesture.hovered());
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.lit() == std::optional<std::size_t>(0));
    for (int i = 0; i < 2; ++i) w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.lit() == std::optional<std::size_t>(2));
    int cues = w.cues;
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.lit() == std::optional<std::size_t>(2) && w.cues == cues);  // Down on the last row: stays, no cue
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(w.lit() == std::optional<std::size_t>(1) && w.cues == cues + 1);
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    cues = w.cues;
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(w.lit() == std::optional<std::size_t>(0) && w.cues == cues);  // Up on the top row: stays, no cue
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.lit() == std::optional<std::size_t>(1));
    w.type('x');
    CHECK(w.menuShows() && w.lit() == std::optional<std::size_t>(1));
    CHECK(w.ai().draft == "draft");
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
    CHECK(!w.menuShows() && w.transcriptHas("second"));
    w.click(w.tabNode("rowan"));
    CHECK(w.menuShows());
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    CHECK(!w.menuShows() && w.transcriptHas("second"));
}

// A click off the open menu closes it and changes nothing; so does a second click on the tab. Plant: keep the menu on a
// press off its rows.
void aClickOffTheMenuCloses() {
    Window w({{1, "first"}, {2, "second"}});
    w.click(w.tabNode("rowan"));
    CHECK(w.menuShows());
    w.click(PrVec2{w.extent.x / 2, w.extent.y / 2});
    CHECK(!w.menuShows() && w.transcriptHas("first"));
    w.click(w.tabNode("rowan"));
    CHECK(w.menuShows());
    w.click(w.tabNode("rowan"));
    CHECK(!w.menuShows() && w.transcriptHas("first"));
}

// A press on a tab not selected only selects it; a double-click on one selects it and opens nothing, in no frame; a
// double-click on the selected tab opens no account menu either. Plants: open on any AI's tab; open on the second
// press of a double-click (clicks == 2).
void aDoubleClickOnATabOnlySelects() {
    Window w({{1, "first"}, {2, "second"}});
    w.model.select_tab(w.tabOf("stella"));
    w.frames(3);
    const PrVec2 at = w.centre(w.tabNode("rowan"));
    int shown = 0;
    w.press(at, 1);
    shown += w.menuShows();
    w.lift(at, 1);
    shown += w.menuShows();
    w.press(at, 2);
    shown += w.menuShows();
    w.lift(at, 2);
    shown += w.menuShows();
    for (int i = 0; i < 10; ++i) {
        w.frame();
        shown += w.menuShows();
    }
    CHECK(shown == 0);
    CHECK(w.model.active() == w.tabOf("rowan"));
    CHECK(w.view.accounts.dialog == AccountMenuView::Dialog::None);
}

// A press on the selected tab then a drag mostly sideways past the threshold: the menu closes and the tab moves, as a
// tab's drag always did. Plant: keep the menu (and the press) when the movement is sideways.
void aSidewaysDragMovesTheTab() {
    Window w({{1, "first"}, {2, "second"}});
    CHECK(w.tabOf("rowan") + 1 == w.tabOf("stella"));
    const PrVec2 start = w.centre(w.tabNode("rowan"));
    const PrRect stella = w.bounds(w.tabNode("stella"));
    w.press(start);
    CHECK(w.menuShows());
    w.slide(PrVec2{start.x + 20, start.y + 2});
    CHECK(!w.menuShows());
    w.slide(PrVec2{stella.right - 2, start.y});
    w.lift(PrVec2{stella.right - 2, start.y});
    w.frames(4);
    CHECK(w.tabOf("stella") + 1 == w.tabOf("rowan"));
    CHECK(!w.menuShows());
}

// A narrow window: the menu fits inside it. Plant: lay the menu out without the window's right edge.
void theMenuFitsANarrowWindow() {
    Window w({{1, "a long first line that the person wrote to start this session off"}, {2, "second"}}, {420, 800});
    w.click(w.tabNode("rowan"));
    CHECK(w.menuShows());
    const PrRect menu = w.bounds(w.view.sessionMenu.node);
    CHECK(menu.right <= 420 && menu.left >= 0);
}

// Command-N: one create copying the shown session; a second press before the new session comes sends nothing; once
// the server holds it, it is at the top of the menu and shown, its prompt empty and the caret in it. Plant: drop
// awaitNew from FrameHost's newSession; the tab stays on "first".
void commandNMakesAndShows() {
    Window w({{1, "first"}, {2, "second"}});
    w.model.set_draft(w.model.active(), "half written");
    const auto sent = w.link.sent.size();
    w.commandN();
    CHECK(w.link.sent.size() == sent + 1);
    if (w.link.sent.size() != sent + 1) return;
    CHECK(w.link.sent.back().kind == sync::ActionKind::Create && w.link.sent.back().aiName == "rowan" &&
          w.link.sent.back().session == 1);
    w.commandN();
    CHECK(w.link.sent.size() == sent + 1);      // the second press: nothing more
    w.open.push_back({3, "made"});
    w.publish();
    w.frames(3);
    CHECK(w.transcriptHas("made"));
    CHECK(w.ai().draft.empty());
    const auto rows = w.view.sessionList();
    CHECK(rows.size() == 3 && rows.front().label == "made" && rows.front().shown);
    CHECK(w.view.prompt != kPrLayoutNodeNone && prUiFocus(w.ui) == w.view.prompt);
}

// Command-N's cue (Glenn, 2026-12-04: "cmd-n should have a sound too", "rising in tone"): sounds.session_new, requested
// exactly once on the press that sends the create, and nothing more: not on a second press while the first waits, not
// when the server's state brings the new session (no tab blip, no sound on the round trip). Pressed with the session
// menu open, the menu goes and the cue sounds once. Plants: drop View::chirpNewSession from FrameHost's newSession (the
// first check fails); play it again when the new session shows (the round-trip check fails).
void commandNRequestsTheNewSessionCueOnce() {
    Window w({{1, "first"}, {2, "second"}});
    CHECK(w.view.windowApp.surface.sessionNewChirp.gain > 0);
    w.names.clear();
    w.commandN();
    CHECK((w.names == std::vector<std::string>{"new"}));
    w.commandN();                                   // the first still waits: nothing sent, nothing heard
    CHECK((w.names == std::vector<std::string>{"new"}));
    w.open.push_back({3, "made"});
    w.publish();
    w.frames(10);
    CHECK(w.transcriptHas("made") && (w.names == std::vector<std::string>{"new"}));
    w.click(w.tabNode("rowan"));
    CHECK(w.menuShows());
    w.names.clear();
    const auto sent = w.link.sent.size();
    w.commandN();
    CHECK(!w.menuShows() && w.link.sent.size() == sent + 1 && (w.names == std::vector<std::string>{"new"}));
}

// Glenn, 2026-12-04: "Do not even show \"a new session with rowan is being made\" just queue up anything i type and
// enter in prompt the end.", and of the line, "never print this"; "When i go cmd-N, the new session should be
// INSTANT", "no RTT, no delay", "no wait for ready."): with the create's reply and the driver's ready both withheld,
// Command-N shows the new session's page, drawn, and its prompt focused in the press's own frame (the old session's contents kept), says nothing, and a second press says
// nothing and sounds nothing; Enter queues as anywhere, and what is sent before the server makes the session shows
// sending and goes to it, in order, once it does, with no flicker after; a refused create
// puts the tab back on the old session, as it was, and what was entered back in the held bubble, saying so. Plants:
// awaitNew in place of awaitNewShown in FrameHost's newSession (the old page stays, the bubble goes to the old
// session); drop the pending branch of submit (the same); restore the "being made" refusal text; clear the page when
// the session binds (Mirror::apply, the flicker); each fails here.
void newSessionIsInstant() {
    {
        Window w({{1, "first"}, {2, "second"}});
        w.readiness = sync::Readiness::Checking;  // the AI's driver not reported ready, and stays so
        w.publish();
        w.frame();
        w.model.set_draft(w.model.active(), "half written");
        const auto sent = w.link.sent.size();
        // No round trip: the new page is on screen in the press's own frame (0 frames after it), no reply in.
        CHECK(w.textOf(w.view.transcript).find("first") != std::string::npos);
        w.pressN();
        w.frame();
        CHECK(w.link.sent.size() == sent + 1 && w.link.sent.back().kind == sync::ActionKind::Create);
        CHECK(!w.transcriptHas("first") && w.ai().transcript.empty() && w.ai().draft.empty());
        CHECK(w.textOf(w.view.transcript).find("first") == std::string::npos);   // as drawn
        CHECK(w.view.problem.empty() && w.mirrorSession() == 0);
        CHECK(w.view.prompt != kPrLayoutNodeNone && prUiFocus(w.ui) == w.view.prompt);   // typable
        const auto news = w.heardOf("new");
        w.commandN();                             // a second press: nothing sent, nothing said, no cue
        CHECK(w.link.sent.size() == sent + 1 && w.view.problem.empty() && w.heardOf("new") == news);
        // Enter queues (the held bubble, the locked rule), on the new page as anywhere; nothing goes.
        for (const char c : std::string("hello")) w.type(c);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        for (const char c : std::string("more")) w.type(c);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        CHECK(w.ai().held == "hello\n\nmore" && w.link.sent.size() == sent + 1 && w.view.problem.empty());
        // The empty Enter sends the bubble: shown sending, held until the session exists, never to the old one.
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        CHECK(w.ai().held.empty() && w.ai().draft.empty() && w.link.sent.size() == sent + 1 && w.view.problem.empty());
        CHECK(std::any_of(w.view.outgoing.begin(), w.view.outgoing.end(),
                          [](const auto& b) { return b.text == "hello\n\nmore" && b.action == 0; }));
        for (const char c : std::string("after")) w.type(c);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);   // queued again, before the session comes
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        const auto before = w.ai().transcriptGeneration;
        w.open.push_back({3, "Session made."});  // the server makes it; its driver still starting
        w.clean = {3};
        w.activity[3] = sync::Activity::Busy;
        w.publish();
        w.frame();
        CHECK(w.mirrorSession() == 3 && !w.transcriptHas("first"));
        CHECK(w.ai().transcriptGeneration == before);  // bound in place: the page never cleared, no flicker
        // The prompts, in order, to the new session, each as the empty Enter sends a bubble (a queue action); besides
        // them only the window's view of the session it shows.
        std::vector<sync::Action> prompts;
        for (std::size_t k = sent + 1; k < w.link.sent.size(); ++k)
            if (w.link.sent[k].kind == sync::ActionKind::Queue || w.link.sent[k].kind == sync::ActionKind::Send)
                prompts.push_back(w.link.sent[k]);
            else
                CHECK(w.link.sent[k].kind == sync::ActionKind::View && w.link.sent[k].session == 3);
        // First the opening prompt Command-N sends by itself (commandNSendsTheOpeningPrompt).
        CHECK(prompts.size() == 3);
        if (prompts.size() == 3)
            CHECK(prompts[0].opening && prompts[0].text == w.look.words.session_new_prompt &&
                  prompts[1].session == 3 && prompts[1].text == "hello\n\nmore" && prompts[2].session == 3 &&
                  prompts[2].text == "after");
        CHECK(std::none_of(w.view.outgoing.begin(), w.view.outgoing.end(), [](const auto& b) { return b.action == 0; }));
        const auto generation = w.ai().transcriptGeneration;
        const auto size = w.ai().transcript.size();
        w.frames(5);                              // still
        CHECK(w.ai().transcriptGeneration == generation && w.ai().transcript.size() == size);
        // The old one, back through the menu: its contents at once.
        w.click(w.tabNode("rowan"));
        if (w.view.sessionMenu.rowNodes.size() == 3) w.click(w.view.sessionMenu.rowNodes[2]);
        w.frame();
        CHECK(w.mirrorSession() == 1 && w.transcriptHas("first") && w.ai().draft == "half written");
    }
    {   // Refused: back on the old session, what was entered back in the held bubble, said plainly.
        Window w({{1, "first"}, {2, "second"}});
        w.commandN();
        for (const char c : std::string("keep me")) w.type(c);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);   // sent: waits for the session
        CHECK(w.ai().held.empty());
        w.publish();                              // the create answered, no session made
        w.frame();
        CHECK(w.mirrorSession() == 1 && w.transcriptHas("first"));
        CHECK(w.ai().held == "keep me" && w.view.problem.find("not made") != std::string::npos);
        CHECK(std::none_of(w.view.outgoing.begin(), w.view.outgoing.end(),
                           [](const auto& b) { return b.text == "keep me"; }));
    }
}

// Glenn, 2026-12-04: "When I go cmd-N, i am not allowed to have cmd-W work, until the new session has initialized or done
// something (yet it still makes noise). please always, immediately, close that new session window, clean it up in the
// background as needed. user input cmd-w must have instant feedback.": Command-W on the new session's page before the
// server made it closes it in the frame of the press (Mirror::closeNewPage, FrameHost closeNewSession): the session
// shown before is back with its contents, the close cue once, no question; the session the create makes is archived
// once when a state holds it and is never shown or listed; a refused create leaves nothing to archive; Command-N again
// at once works, its create going once the closed one is answered (Mirror::awaitNewDeferred). Plants: drop the
// closeNewSession call in view.cpp ArchiveSession (nothing closes: the page stays, as before); keep the wait in
// closeNewPage (the made session is shown); push the archive twice (two closes); let the second wait take the closed
// session (Mirror::apply without the archived_ check, or createDue ignoring dropped_).
void commandWClosesTheNewPageAtOnce() {
    for (const bool one : {true, false}) {   // the AI with one session before Command-N, and with two
        Window w(one ? std::vector<std::pair<sync::SessionId, std::string>>{{1, "first"}}
                     : std::vector<std::pair<sync::SessionId, std::string>>{{1, "first"}, {2, "second"}});
        w.frames(2);
        CHECK(w.transcriptHas("first"));
        w.commandN();
        CHECK(!w.transcriptHas("first"));       // the new page
        const auto sent = w.link.sent.size();
        w.heard.clear();
        w.names.clear();
        w.key(PrAppKey('W'), PrAppKeyCode_KeyW, style::kCommand);   // the very next frame, no server reply
        CHECK(w.transcriptHas("first") && w.mirrorSession() == 1);  // back, in the press's frame
        CHECK(!w.view.modal && openModal(w.view) == nullptr);
        CHECK(w.heardOf("close") == 1 && w.names.size() == 1);
        CHECK(w.link.sent.size() == sent && w.view.problem.empty());
        // The server makes it later: one archive, never shown, never in the menu.
        const sync::SessionId made = one ? 2 : 3;
        w.open.push_back({made, "made"});
        w.clean.insert(made);
        w.publish();
        w.frames(3);
        CHECK(w.closesOf(sent, made) == 1 && w.mirrorSession() == 1 && w.transcriptHas("first"));
        const auto rows = w.view.sessionList ? w.view.sessionList() : std::vector<SessionMenuRow>{};
        CHECK(!rows.empty() && std::none_of(rows.begin(), rows.end(), [&](const SessionMenuRow& r) { return r.id == made; }));
        w.publish();                            // a later state that still holds it
        w.frames(3);
        CHECK(w.closesOf(sent, made) == 1 && w.mirrorSession() == 1 && w.heardOf("close") == 1);
    }
    {   // Refused: nothing to archive, nothing shown.
        Window w({{1, "first"}, {2, "second"}});
        w.commandN();
        const auto sent = w.link.sent.size();
        w.commandW();
        w.publish();                            // answered, no session made
        w.frames(3);
        CHECK(w.mirrorSession() == 1 && w.view.problem.empty());
        for (std::size_t k = sent; k < w.link.sent.size(); ++k)     // nothing but the window's view of what it shows
            CHECK(w.link.sent[k].kind == sync::ActionKind::View);
    }
    {   // What was entered on the page is held again, unsent, said plainly; nothing typed is lost.
        Window w({{1, "first"}, {2, "second"}});
        w.commandN();
        for (const char c : std::string("keep me")) w.type(c);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);   // sent: waits for the session
        w.commandW();
        CHECK(w.mirrorSession() == 1 && w.ai().held == "keep me" && w.view.problem.find("Closed") != std::string::npos);
    }
    {   // Command-N, Command-W, Command-N again: the second page at once; its create goes once the first is answered,
        // and it takes its own session, never the closed one.
        Window w({{1, "first"}, {2, "second"}});
        w.commandN();
        const auto creates = [&] {
            return std::count_if(w.link.sent.begin(), w.link.sent.end(),
                                 [](const sync::Action& a) { return a.kind == sync::ActionKind::Create; });
        };
        CHECK(creates() == 1);
        w.commandW();
        const auto news = w.heardOf("new");
        w.commandN();
        CHECK(!w.transcriptHas("first") && w.heardOf("new") == news + 1 && creates() == 1);   // the page, no create yet
        // A state from before the first create was answered: the second still waits.
        std::uint64_t first = 0;
        for (std::size_t k = 0; k < w.link.sent.size(); ++k)
            if (w.link.sent[k].kind == sync::ActionKind::Create) first = k + 1;
        w.publish();
        w.link.state.sessions.setNextAction(first);
        w.frames(2);
        CHECK(creates() == 1 && !w.transcriptHas("first"));
        const auto sent = w.link.sent.size();
        w.open.push_back({3, "closed one"});
        w.clean.insert(3);
        w.publish();                            // the first create answered: session 3
        w.frames(2);
        CHECK(w.closesOf(sent, 3) == 1 && creates() == 2 && !w.transcriptHas("closed one"));
        w.open.push_back({4, "wanted"});
        w.publish();
        w.frames(2);
        CHECK(w.transcriptHas("wanted") && !w.transcriptHas("closed one") && w.closesOf(sent, 4) == 0);
    }
}

// Glenn, 2026-12-04: "cmd-n does not repeat if held" / "only create on initial press. thanks": a held Command-N makes
// one session, with one cue, however long it is held, even once the server has made it (so the "a new one is being
// made" rule cannot be what stops a repeat). Plants: put "Command+N" in repeating_keys (the shipped window.star, or a
// person's layer, as the second case does), or let a repeat run the binding in view.cpp: a second create and cue.
void heldCommandNMakesOne() {
    const auto creates = [](const Window& w) {
        return std::count_if(w.link.sent.begin(), w.link.sent.end(),
                             [](const sync::Action& a) { return a.kind == sync::ActionKind::Create; });
    };
    const auto hold = [](Window& w) {
        w.command(true);
        w.held(PrAppKey('N'), PrAppKeyCode_KeyN);
        w.open.push_back({3, "made"});      // the server makes it while the key is still down
        w.publish();
        w.frames(2);
        for (int i = 0; i < 6; ++i) w.held(PrAppKey('N'), PrAppKeyCode_KeyN, true);
        w.command(false);
    };
    {
        Window w({{1, "first"}, {2, "second"}});
        w.names.clear();
        hold(w);
        CHECK(creates(w) == 1 && w.heardOf("new") == 1);
    }
    {   // The plant, kept as a check that the hold above would see a repeat: with Command+N repeating, it makes more.
        Window w({{1, "first"}, {2, "second"}});
        w.layer(R"({"repeating_keys":["Command+N"]})");
        w.names.clear();
        hold(w);
        CHECK(creates(w) > 1);
    }
}

// Glenn, 2026-12-04: "When I load a new session with cmd-n, please implicitly put in as if i typed it "Let's begin"",
// "Do not call the session let's begin :)", "it is new session until i actually type something": Command-N's session
// gets the opening prompt (ui_text session_new_prompt) first and once, as a send the person made: sent with
// Action::opening when the server makes the session, before a prompt typed right after it, with no sound of its own.
// Glenn, 2026-12-05: "when a new session starts with cmd-N, I don't want to see this. 'Let's begin' should only go to
// the AI, not on the screen.": its outgoing entry is hidden (never drawn, the AI still shown at work), the server keeps
// no entry of it, and the next prompt that shows still blips as ever. Its name stays session_unnamed until the first
// typed prompt names it, and a session holding only it is clean, so Command-W archives it with no question (a server
// from before writes its entry, which still counts as clean). "" sends nothing; a switch, a session the server made by
// itself, or a refused create sends or holds nothing. Plants: return early from FrameHost::queueOpening (no opening);
// leave Action::opening false (the server names the session from it); push it unhidden (it shows); put it back in the
// held bubble on a refusal; drop the opening-prompt skip in sync::sessionLabel (the name); count the opening in
// sendAfterCreate's blipped_ (the next prompt that shows makes no blip); drop the opening in sessionLooksClean (a
// question): each fails here.
void commandNSendsTheOpeningPrompt() {
    const auto prompts = [](const Window& w, std::size_t from) {
        std::vector<sync::Action> out;
        for (std::size_t k = from; k < w.link.sent.size(); ++k)
            if (w.link.sent[k].kind == sync::ActionKind::Send || w.link.sent[k].kind == sync::ActionKind::Queue)
                out.push_back(w.link.sent[k]);
        return out;
    };
    const auto labelOf = [](Window& w, sync::SessionId id) {
        for (const auto& row : w.view.sessionList()) if (row.id == id) return row.label;
        return std::string("(none)");
    };
    {
        Window w({{1, "first"}, {2, "second"}});
        const std::string opening = w.look.words.session_new_prompt;
        CHECK(opening == "Let's begin" && w.look.words.session_unnamed == "new session");   // the shipped config
        const auto sent = w.link.sent.size();
        w.commandN();
        // Waiting, hidden, in the press's frame: no bubble drawn; nothing goes before the session exists.
        CHECK(std::any_of(w.view.outgoing.begin(), w.view.outgoing.end(),
                          [&](const auto& b) { return b.text == opening && b.action == 0 && b.hidden; }));
        CHECK(std::none_of(w.view.outgoing.begin(), w.view.outgoing.end(),
                           [&](const auto& b) { return b.text == opening && !b.hidden; }));
        CHECK(prompts(w, sent).empty() && w.ai().held.empty() && w.ai().draft.empty());
        for (const char c : std::string("typed")) w.type(c);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);   // the bubble sent: it waits behind the opening
        w.history[3] = {};
        w.open.push_back({3, ""});
        w.names.clear();
        w.publish();
        w.frames(2);
        const auto p = prompts(w, sent);
        CHECK(p.size() == 2);
        if (p.size() == 2) {
            CHECK(p[0].kind == sync::ActionKind::Send && p[0].text == opening && p[0].opening && p[0].session == 3);
            CHECK(p[1].text == "typed" && !p[1].opening && p[1].session == 3);
        }
        CHECK(w.names.empty());                       // no sound of its own
        CHECK(labelOf(w, 3) == w.look.words.session_unnamed);
        // The server took the opening and keeps no entry of it: nothing shows, still the fresh name, no blip; a clean
        // session for Command-W.
        w.history[3] = {};
        w.publish();
        w.frames(2);
        CHECK(!w.transcriptHas(opening) && w.names.empty());
        CHECK(labelOf(w, 3) == w.look.words.session_unnamed);
        CHECK(w.view.sessionLooksClean && w.view.sessionLooksClean(3));
        // The typed prompt shows: it names the session, and blips no second time (it blipped on the press).
        w.history[3] = {"typed"};
        w.publish();
        w.frames(2);
        CHECK(labelOf(w, 3) == "typed" && w.names.empty() && !w.transcriptHas(opening));
        CHECK(w.view.sessionLooksClean && !w.view.sessionLooksClean(3));
        // The next prompt that shows, not this window's press (another window's, or a queued one taken), blips once:
        // nothing counted for the opening silences it.
        w.history[3] = {"typed", "from elsewhere"};
        w.publish();
        w.frames(2);
        CHECK((w.names == std::vector<std::string>{"other"}) && !w.transcriptHas(opening));
        CHECK(prompts(w, sent).size() == 2);          // once: later states send nothing more
    }
    {   // A server from before writes the opening's entry: it still counts as clean, and still names nothing.
        Window w({{1, "first"}, {2, "second"}});
        w.commandN();
        w.history[3] = {};
        w.open.push_back({3, ""});
        w.publish();
        w.frames(2);
        w.history[3] = {w.look.words.session_new_prompt};
        w.publish();
        w.frames(2);
        CHECK(w.view.sessionLooksClean && w.view.sessionLooksClean(3));
        CHECK(labelOf(w, 3) == w.look.words.session_unnamed);
    }
    {   // A session that took only the opening (no entry of it): Command-W archives it at once, no question.
        Window w({{1, "first"}, {2, "second"}});
        w.commandN();
        w.history[3] = {};
        w.open.push_back({3, ""});
        w.publish();
        w.frames(2);
        CHECK(w.mirrorSession() == 3);
        const auto sent = w.link.sent.size();
        w.commandW();
        CHECK(!w.view.modal && openModal(w.view) == nullptr && w.closesOf(sent, 3) == 1);
    }
    {   // "" sends nothing and shows nothing.
        Window w({{1, "first"}, {2, "second"}});
        w.layer(R"({"ui_text":{"session_new_prompt":""}})");   // a person's layer, as `nexus_ui` set writes it
        CHECK(w.look.words.session_new_prompt.empty());
        const auto sent = w.link.sent.size();
        w.commandN();
        CHECK(w.view.outgoing.empty());
        w.open.push_back({3, "made"});
        w.publish();
        w.frames(2);
        CHECK(w.mirrorSession() == 3 && prompts(w, sent).empty());
    }
    {   // A switch, another tab and back, and a session the server made by itself: nothing sent.
        Window w({{1, "first"}, {2, "second"}});
        const auto sent = w.link.sent.size();
        w.pick(1);
        w.model.select_tab(w.tabOf("stella"));
        w.frames(2);
        w.model.select_tab(w.tabOf("rowan"));
        w.frames(2);
        w.open.push_back({3, "the server's"});
        w.publish();
        w.frames(2);
        CHECK(prompts(w, sent).empty() && w.view.outgoing.empty());
    }
    {   // Refused: nothing held, nothing said, no bubble left; what the person entered is held as ever.
        Window w({{1, "first"}, {2, "second"}});
        w.commandN();
        w.publish();                                  // answered, no session made
        w.frames(2);
        CHECK(w.mirrorSession() == 1 && w.ai().held.empty() && w.view.problem.empty() && w.view.outgoing.empty());
        w.commandN();
        for (const char c : std::string("keep me")) w.type(c);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.publish();
        w.frames(2);
        CHECK(w.ai().held == "keep me" && w.view.problem.find("not made") != std::string::npos && w.view.outgoing.empty());
    }
}

// Glenn, 2026-12-05: "when I switch between sessions, each session should have its own knight rider bar, position and
// pip count, and it's not the knight rider bar that is shared across all and changes with the selection OK?": two
// sessions of one AI at work, A started 0.6 of a cycle before B, so A is 0.3 into its sweep when B is 0.7, with 2 and
// 3 agents. Shown A, then B, then A: each shows its own phase and count, kept on its own clock while the other
// showed; nothing restarts. Archived, a session's strip is dropped. Plants: key View::scanners by the tab (B shows
// A's phase); drop the sessionScanners follow (B starts its sweep only when shown).
void eachSessionHasItsOwnScanner() {
    Window w({{1, "first"}, {2, "second"}});
    w.layer(R"({"ui_text":{"session_new_prompt":""}})");
    const double cycle = w.look.transcriptStyle.scannerSeconds;
    const auto tab = w.ai().id;
    w.view.showSession(1);
    w.frames(2);
    CHECK(w.mirrorSession() == 1);
    w.agents[1] = 2;
    w.agents[2] = 3;
    w.activity[1] = sync::Activity::Working;
    w.publish();
    w.frame();
    const double aStart = w.time;
    while (w.time < aStart + 0.6 * cycle) w.frame();
    w.activity[2] = sync::Activity::Working;     // B, not shown, begins working: its own clock starts now
    w.publish();
    w.frame();
    const double bStart = w.time;
    while (w.time < aStart + 1.3 * cycle) w.frame();
    const auto phase = [&](const View::Scanner* s) {
        const double c = s ? (w.time - s->started) / cycle : -1;
        return c - std::floor(c);
    };
    const auto near = [](double a, double b) { return std::abs(a - b) < 0.05; };
    const View::Scanner* a = w.view.scannerOf(tab);
    CHECK(a && a->busy && a->count == 2 && near(a->started, aStart) && near(phase(a), 0.3));
    const double checked = w.time;
    w.view.showSession(2);
    w.frame();
    const View::Scanner* b = w.view.scannerOf(tab);
    CHECK(w.mirrorSession() == 2 && b && b != a);
    CHECK(b && b->busy && b->count == 3 && near(b->started, bStart) && near(phase(b), 0.7));
    w.frames(3);
    w.view.showSession(1);
    w.frame();
    a = w.view.scannerOf(tab);
    CHECK(w.mirrorSession() == 1 && a && a->busy && a->count == 2 && near(a->started, aStart));
    CHECK(a && near(phase(a), std::fmod(0.3 + (w.time - checked) / cycle, 1.0)));
    CHECK(w.view.scanners.contains(2 | View::kSessionScanner) &&
          near(w.view.scanners.at(2 | View::kSessionScanner).started, bStart));
    // Archived (gone from the server's live sessions): its strip goes.
    w.open.erase(std::remove_if(w.open.begin(), w.open.end(), [](const auto& o) { return o.first == 2; }), w.open.end());
    w.publish();
    w.frames(2);
    CHECK(!w.view.scanners.contains(2 | View::kSessionScanner) && w.view.scannerOf(tab) != nullptr);
}

// Glenn, 2026-12-05: "I should actually be able to queue up stuff in one session, switch to another, queue up stuff in
// that session, switch back and between, and the queues remain there, inside each session.": two held in A, one in B;
// back to A shows A's two, to B B's one; each empty Enter sends its own session's bubble to that session, in order,
// and a sending bubble shows only in its own session. The prompt's draft is not part of it (swapDraft, as before).
// Plants: drop swapHeld from Mirror::show (B shows A's bubble); drop the session test in View::showsOutgoing (A shows
// B's sending bubble).
void eachSessionKeepsItsOwnQueue() {
    Window w({{1, "first"}, {2, "second"}});
    w.layer(R"({"ui_text":{"session_new_prompt":""}})");
    const auto enter = [&](const std::string& text) {
        for (const char c : text) w.type(c);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    };
    const auto show = [&](sync::SessionId id) {
        w.view.showSession(id);
        w.frames(2);
        CHECK(w.mirrorSession() == id);
    };
    show(1);
    enter("a1");
    enter("a2");
    CHECK(w.ai().held == "a1\n\na2");
    show(2);
    CHECK(w.ai().held.empty());
    enter("b1");
    CHECK(w.ai().held == "b1");
    show(1);
    CHECK(w.ai().held == "a1\n\na2");
    show(2);
    CHECK(w.ai().held == "b1");
    // The prompts the window sent, in order, with their sessions (a switch sends its own actions besides).
    const auto prompts = [&] {
        std::vector<std::pair<sync::SessionId, std::string>> out;
        for (const auto& a : w.link.sent)
            if (a.kind == sync::ActionKind::Send || a.kind == sync::ActionKind::Queue) out.emplace_back(a.session, a.text);
        return out;
    };
    const auto sent = prompts().size();
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);           // B's goes to B
    CHECK(prompts().size() == sent + 1 && prompts().back() == std::make_pair(sync::SessionId(2), std::string("b1")));
    CHECK(w.ai().held.empty());
    const auto tab = w.ai().id;
    const auto shownHere = [&] {
        std::size_t n = 0;
        for (const auto& b : w.view.outgoing) n += w.view.showsOutgoing(b, tab) && !b.hidden;
        return n;
    };
    CHECK(shownHere() == 1);
    show(1);
    CHECK(shownHere() == 0 && w.ai().held == "a1\n\na2");  // B's sending bubble is B's
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);           // A's goes to A
    CHECK(prompts().size() == sent + 2 && prompts().back() == std::make_pair(sync::SessionId(1), std::string("a1\n\na2")));
    CHECK(w.ai().held.empty() && shownHere() == 1);
}

// Glenn, 2026-12-05: "Everything inside the output window of a session, belongs to that session.": A scrolled to its
// top, its find bar open on "apple", a notice's details open; B at its end with none of them. Shown A, B, A, B: each
// time each session's own scroll, find bar and query, and open details come back, and none of A's shows in B. The prompt
// is not part of it. Plants: return at once from Builder::followSession (B shows A's scroll, find bar and details).
void eachSessionKeepsItsOutputWindow() {
    Window w({{1, "first"}, {2, "second"}});
    w.layer(R"({"ui_text":{"session_new_prompt":""}})");
    for (const sync::SessionId id : {1, 2})
        for (int k = 0; k < 80; ++k) w.history[id].push_back("apple line " + std::to_string(k) + " of " + std::to_string(id));
    w.publish();
    w.frames(3);
    const auto tab = w.ai().id;
    const auto show = [&](sync::SessionId id) {
        w.view.showSession(id);
        w.frames(3);
        CHECK(w.mirrorSession() == id);
    };
    const auto scroll = [&]() -> std::pair<float, bool> {
        PrLayoutScrollInfo info{};
        if (w.view.transcript == kPrLayoutNodeNone || !prLayoutNodeScrollInfo(w.tree, w.view.transcript, &info))
            return {-1, false};
        return {prLayoutUnitToPx(info.offset.y), info.offset.y.raw >= info.range.bottom.raw};
    };
    show(1);
    CHECK(scroll().second);                                   // a session never scrolled: at its end
    w.key(PrAppKey('F'), PrAppKeyCode_KeyF, style::kCommand);
    for (const char c : std::string("apple")) w.type(c);
    w.frames(2);
    CHECK(w.view.find.open && w.view.find.tab == tab && w.view.find.matches.query() == "apple");
    w.view.openDetails.insert({tab, 3});
    prLayoutNodeSetScroll(w.tree, w.view.transcript, PrLayoutVec{prLayoutUnitFromPx(0), prLayoutUnitFromPx(0)});
    w.frames(2);
    CHECK(scroll().first == 0 && !scroll().second);
    show(2);
    CHECK(scroll().second);                                   // B's own: at its end
    CHECK(!w.view.find.open && !w.view.openDetails.contains({tab, 3}));
    show(1);
    CHECK(scroll().first == 0 && !scroll().second);           // A's top again
    CHECK(w.view.find.open && w.view.find.tab == tab && w.view.find.matches.query() == "apple");
    CHECK(w.view.openDetails.contains({tab, 3}));
    show(2);
    CHECK(scroll().second && !w.view.find.open && !w.view.openDetails.contains({tab, 3}));
}

// Glenn, 2026-12-05: "sometimes when I switch to another session tab, I see a little bit of a flash as the session
// updates. It must not do this. The session should be correct right away when I switch to it, the exception being
// sometimes the session has to load stuff in first, that's OK": six sessions of long, wrapping entries, the first
// scrolled up, the second at work with three agents; each way a tab switches session (a pick in the menu, a
// notification's click, Command-L's load of a session held) goes A, B, A, and more sessions than the tab keeps. The
// first frame after each switch is the target's own and final: its transcript, scroll, cursor and bar, the same in
// every frame after it, never empty, never the hollow "lost" cursor. Plant: drop mirror.apply from
// FrameHost::switchSession; the notification's and the load's first frames are empty under the lost cursor.
void aSwitchIsCompleteInItsFirstFrame() {
    std::vector<std::pair<sync::SessionId, std::string>> sessions;
    for (sync::SessionId id = 1; id <= 6; ++id) sessions.push_back({id, "s" + std::to_string(id)});
    Window w(sessions);
    w.layer(R"({"ui_text":{"session_new_prompt":""}})");
    for (sync::SessionId id = 1; id <= 6; ++id)
        for (int k = 0; k < 40; ++k) {
            std::string t = "S" + std::to_string(id) + " entry " + std::to_string(k) + ": ";
            for (int r = 0; r < 1 + (k * 7 + int(id)) % 9; ++r) t += "a long sentence that wraps across the column, ";
            w.history[id].push_back(t);
        }
    w.activity[2] = sync::Activity::Working;
    w.agents[2] = 3;
    w.publish();
    w.frames(4);
    const auto tab = w.ai().id;
    struct Look {
        sync::SessionId shown = 0;
        std::string text;
        float offset = -1;
        bool atEnd = false;
        CursorState cursor = CursorState::None;
        unsigned lamps = 0;
        bool operator==(const Look&) const = default;
    };
    const auto look = [&] {
        Look l;
        PrLayoutScrollInfo info{};
        const bool has = w.view.transcript != kPrLayoutNodeNone && prLayoutNodeScrollInfo(w.tree, w.view.transcript, &info);
        l.shown = w.mirrorSession();
        l.text = w.textOf(w.view.transcript);
        l.offset = has ? prLayoutUnitToPx(info.offset.y) : -1;
        l.atEnd = has && info.offset.y.raw >= info.range.bottom.raw;
        l.cursor = w.view.cursor(tab);
        const auto* bar = w.view.scannerOf(tab);
        l.lamps = bar ? bar->count : 0;
        return l;
    };
    enum class Way { Pick, Notification, Load };
    const auto go = [&](sync::SessionId id, Way way, const char* what) {
        if (way == Way::Pick) w.view.showSession(id);
        else if (way == Way::Notification) w.host.showSession(id);
        else w.view.loadSession(id);
        w.frame();
        const Look first = look();
        w.frames(3);
        const Look settled = look();
        const std::string mark = "S" + std::to_string(id) + " entry";
        const bool ok = first.shown == id && first == settled && first.text.find(mark) != std::string::npos &&
            first.cursor != CursorState::Lost && first.cursor != CursorState::None;
        if (!ok)
            std::fprintf(stderr, "%s to %llu: first frame shown %llu, %zu chars, cursor %d, lamps %u, offset %.1f; "
                "settled %zu chars, cursor %d, lamps %u, offset %.1f\n", what, (unsigned long long)id,
                (unsigned long long)first.shown, first.text.size(), int(first.cursor), first.lamps, first.offset,
                settled.text.size(), int(settled.cursor), settled.lamps, settled.offset);
        CHECK(ok);
        return first;
    };
    for (const Way way : {Way::Pick, Way::Notification, Way::Load}) {
        const char* what = way == Way::Pick ? "a pick" : way == Way::Notification ? "a notification" : "a load";
        go(1, Way::Pick, what);
        prLayoutNodeSetScroll(w.tree, w.view.transcript, PrLayoutVec{prLayoutUnitFromPx(0), prLayoutUnitFromPx(1500)});
        w.frames(2);
        const Look a = look();
        CHECK(!a.atEnd);
        const Look b = go(2, way, what);
        CHECK(b.atEnd && b.lamps == 3 && b.cursor != CursorState::Idle);
        const Look back = go(1, way, what);
        CHECK(back.offset == a.offset && back.text == a.text);   // A as it was left, scrolled up
    }
    for (sync::SessionId id = 3; id <= 6; ++id) go(id, Way::Notification, "past the sessions kept");
    go(1, Way::Notification, "back to one no longer kept");
    // Another AI's tab and back (Command-1/2/3): each tab's first frame is its own and final too.
    for (const char* name : {"stella", "rowan", "stella", "rowan"}) {
        w.model.select_tab(w.tabOf(name));
        w.frame();
        const std::string firstText = w.textOf(w.view.transcript);
        const CursorState firstCursor = w.view.cursor(w.model.tab(w.model.active()).id);
        PrLayoutScrollInfo info{};
        prLayoutNodeScrollInfo(w.tree, w.view.transcript, &info);
        const float firstOffset = prLayoutUnitToPx(info.offset.y);
        w.frames(3);
        prLayoutNodeScrollInfo(w.tree, w.view.transcript, &info);
        const bool same = firstText == w.textOf(w.view.transcript) && firstOffset == prLayoutUnitToPx(info.offset.y) &&
            firstCursor == w.view.cursor(w.model.tab(w.model.active()).id);
        if (!same) std::fprintf(stderr, "the tab %s: its first frame is not its settled one\n", name);
        CHECK(same);
    }
}

// Glenn, 2026-12-04: "Please always go to activity of the AI in the knight rider pip while you are loading that AI in
// the new session. always flashing like active. otherwise, seems like not working, doing anything.": from Command-N's
// press until the window hears its create answered, the tab's cursor is the AI at work (FrameHost::cursorShown,
// Mirror::pending), whatever the session shown before is doing (idle, down); the strip sweeps from the press frame,
// every frame, and the server's look of the new session takes over with no restarted sweep. A refused create ends it.
// The opening prompt is turned off here: its sending bubble would show the AI at work by the older rule. Plant: drop
// the pending branch in cursorShown: the press frame shows the old session's grey.
void commandNShowsTheAIAtWork() {
    for (const auto before : {sync::Activity::Idle, sync::Activity::Down}) {
        Window w({{1, "first"}, {2, "second"}});
        w.layer(R"({"ui_text":{"session_new_prompt":""}})");
        w.activity[1] = before;
        w.publish();
        w.frames(2);
        const auto tab = w.ai().id;
        CHECK(w.view.cursor(tab) != CursorState::Busy);
        w.pressN();
        w.frame();                                         // the press's own frame
        CHECK(w.view.cursor(tab) == CursorState::Busy && w.view.scannerOf(tab) && w.view.scannerOf(tab)->busy);
        const double started = w.view.scannerOf(tab) ? w.view.scannerOf(tab)->started : -1;
        for (int i = 0; i < 6; ++i) {                      // no server answer yet: at work, every frame
            w.frame();
            CHECK(w.view.cursor(tab) == CursorState::Busy && w.view.scannerOf(tab) && w.view.scannerOf(tab)->busy);
        }
        // The server makes it, its driver starting (busy): the same look, the same sweep.
        w.open.push_back({3, "made"});
        w.activity[3] = sync::Activity::Busy;
        w.publish();
        w.frames(2);
        CHECK(w.mirrorSession() == 3 && w.view.cursor(tab) == CursorState::Busy);
        CHECK(w.view.scannerOf(tab) && w.view.scannerOf(tab)->busy && w.view.scannerOf(tab)->started == started);
        // Its real state from then on: idle shows idle.
        w.activity[3] = sync::Activity::Idle;
        w.publish();
        w.frames(2);
        CHECK(w.view.cursor(tab) == CursorState::Idle);
    }
    {   // Refused: the session shown before, as the server has it.
        Window w({{1, "first"}, {2, "second"}});
        w.layer(R"({"ui_text":{"session_new_prompt":""}})");
        const auto tab = w.ai().id;
        w.commandN();
        CHECK(w.view.cursor(tab) == CursorState::Busy);
        w.publish();
        w.frames(2);
        CHECK(w.mirrorSession() == 1 && w.view.cursor(tab) == CursorState::Idle);
    }
}

// Command-Down opens the menu under the AI's tab in the frame of the press, before the key is let go: the shown session
// lit, nothing shown yet, aligned left under the tab as a click opens it, the tab's text the AI's name alone, the caret
// still in the prompt. Command-Up opens it the same way. Plants: open on the lift (KeyUp) rather than the press; light
// the top row (session_menu.h command: hovered_ = 0); show the session on the step (#941's switch).
void commandOpensTheMenuOnTheShown() {
    for (const bool up : {false, true}) {
        Window w({{1, "first"}, {2, "second"}, {3, "third"}});
        w.frames(2);
        const auto focus = prUiFocus(w.ui);
        CHECK(w.transcriptHas("first") && !w.menuShows());
        w.commandKey(PrAppEventKind_KeyDown, up);
        CHECK(w.menuShows());                                   // in the frame of the press
        CHECK(w.view.sessionMenu.gesture.keyed());
        // "first", the oldest and shown, is the bottom row, its tick kept; the light is one step from it: Down wraps
        // to the top, Up is the row above (Glenn, 2026-12-05: "always go +1 or -1 from the current session").
        const std::optional<std::size_t> step(up ? 1 : 0);
        CHECK(w.lit() == step && w.shownRow() == std::optional<std::size_t>(2));
        CHECK((w.rows() == std::vector<std::string>{"third", "second", "first"}));
        CHECK(w.transcriptHas("first"));
        const PrRect tab = w.bounds(w.tabNode("rowan")), menu = w.bounds(w.view.sessionMenu.node);
        CHECK(menu.top >= tab.bottom && menu.top - tab.bottom <= 8 && std::fabs(menu.left - tab.left) <= 0.5f);
        CHECK(w.tabText("rowan") == "Rowan");
        CHECK(prUiFocus(w.ui) == focus && focus == w.view.prompt);
        w.commandKey(PrAppEventKind_KeyUp, up);
        CHECK(w.menuShows() && w.lit() == step && w.transcriptHas("first"));
    }
}

// Command-Down and Command-Up open the menu with the light one step from the shown session, the tick (the shown mark)
// still on the shown one, so with two sessions either key then Enter switches (Glenn, 2026-12-05: "always go +1 or -1
// from the current session. This way if i have two sessions, I save a keypress, just go up (or down), then enter and it
// switches always see"; "The tick stays on the current session."). Plants: light the shown session on opening (the
// lit check fails); move the tick with the light (the tick check fails).
void commandStepsFromTheShownAndKeepsTheTick() {
    for (const bool up : {false, true}) {
        Window w({{1, "first"}, {2, "second"}});
        w.frames(2);
        CHECK(w.transcriptHas("first"));
        w.commandArrow(up);
        CHECK(w.menuShows());
        CHECK((w.rows() == std::vector<std::string>{"second", "first"}));
        CHECK(w.shownRow() == std::optional<std::size_t>(1));     // the tick stays on "first"
        CHECK(w.lit() == std::optional<std::size_t>(0));          // the light on "second", Down and Up alike
        CHECK(w.transcriptHas("first") && !w.transcriptHas("second"));
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.frames(2);
        CHECK(!w.menuShows() && w.transcriptHas("second") && !w.transcriptHas("first"));
    }
}

// Three sessions, the wrap as shipped (ui_flags session_menu_wrap_sessions true): from the shown bottom row Command-Down
// lights the top, and each press steps on round; Command-Up lights the row above the shown one and wraps from the top
// to the bottom. The tick never moves while the light does; each step plays the step cue. Plants: clamp at the ends
// (the first wrap check fails); ship the wrap off (the setting check fails).
void commandWrapsBothWays() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.frames(2);
    CHECK(w.view.windowApp.surface.flags.session_menu_wrap_sessions);
    w.commandArrow(false);                                      // "first" is shown, the bottom row
    CHECK(w.shownRow() == std::optional<std::size_t>(2) && w.lit() == std::optional<std::size_t>(0));
    int cues = w.cues;
    for (const std::size_t want : {std::size_t(1), std::size_t(2), std::size_t(0)}) {
        w.commandArrow(false);
        CHECK(w.lit() == std::optional<std::size_t>(want) && w.shownRow() == std::optional<std::size_t>(2));
    }
    CHECK(w.cues == cues + 3);
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frames(2);
    CHECK(!w.menuShows() && w.transcriptHas("first"));
    w.commandArrow(true);
    CHECK(w.lit() == std::optional<std::size_t>(1) && w.shownRow() == std::optional<std::size_t>(2));
    cues = w.cues;
    for (const std::size_t want : {std::size_t(0), std::size_t(2), std::size_t(1)}) {
        w.commandArrow(true);
        CHECK(w.lit() == std::optional<std::size_t>(want) && w.shownRow() == std::optional<std::size_t>(2));
    }
    CHECK(w.cues == cues + 3);
    CHECK(w.transcriptHas("first"));
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
    CHECK(!w.menuShows() && w.transcriptHas("second") && !w.transcriptHas("first"));
}

// Each press of Command-Up or Down moves the light one row, stopping at both ends as shipped (no cue then), and shows
// nothing; a held key moves it once (bindings fire on press only); releasing Command does nothing; Enter shows the lit
// session and closes the menu. Plants: wrap at the ends; cue a step that stays; show the lit session on each step;
// close on the Command key's lift (an app switcher).
void commandMovesTheLightAndEnterShows() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.frames(2);
    w.stopRows();                                           // the wrap off: the ends stop
    w.commandArrow(false);                                  // one step down from "first", the bottom row: stays there
    CHECK(w.lit() == std::optional<std::size_t>(2));
    int cues = w.cues;
    w.commandArrow(false);
    CHECK(w.lit() == std::optional<std::size_t>(2) && w.cues == cues);  // Command-Down on the last row: stays
    CHECK(w.transcriptHas("first"));
    w.commandArrow(true);
    CHECK(w.lit() == std::optional<std::size_t>(1));
    w.commandArrow(true, 3);                                // pressed, then three repeats: one step
    CHECK(w.lit() == std::optional<std::size_t>(0));
    cues = w.cues;
    w.commandArrow(true);
    CHECK(w.lit() == std::optional<std::size_t>(0) && w.cues == cues);  // Command-Up on the top row: stays
    w.commandArrow(false);
    CHECK(w.lit() == std::optional<std::size_t>(1));
    CHECK(w.transcriptHas("first") && !w.transcriptHas("second"));
    w.releaseCommand();
    CHECK(w.menuShows() && w.lit() == std::optional<std::size_t>(1) && w.transcriptHas("first"));
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
    CHECK(!w.menuShows() && w.transcriptHas("second") && !w.transcriptHas("first"));
    CHECK(w.tabText("rowan") == "Rowan");
    // Opened again, it lights the row one step up from the session now shown ("second", row 1).
    w.commandArrow(true);
    CHECK(w.lit() == std::optional<std::size_t>(0) && w.shownRow() == std::optional<std::size_t>(1));
}

// Glenn, 2026-12-05: "Can you please fix it so that even if i am still holding cmd, enter will select the session from
// the menu. same for esc": with the menu Command-Down opened, Command still held, Command-Enter picks the lit row as
// Enter does (its cue, the session shown) and sends nothing to the AI (no force send, no take, no stop); Command-Escape
// closes it as Escape does (silent, the session as it was, nothing hidden) and stops nothing. Plants: read the menu's
// confirm and dismiss keys with no Command alone (each goes to the menu as any other key: the menu stays open).
void commandEnterAndEscapeAnswerTheMenu() {
    const auto prompts = [](const Window& w, std::size_t from) {
        std::size_t n = 0;
        for (std::size_t k = from; k < w.link.sent.size(); ++k) {
            const auto kind = w.link.sent[k].kind;
            n += kind == sync::ActionKind::Send || kind == sync::ActionKind::Queue || kind == sync::ActionKind::Stop ||
                 kind == sync::ActionKind::TakeQueue;
        }
        return n;
    };
    {
        Window w({{1, "first"}, {2, "second"}});
        w.model.set_draft(w.model.active(), "draft stays");
        w.frames(2);
        w.commandArrow(false);                              // the light on "second", Command still held
        CHECK(w.menuShows() && w.lit() == std::optional<std::size_t>(0));
        const auto sent = w.link.sent.size();
        const auto confirms = w.heardOf("confirm");
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter, style::kCommand);
        w.frames(2);
        CHECK(!w.menuShows() && w.transcriptHas("second") && !w.transcriptHas("first"));
        CHECK(w.heardOf("confirm") == confirms + 1);
        CHECK(prompts(w, sent) == 0 && w.ai().held.empty());     // the draft was not sent: it is kept for "first"
        CHECK(w.ai().draft.empty());
        w.view.showSession(1);
        w.frames(2);
        CHECK(w.ai().draft == "draft stays" && prompts(w, sent) == 0);
    }
    {
        Window w({{1, "first"}, {2, "second"}});
        int hidden = 0;
        w.view.hide = [&] { ++hidden; };
        w.activity[1] = sync::Activity::Working;
        w.publish();
        w.frames(2);
        w.commandArrow(false);
        CHECK(w.menuShows());
        const auto sent = w.link.sent.size();
        const auto cues = w.cues;
        w.key(PrAppKey_Escape, PrAppKeyCode_Escape, style::kCommand);
        w.frames(2);
        CHECK(!w.menuShows() && !w.view.sessionMenu.gesture.open() && w.transcriptHas("first"));
        CHECK(prompts(w, sent) == 0 && hidden == 0 && w.cues == cues);
    }
}

// Escape on a menu Command-Down opened and moved closes it and changes nothing: the same session, no light, and the
// overlay stays (Escape backs out one context). Plants: pick the lit row on Escape; let Escape go on to hide.
void escapeAbortsAndHidesNothing() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    int hidden = 0;
    w.view.hide = [&] { ++hidden; };
    w.model.set_draft(w.model.active(), "draft");
    w.frames(2);
    w.commandArrow(false);                                  // "third", one step down from "first", wrapped
    w.commandArrow(true);                                   // "first", wrapped back
    w.commandArrow(true);                                   // "second"
    CHECK(w.menuShows() && w.lit() == std::optional<std::size_t>(1));
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frames(2);
    CHECK(!w.menuShows() && !w.view.sessionMenu.gesture.open() && !w.view.sessionMenu.gesture.keyed());
    CHECK(w.transcriptHas("first") && !w.transcriptHas("third"));
    CHECK(hidden == 0);
    CHECK(w.ai().draft == "draft");
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);            // with nothing open, Escape hides as ever
    CHECK(hidden == 1);
}

// The menu Command-Down opened is modal for keys: a letter typed reaches nothing, a window binding not listed to pass
// (Command-H, hide mode) does nothing, and the menu stays with its light; plain Up and Down move the light; the pointer moving off the rows keeps it; a
// press off the menu closes it with no change. Command-Option-Down scrolls and opens nothing. Plants: pass other keys
// on (#940's close-and-go-on); clear a keyed menu's light off the rows (session_menu.h move).
void commandMenuIsModal() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.model.set_draft(w.model.active(), "draft");
    w.frames(2);
    w.commandArrow(false, 0, style::kOption);
    CHECK(!w.menuShows());
    w.commandArrow(false);                                  // one step down from "first", the bottom row: the top
    CHECK(w.lit() == std::optional<std::size_t>(0));
    const auto sent = w.link.sent.size();
    const bool hideMode = w.view.hideMode;
    w.type('a');
    w.key(PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
    CHECK(w.menuShows() && w.lit() == std::optional<std::size_t>(0));
    CHECK(w.ai().draft == "draft" && w.link.sent.size() == sent && w.view.hideMode == hideMode);
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.lit() == std::optional<std::size_t>(1));
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(w.lit() == std::optional<std::size_t>(0));
    w.slide(PrVec2{w.extent.x / 2, w.extent.y - 40});
    CHECK(w.menuShows() && w.lit() == std::optional<std::size_t>(0));
    w.click(PrVec2{w.extent.x / 2, w.extent.y / 2});
    CHECK(!w.menuShows() && w.transcriptHas("first"));
    // Opened again and closed by Escape, the prompt has its keys again (the caret never left it).
    if (w.view.prompt != kPrLayoutNodeNone) prUiSetFocus(w.ui, w.view.prompt);
    w.frame();
    w.commandArrow(false);
    CHECK(w.menuShows() && prUiFocus(w.ui) == w.view.prompt);
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.type('b');
    CHECK(!w.menuShows() && w.ai().draft.size() == 6 && w.ai().draft.find('b') != std::string::npos);
}

// One session: Command-Down still opens the menu, its one row lit; Enter changes nothing. Plant: ask for two rows or
// more, as the click does; the first check fails.
void commandOpensOneRow() {
    Window w({{1, "the only one"}});
    w.frames(2);
    w.commandArrow(false);
    CHECK(w.menuShows() && w.rows().size() == 1 && w.lit() == std::optional<std::size_t>(0));
    w.commandArrow(false);
    CHECK(w.lit() == std::optional<std::size_t>(0));        // stays: the one row
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    CHECK(!w.menuShows() && w.transcriptHas("the only one"));
}

// No flicker: from the press that opens it, the menu is drawn on every frame, in the same place with the same rows, the
// light where the last press put it; 120 frames with no input change nothing, and the strip never moves. Plants: draw
// the menu a frame late (open on the lift); dismiss it on the Command key's repeat.
void commandMenuIsStill() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.frames(2);
    const PrRect tab = w.bounds(w.tabNode("rowan"));
    w.commandKey(PrAppEventKind_KeyDown, false);
    CHECK(w.menuShows());
    const PrRect menu = w.bounds(w.view.sessionMenu.node);
    const auto rows = w.rows();
    int missing = 0, moved = 0;
    const auto look = [&](std::optional<std::size_t> want) {
        const PrRect now = w.bounds(w.view.sessionMenu.node), t = w.bounds(w.tabNode("rowan"));
        missing += !w.menuShows();
        moved += std::memcmp(&now, &menu, sizeof(PrRect)) != 0 || std::memcmp(&t, &tab, sizeof(PrRect)) != 0 ||
            w.rows() != rows || w.lit() != want;
    };
    look(0);                                                // one step down from "first", the bottom row, wrapped
    w.commandKey(PrAppEventKind_KeyDown, false, true);      // a repeat steps on (ui_flags session_menu_repeats)
    look(1);
    w.commandKey(PrAppEventKind_KeyUp, false);
    look(1);
    for (int i = 0; i < 120; ++i) {
        w.frame();
        look(1);
    }
    w.commandKey(PrAppEventKind_KeyDown, true);
    look(0);
    w.commandKey(PrAppEventKind_KeyUp, true);
    look(0);
    w.releaseCommand();
    look(0);
    for (int i = 0; i < 30; ++i) {
        w.frame();
        look(0);
    }
    CHECK(missing == 0 && moved == 0);
}

// `--ai-shot FILE`: rowan and stella with three sessions each, after Command-Down on rowan and Command-Right, the menu
// carried to stella's tab, at 2x.
int aiShot(const char* path) {
    Window w({{1, "first: plan the release"}, {2, "second: review the session menu"}, {3, "third: fix the nightly"}});
    w.extra = 2;
    w.publish();
    w.frames(3);
    w.command(true);
    w.held(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    w.held(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    if (!w.menuShows() || w.activeName() != "stella") {
        std::fprintf(stderr, "ai shot: the menu is not under stella's tab\n");
        return 2;
    }
    OffscreenFrame shot(w.view, w.fonts, w.extent, 2, false);
    for (int i = 0; i < 4; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

// An offscreen render draws as the live window does: a card's text in message_card.ink (white), never the kit's default
// ink (black). The offscreen frame makes a kit of its own; it is given the window's configured theme when it is made
// (offscreen.cpp), since the window pushes its theme only when its settings change, and nothing changes between a
// test's frames and its shot. Plant: make the offscreen kit with windowTheme's defaults again (the heading reads dark).
void offscreenDrawsTheCardInk() {
    Window w({{1, "first"}, {9, "now"}});
    w.view.sessionCapabilities = [](std::string& model, std::string& effort, std::string& catalog) {
        model = "opus";
        effort = "high";
        catalog = R"({"models":{"opus":["low","high"],"sonnet":["low"]},"order":["opus","sonnet"]})";
    };
    w.frames(2);
    w.view.choiceKind = "model";
    w.view.choiceTab = w.model.tab(w.model.active()).id;
    w.frames(4);
    CHECK(w.view.look->messageCard.ink == 0xffffff);
    OffscreenFrame shot(w.view, w.fonts, w.extent, 1, false);
    for (int i = 0; i < 6; ++i) shot.frame();
    PrLayoutTree* tree = prUiTree(shot.ui());
    PrLayoutNode card = kPrLayoutNodeNone;
    for (const auto& p : w.view.popups)
        if (p.kind == "account_selector") card = p.card;
    CHECK(card != kPrLayoutNodeNone && !w.view.accountRows.empty());
    if (card == kPrLayoutNodeNone || w.view.accountRows.empty()) return;
    const PrRect box = prLayoutRectToPx(prLayoutNodeBounds(tree, card, PrLayoutCoordinates_Viewport));
    const PrRect row = prLayoutRectToPx(prLayoutNodeBounds(tree, w.view.accountRows.front(), PrLayoutCoordinates_Viewport));
    std::vector<uint8_t> rgba;
    CHECK(shot.pixels(rgba, false));
    const int width = int(w.extent.x);
    // The heading ("Model"), between the card's top and its first row, inside the modal outline: its brightest pixel,
    // as the least of its three channels (white is high in all three; the orange outline and the grey card are not).
    int brightest = 0;
    for (int y = int(box.top) + 20; y < int(row.top) - 2; ++y)
        for (int x = int(box.left) + 20; x < int(box.right) - 20; ++x) {
            const std::size_t at = (std::size_t(y) * std::size_t(width) + std::size_t(x)) * 4;
            if (at + 3 >= rgba.size()) continue;
            brightest = std::max(brightest, int(std::min({rgba[at], rgba[at + 1], rgba[at + 2]})));
        }
    if (brightest <= 200) std::fprintf(stderr, "  the card's heading is at most %d bright\n", brightest);
    CHECK(brightest > 200);
}

// `--step-shot FILE`: rowan with three sessions after Command-Down, at 2x as the window draws it (offscreen.h).
int stepShot(const char* path) {
    Window w({{1, "first: plan the release"}, {2, "second: review the session menu"}, {3, "third: fix the nightly"}});
    w.frames(2);
    w.commandArrow(false);
    if (!w.menuShows()) {
        std::fprintf(stderr, "step shot: the menu did not open\n");
        return 2;
    }
    OffscreenFrame shot(w.view, w.fonts, w.extent, 2, false);
    for (int i = 0; i < 4; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

// `--load-shot FILE`: rowan's Command-L list over five archived sessions, at 2x as the window draws it (offscreen.h).
int loadShot(const char* path) {
    Window w({{1, "first"}, {9, "now"}});
    w.pick(0);
    w.frames(2);
    w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
    std::vector<sync::SessionRef> rows;
    const char* names[] = {"plan the v1 release", "review the session menu", "fix the nightly TLC run",
                           "fixed-point variant of the sprint card", "paste as a quote"};
    const std::uint64_t now = 1764964800000;
    for (int i = 0; i < 5; ++i) {
        auto v = std::make_shared<sync::SessionView>();
        v->id = sync::SessionId(8 - i);
        v->info = {"rowan", "claude", "", "", ""};
        v->info.archivedMs = now - std::uint64_t(i) * 3'600'000ull * 7;
        v->entries.push_back(std::make_shared<const sync::SessionEntry>(
            sync::SessionEntry{EntryKind::Person, names[i], true}));
        rows.push_back(sync::SessionRef(v));
    }
    w.link.pages.push_back({"rowan", 0, rows, false, {}});
    w.frames(2);
    w.link.pages.push_back({"rowan", 4, {}, true, "the server lists no archived sessions (it is older than this window, or not running)"});
    w.frames(3);
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    if (!w.view.archived.open() || w.view.archived.rows.size() != 5) {
        std::fprintf(stderr, "load shot: the list is not open with its five rows (open %d, rows %zu)\n",
                     int(w.view.archived.open()), w.view.archived.rows.size());
        return 2;
    }
    // The offscreen frame is a context of its own: a dialog opened in the window's opens again in it.
    w.view.archived.shown = false;
    OffscreenFrame shot(w.view, w.fonts, w.extent, 2, false);
    for (int i = 0; i < 8; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

// Command-W always asks first, with the policy's archive_session modal (window.star _modals; Glenn, 2026-12-04: "no
// rounded yes/no buttons", "just the question.", "enter/esc are implicit.", "we are MINIMAL here"; 2026-12-05: "there is
// no \"yes\". The archive is just a simple modal with nothing in it except \"Archive <session name>?\" and enter
// archives, esc cancels. Got it? There is not any YES or NO buttons."): the card holds the one question "Archive <the
// name its session menu row shows>?" and nothing else, and nothing is sent while it asks. Escape and a press outside the
// card leave the session; a press on the card does nothing; Enter alone archives it
// (a stop, a close that says "archive", and an ensure of the AI). Y and N are not answers. A key's answer takes the
// modal down in the frame it is pressed in. Once the server holds the session no more, the tab shows its neighbour,
// the next older session. Plants: send the close on the press of Command-W (the first "nothing sent" check fails);
// drop Enter from FrameHost::route (the Enter check fails); show the AI's first session after a close (the neighbour
// check fails); word it "Archive session?" again (the question check fails); let a press on the card confirm (the
// card-press check fails).
void archiveAsksFirst() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.pick(0);                                    // "third"
    CHECK(w.transcriptHas("third"));
    auto sent = w.link.sent.size();
    w.commandW();
    CHECK(w.view.modal && w.view.modal->id == "archive_session" && w.view.modal->subject == 3);
    CHECK(openModal(w.view) != nullptr && std::string(openModal(w.view)) == "modal");
    // The question, once, and nothing else in the card: the session's name as its menu row shows it.
    PrLayoutNode card = kPrLayoutNodeNone;
    for (const auto& p : w.view.popups)
        if (p.kind == "modal") card = p.card;
    std::string name;
    for (const auto& row : w.view.sessionList()) if (row.id == 3) name = row.label;
    CHECK(!name.empty() && w.textOf(card) == "Archive " + name + "?");
    if (w.textOf(card) != "Archive " + name + "?") std::fprintf(stderr, "  the card says \"%s\"\n", w.textOf(card).c_str());
    // A press on the card confirms nothing: no button, and still asking.
    const PrRect inside = w.bounds(card);
    w.click(PrVec2{(inside.left + inside.right) / 2, (inside.top + inside.bottom) / 2});
    w.frames(2);
    CHECK(w.view.modal && w.link.sent.size() == sent);
    CHECK(w.link.sent.size() == sent);            // nothing sent while it asks
    w.key(PrAppKey('A'), PrAppKeyCode_KeyA);      // any other key: still asking, nothing typed or sent
    CHECK(w.view.modal && w.link.sent.size() == sent && w.ai().draft.empty());
    w.key(PrAppKey('N'), PrAppKeyCode_KeyN);      // N and Y are not answers
    w.key(PrAppKey('Y'), PrAppKeyCode_KeyY);
    CHECK(w.view.modal && w.link.sent.size() == sent && w.ai().draft.empty());
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);  // one frame: gone in it
    CHECK(!w.view.modal && w.link.sent.size() == sent);
    // A press outside the card: no.
    w.commandW();
    CHECK(w.view.modal);
    w.click(PrVec2{4, w.extent.y - 4});
    w.frames(2);
    CHECK(!w.view.modal && w.link.sent.size() == sent);
    sent = w.link.sent.size();
    w.commandW();
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    CHECK(!w.view.modal && w.closesOf(sent, 3) == 1);
    // In order: the stop of its turn, the archive, the ensure.
    std::vector<sync::ActionKind> kinds;
    for (std::size_t i = sent; i < w.link.sent.size(); ++i) kinds.push_back(w.link.sent[i].kind);
    CHECK((kinds == std::vector<sync::ActionKind>{sync::ActionKind::Stop, sync::ActionKind::Close,
                                                  sync::ActionKind::Ensure}));
    CHECK(w.link.sent.size() == sent + 3 && w.link.sent[sent].session == 3 && w.link.sent[sent + 2].aiName == "rowan");
    CHECK(w.ai().draft.empty());                  // Enter answered the question; nothing was sent as a prompt
    // The server archives it: the tab shows the neighbour below it, "second", not the AI's first.
    w.open.erase(w.open.begin() + 2);
    w.publish();
    w.frames(3);
    CHECK(w.transcriptHas("second") && !w.transcriptHas("first"));
}

// Ask only when dirty (Glenn, 2026-12-04: "When is the cmd-w on dirty not going to prompt?" / "on not dirty."):
// Command-W on a session that holds nothing but notices, with nothing typed in the prompt, asks nothing: the close
// cue once and no other, then a stop, the archive and an ensure, as the yes path sends. A draft, a prompt in the
// session, or ui_flags archive_clean_session_without_asking off, and it asks, sending nothing. Plants: drop the draft
// check in view.cpp ArchiveSession (the draft case archives), or the Notice test in frame_host.cpp sessionLooksClean
// (the dirty case archives); each fails here.
void cleanArchivesWithoutAsking() {
    const auto setUp = [](Window& w) {
        w.clean = {3};
        w.publish();
        w.frames(2);
        w.pick(0);                                // "fresh", the newest
    };
    {
        Window w({{1, "first"}, {2, "second"}, {3, "fresh"}});
        setUp(w);
        const auto sent = w.link.sent.size();
        w.heard.clear();
        w.commandW();
        CHECK(!w.view.modal && openModal(w.view) == nullptr);
        std::vector<sync::ActionKind> kinds;
        for (std::size_t i = sent; i < w.link.sent.size(); ++i) kinds.push_back(w.link.sent[i].kind);
        CHECK((kinds == std::vector<sync::ActionKind>{sync::ActionKind::Stop, sync::ActionKind::Close,
                                                      sync::ActionKind::Ensure}));
        CHECK(w.closesOf(sent, 3) == 1);
        const Chirp& close = w.view.windowApp.surface.sessionCloseChirp;
        CHECK(w.heard.size() == 1 && w.heard[0].startHz == close.startHz && w.heard[0].notes == close.notes &&
              w.heard[0].gain == close.gain && close.gain > 0);
    }
    {   // A draft typed in its prompt: it asks.
        Window w({{1, "first"}, {2, "second"}, {3, "fresh"}});
        setUp(w);
        w.type('x');
        CHECK(w.ai().draft == "x");
        const auto sent = w.link.sent.size();
        w.commandW();
        CHECK(w.view.modal && w.view.modal->id == "archive_session" && w.link.sent.size() == sent);
    }
    {   // A prompt in the session: it asks.
        Window w({{1, "first"}, {2, "fresh"}, {3, "third"}});
        w.clean = {2};
        w.publish();
        w.frames(2);
        w.pick(0);                                // "third"
        const auto sent = w.link.sent.size();
        w.commandW();
        CHECK(w.view.modal && w.view.modal->id == "archive_session" && w.link.sent.size() == sent);
    }
    {   // The setting off: it asks.
        Window w({{1, "first"}, {2, "second"}, {3, "fresh"}});
        w.layer(R"({"ui_flags":{"archive_clean_session_without_asking":false}})");
        setUp(w);
        const auto sent = w.link.sent.size();
        w.commandW();
        CHECK(w.view.modal && w.view.modal->id == "archive_session" && w.link.sent.size() == sent);
    }
}

// Glenn, 2026-12-04: "When I go cmd-n it creates a new session, but then when i go cmd-w, the old session takes many
// [seconds] before it shows its contents again" and "the old session should maintain its contents so i can switch to it
// instantly.": a session the tab left keeps its contents in the window (sync::Mirror::setKept, ui_style
// sessions_kept_per_tab), so going back to it shows the whole of it in the frame the switch is applied, though the
// state now carries only its tail, with no "not shown" notice and no history to wait for, and it then holds still.
// The same through Command-N then Command-W's fall-back, and through the session menu. Plant: keep nothing in
// Mirror::restart (sessions_kept_per_tab 0, or drop the restore); the fall-back shows the tail and the notice.
std::size_t personLines(const Window& w) {
    std::size_t n = 0;
    for (const auto& e : w.ai().transcript) n += e.kind == EntryKind::Person;
    return n;
}
bool noticeOfMissing(const Window& w) {
    for (const auto& e : w.ai().transcript)
        if (e.kind == EntryKind::Notice && e.text.find("not shown") != std::string::npos) return true;
    return false;
}
void switchBackIsInstant() {
    const auto lines = [] {
        std::vector<std::string> out;
        out.push_back("first");                   // the prompt the window was first sent
        for (int k = 1; k < 40; ++k) out.push_back("line " + std::to_string(k));
        return out;
    };
    // Command-N, then Command-W on the new clean session: the tab falls back to the old one.
    {
        Window w({{1, "first"}});
        w.history[1] = lines();
        w.publish();
        w.frames(2);
        CHECK(personLines(w) == 40 && w.transcriptHas("first") && w.transcriptHas("line 39"));
        w.commandN();
        w.open.push_back({2, "made"});
        w.clean = {2};
        w.tailFrom[1] = 24;                       // the server now sends the old session's tail alone
        w.publish();
        w.frames(3);
        CHECK(!w.transcriptHas("line 39") && w.mirrorSession() == 2);
        const auto sent = w.link.sent.size();
        w.commandW();
        CHECK(!w.view.modal && w.closesOf(sent, 2) == 1);
        w.open.pop_back();                        // the server archives it
        w.publish();
        w.frame();                                // the one frame that applies the state
        CHECK(w.mirrorSession() == 1);
        CHECK(personLines(w) == 40 && w.transcriptHas("first") && w.transcriptHas("line 39") && !noticeOfMissing(w));
        const auto generation = w.ai().transcriptGeneration;
        w.frames(5);                              // and it holds still
        CHECK(w.ai().transcriptGeneration == generation && personLines(w) == 40 && w.link.history.empty());
    }
    // The session menu: show the other session, then back.
    {
        Window w({{1, "first"}, {2, "second"}});
        w.history[1] = lines();
        w.publish();
        w.frames(2);
        CHECK(personLines(w) == 40);
        w.pick(0);                                // "second", the newest
        CHECK(w.transcriptHas("second") && !w.transcriptHas("line 39"));
        w.tailFrom[1] = 24;
        w.publish();
        w.frames(2);
        w.click(w.tabNode("rowan"));
        CHECK(w.view.sessionMenu.rowNodes.size() == 2);
        if (w.view.sessionMenu.rowNodes.size() == 2) w.click(w.view.sessionMenu.rowNodes[1]);
        w.frame();
        CHECK(w.mirrorSession() == 1);
        CHECK(personLines(w) == 40 && w.transcriptHas("first") && !noticeOfMissing(w));
    }
}

// The Sends (prompts and server commands) sent from index `from`, as session and text.
std::vector<std::pair<sync::SessionId, std::string>> sendsOf(const Window& w, std::size_t from) {
    std::vector<std::pair<sync::SessionId, std::string>> out;
    for (std::size_t i = from; i < w.link.sent.size(); ++i)
        if (w.link.sent[i].kind == sync::ActionKind::Send || w.link.sent[i].kind == sync::ActionKind::Queue)
            out.push_back({w.link.sent[i].session, w.link.sent[i].text});
    return out;
}

// `text` typed in rowan's prompt and Enter pressed.
void enterTyped(Window& w, const std::string& text) {
    w.model.set_draft(w.tabOf("rowan"), text);
    w.frames(1);
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
}

// With the AI's last live session Command-W does what /clear does (Glenn, 2026-12-08: of /close, "When you are on the
// last session for that AI tab, /close becomes /clear OK?", then "Same for if I do cmd-w" and "(but cmd-w always has
// the confirm, if the session is dirty)"). Clean (Command-W's one test of dirty, cleanArchivesWithoutAsking): /clear goes
// up at once as typed, no question, nothing closed or archived, the tab stays. Dirty (a prompt in it, or a draft
// typed): "Clear <session name>?" first and nothing sent; Escape sends nothing; Enter sends /clear and keeps the draft.
// A key repeat of a held Command-W does nothing more. Plants: the old `live < 2` fall-back to CloseTab in view.cpp
// closeShownSession (nothing is sent: the first check fails); drop the dirty test there (the second case clears at
// once); drop clear_session from answerModal (Enter sends nothing).
void lastSessionCommandWClears() {
    {   // Clean: cleared at once.
        Window w({{1, "only"}});
        w.clean = {1};
        w.publish();
        w.frames(2);
        const auto tabs = w.model.tab_count();
        const auto sent = w.link.sent.size();
        w.commandW();
        CHECK(!w.view.modal && openModal(w.view) == nullptr);
        CHECK((sendsOf(w, sent) == std::vector<std::pair<sync::SessionId, std::string>>{{1, "/clear"}}));
        CHECK(w.closesOf(sent, 1) == 0 && w.model.tab_count() == tabs && w.activeName() == "rowan");
    }
    {   // Dirty, by a prompt in it: asks first.
        Window w({{1, "only"}});
        const auto sent = w.link.sent.size();
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.modifiers = style::kCommand;
        e.keyboard.key = PrAppKey('W');
        e.keyboard.code = PrAppKeyCode_KeyW;
        w.input(e);
        w.frame();
        CHECK(w.view.modal && w.view.modal->id == "clear_session" && w.link.sent.size() == sent);
        e.keyboard.repeat = true;               // held: the repeats ask nothing more and send nothing
        w.input(e);
        w.frame();
        e.kind = PrAppEventKind_KeyUp;
        e.keyboard.repeat = false;
        w.input(e);
        w.frame();
        CHECK(w.view.modal && w.view.modal->id == "clear_session" && w.link.sent.size() == sent);
        w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        w.frames(2);
        CHECK(!w.view.modal && w.link.sent.size() == sent);
        w.commandW();
        CHECK(w.view.modal && w.view.modal->id == "clear_session");
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.frames(2);
        CHECK(!w.view.modal && (sendsOf(w, sent) == std::vector<std::pair<sync::SessionId, std::string>>{{1, "/clear"}}));
        CHECK(w.closesOf(sent, 1) == 0 && w.transcriptHas("only"));
    }
    {   // Dirty, by a draft: asks, and the draft stays after the clear.
        Window w({{1, "only"}});
        w.clean = {1};
        w.publish();
        w.frames(2);
        w.type('x');
        const auto sent = w.link.sent.size();
        w.commandW();
        CHECK(w.view.modal && w.view.modal->id == "clear_session" && w.link.sent.size() == sent);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.frames(2);
        CHECK((sendsOf(w, sent) == std::vector<std::pair<sync::SessionId, std::string>>{{1, "/clear"}}));
        CHECK(w.ai().draft == "x");
    }
}

// /new is Command-N typed, and /new <name> names the new session as /name does (Glenn, 2026-12-08: "can you please add
// /new and /terminal as commands in any AI prompt, they simply create a new session in the current AI tab and a
// terminal tab respectively. /new can take the name as an argument (optionally)."). Enter on /new sends the one create
// Command-N sends (the AI's, copying the session shown), with Command-N's cue, and nothing as a prompt; the tab shows
// the new session once the server makes it. With a name, /name <name> goes to the new session once it exists, after the
// opening prompt, and never to the old one; /new is never in any transcript. Plants: drop the /new rows from window.star
// prompt_key (/new goes to the AI as a prompt); drop the runTyped of /name in view.cpp (no name is sent).
void slashNewMakesAndNames() {
    {
        Window w({{1, "first"}});
        const auto sent = w.link.sent.size();
        w.names.clear();
        enterTyped(w, "/new");
        CHECK(w.link.sent.size() == sent + 1);
        if (w.link.sent.size() == sent + 1)
            CHECK(w.link.sent.back().kind == sync::ActionKind::Create && w.link.sent.back().aiName == "rowan" &&
                  w.link.sent.back().session == 1);
        CHECK((w.names == std::vector<std::string>{"new"}) && w.ai().draft.empty());
        w.open.push_back({2, "made"});
        w.publish();
        w.frames(4);
        CHECK(w.mirrorSession() == 2 && w.transcriptHas("made") && !w.transcriptHas("/new"));
        for (const auto& [session, text] : sendsOf(w, sent)) CHECK(text.find("/new") == std::string::npos &&
                                                                    text.find("/name") == std::string::npos);
    }
    {
        Window w({{1, "first"}});
        const auto sent = w.link.sent.size();
        enterTyped(w, "/new  the big plan ");
        CHECK(w.link.sent.size() == sent + 1 && w.link.sent.back().kind == sync::ActionKind::Create);
        CHECK(w.ai().draft.empty() && sendsOf(w, sent).empty());   // the name waits for the session
        w.open.push_back({2, "made"});
        w.publish();
        w.frames(4);
        CHECK(w.mirrorSession() == 2);
        const auto sends = sendsOf(w, sent);
        CHECK(!sends.empty() && sends.back() == std::make_pair(sync::SessionId(2), std::string("/name the big plan")));
        for (const auto& [session, text] : sends) CHECK(session == 2 && text.find("/new") == std::string::npos);
        if (sends.empty() || sends.back().second != "/name the big plan")
            for (const auto& [session, text] : sends) std::fprintf(stderr, "  sent %llu: %s\n", (unsigned long long)session, text.c_str());
    }
}

// /terminal is Command-T typed (Glenn, 2026-12-08): Enter on it opens a terminal tab and shows it, as Command-T does,
// sends nothing to the AI, and leaves the AI's prompt empty. Plant: drop the /terminal row from window.star prompt_key.
void slashTerminalOpensATerminal() {
    Window w({{1, "first"}});
    const auto tabs = w.model.tab_count();
    const auto sent = w.link.sent.size();
    enterTyped(w, "/terminal");
    CHECK(w.model.tab_count() == tabs + 1 && w.model.tab(w.model.active()).kind == TabKind::Terminal);
    // Nothing goes to the AI (the window may tell the server what it read as the AI's tab is left, as Command-T's does).
    CHECK(w.terminals.running.size() == 1 && sendsOf(w, sent).empty() && w.ai().draft.empty());
    // The same as Command-T: one more terminal tab.
    w.key(PrAppKey('T'), PrAppKeyCode_KeyT, style::kCommand);
    CHECK(w.model.tab_count() == tabs + 2 && w.terminals.running.size() == 2);
}

// /close closes the session the tab shows at once, dirty or not, never asking (Glenn, 2026-12-08: "please add /close
// which means close the current AI tab session. When done this way there is no confirm dialog. When you are on the last
// session for that AI tab, /close becomes /clear OK?"): with two sessions, the shown one (with prompts in it) gets the
// close /close always made (a final Close, then an ensure of the AI) with the close cue once, no question, and /close
// is sent to no one; with the AI's last session, /clear goes up as typed and nothing is closed. Command-W on the same
// dirty session still asks (archiveAsksFirst, cleanArchivesWithoutAsking). Plants: put back the /close confirm draft in
// window.star prompt_key (nothing closes); ask in closeShownSession with no key (a modal shows).
void slashCloseClosesAtOnce() {
    {
        Window w({{1, "first"}, {2, "second"}});
        w.pick(0);                                // "second", the newest
        CHECK(w.mirrorSession() == 2);
        const auto sent = w.link.sent.size();
        w.names.clear();
        enterTyped(w, "/close");
        CHECK(!w.view.modal && openModal(w.view) == nullptr);
        CHECK(w.link.sent.size() == sent + 2);
        if (w.link.sent.size() == sent + 2) {
            CHECK(w.link.sent[sent].kind == sync::ActionKind::Close && w.link.sent[sent].session == 2 &&
                  w.link.sent[sent].text.empty());
            CHECK(w.link.sent[sent + 1].kind == sync::ActionKind::Ensure && w.link.sent[sent + 1].aiName == "rowan");
        }
        CHECK(w.heardOf("close") == 1 && w.ai().draft.empty() && sendsOf(w, sent).empty());
        // The same dirty session's Command-W asks first, as before.
        Window k({{1, "first"}, {2, "second"}});
        k.pick(0);
        const auto before = k.link.sent.size();
        k.commandW();
        CHECK(k.view.modal && k.view.modal->id == "archive_session" && k.link.sent.size() == before);
    }
    {
        Window w({{1, "only"}});
        const auto sent = w.link.sent.size();
        enterTyped(w, "/close");
        CHECK(!w.view.modal && w.closesOf(sent, 1) == 0);
        CHECK((sendsOf(w, sent) == std::vector<std::pair<sync::SessionId, std::string>>{{1, "/clear"}}));
        CHECK(w.ai().draft.empty() && !w.transcriptHas("/close"));
    }
}

// A client policy edit the window refuses draws nothing in the person's window (Glenn, 2026-12-05: "please don't show
// me stuff like this"; "this goes to the AI who did the request only."): no line under the transcript, no notice, no
// transcript entry; the last good settings stay, and the refusal is counted for the log. Plant: set View::problem from
// the refusal again (#998's on-screen line).
void refusedPolicyDrawsNothing() {
    Window w({{1, "first"}, {2, "second"}});
    w.frames(2);
    const auto entries = w.ai().transcript.size();
    const auto refusals = w.view.windowApp.refusals;
    const bool wrap = w.view.windowApp.surface.flags.session_menu_wrap_sessions;
    std::string why;
    CHECK(w.view.application->adoptLayer("./refused-test.bundle.json",
                                         R"({"version":1,"settings":{"tab_style":{"opacity":7}}})", why) != 0);
    w.frames(3);
    CHECK(w.view.windowApp.refusals == refusals + 1);
    CHECK(w.view.windowApp.refusedWhy.find("tab_style") != std::string::npos);
    CHECK(w.view.problem.empty());
    CHECK(w.ai().transcript.size() == entries);
    for (const auto& e : w.ai().transcript) CHECK(e.text.find("refused") == std::string::npos);
    CHECK(w.view.windowApp.surface.flags.session_menu_wrap_sessions == wrap);   // the last good settings
}

// /load is Command-L typed (Glenn, 2026-12-05: "/load is a nexus feature", "cmd-L and /load are the same!"): Enter on
// it opens the same Load modal, asking the first page as Command-L does, sends nothing to the AI, and leaves the
// prompt empty; Escape closes it with nothing sent. Words after it open nothing and send nothing. Plants: drop the
// /load row from window.star prompt_key (it goes to the AI as a prompt); open a modal of its own (the asked check).
void slashLoadIsCommandL() {
    Window w({{1, "first"}, {4, "fourth"}});
    w.frames(2);
    const auto sent = w.link.sent.size();
    w.model.set_draft(w.model.active(), "/load");
    w.frames(1);
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
    CHECK(w.view.archived.open() && openModal(w.view) != nullptr && std::string(openModal(w.view)) == "archived");
    CHECK((w.link.asked == std::vector<std::pair<std::string, sync::SessionId>>{{"rowan", 0}}));
    CHECK(w.link.sent.size() == sent && !w.transcriptHas("/load"));
    CHECK(w.ai().draft.empty());
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frames(2);
    CHECK(!w.view.archived.open() && w.link.sent.size() == sent);
    // The same as Command-L: the same modal, the same first ask.
    w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
    CHECK(w.view.archived.open() && w.link.asked.size() == 2 && w.link.asked.back().second == 0);
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frames(2);
    // Words after it: one line, nothing opened, nothing sent, the draft kept.
    w.model.set_draft(w.model.active(), "/load please");
    w.frames(1);
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
    CHECK(!w.view.archived.open() && w.link.sent.size() == sent && w.link.asked.size() == 2);
    CHECK(w.ai().draft == "/load please" && !w.transcriptHas("/load please"));
}

// Command-L on an AI's tab: the list of its archived sessions opens and asks the server for the first page (below no
// id); the rows come newest first, each with its archive time; Down past the last row asks the next page below the
// oldest held, and an empty page ends the asking; Up and Down move the highlight, as the model picker's; Escape closes and
// sends nothing; Enter loads the highlighted one (a Load naming it, and the tab's shown session for a refusal);
// once the server holds it again the tab shows it, in the menu at its place by creation (between 1 and 4, not the
// top). Plants: drop the Command-L binding from window.star (the list never opens); ask the next page with before = 0
// (the second ask's check fails); have loadSession skip awaitLoad (the tab stays on "fourth").
void archivedListLoads() {
    Window w({{1, "first"}, {4, "fourth"}});
    w.pick(0);                                    // "fourth"
    CHECK(w.transcriptHas("fourth"));
    const auto row = [](sync::SessionId id, const char* prompt, std::uint64_t ms) {
        auto v = std::make_shared<sync::SessionView>();
        v->id = id;
        v->info = {"rowan", "claude", "", "", ""};
        v->info.archivedMs = ms;
        v->entries.push_back(std::make_shared<const sync::SessionEntry>(
            sync::SessionEntry{EntryKind::Person, prompt, true}));
        return sync::SessionRef(v);
    };
    const auto sent = w.link.sent.size();
    w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
    CHECK(w.view.archived.open() && openModal(w.view) != nullptr && std::string(openModal(w.view)) == "archived");
    CHECK((w.link.asked == std::vector<std::pair<std::string, sync::SessionId>>{{"rowan", 0}}));
    // The first page: 3 and 2, newest first.
    w.link.pages.push_back({"rowan", 0, {row(3, "third", 1764892800000), row(2, "second", 1764806400000)}, false, {}});
    w.frames(2);
    CHECK(w.view.archived.rows.size() == 2 && w.view.archived.rows[0].id == 3 && w.view.archived.rows[1].id == 2);
    CHECK(w.view.archived.rows[0].label == "third" && w.view.archived.rows[0].archivedMs == 1764892800000);
    CHECK(w.view.accountRows.size() == 2);       // the selector's rows (view.cpp accountSelector)
    // Its last row is highlighted-reachable: the next page was asked below the oldest held, 2.
    CHECK(w.link.asked.size() == 2 && w.link.asked.back() == std::make_pair(std::string("rowan"), sync::SessionId(2)));
    w.link.pages.push_back({"rowan", 2, {}, false, {}});
    w.frames(2);
    CHECK(w.view.archived.end && !w.view.archived.asking && w.link.asked.size() == 2);
    // The keys, as the model picker's: Down moves to "second", Up moves back.
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    w.frames(1);
    CHECK(w.view.archived.highlight == 1);
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    w.frames(1);
    CHECK(w.view.archived.highlight == 0);
    CHECK(w.ai().draft.empty());                  // no key reached the prompt
    // Escape closes, sending nothing.
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frames(2);
    CHECK(!w.view.archived.open() && openModal(w.view) == nullptr && w.link.sent.size() == sent);
    // Open again: a fresh first page; Down to "second", Enter loads it.
    w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
    CHECK(w.view.archived.open() && w.view.archived.rows.empty());
    CHECK(w.link.asked.size() == 3 && w.link.asked.back().second == 0);
    w.link.pages.push_back({"rowan", 0, {row(3, "third", 0), row(2, "second", 0)}, false, {}});
    w.frames(2);
    w.link.pages.push_back({"rowan", 2, {}, false, {}});
    w.frames(2);
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    w.frames(1);
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
    CHECK(!w.view.archived.open());
    CHECK(w.link.sent.size() == sent + 1);
    if (w.link.sent.size() != sent + 1) return;
    CHECK(w.link.sent.back().kind == sync::ActionKind::Load && w.link.sent.back().session == 2 &&
          w.link.sent.back().request == 4 && w.link.sent.back().text.empty());
    CHECK(w.ai().draft.empty());                  // Enter loaded; nothing was sent as a prompt
    // The server holds it again: the tab shows it, at its place by creation.
    w.open = {{1, "first"}, {2, "second"}, {4, "fourth"}};
    w.publish();
    w.frames(3);
    CHECK(w.transcriptHas("second") && !w.transcriptHas("fourth"));
    w.click(w.tabNode("rowan"));
    CHECK((w.rows() == std::vector<std::string>{"fourth", "second", "first"}));
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    // A click on a row loads too; a failed page says why.
    w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
    w.link.pages.push_back({"rowan", 0, {row(3, "third", 0)}, false, {}});
    w.frames(2);
    w.link.pages.push_back({"rowan", 3, {}, true, "not reached"});
    w.frames(2);
    CHECK(w.view.archived.problem == "not reached" && w.view.archived.end);
    CHECK(w.view.accountRows.size() == 1);
    if (w.view.accountRows.size() == 1) w.click(w.view.accountRows[0]);
    w.frames(2);
    CHECK(!w.view.archived.open() && w.link.sent.back().kind == sync::ActionKind::Load &&
          w.link.sent.back().session == 3);
}

// Command-L's list is the model picker's selector (Glenn, 2026-12-05: "I dislike the archived sessions load dialog.
// It's too cluttered.", then "It should just be a standard selection dialog, like with models, and for the current AI
// only", "it should scroll and wrap around", "up/down"): the window's one selector card, centred, with no title bar,
// close button or other button, a row per archived session of the tab's AI by name, and nothing said of a page the server
// could not give. The empty line shows only when the list is known to be empty. Plain Up and Down move the highlight,
// wrapping at the ends, the rows scrolling so that the highlighted one is always shown.
namespace load {

sync::SessionRef archivedRow(sync::SessionId id, const std::string& name) {
    auto v = std::make_shared<sync::SessionView>();
    v->id = id;
    v->info = {"rowan", "claude", "", "", ""};
    v->info.archivedMs = 1764892800000;
    v->entries.push_back(std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::Person, name, true}));
    return sync::SessionRef(v);
}

// The text of the selector card that shows, or "" when none does.
std::string selectorText(Window& w) {
    for (const auto& p : w.view.popups)
        if (p.kind == "account_selector") return w.textOf(p.card);
    return {};
}

bool anyPopupHas(Window& w, std::string_view text) {
    for (const auto& p : w.view.popups)
        if (w.textOf(p.card).find(text) != std::string::npos) return true;
    return false;
}

} // namespace load

void loadListIsTheModelSelector() {
    Window w({{1, "first"}, {4, "fourth"}});
    w.pick(0);
    w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
    // The tab's AI alone is asked.
    CHECK((w.link.asked == std::vector<std::pair<std::string, sync::SessionId>>{{"rowan", 0}}));
    w.link.pages.push_back({"rowan", 0, {load::archivedRow(3, "third"), load::archivedRow(2, "second")}, false, {}});
    w.frames(2);
    // The next page fails: said nowhere on the card.
    w.link.pages.push_back({"rowan", 2, {}, true, "the server lists no archived sessions (it is older than this window, "
                                                  "or not running)"});
    w.frames(3);
    const std::string card = load::selectorText(w);
    if (card.empty() || card.find("third") == std::string::npos)
        std::fprintf(stderr, "  the selector says \"%s\"\n", card.c_str());
    CHECK(card.find("third") != std::string::npos && card.find("second") != std::string::npos);
    CHECK(!load::anyPopupHas(w, "lists no archived sessions") && !load::anyPopupHas(w, "older than this window"));
    CHECK(!load::anyPopupHas(w, "Archived sessions") && !load::anyPopupHas(w, "×") &&
          !load::anyPopupHas(w, "archived Sat") && !load::anyPopupHas(w, "No archived sessions"));
    for (const auto& p : w.view.popups) CHECK(p.kind != "archived");    // no dialog of its own: the selector
    // Plain Down, then Enter: the second loads.
    const auto sent = w.link.sent.size();
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    w.frames(2);
    CHECK(w.view.archived.highlight == 1);
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
    CHECK(!w.view.archived.open() && w.link.sent.size() == sent + 1);
    if (w.link.sent.size() == sent + 1)
        CHECK(w.link.sent.back().kind == sync::ActionKind::Load && w.link.sent.back().session == 2);
}

void loadEmptyLineOnlyWhenEmpty() {
    {
        // Known empty: the one line.
        Window w({{1, "first"}, {4, "fourth"}});
        w.pick(0);
        w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
        w.link.pages.push_back({"rowan", 0, {}, false, {}});
        w.frames(3);
        CHECK(load::selectorText(w).find("No archived sessions") != std::string::npos);
        w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        w.frames(2);
        CHECK(!w.view.archived.open() && load::selectorText(w).empty());
    }
    {
        // A server that cannot answer: nothing more than the card, no line of why, no empty line.
        Window w({{1, "first"}, {4, "fourth"}});
        w.pick(0);
        w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
        w.link.pages.push_back({"rowan", 0, {}, true, "the server was not reached for its archived sessions"});
        w.frames(3);
        CHECK(!load::anyPopupHas(w, "not reached") && !load::anyPopupHas(w, "No archived sessions"));
    }
}

void loadWrapsAndScrolls() {
    Window w({{1, "first"}, {40, "newest"}});
    w.pick(0);
    w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
    std::vector<sync::SessionRef> rows;
    for (int i = 0; i < 30; ++i) rows.push_back(load::archivedRow(sync::SessionId(39 - i), "session " + std::to_string(i)));
    w.link.pages.push_back({"rowan", 0, rows, false, {}});
    w.frames(2);
    w.link.pages.push_back({"rowan", 10, {}, false, {}});
    w.frames(3);
    CHECK(w.view.archived.rows.size() == 30 && w.view.archived.end);
    const auto shows = [&](int i) {
        const std::string card = load::selectorText(w);
        return card.find("session " + std::to_string(i)) != std::string::npos;
    };
    CHECK(w.view.archived.highlight == 0 && shows(0) && !shows(29));
    // Plain Up from the first: the last, in sight.
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    w.frames(2);
    CHECK(w.view.archived.highlight == 29);
    CHECK(shows(29) && !shows(0));
    // Plain Down from the last: the first, in sight.
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    w.frames(2);
    CHECK(w.view.archived.highlight == 0);
    CHECK(shows(0) && !shows(29));
    // Plain Down through the list: each step one row, the highlighted one always shown.
    for (int i = 1; i < 30; ++i) {
        w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
        w.frames(1);
        if (w.view.archived.highlight != std::size_t(i) || !shows(i)) {
            std::fprintf(stderr, "  step %d: highlight %zu\n", i, w.view.archived.highlight);
            CHECK(false);
            break;
        }
    }
}

// The close cue (Glenn, 2026-12-04: "we should have a sound for cmd-w, same for on tabs when closed, and AI session
// when closed. iconic, for closing a session, and distinct from other sounds."; "please don't play the close overlay
// sound when i go cmd-w on an ai session"): sounds.session_close, requested exactly once by each close and by nothing
// else, on the press. Command-W on a terminal's tab closes it with the cue and no tab blip; the archive question
// answered yes (Enter) plays the generic selection sound alone, sounds.select, the tab's "bloop", and never the close cue
// beside it (Glenn, 2026-12-05: "can you please make sure when I go \"enter\" in archive session, it just plays the same
// \"bloop\" as tab selection? This is our generic \"selection\" sound see."); backed out of by Escape it requests
// `cancel` alone, by a press outside no close cue. Plants: drop View::chirpClosed from view.cpp's CloseTab (the
// terminal check fails); play the close cue on the archive's yes as well (each yes check fails); call it twice (every
// "exactly once" fails); play the tab blip for the neighbour a close leaves selected (the terminal check fails).
void everyCloseRequestsTheCloseCueOnce() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}, {4, "fourth"}});
    CHECK(w.view.windowApp.surface.sessionCloseChirp.gain > 0);     // the shipped table has it, audible
    const auto tabs = w.model.tab_count();
    w.model.add_terminal();
    w.frames(2);
    CHECK(w.model.tab(w.model.active()).kind == TabKind::Terminal && w.model.tab_count() == tabs + 1);
    w.names.clear();
    w.commandW();
    CHECK(w.model.tab_count() == tabs && w.model.tab(w.model.active()).kind != TabKind::Terminal);
    CHECK((w.names == std::vector<std::string>{"close"}));
    w.model.select_tab(w.tabOf("rowan"));
    w.frames(2);
    w.pick(0);
    w.names.clear();
    w.commandW();
    CHECK(w.view.modal && (w.names == std::vector<std::string>{"other"}));   // asking is not closing: it shows with modal_open
    w.names.clear();
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    CHECK(!w.view.modal && (w.names == std::vector<std::string>{"cancel"}));
    w.commandW();
    w.click(PrVec2{4, w.extent.y - 4});
    w.frames(2);
    CHECK(!w.view.modal && w.heardOf("close") == 0);
    for (int round = 0; round < 2; ++round) {
        const auto sent = w.link.sent.size();
        const auto shown = w.view.shownSession ? w.view.shownSession() : 0;
        w.commandW();
        CHECK(w.view.modal && shown != 0);
        w.names.clear();
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        CHECK(!w.view.modal && w.closesOf(sent, shown) == 1);
        CHECK((w.names == std::vector<std::string>{"select"}));
        CHECK(w.heard.size() >= 1 && w.heard.back().startHz == w.view.windowApp.surface.tabChirp.startHz &&
              w.heard.back().endHz == w.view.windowApp.surface.tabChirp.endHz &&
              w.heard.back().durationMs == w.view.windowApp.surface.tabChirp.durationMs);  // the tab's own bloop
        w.open.erase(std::remove_if(w.open.begin(), w.open.end(), [shown](const auto& o) { return o.first == shown; }),
                     w.open.end());
        w.publish();
        w.frames(3);
    }
    w.names.clear();
    w.frames(10);
    CHECK(w.heardOf("close") == 0);                                 // nothing on the server's round trip
}

// A closed session leaves the menu; with one left, the tab shows the AI's name alone and the tab opens nothing.
// Plant: keep a closed session's row.
void closedLeaves() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.open.erase(w.open.begin() + 1);
    w.publish();
    w.frames(2);
    w.click(w.tabNode("rowan"));
    CHECK((w.rows() == std::vector<std::string>{"third", "first"}));
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.open.erase(w.open.begin() + 1);
    w.publish();
    w.frames(2);
    w.click(w.tabNode("rowan"));
    CHECK(!w.menuShows() && w.tabText("rowan") == "Rowan");
}

} // namespace

// The wrap is a setting (ui_flags session_menu_wrap_sessions, a person's layer, live with no rebuild), shipped on since
// 2026-12-05 (Glenn: "let's add wrapping around"): on, Down on the last row lights the top and Up on the top the last,
// plain or with Command, each with its cue; off, they stop there with no cue. Plants: ignore the setting (session_menu.h
// wrap: never wrap); ship it off.
void wrapIsASetting() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.frames(2);
    CHECK(w.view.windowApp.surface.flags.session_menu_wrap_sessions);
    w.commandArrow(true);                                   // one step up from "first", the bottom row
    CHECK(w.lit() == std::optional<std::size_t>(1));
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.lit() == std::optional<std::size_t>(2));
    int cues = w.cues;
    w.commandArrow(false);
    CHECK(w.lit() == std::optional<std::size_t>(0) && w.cues == cues + 1);  // Command-Down on the last row: the top
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(w.lit() == std::optional<std::size_t>(2));        // Up on the top row: the last
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.lit() == std::optional<std::size_t>(0));
    w.stopRows();
    CHECK(w.menuShows() && !w.view.windowApp.surface.flags.session_menu_wrap_sessions);
    cues = w.cues;
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(w.lit() == std::optional<std::size_t>(0) && w.cues == cues);    // off: stops, no cue
    w.wrapRows();
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(w.lit() == std::optional<std::size_t>(2) && w.cues == cues + 1); // on again, live
}

// Tab stepping by Command-Left/Right with no menu wraps round the row (Glenn, 2026-12-09: "can you please make it so
// that the tab menu left/right wraps around selection"): on the first of three tabs Command-Left selects the last, and
// on the last Command-Right the first, each with the tab cue once, and the window then stands still (no tab, strip or
// cue changes over 60 frames). With tab_navigation_wrap false in a person's layer the ends stop again, quiet (Glenn,
// 2026-12-04: "and all left/right tab selection :)"). Plant: ship tab_navigation_wrap false (the ends stop).
void tabStepWrapsAtTheEnds() {
    Window w({{1, "first"}, {2, "second"}});
    w.model.add_terminal();
    w.frames(2);
    const std::size_t last = w.model.tab_count() - 1;
    CHECK(last == 2);
    w.model.select_tab(0);
    w.frames(3);
    int cues = w.cues;
    w.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft, style::kCommand);
    w.frames(2);
    CHECK(w.model.active() == last && w.cues == cues + 1 && w.names.back() == "tab");
    cues = w.cues;
    w.key(PrAppKey_Right, PrAppKeyCode_ArrowRight, style::kCommand);
    w.frames(2);
    CHECK(w.model.active() == 0 && w.cues == cues + 1 && w.names.back() == "tab");
    w.key(PrAppKey_Right, PrAppKeyCode_ArrowRight, style::kCommand);
    w.frames(2);
    CHECK(w.model.active() == 1 && w.cues == cues + 2);
    // Still: after the wrap, nothing moves or plays.
    w.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft, style::kCommand);
    w.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft, style::kCommand);
    w.frames(2);
    CHECK(w.model.active() == last);
    cues = w.cues;
    std::vector<PrRect> strip;
    for (std::size_t i = 0; i < w.model.tab_count(); ++i) strip.push_back(w.bounds(w.view.tabNodes[i]));
    int moved = 0;
    for (int i = 0; i < 60; ++i) {
        w.frame();
        moved += w.model.active() != last || w.cues != cues;
        for (std::size_t t = 0; t < strip.size(); ++t) {
            const PrRect r = w.bounds(w.view.tabNodes[t]);
            moved += std::memcmp(&r, &strip[t], sizeof(PrRect)) != 0;
        }
    }
    CHECK(moved == 0);
    // The setting off: the ends stop, and a key that moves nothing plays nothing.
    w.layer(R"({"tab_navigation_wrap":false})");
    cues = w.cues;
    w.key(PrAppKey_Right, PrAppKeyCode_ArrowRight, style::kCommand);
    w.frames(2);
    CHECK(w.model.active() == last && w.cues == cues);
    w.model.select_tab(0);
    w.frames(3);
    cues = w.cues;
    w.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft, style::kCommand);
    w.frames(2);
    CHECK(w.model.active() == 0 && w.cues == cues);
}

// The bindings window.star _SESSION_MENU_PASSES lists run through the open menu and close it, nothing of the menu
// applied: Command-N makes a session of the AI the menu is under and shows it; Command-W asks about the session lit,
// not the one shown; with ui_flags session_menu_follows_tab_step off, Command-Left selects the tab left of the one the
// menu was under, and Command-1 the first tab, the menu closed, as with no menu. The old help key (Command-?, unbound
// since 2026-12-05) is not a pass: the menu keeps it and stays open, and help does not open. Plants: swallow every key
// (no pass); archive the shown session; keep the menu open under the new tab; bind help again.
void listedKeysPassTheMenu() {
    {
        Window w({{1, "first"}, {2, "second"}, {3, "third"}});
        w.withClaude = true;
        w.extra = 2;
        w.publish();
        w.frames(3);
        w.model.select_tab(w.tabOf("stella"));
        w.frames(3);
        w.commandArrow(false);
        const std::string to = w.activeName();
        CHECK(to == "stella" && w.menuShows());
        const auto sent = w.link.sent.size();
        w.commandN();
        CHECK(!w.menuShows() && !w.view.sessionMenu.gesture.open() && w.activeName() == to);
        CHECK(w.link.sent.size() == sent + 1 && w.link.sent.back().kind == sync::ActionKind::Create &&
              w.link.sent.back().aiName == to);
        // Not following (the setting off): Command-Left, the tab to the left of the one the menu was under; then
        // Command-1, the first tab; the menu closes each time.
        w.layer(R"({"ui_flags":{"session_menu_follows_tab_step":false}})");
        w.commandArrow(false);
        const std::size_t under = w.model.active();
        CHECK(w.menuShows() && under > 0);
        w.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft, style::kCommand);
        w.frames(2);
        CHECK(!w.menuShows() && !w.view.sessionMenu.gesture.open() && w.model.active() == under - 1);
        w.model.select_tab(w.tabOf("stella"));
        w.frames(3);
        w.commandArrow(false);
        CHECK(w.menuShows());
        w.key(PrAppKey('1'), PrAppKeyCode_Digit1, style::kCommand);
        w.frames(2);
        CHECK(!w.menuShows() && !w.view.sessionMenu.gesture.open() && w.model.active() == 0);
    }
    {
        Window w({{1, "first"}, {2, "second"}, {3, "third"}});
        w.frames(2);
        w.commandArrow(false);                              // "third" lit, one step down from "first", wrapped
        w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);       // "second" lit
        const auto sent = w.link.sent.size();
        w.commandW();
        CHECK(!w.menuShows() && w.view.modal && w.view.modal->id == "archive_session" && w.view.modal->subject == 2);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        CHECK(!w.view.modal && w.closesOf(sent, 2) == 1 && w.closesOf(sent, 1) == 0);
    }
    {
        Window w({{1, "first"}, {2, "second"}, {3, "third"}});
        w.frames(2);
        w.commandArrow(false);
        w.key(PrAppKey('?'), PrAppKeyCode_Slash, PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift));
        w.frames(2);
        CHECK(w.menuShows() && !w.view.help.open);
    }
}

// Rounded (Glenn, 2026-12-04: "Can you please make the AI tab session menu rounded"): the menu's box has the menu radius
// on all four corners; with the bottom row lit, that row's bottom corners carry the same radius and its top corners
// none; the top row's top corners carry it too, so neither end squares off the box. Plants: drop the last row's bottom
// radius (sessionDropMenu placeRow); square the menu's bottom corners.
void theMenuIsRounded() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.frames(2);
    w.commandArrow(false);                                  // opens on "third", the top row, lit
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);               // wraps to "first", the bottom row
    CHECK(w.menuShows() && w.lit() == std::optional<std::size_t>(2) && w.view.sessionMenu.rowNodes.size() == 3);
    if (w.view.sessionMenu.rowNodes.size() != 3) return;
    const auto radii = [&](PrLayoutNode node) {
        const auto record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, node));
        const auto d = prLayoutDecorationStyleRecord(w.tree, record.groups[PrLayoutGroup_Decoration]);
        std::vector<std::uint32_t> out;
        for (const auto& l : d.radii) out.push_back(l.bits);
        return out;
    };
    const auto box = radii(w.view.sessionMenu.node);
    const auto top = radii(w.view.sessionMenu.rowNodes[0]);
    const auto middle = radii(w.view.sessionMenu.rowNodes[1]);
    const auto bottom = radii(w.view.sessionMenu.rowNodes[2]);
    CHECK(std::all_of(box.begin(), box.end(), [&](std::uint32_t r) { return r == box[0]; }));
    CHECK(box[0] != middle[0]);                             // a radius, not none
    for (int i = 0; i < 8; ++i) {
        CHECK(bottom[i] == (i < 4 ? middle[i] : box[0]));   // the lit last row: rounded at the bottom only
        CHECK(top[i] == (i < 4 ? box[0] : middle[i]));      // the first row: rounded at the top only
    }
}

// Two shapes that meet are one shape (joined_shape.h; Glenn, 2026-12-05: "all inner and outer edges rounded as the two
// join.", "No square edges."): the outline of a tab's highlight and the menu under it, for each way the two can sit.
// Points are tested against the outline flattened: inside where the shape fills, outside past every rounded corner and
// inside every fillet's centre. Plants: drop a fillet (the inner corner goes square: the point in its crook is
// outside); leave a corner square (the point past it is inside); skip the bridge (the gap's point is outside).
void joinedOutlineGeometry() {
    const JoinStyle style{.anchorRadius = 8, .panelRadius = 10, .joinRadius = 10, .minStep = 1};
    const auto in = [](const JoinedOutline& o, float x, float y) { return joinedContains(flatten(o), {x, y}); };
    const auto closed = [](const JoinedOutline& o) {
        return !o.segments.empty() && o.segments.back().to == o.start;
    };
    {
        // The shipped layout: the menu's left edge on the tab's, the menu wider. Left: one straight edge; right: a
        // fillet rising up the tab's side and the menu's top right corner rounded.
        const MenuBox tab{100, 10, 180, 55}, menu{100, 59, 300, 191};
        const auto o = joinedOutline(tab, menu, style);
        CHECK(closed(o));
        CHECK(o.leftJoin == 0 && o.topLeft == 0 && o.rightJoin == 10 && o.topRight == 10);
        CHECK(in(o, 140, 57));                  // the gap between them is filled
        CHECK(in(o, 100.5f, 57));               // straight down the left
        CHECK(in(o, 181, 58));                  // in the crook of the fillet
        CHECK(!in(o, 189, 50));                 // the fillet's centre is outside
        CHECK(!in(o, 299.5f, 59.5f));           // the menu's top right corner is round
        CHECK(!in(o, 299.5f, 190.5f) && !in(o, 100.5f, 190.5f));   // and its bottom corners
        CHECK(!in(o, 100.5f, 10.5f) && !in(o, 179.5f, 10.5f));     // and the tab's top corners
        CHECK(in(o, 140, 30) && in(o, 200, 120));
    }
    {
        // The menu wider on both sides: a fillet each side, the menu's top corners round.
        const MenuBox tab{150, 10, 200, 55}, menu{100, 59, 300, 191};
        const auto o = joinedOutline(tab, menu, style);
        CHECK(closed(o) && o.leftJoin == 10 && o.rightJoin == 10 && o.topLeft == 10 && o.topRight == 10);
        CHECK(in(o, 149, 58) && in(o, 201, 58));
        CHECK(!in(o, 140, 50) && !in(o, 210, 50));
        CHECK(!in(o, 100.5f, 59.5f) && !in(o, 299.5f, 59.5f));
    }
    {
        // The tab wider than the menu: the tab's bottom corners round, fillets falling down the menu's sides.
        const MenuBox tab{100, 10, 300, 55}, menu{150, 59, 250, 191};
        const auto o = joinedOutline(tab, menu, style);
        CHECK(closed(o) && o.leftJoin == 10 && o.rightJoin == 10 && o.topLeft == 0 && o.topRight == 0);
        CHECK(!in(o, 100.5f, 58.5f) && !in(o, 299.5f, 58.5f));     // the tab's bottom corners are round
        CHECK(in(o, 149, 60) && in(o, 251, 60));                   // in the crook of each fillet
        CHECK(!in(o, 140, 69) && !in(o, 260, 69));                 // the fillets' centres are outside
    }
    {
        // A step of 4 points: the fillet and the corner share it, a small S, never wider than the step.
        const MenuBox tab{100, 10, 180, 55}, menu{100, 59, 184, 191};
        const auto o = joinedOutline(tab, menu, style);
        CHECK(closed(o) && o.rightJoin > 0 && o.topRight > 0 && o.rightJoin + o.topRight <= 4.001f);
        // Under a point apart: one straight edge, no step at all.
        const auto flush = joinedOutline(tab, MenuBox{100.5f, 59, 179.5f, 191}, style);
        CHECK(closed(flush) && flush.leftJoin == 0 && flush.rightJoin == 0);
        CHECK(in(flush, 100.7f, 57) && in(flush, 179.3f, 57));
    }
    {
        // Every point of every outline stays inside the two boxes' span.
        for (const auto& [tab, menu] : std::vector<std::pair<MenuBox, MenuBox>>{
                 {{100, 10, 180, 55}, {100, 59, 300, 191}}, {{150, 10, 200, 55}, {100, 59, 300, 191}},
                 {{100, 10, 300, 55}, {150, 59, 250, 191}}, {{100, 10, 180, 55}, {60, 59, 184, 191}}}) {
            for (const auto& p : flatten(joinedOutline(tab, menu, style)))
                CHECK(p.x >= std::min(tab.left, menu.left) - 0.01f && p.x <= std::max(tab.right, menu.right) + 0.01f &&
                      p.y >= tab.top - 0.01f && p.y <= menu.bottom + 0.01f);
        }
    }
}

// The session menu and its tab drawn as one (view.cpp joinedPanel): with the menu open the shape spans from the tab's
// top to the menu's bottom across both, in the menu's fill; the tab's own fill and the menu box's are clear (the shape
// carries them, no seam); account_menu join off draws the menu as its own box again and the tab keeps its fill. Plants:
// leave the tab's highlight drawn (two fills meet with a seam); draw the shape from the menu's top (no bridge).
void theMenuJoinsItsTab() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.frames(2);
    w.commandArrow(false);
    w.frames(2);
    const auto fill = [&](PrLayoutNode node) {
        const auto record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, node));
        return PrColor(prLayoutDecorationStyleRecord(w.tree, record.groups[PrLayoutGroup_Decoration]).background);
    };
    CHECK(w.menuShows() && w.view.sessionMenu.joined != kPrLayoutNodeNone);
    if (w.view.sessionMenu.joined == kPrLayoutNodeNone || w.view.menuAnchor == kPrLayoutNodeNone) return;
    const auto shape = w.bounds(w.view.sessionMenu.joined);
    const auto tab = w.bounds(w.view.menuAnchor);
    const auto menu = w.bounds(w.view.sessionMenu.node);
    CHECK(std::abs(shape.top - tab.top) < 0.5f && std::abs(shape.bottom - menu.bottom) < 0.5f);
    CHECK(std::abs(shape.left - std::min(tab.left, menu.left)) < 0.5f &&
          std::abs(shape.right - std::max(tab.right, menu.right)) < 0.5f);
    CHECK(fill(w.view.menuAnchor).a == 0 && fill(w.view.sessionMenu.node).a == 0);
    w.view.windowApp.surface.accountMenu.join = false;
    w.frames(2);
    CHECK(w.menuShows() && w.view.sessionMenu.joined == kPrLayoutNodeNone);
    CHECK(fill(w.view.menuAnchor).a > 0 && fill(w.view.sessionMenu.node).a > 0);
}

// Command-N and Command-W as AppKit hands them over (Prax's PrAppKitView keyDown:, flagsChanged:): Command's own press
// first, the letter with Command held, no lift of the letter (AppKit sends none for a Command chord), then Command's
// lift; with the menu opened by the keys, by a click, and with the AI's one live session (Command-Down opens a menu of
// one row; Command-W there closes it and does what it does with the menu shut on a last session: nothing, no question,
// nothing sent). Plants: drop new_session from _SESSION_MENU_PASSES (the menu takes Command-N); open the menu on a
// click in the Held phase alone (the pass needs Open).
void commandNWAsAppKitSendsThem() {
    const auto chord = [](Window& w, PrAppKey k, PrAppKeyCode code) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.keyboard.key = PrAppKey_Meta;
        e.keyboard.code = PrAppKeyCode_MetaLeft;
        e.modifiers = style::kCommand;
        w.input(e);
        w.frame();
        e.keyboard.key = k;
        e.keyboard.code = code;
        w.input(e);
        w.frame();
        e.kind = PrAppEventKind_KeyUp;
        e.keyboard.key = PrAppKey_Meta;
        e.keyboard.code = PrAppKeyCode_MetaLeft;
        e.modifiers = 0;
        w.input(e);
        w.frames(2);
    };
    {
        // Opened by the keys (Command held from Command-Down into the N).
        Window w({{1, "first"}, {2, "second"}, {3, "third"}});
        w.frames(2);
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.keyboard.key = PrAppKey_Meta;
        e.keyboard.code = PrAppKeyCode_MetaLeft;
        e.modifiers = style::kCommand;
        w.input(e);
        w.frame();
        e.keyboard.key = PrAppKey_Down;
        e.keyboard.code = PrAppKeyCode_ArrowDown;
        w.input(e);
        w.frame();
        CHECK(w.menuShows());
        const auto sent = w.link.sent.size();
        e.keyboard.key = PrAppKey('N');
        e.keyboard.code = PrAppKeyCode_KeyN;
        w.input(e);
        w.frames(2);
        CHECK(!w.menuShows() && !w.view.sessionMenu.gesture.open());
        CHECK(w.link.sent.size() == sent + 1 && w.link.sent.back().kind == sync::ActionKind::Create);
    }
    {
        // Opened by a click on the selected tab: Command-N, then again with Command-W.
        Window w({{1, "first"}, {2, "second"}, {3, "third"}});
        w.frames(2);
        w.click(w.tabNode("rowan"));
        CHECK(w.menuShows());
        auto sent = w.link.sent.size();
        chord(w, PrAppKey('N'), PrAppKeyCode_KeyN);
        CHECK(!w.menuShows() && w.link.sent.size() == sent + 1 && w.link.sent.back().kind == sync::ActionKind::Create);
        Window v({{1, "first"}, {2, "second"}, {3, "third"}});
        v.frames(2);
        v.click(v.tabNode("rowan"));
        CHECK(v.menuShows());
        sent = v.link.sent.size();
        chord(v, PrAppKey('W'), PrAppKeyCode_KeyW);
        CHECK(!v.menuShows() && v.view.modal && v.view.modal->id == "archive_session");
        CHECK(v.link.sent.size() == sent);
    }
    {
        // One live session: Command-Down opens one row; Command-W closes the menu and, the session dirty, asks to clear
        // it (lastSessionCommandWClears), sending nothing; Escape backs out.
        Window w({{1, "only"}});
        w.frames(2);
        w.commandArrow(false);
        CHECK(w.menuShows() && w.rows().size() == 1);
        const auto tabs = w.model.tab_count();
        const auto sent = w.link.sent.size();
        chord(w, PrAppKey('W'), PrAppKeyCode_KeyW);
        CHECK(!w.menuShows() && !w.view.sessionMenu.gesture.open() && w.view.modal && w.view.modal->id == "clear_session");
        CHECK(w.link.sent.size() == sent && w.model.tab_count() == tabs && w.activeName() == "rowan");
        w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        CHECK(!w.view.modal && w.link.sent.size() == sent);
        // and the keys work as with no menu: Command-N makes a session.
        chord(w, PrAppKey('N'), PrAppKeyCode_KeyN);
        CHECK(w.link.sent.size() == sent + 1 && w.link.sent.back().kind == sync::ActionKind::Create);
    }
}

// Enter picks with the select cue always (Glenn, 2026-12-04: "If there is only one session, and even if it is the saem
// one as current in an AI, play the select sound."): in a menu of one row, and on the session already shown in a menu
// of three, the select cue plays once, the menu closes, and the shown session stays. Plant: no cue on the shown row.
void enterOnTheShownSessionPlaysSelect() {
    for (const bool one : {true, false}) {
        std::vector<std::pair<sync::SessionId, std::string>> sessions{{1, "only"}};
        if (!one) sessions = {{1, "first"}, {2, "second"}, {3, "third"}};
        Window w(sessions);
        w.frames(3);
        w.commandArrow(false);
        CHECK(w.menuShows() && w.view.sessionMenu.rows.size() == (one ? 1u : 3u));
        const auto shown = w.shownRow();
        CHECK(shown.has_value());
        for (std::size_t i = 0; i < 3; ++i) w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
        for (std::size_t i = 0; i < *shown; ++i) w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
        CHECK(w.lit() == shown);
        const auto confirms = w.heardOf("confirm");
        const int cues = w.cues;
        const auto sent = w.link.sent.size();
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.frames(2);
        CHECK(!w.menuShows() && w.heardOf("confirm") == confirms + 1 && w.cues == cues + 1 &&
              w.link.sent.size() == sent && w.activeName() == "rowan");
    }
}

// A held Up or Down in the open menu keeps stepping on the key's repeat (ui_flags session_menu_repeats; Glenn,
// 2026-12-04: "repeats don't work in session menu up/down"), stopping at the end with no cue there; a repeat of Enter,
// Escape or any other key never acts; with the flag false a repeat steps nothing. Plants: a repeat ignored, a repeat
// on Enter that picks, the flag ignored.
void heldUpDownRepeatsInTheMenu() {
    for (const bool repeats : {true, false}) {
        Window w({{1, "first"}, {2, "second"}, {3, "third"}, {4, "fourth"}});
        w.extra = 2;
        w.publish();
        w.frames(3);
        // The wrap off, so the held key stops at the end (shipped on: commandWrapsBothWays).
        w.layer(repeats ? R"({"ui_flags":{"session_menu_wrap_sessions":false}})"
                        : R"({"ui_flags":{"session_menu_wrap_sessions":false,"session_menu_repeats":false}})");
        w.commandArrow(false);
        CHECK(w.menuShows() && w.lit());
        const auto rows = w.view.sessionMenu.rows.size();
        CHECK(rows >= 3);
        const auto send = [&](PrAppKey k, PrAppKeyCode code, bool repeat) {
            PrAppEvent e{};
            e.kind = PrAppEventKind_KeyDown;
            e.keyboard.key = k;
            e.keyboard.code = code;
            e.keyboard.repeat = repeat;
            w.input(e);
            w.frame();
        };
        const auto up = [&](bool repeat) { send(PrAppKey_Up, PrAppKeyCode_ArrowUp, repeat); };
        const auto down = [&](bool repeat) { send(PrAppKey_Down, PrAppKeyCode_ArrowDown, repeat); };
        // To the top row by presses, then one press down: the light on row 1.
        for (std::size_t i = 0; i < rows; ++i) up(false);
        CHECK(w.lit() == std::optional<std::size_t>(0));
        down(false);
        CHECK(w.lit() == std::optional<std::size_t>(1));
        int cues = w.cues;
        // The key held: its repeats carry the light to the bottom row, a cue a step, and none at the end.
        for (std::size_t i = 0; i < rows + 2; ++i) down(true);
        if (repeats) {
            CHECK(w.lit() == std::optional<std::size_t>(rows - 1) && w.cues == cues + int(rows - 2));
            cues = w.cues;
            up(true);
            CHECK(w.lit() == std::optional<std::size_t>(rows - 2) && w.cues == cues + 1);
        } else {
            CHECK(w.lit() == std::optional<std::size_t>(1) && w.cues == cues);
            up(true);
            CHECK(w.lit() == std::optional<std::size_t>(1) && w.cues == cues);
        }
        // A repeat of Enter, Escape or a letter does nothing: the menu stays, its light too, nothing sent or played.
        const auto lit = w.lit();
        const auto sent = w.link.sent.size();
        cues = w.cues;
        send(PrAppKey_Enter, PrAppKeyCode_Enter, true);
        send(PrAppKey_Escape, PrAppKeyCode_Escape, true);
        send(PrAppKey('A'), PrAppKeyCode_KeyA, true);
        CHECK(w.menuShows() && w.lit() == lit && w.link.sent.size() == sent && w.cues == cues &&
              w.activeName() == "rowan");
    }
}

// Plain Left and Right are no keys of the open menu (Glenn, 2026-12-04: "skip the left/right without cmd"): the press,
// its repeats and its lift change nothing, the tab, the menu and its light stay, and nothing plays. Plant: step to the
// next AI on plain Right, as before.
void plainLeftRightAreNotTheMenus() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.extra = 2;
    w.publish();
    w.frames(3);
    w.commandArrow(false);
    CHECK(w.menuShows() && w.activeName() == "rowan");
    const auto lit = w.lit();
    const int cues = w.cues;
    for (const auto& [k, code] : {std::pair{PrAppKey_Right, PrAppKeyCode_ArrowRight}, std::pair{PrAppKey_Left, PrAppKeyCode_ArrowLeft}}) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.keyboard.key = k;
        e.keyboard.code = code;
        w.input(e);
        w.frame();
        e.keyboard.repeat = true;
        w.input(e);
        w.frame();
        e.kind = PrAppEventKind_KeyUp;
        e.keyboard.repeat = false;
        w.input(e);
        w.frame();
    }
    CHECK(w.menuShows() && w.activeName() == "rowan" && w.lit() == lit && w.cues == cues);
}

// The Command tab keys carry the menu (Glenn, 2026-12-04, his words above), as AppKit hands them over with Command
// held: rowan, stella (three sessions each) and a terminal. Command-Down opens rowan's menu; Command-Right selects
// stella and the menu is under stella in the frame of the press, stella's shown session lit, the tab cue alone, rowan's
// session as it was; Command-Right onto the terminal: no menu; Command-Left back to stella: the menu again (it lasts
// while Command is held); a held repeat of Command-Left carries it to rowan; Command-2 (a tab by number) to stella:
// the menu again. Still for 60 frames, the strip unmoved. Escape closes it there, on stella. Command let go: Command-Left
// selects rowan with no menu. Plants: close the menu on a step and open none (followSessionMenu does nothing); forget
// following on the terminal (tabStep: following_ = on && toAI); light the top row (tabStep: hovered_ = 0); open the menu
// with its own cue too; draw it a frame late.
void commandTabKeysCarryTheMenu() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.extra = 2;
    w.publish();
    w.frames(3);
    w.model.add_terminal();
    w.frames(2);
    w.model.select_tab(w.tabOf("rowan"));
    w.frames(3);
    const std::size_t rowan = w.tabOf("rowan"), stella = w.tabOf("stella");
    const std::size_t terminal = w.model.tab_count() - 1;
    CHECK(stella == rowan + 1 && terminal == stella + 1 && w.model.tab(terminal).kind == TabKind::Terminal);
    const auto shownOf = [&](std::size_t tab) {
        const auto keep = w.model.active();
        w.model.select_tab(tab);
        std::uint64_t id = 0;
        for (const auto& r : w.view.sessionList()) if (r.shown) id = r.id;
        w.model.select_tab(keep);
        return id;
    };
    const auto rowanShown = shownOf(rowan), stellaShown = shownOf(stella);
    // `stepped`: opened by Command-Down, the light one step below the shown row (wrapped from the bottom: the top);
    // carried by a tab key, on the shown row.
    const auto under = [&](std::size_t tab, bool stepped = false) {
        const PrRect t = w.bounds(w.view.tabNodes[tab]), menu = w.bounds(w.view.sessionMenu.node);
        const auto shown = w.shownRow();
        const auto want = stepped && shown ? std::optional<std::size_t>((*shown + 1) % w.view.sessionMenu.rows.size())
                                           : shown;
        return w.menuShows() && w.model.active() == tab && menu.top >= t.bottom && menu.top - t.bottom <= 8 &&
               std::fabs(menu.left - t.left) <= 0.5f && w.view.sessionMenu.gesture.keyed() && w.lit() == want;
    };
    w.command(true);
    w.held(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(under(rowan, true));
    int cues = w.cues;
    w.held(PrAppKey_Right, PrAppKeyCode_ArrowRight);            // checked in the frame of the press
    CHECK(under(stella) && w.cues == cues + 1);
    CHECK(shownOf(rowan) == rowanShown && shownOf(stella) == stellaShown);
    w.held(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    CHECK(w.model.active() == terminal && !w.menuShows() && !w.view.sessionMenu.gesture.open());
    w.held(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    CHECK(under(stella));
    w.held(PrAppKey_Left, PrAppKeyCode_ArrowLeft, true);       // a held key's repeat
    CHECK(under(rowan));
    w.held(PrAppKey('2'), PrAppKeyCode_Digit2);
    CHECK(under(stella));
    // Still: the menu in one place on every frame, the strip unmoved.
    const PrRect menu = w.bounds(w.view.sessionMenu.node);
    std::vector<PrRect> strip;
    for (std::size_t i = 0; i < w.model.tab_count(); ++i) strip.push_back(w.bounds(w.view.tabNodes[i]));
    int moved = 0;
    for (int i = 0; i < 60; ++i) {
        w.frame();
        const PrRect now = w.bounds(w.view.sessionMenu.node);
        moved += !w.menuShows() || std::memcmp(&now, &menu, sizeof(PrRect)) != 0;
        for (std::size_t t = 0; t < strip.size(); ++t) {
            const PrRect r = w.bounds(w.view.tabNodes[t]);
            moved += std::memcmp(&r, &strip[t], sizeof(PrRect)) != 0;
        }
    }
    CHECK(moved == 0);
    w.command(false);
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frames(2);
    CHECK(!w.menuShows() && w.model.active() == stella && shownOf(stella) == stellaShown);
    // Command let go and pressed again: no menu to carry.
    w.command(true);
    w.held(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    CHECK(w.model.active() == rowan && !w.menuShows());
    w.command(false);
}

// With the session menu open the Command tab keys wrap round the row too (Glenn, 2026-12-09: "in all cases, including
// with menu open"). Following (Command held): on the first tab Command-Left carries rowan's menu to the last tab,
// stella's, open under it with its shown session lit and the tab cue once, and Command-Right on the last carries it
// back to rowan's. Not following (session_menu_follows_tab_step false, the select_tab binding passing the menu):
// Command-Left on the first tab selects the last and closes the menu. With tab_navigation_wrap false the end stops as
// before: the carried menu stays, its light where Down put it, and nothing plays. Plant: ship tab_navigation_wrap false.
void commandTabKeyWrapsWithTheMenuOpen() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.extra = 2;
    w.publish();
    w.frames(3);
    const std::size_t rowan = w.tabOf("rowan"), stella = w.tabOf("stella");
    w.model.select_tab(0);
    w.frames(3);
    CHECK(rowan == 0 && stella == w.model.tab_count() - 1);
    if (rowan != 0 || stella != w.model.tab_count() - 1) return;
    const auto under = [&](std::size_t tab) {
        return w.menuShows() && w.model.active() == tab && w.view.sessionMenu.gesture.keyed() &&
               w.lit() == w.shownRow();
    };
    w.command(true);
    w.held(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.menuShows() && w.model.active() == rowan);
    int cues = w.cues;
    w.held(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    CHECK(under(stella) && w.cues == cues + 1 && w.names.back() == "tab");
    cues = w.cues;
    w.held(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    CHECK(under(rowan) && w.cues == cues + 1 && w.names.back() == "tab");
    w.command(false);
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frames(2);
    CHECK(!w.menuShows() && w.model.active() == rowan);
    // Not following: the binding passes the open menu, which closes, and the tab beyond the end is the last.
    w.layer(R"({"ui_flags":{"session_menu_follows_tab_step":false}})");
    w.commandArrow(false);
    CHECK(w.menuShows() && w.model.active() == rowan);
    w.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft, style::kCommand);
    w.frames(2);
    CHECK(!w.menuShows() && !w.view.sessionMenu.gesture.open() && w.model.active() == stella);
    // The wrap off: at the end the key changes nothing, the carried menu included.
    w.layer(R"({"tab_navigation_wrap":false})");
    w.model.select_tab(rowan);
    w.frames(3);
    w.command(true);
    w.held(PrAppKey_Down, PrAppKeyCode_ArrowDown);          // "third", one step down from "first", wrapped
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);           // "second"
    const auto lit = w.lit();
    CHECK(w.menuShows() && lit != w.shownRow());
    cues = w.cues;
    w.held(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    CHECK(w.menuShows() && w.model.active() == rowan && w.lit() == lit && w.cues == cues);
    w.held(PrAppKey('1'), PrAppKeyCode_Digit1);
    CHECK(w.menuShows() && w.model.active() == rowan && w.lit() == lit && w.cues == cues);
    w.command(false);
}

// The follow ends when the key that is Command on this keyboard is let go, and only then: Command (Meta) on a Mac, Alt
// on a PC keyboard (style.h kCommand), so off macOS it ends at all (it waited for Meta, the Windows key there, which
// is Option). Command held: Command-Down opens rowan's menu, Command-Right carries it to stella; Option pressed and let
// go with Command still held ends nothing, so Command-Right onto the terminal and Command-Left back to stella opens
// the menu again; then Command let go, and pressed again, Command-Left selects rowan with no menu.
void lettingGoOfCommandEndsTheFollowOnEveryKeyboard() {
    CHECK(style::isCommandKey(kCommandKey) && !style::isCommandKey(kOptionKey));
    CHECK(style::modifierOfKey(PrAppKey_Alt) == PrAppModifierFlag_Alt);
    CHECK(style::modifierOfKey(PrAppKey_Meta) == PrAppModifierFlag_Super);
    CHECK(style::modifierOfKey(PrAppKey_Up) == 0);
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.extra = 2;
    w.publish();
    w.frames(3);
    w.model.add_terminal();
    w.frames(2);
    w.model.select_tab(w.tabOf("rowan"));
    w.frames(3);
    const std::size_t rowan = w.tabOf("rowan"), stella = w.tabOf("stella");
    const std::size_t terminal = w.model.tab_count() - 1;
    CHECK(stella == rowan + 1 && terminal == stella + 1);
    w.command(true);
    w.held(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    w.held(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    CHECK(w.model.active() == stella && w.menuShows());
    w.option(true);
    w.option(false);
    CHECK(w.view.sessionMenu.gesture.following());
    w.held(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    CHECK(w.model.active() == terminal && !w.menuShows());
    w.held(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    CHECK(w.model.active() == stella && w.menuShows());
    w.held(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    CHECK(w.model.active() == terminal && !w.menuShows());
    w.command(false);
    CHECK(!w.view.sessionMenu.gesture.following());
    w.command(true);
    w.held(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    CHECK(w.model.active() == stella && !w.menuShows());
    w.command(false);
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--step-shot") return stepShot(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--load-shot") return loadShot(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--ai-shot") return aiShot(argv[2]);
    // One test by name (--only <name>), for a quick run of the per-session cases.
    if (argc == 3 && std::string(argv[1]) == "--only") {
        const std::map<std::string, void (*)()> named{
            {"eachSessionHasItsOwnScanner", eachSessionHasItsOwnScanner},
            {"eachSessionKeepsItsOwnQueue", eachSessionKeepsItsOwnQueue},
            {"eachSessionKeepsItsOutputWindow", eachSessionKeepsItsOutputWindow},
            {"commandNShowsTheAIAtWork", commandNShowsTheAIAtWork},
            {"aSwitchIsCompleteInItsFirstFrame", aSwitchIsCompleteInItsFirstFrame},
            {"commandEnterAndEscapeAnswerTheMenu", commandEnterAndEscapeAnswerTheMenu},
        };
        const auto test = named.find(argv[2]);
        if (test == named.end()) return 2;
        test->second();
        std::printf("%s: %s\n", argv[2], failures ? "failed" : "passed");
        return failures ? 1 : 0;
    }
    noSidebarAtAnySize();
    oneSessionNoMenuNoName();
    theTabIsTheAINameAlone();
    clickOnTheSelectedTabOpensTheMenu();
    eachLightIsItsCursorsColour();
    outOfCreditsIsRed();
    clickOnARowShowsIt();
    keysPickAndEscapeCloses();
    aClickOffTheMenuCloses();
    aDoubleClickOnATabOnlySelects();
    aSidewaysDragMovesTheTab();
    theMenuFitsANarrowWindow();
    commandNMakesAndShows();
    commandNRequestsTheNewSessionCueOnce();
    commandOpensTheMenuOnTheShown();
    commandStepsFromTheShownAndKeepsTheTick();
    commandWrapsBothWays();
    commandMovesTheLightAndEnterShows();
    escapeAbortsAndHidesNothing();
    commandEnterAndEscapeAnswerTheMenu();
    commandMenuIsModal();
    commandOpensOneRow();
    commandMenuIsStill();
    archiveAsksFirst();
    cleanArchivesWithoutAsking();
    newSessionIsInstant();
    commandWClosesTheNewPageAtOnce();
    heldCommandNMakesOne();
    commandNSendsTheOpeningPrompt();
    commandNShowsTheAIAtWork();
    eachSessionHasItsOwnScanner();
    eachSessionKeepsItsOwnQueue();
    eachSessionKeepsItsOutputWindow();
    aSwitchIsCompleteInItsFirstFrame();
    switchBackIsInstant();
    lastSessionCommandWClears();
    slashNewMakesAndNames();
    slashTerminalOpensATerminal();
    slashCloseClosesAtOnce();
    everyCloseRequestsTheCloseCueOnce();
    archivedListLoads();
    offscreenDrawsTheCardInk();
    loadListIsTheModelSelector();
    loadEmptyLineOnlyWhenEmpty();
    loadWrapsAndScrolls();
    refusedPolicyDrawsNothing();
    slashLoadIsCommandL();
    closedLeaves();
    wrapIsASetting();
    tabStepWrapsAtTheEnds();
    listedKeysPassTheMenu();
    theMenuIsRounded();
    joinedOutlineGeometry();
    theMenuJoinsItsTab();
    commandNWAsAppKitSendsThem();
    plainLeftRightAreNotTheMenus();
    heldUpDownRepeatsInTheMenu();
    enterOnTheShownSessionPlaysSelect();
    commandTabKeysCarryTheMenu();
    commandTabKeyWrapsWithTheMenuOpen();
    lettingGoOfCommandEndsTheFollowOnEveryKeyboard();
    if (failures) {
        std::fprintf(stderr, "session menu window tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("session menu window tests: all passed\n");
    return 0;
}
