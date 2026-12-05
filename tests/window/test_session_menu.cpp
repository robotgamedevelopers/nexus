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
//   - Command-Up/Down step through the sessions in the menu's order, no wrap, one step a press, and open no menu.
//   - Command-W asks before it archives, and the neighbour shows after; with one session it asks nothing.
//
// No clock (the frames' time is made up), no process, no socket, no network.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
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
#include "ui_compositor.h"
#include "model.h"
#include "style.h"
#include "test_link_port.h"
#include "view.h"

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

constexpr double kFrame = 1.0 / 120;
constexpr sync::SessionId kStella = 100;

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
    double time = 1000;
    PrVec2 extent;
    // The server's sessions with rowan: id, the person's prompt in it; and stella's one session (kStella).
    std::vector<std::pair<sync::SessionId, std::string>> open;
    bool withClaude = false;    // a third AI, "claude", with as many sessions as stella
    std::size_t extra = 0;      // more sessions each of stella and claude holds, besides their first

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
        view.look = &look;
        view.extent = extent;
        view.idiom = idiom;
        host.model = &model;
        host.view = &view;
        host.ui = ui;
        host.connect(&link, "server.test");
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
            v->entries.push_back(std::make_shared<const sync::SessionEntry>(
                sync::SessionEntry{EntryKind::Person, prompt, true}));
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
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.modifiers = style::kCommand;
        e.keyboard.key = PrAppKey('N');
        e.keyboard.code = PrAppKeyCode_KeyN;
        input(e);
        e.kind = PrAppEventKind_KeyUp;
        input(e);
        frame();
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

// The keys of the open menu: Down lights the top row, then the next, stopping at the end; Up goes back; Enter shows the
// lit row; Escape closes and changes nothing; the keys reach nothing else (the draft is untouched). Plants: wrap the
// arrows; let Escape pass the open menu.
void keysPickAndEscapeCloses() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.model.set_draft(w.model.active(), "draft");
    w.click(w.tabNode("rowan"));
    CHECK(w.menuShows() && !w.view.sessionMenu.gesture.hovered());
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.view.sessionMenu.gesture.hovered() == std::optional<std::size_t>(0));
    for (int i = 0; i < 3; ++i) w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.view.sessionMenu.gesture.hovered() == std::optional<std::size_t>(2));
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(w.view.sessionMenu.gesture.hovered() == std::optional<std::size_t>(1));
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

// Command-Up/Down: the session above or below the shown one in the menu's order, no wrap; a held key steps once, on its
// press (bindings fire on press only); Command-Option-Up/Down step nothing (they scroll the transcript); no step opens
// the menu, and one with the menu open closes it. The sessions have no names of their own (each is labelled by its
// prompt). Plant: add "step_session" to the default repeating_keys; the held-key check fails.
void commandArrowsStep() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}, {4, "fourth"}});
    CHECK(w.transcriptHas("first"));                 // the bottom row
    w.commandArrow(false);
    CHECK(w.transcriptHas("first"));                 // no wrap past the bottom
    w.commandArrow(true);
    CHECK(w.transcriptHas("second") && !w.menuShows());
    w.commandArrow(true, 1);                         // pressed, then one repeat: one step (press only)
    CHECK(w.transcriptHas("third"));
    w.commandArrow(true);
    CHECK(w.transcriptHas("fourth"));
    w.commandArrow(true);
    CHECK(w.transcriptHas("fourth"));                // no wrap past the top
    w.commandArrow(false, 0, style::kOption);
    CHECK(w.transcriptHas("fourth"));                // Command-Option-Down scrolls; the session stays
    w.click(w.tabNode("rowan"));
    CHECK(w.menuShows());
    w.commandArrow(false);
    CHECK(w.transcriptHas("third") && !w.menuShows());
}

// Command-W always asks "Do you really want to archive this session?" with yes and no, and sends nothing while it
// asks: Escape, N and no leave the session; Enter, Y and yes archive it (a stop, a close that says "archive", and an
// ensure of the AI). A key's answer takes the modal down in the frame it is pressed in. Once the server holds the session
// no more, the tab shows its neighbour, the next older session. Plants: send the close on the press of Command-W (the
// first "nothing sent" check fails); drop N from FrameHost::route (the N check fails); show the AI's first session after
// a close (the neighbour check fails).
void archiveAsksFirst() {
    Window w({{1, "first"}, {2, "second"}, {3, "third"}});
    w.pick(0);                                    // "third"
    CHECK(w.transcriptHas("third"));
    auto sent = w.link.sent.size();
    w.commandW();
    CHECK(w.view.archiveAsk == 3 && openModal(w.view) != nullptr && std::string(openModal(w.view)) == "archive");
    CHECK(w.view.archiveYes != kPrLayoutNodeNone && w.view.archiveNo != kPrLayoutNodeNone);
    // The question is drawn whole, inside the card (it was the dialog's one-line title once, cut at the card's edge).
    PrLayoutNode card = kPrLayoutNodeNone;
    for (const auto& p : w.view.popups)
        if (p.kind == "archive") card = p.card;
    const PrRect c = w.bounds(card), q = w.bounds(w.view.archiveQuestion);
    CHECK(w.textOf(w.view.archiveQuestion) == "Do you really want to archive this session?");
    CHECK(q.right > q.left && q.left >= c.left && q.right <= c.right && q.top >= c.top && q.bottom <= c.bottom);
    CHECK(w.link.sent.size() == sent);            // nothing sent while it asks
    w.key(PrAppKey('A'), PrAppKeyCode_KeyA);      // any other key: still asking, nothing typed or sent
    CHECK(w.view.archiveAsk == 3 && w.link.sent.size() == sent && w.ai().draft.empty());
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);  // one frame: gone in it
    CHECK(w.view.archiveAsk == 0 && w.link.sent.size() == sent && w.view.archiveYes == kPrLayoutNodeNone);
    w.commandW();
    w.key(PrAppKey('N'), PrAppKeyCode_KeyN);
    CHECK(w.view.archiveAsk == 0 && w.link.sent.size() == sent && w.view.archiveYes == kPrLayoutNodeNone);
    CHECK(w.ai().draft.empty());                  // N answered the question; it was not typed
    w.commandW();
    w.click(w.view.archiveNo);
    w.frames(2);
    CHECK(w.view.archiveAsk == 0 && w.link.sent.size() == sent);
    w.commandW();
    w.click(w.view.archiveYes);
    w.frames(2);
    CHECK(w.view.archiveAsk == 0 && w.closesOf(sent, 3) == 1);
    sent = w.link.sent.size();
    w.commandW();
    w.key(PrAppKey('Y'), PrAppKeyCode_KeyY);
    CHECK(w.view.archiveAsk == 0 && w.view.archiveYes == kPrLayoutNodeNone && w.closesOf(sent, 3) == 1);
    CHECK(w.ai().draft.empty());
    sent = w.link.sent.size();
    w.commandW();
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    CHECK(w.view.archiveAsk == 0 && w.view.archiveYes == kPrLayoutNodeNone && w.closesOf(sent, 3) == 1);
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

// With the AI's last live session Command-W does what it did on an AI's tab before sessions: the close key's rule, which
// on the shipped window closes nothing there. It asks nothing, sends nothing, and the tab stays. Plant: ask to archive
// with one session (drop the `live < 2` branch in view.cpp ArchiveSession); the first check fails.
void lastSessionKeepsCommandW() {
    Window w({{1, "only"}});
    const auto tabs = w.model.tab_count();
    const auto sent = w.link.sent.size();
    w.commandW();
    CHECK(w.view.archiveAsk == 0 && openModal(w.view) == nullptr);
    CHECK(w.link.sent.size() == sent && w.model.tab_count() == tabs && w.model.tab(w.model.active()).name == "rowan");
    CHECK(w.transcriptHas("only"));
}

// Command-L on an AI's tab: the list of its archived sessions opens and asks the server for the first page (below no
// id); the rows come newest first, each with its archive time; Down past the last row asks the next page below the
// oldest held, and an empty page ends the asking; Up and Down move the highlight on the press only; Escape closes and
// sends nothing; Enter reopens the highlighted one (a Reopen naming it, and the tab's shown session for a refusal);
// once the server holds it again the tab shows it, in the menu at its place by creation (between 1 and 4, not the
// top). Plants: drop the Command-L binding from window.star (the list never opens); ask the next page with before = 0
// (the second ask's check fails); have reopenSession skip awaitReopen (the tab stays on "fourth").
void archivedListReopens() {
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
    CHECK(w.view.archived.rowNodes.size() == 2);
    // Its last row is highlighted-reachable: the next page was asked below the oldest held, 2.
    CHECK(w.link.asked.size() == 2 && w.link.asked.back() == std::make_pair(std::string("rowan"), sync::SessionId(2)));
    w.link.pages.push_back({"rowan", 2, {}, false, {}});
    w.frames(2);
    CHECK(w.view.archived.end && !w.view.archived.asking && w.link.asked.size() == 2);
    // The keys: Down moves to "second", a repeat of Up moves nothing, Up moves back.
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(w.view.archived.highlight == 1);
    {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.keyboard.key = PrAppKey_Up;
        e.keyboard.code = PrAppKeyCode_ArrowUp;
        e.keyboard.repeat = true;
        w.input(e);
        w.frame();
    }
    CHECK(w.view.archived.highlight == 1);
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(w.view.archived.highlight == 0);
    CHECK(w.ai().draft.empty());                  // no key reached the prompt
    // Escape closes, sending nothing.
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frames(2);
    CHECK(!w.view.archived.open() && openModal(w.view) == nullptr && w.link.sent.size() == sent);
    // Open again: a fresh first page; Down to "second", Enter reopens it.
    w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
    CHECK(w.view.archived.open() && w.view.archived.rows.empty());
    CHECK(w.link.asked.size() == 3 && w.link.asked.back().second == 0);
    w.link.pages.push_back({"rowan", 0, {row(3, "third", 0), row(2, "second", 0)}, false, {}});
    w.frames(2);
    w.link.pages.push_back({"rowan", 2, {}, false, {}});
    w.frames(2);
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
    CHECK(!w.view.archived.open());
    CHECK(w.link.sent.size() == sent + 1);
    if (w.link.sent.size() != sent + 1) return;
    CHECK(w.link.sent.back().kind == sync::ActionKind::Reopen && w.link.sent.back().session == 2 &&
          w.link.sent.back().request == 4 && w.link.sent.back().text.empty());
    CHECK(w.ai().draft.empty());                  // Enter reopened; nothing was sent as a prompt
    // The server holds it again: the tab shows it, at its place by creation.
    w.open = {{1, "first"}, {2, "second"}, {4, "fourth"}};
    w.publish();
    w.frames(3);
    CHECK(w.transcriptHas("second") && !w.transcriptHas("fourth"));
    w.click(w.tabNode("rowan"));
    CHECK((w.rows() == std::vector<std::string>{"fourth", "second", "first"}));
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    // A click on a row reopens too; a failed page says why.
    w.key(PrAppKey('L'), PrAppKeyCode_KeyL, style::kCommand);
    w.link.pages.push_back({"rowan", 0, {row(3, "third", 0)}, false, {}});
    w.frames(2);
    w.link.pages.push_back({"rowan", 3, {}, true, "not reached"});
    w.frames(2);
    CHECK(w.view.archived.problem == "not reached" && w.view.archived.end);
    if (w.view.archived.rowNodes.size() == 1) w.click(w.view.archived.rowNodes[0]);
    w.frames(2);
    CHECK(!w.view.archived.open() && w.link.sent.back().kind == sync::ActionKind::Reopen &&
          w.link.sent.back().session == 3);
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

int main() {
    noSidebarAtAnySize();
    oneSessionNoMenuNoName();
    theTabIsTheAINameAlone();
    clickOnTheSelectedTabOpensTheMenu();
    clickOnARowShowsIt();
    keysPickAndEscapeCloses();
    aClickOffTheMenuCloses();
    aDoubleClickOnATabOnlySelects();
    aSidewaysDragMovesTheTab();
    theMenuFitsANarrowWindow();
    commandNMakesAndShows();
    commandArrowsStep();
    archiveAsksFirst();
    lastSessionKeepsCommandW();
    archivedListReopens();
    closedLeaves();
    if (failures) {
        std::fprintf(stderr, "session menu window tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("session menu window tests: all passed\n");
    return 0;
}
