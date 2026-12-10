// Unit tests of the "Disconnected" card (src/sync/disconnected.h, drawn by src/view.cpp, stepped by src/frame_host.cpp
// stepDisconnect; AGENTS.md "While it has lost its server, the window says so"): the window's real frame code over a
// kit with no window, the server's state through a fake link. A window that heard its server and then loses it shows,
// a second later, one centred card on its dashboard and AI tabs and none on a terminal tab; the card is still while the
// loss lasts (consecutive frames identical) and goes the frame the link is heard again. Each test names the plant that
// turns it red.
//
// No clock (the frames' time is made up), no process, no socket, no network.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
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

constexpr sync::SessionId kRowan = 7;
constexpr double kFrame = 1.0 / 120;

// A terminal with no process: it declares its view where the tab shows.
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

// A dashboard's page with no page: it records whether the window holds it (Board::hold) and what it is asked.
struct FakeBoard final : Board {
    bool held = false;
    int reloads = 0;
    bool show(PrLayoutNode, PrVec2, std::string*) override { return true; }
    void hidden() override {}
    void setTextScale(float) override {}
    void home() override {}
    void reload() override { ++reloads; }
    void hold(bool h) override { held = h; }
};

// What the card looks like, as the layout has it: its text, font, size, colour and frame; and the card's own frame.
struct Looks {
    bool shows = false;
    std::string text;
    const void* font = nullptr;
    float size = 0;
    std::uint64_t color = 0;
    std::uint64_t outline = 0;  // the card's modal outline colour (view.cpp modalOutline), which never pulses here
    int outlines = 0;           // how many solid outlines the card holds
    PrRect frame{}, card{};
    bool operator==(const Looks& o) const {
        return shows == o.shows && text == o.text && font == o.font && size == o.size && color == o.color &&
               outline == o.outline && outlines == o.outlines &&
               std::memcmp(&frame, &o.frame, sizeof frame) == 0 && std::memcmp(&card, &o.card, sizeof card) == 0;
    }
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
    FakeBoard board;
    int hides = 0;          // Escape's hide requests (View::hide)
    double time = 1000;
    PrVec2 extent{1376, 1032};

    // `heard`: the server is heard before the first frame, as at a launch that reached it.
    explicit Window(bool heard = true) {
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
        view.terminals = &terminals;
        view.board = &board;
        view.hide = [this] { ++hides; };
        host.model = &model;
        host.view = &view;
        host.ui = ui;
        host.connect(&link, "server.test");
        if (heard) {
            publish();
            for (int i = 0; i < 3; ++i) frame();
            model.select_tab(tabOf(TabKind::AI));
        } else {
            link.state.phase = sync::LinkPhase::Connecting;
            link.changed = true;
        }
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

    // The server's state: rowan's session, one dashboard; the link heard.
    void publish() {
        auto r = std::make_shared<sync::SessionView>();
        r->id = kRowan;
        r->info = {"rowan", "claude", "", "", ""};
        link.state.phase = sync::LinkPhase::Connected;
        link.state.heardMsAgo = 0;
        link.state.sessions = sync::Sessions({r});
        link.state.sessions.setAIs({{"rowan", {}}});
        link.state.sessions.setDashboards({{"Dashboard", "http://100.64.0.10:8080/"}});
        link.state.sessions.setNextAction(link.sent.size() + 1);
        link.changed = true;
    }
    // The link thread's snapshot once it has lost the server (link/client.cpp: not live, so Connecting again while it
    // runs the bootstrap), the sessions the window had kept.
    void lose() {
        link.state.phase = sync::LinkPhase::Connecting;
        link.state.heardMsAgo = 0;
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
            // At the root, as the macOS window builds it (main.cpp: FrameHost::build under the studio window's surface),
            // so that a key with no focus (on the dashboard's tab, or under the card) reaches the window's claims.
            w.host.build(w.kit, root);
        }, this);
    }
    // Frames for `seconds` of made-up time.
    void frames(double seconds) {
        for (int i = 0; i < int(seconds / kFrame + 0.5); ++i) frame();
    }

    std::size_t tabOf(TabKind kind) const {
        for (std::size_t i = 0; i < model.tab_count(); ++i)
            if (model.tab(i).kind == kind) return i;
        return model.tab_count();
    }
    PrRect bounds(PrLayoutNode node) const {
        if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, node)) return {};
        return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    }
    PrLayoutNode textIn(PrLayoutNode node) const {
        if (node == kPrLayoutNodeNone) return node;
        if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) return node;
        for (PrLayoutNode n = prLayoutNodeFirstChild(tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n)) {
            const auto found = textIn(n);
            if (found != kPrLayoutNodeNone) return found;
        }
        return kPrLayoutNodeNone;
    }
    // Input as the app hands it on (main.cpp): to the host first, then, unless the host took it, to the tree. True:
    // the host took it.
    bool input(PrAppEvent e) {
        e.time = time;
        const bool taken = host.event(e);
        if (!taken) prUiPushEvent(ui, kPrUiViewportMain, &e);
        return taken;
    }
    // A key pressed and let go, with its text if it types any, then a frame. True: the host took every event of it.
    bool key(PrAppKey k, PrAppKeyCode code, PrAppModifierFlags modifiers = 0, const char* text = nullptr) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.modifiers = modifiers;
        e.keyboard.key = k;
        e.keyboard.code = code;
        bool taken = input(e);
        if (text != nullptr) {
            PrAppEvent t{};
            t.kind = PrAppEventKind_Text;
            t.modifiers = modifiers;
            t.input.text = PrStringView{text, std::strlen(text)};
            taken = input(t) && taken;
        }
        e.kind = PrAppEventKind_KeyUp;
        taken = input(e) && taken;
        frame();
        return taken;
    }
    bool type(const char* text) {
        bool taken = true;
        for (const char* c = text; *c != 0; ++c) {
            const char one[2] = {*c, 0};
            taken = key(PrAppKey(*c), 0, 0, one) && taken;
        }
        return taken;
    }
    bool enter(PrAppModifierFlags modifiers = 0) { return key(PrAppKey_Enter, PrAppKeyCode_Enter, modifiers); }
    bool command(char letter, PrAppKeyCode code) { return key(PrAppKey(letter), code, style::kCommand); }
    bool commandDigit(int digit) {
        return key(PrAppKey('0' + digit), digit == 0 ? PrAppKeyCode_Digit0 : PrAppKeyCode(PrAppKeyCode_Digit1 + digit - 1),
            style::kCommand);
    }
    // A press and its lift at `at`, `clicks` the press's count (2: a double-click's second press). True: the host took
    // both.
    bool click(PrVec2 at, std::uint32_t clicks = 1) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_PointerDown;
        e.pointer.position = at;
        e.pointer.primary = true;
        e.pointer.clicks = clicks;
        bool taken = input(e);
        frame();
        e.kind = PrAppEventKind_PointerUp;
        taken = input(e) && taken;
        frame();
        return taken;
    }
    bool scroll(PrVec2 at, float dy) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_Scroll;
        e.scroll.position = at;
        e.scroll.delta = PrVec2{0, dy};
        e.scroll.unit = PrAppScrollUnit_Pixel;
        const bool taken = input(e);
        frame();
        return taken;
    }
    bool paste(const char* text) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_Paste;
        e.input.text = PrStringView{text, std::strlen(text)};
        const bool taken = input(e);
        frame();
        return taken;
    }
    PrVec2 centre(PrLayoutNode node) const {
        const PrRect b = bounds(node);
        return PrVec2{(b.left + b.right) / 2, (b.top + b.bottom) / 2};
    }
    const Tab& ai() const { return model.tab(tabOf(TabKind::AI)); }
    bool promptFocused() const { return view.prompt != kPrLayoutNodeNone && prUiFocus(ui) == view.prompt; }
    // The prompt's caret (view.cpp promptCaret): the element it places absolutely in the prompt's box.
    bool caretDrawn() const {
        if (view.promptBox == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, view.promptBox)) return false;
        for (PrLayoutNode n = prLayoutNodeFirstChild(tree, view.promptBox); n != kPrLayoutNodeNone;
             n = prLayoutNodeNextSibling(tree, n)) {
            const auto record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, n));
            if (prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]).position == PrLayoutPosition_Absolute)
                return true;
        }
        return false;
    }
    // Lost, and the card up.
    void disconnect() {
        lose();
        frames(1.1);
    }
    bool shows() const {
        return view.disconnectedCard != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.disconnectedCard);
    }
    Looks looks() const {
        Looks l;
        l.shows = shows();
        if (!l.shows) return l;
        l.card = bounds(view.disconnectedCard);
        // The modal outline: a box of its own over the card, its one child with a solid outline (view.cpp modalOutline).
        for (PrLayoutNode n = prLayoutNodeFirstChild(tree, view.disconnectedCard); n != kPrLayoutNodeNone;
             n = prLayoutNodeNextSibling(tree, n)) {
            if (prLayoutNodeKind(tree, n) == PrLayoutNodeKind_Text) continue;
            const auto record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, n));
            const auto d = prLayoutDecorationStyleRecord(tree, record.groups[PrLayoutGroup_Decoration]);
            if (d.outlineStyle != PrDrawBorderStyle_Solid) continue;
            ++l.outlines;
            std::memcpy(&l.outline, &d.outlineColor, std::min(sizeof l.outline, sizeof d.outlineColor));
        }
        const PrLayoutNode text = textIn(view.disconnectedCard);
        if (text == kPrLayoutNodeNone) return l;
        const auto t = prLayoutNodeText(tree, text);
        l.text.assign(t.data, t.size);
        const auto record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, prLayoutNodeParent(tree, text)));
        const auto font = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
        l.font = font.font;
        if (font.font) l.size = prTextFontStyle(font.font).size;
        const auto color = prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]);
        std::memcpy(&l.color, &color.color, std::min(sizeof l.color, sizeof color.color));
        l.frame = bounds(text);
        return l;
    }
};

// Connected: no card on any tab, for five seconds of frames. Plant: show it whenever the phase is not Connected
// before the window heard its server, or always.
void connectedShowsNothing() {
    Window w;
    CHECK(w.model.tab(w.model.active()).kind == TabKind::AI);
    int shown = 0;
    for (int i = 0; i < 600; ++i) {
        w.frame();
        shown += w.shows();
    }
    CHECK(shown == 0);
    CHECK(!w.view.disconnected);
}

// Lost: nothing for the grace, then "Disconnected", centred across and down the whole window, on the AI's tab.
// Plant: drop stepDisconnect from beginFrame (the card never shows), or draw it on the frame the loss is seen.
void lostShowsTheCardOnTheAITab() {
    Window w;
    w.lose();
    w.frame();
    CHECK(!w.shows());
    w.frames(0.9);
    CHECK(!w.shows());
    w.frames(0.2);
    CHECK(w.shows());  // behaviour: disconnected-card-after-grace
    const Looks l = w.looks();
    CHECK(l.text == "Disconnected");  // behaviour: disconnected-card-says-disconnected
    CHECK(l.text == w.look.words.disconnected_label);
    const float middle = (l.card.left + l.card.right) / 2;
    CHECK(std::fabs(middle - w.extent.x / 2) <= 1);
    CHECK(l.card.top >= w.view.headerHeight);
    const float centre = (l.card.top + l.card.bottom) / 2;
    CHECK(std::fabs(centre - w.extent.y / 2) <= 1);
    CHECK(l.card.right - l.card.left > 0 && l.card.bottom - l.card.top > 0);
}

// Still frames: while the loss lasts the card is there on every frame and identical from one frame to the next (text,
// font, size, colour, place), for five seconds; and none on any frame while connected. Plant: pulse its ink (as the
// connecting label does), or let it go back to waiting out the grace.
void stillFramesWhileDisconnectedAndConnected() {
    Window w;
    {
        Looks last = w.looks();
        int changed = 0;
        for (int i = 0; i < 300; ++i) {
            w.frame();
            const Looks now = w.looks();
            changed += !(now == last);
            last = now;
        }
        CHECK(changed == 0);
        CHECK(!last.shows);
    }
    w.lose();
    w.frames(1.1);
    CHECK(w.shows());
    Looks last = w.looks();
    int changed = 0, missing = 0;
    for (int i = 0; i < 600; ++i) {
        w.frame();
        const Looks now = w.looks();
        changed += !(now == last);
        missing += !now.shows;
        last = now;
    }
    if (changed || missing) std::fprintf(stderr, "disconnected, 600 frames: %d changed, %d without the card\n", changed, missing);
    CHECK(changed == 0 && missing == 0);  // behaviour: disconnected-card-never-blinks
    // Modal within its tab, it keeps its outline (AGENTS.md "The Disconnected card is modal"), held lit: "It never
    // blinks while the loss lasts" (AGENTS.md). Plant: let the outline breathe as the other modals' does, and the
    // frames above change.
    CHECK(last.outlines == 1);
}

// Heard again: the card goes on that frame, and a loss after it waits a whole grace again. Plant: keep the card once
// shown (DisconnectNotice::observe ignoring a heard link).
void reconnectClearsTheCard() {
    Window w;
    w.lose();
    w.frames(1.1);
    CHECK(w.shows());
    w.publish();
    w.frame();
    CHECK(!w.shows());  // behaviour: disconnected-card-clears-when-heard
    CHECK(!w.view.disconnected);
    w.frames(2);
    CHECK(!w.shows());
    w.lose();
    w.frames(0.5);
    CHECK(!w.shows());
    w.frames(0.6);
    CHECK(w.shows());
}

// A handover whose new server is heard within the grace: no card on any frame. Plant: no grace.
void handoverShowsNothing() {
    Window w;
    w.lose();
    int shown = 0;
    for (int i = 0; i < 60; ++i) {
        w.frame();
        shown += w.shows();
    }
    w.publish();
    for (int i = 0; i < 300; ++i) {
        w.frame();
        shown += w.shows();
    }
    CHECK(shown == 0);
}

// The dashboard tab shows it too; a terminal tab never, and choosing a terminal while disconnected works and shows
// the terminal with no card; back on the AI's tab it is there at once. Plant: cover every tab (disconnectCovers true),
// or only the AI's.
void dashboardYesTerminalNo() {
    Window w;
    w.lose();
    w.frames(1.1);
    const auto dashboard = w.tabOf(TabKind::Dashboard);
    CHECK(dashboard < w.model.tab_count());
    if (dashboard < w.model.tab_count()) {
        w.model.select_tab(dashboard);
        w.frame();
        CHECK(w.shows());  // behaviour: disconnected-card-covers-dashboard
        CHECK(w.looks().text == "Disconnected");
    }
    w.model.add_terminal();
    CHECK(w.model.tab(w.model.active()).kind == TabKind::Terminal);
    int shown = 0;
    for (int i = 0; i < 120; ++i) {
        w.frame();
        shown += w.shows();
    }
    CHECK(shown == 0);  // behaviour: disconnected-card-not-on-terminal
    w.model.select_tab(w.tabOf(TabKind::AI));
    w.frame();
    CHECK(w.shows());
}

// A window that has not yet heard its server (the launch, still connecting) shows the launch's own line, never the
// card. Plant: drop heardOnce.
void neverHeardShowsNoCard() {
    Window w(false);
    int shown = 0;
    for (int i = 0; i < 300; ++i) {
        w.frame();
        shown += w.view.disconnected;
    }
    CHECK(shown == 0);
}

// A link refused for its wire format (t-wire-version: LinkState::refused, the line from sync/formats.h) shows that
// line in the same centred card, at once and before the window ever heard its server (no tab yet), and never on a
// terminal's tab; it is still from frame to frame, and goes once the link is heard. Plant: drop the refusal from
// View's card (it never shows), or show it on every failure.
void aRefusalShowsItsLineCentred() {
    Window w(false);
    const std::string line = "nexus-server is too old for this window (it sends state format 5, and the window reads "
        "6 or later): update nexus-server, then run `nexus-server stop` so the next window starts the new one.";
    w.link.state.phase = sync::LinkPhase::Failed;
    w.link.state.problem = line;
    w.link.state.refused = true;
    w.link.changed = true;
    w.frame();
    w.frame();
    CHECK(w.shows());
    const Looks l = w.looks();
    CHECK(l.text == line);
    const float middle = (l.card.left + l.card.right) / 2;
    CHECK(middle > w.extent.x / 2 - 2 && middle < w.extent.x / 2 + 2);
    CHECK(l.card.top >= w.view.headerHeight);
    int changed = 0;
    for (int i = 0; i < 120; ++i) {
        w.frame();
        changed += !(w.looks() == l);
    }
    CHECK(changed == 0);
    CHECK(w.model.tab_count() == 0);
    w.model.add_terminal();
    w.frame();
    CHECK(!w.shows());
    // Linked at last (the server updated): the card goes.
    w.link.state.refused = false;
    w.publish();
    w.frame();
    CHECK(!w.shows());
}

// A bootstrap that failed for any other reason (no ssh, no server) is the status line alone, never the card.
void aFailureThatIsNoRefusalShowsNoCard() {
    Window w(false);
    w.link.state.phase = sync::LinkPhase::Failed;
    w.link.state.problem = "`ssh studio nexus-server new` exited 255 without a CONNECT line";
    w.link.state.refused = false;
    w.link.changed = true;
    int shown = 0;
    for (int i = 0; i < 60; ++i) {
        w.frame();
        shown += w.shows();
    }
    CHECK(shown == 0);
}

// The card is modal within its tab (Glenn, 2026-11-30: "'Disconnected' was up and I pressed enter. It pushed my current
// prompt text ot teh output window.", "It shouldn't do that. Disconnected popup should be *MODAL*"; view.h
// disconnectedHolds). The tests below drive the window as the app does (Window::input: the host, then the tree).

// The bug he hit: Enter, Command-Enter and Shift-Enter under the card leave the prompt's text exactly as it was, and
// nothing is sent, queued, held or shown. Plant: drop the host's gate (FrameHost::event disconnectedPasses) and the
// view's hold (page: pickerInput under the card).
void enterUnderTheCardSendsNothing() {
    Window w;
    w.type("my prompt");
    CHECK(w.ai().draft == "my prompt");
    w.disconnect();
    CHECK(w.shows());
    const auto sent = w.link.sent.size();
    const auto entries = w.ai().transcript.size();
    CHECK(w.enter());
    CHECK(w.enter(style::kCommand));
    CHECK(w.enter(PrAppModifierFlag_Shift));
    w.frames(0.5);
    if (w.ai().draft != "my prompt") std::fprintf(stderr, "  draft after Enter: \"%s\"\n", w.ai().draft.c_str());
    CHECK(w.ai().draft == "my prompt");  // behaviour: card-enter-leaves-prompt-text
    CHECK(w.ai().held.empty() && w.ai().queue.empty());
    CHECK(w.ai().transcript.size() == entries);
    CHECK(w.link.sent.size() == sent);
    CHECK(w.view.outgoing.empty());
    CHECK(w.shows());
}

// Nothing else reaches the held tab: typing, a paste, a click and a double-click on the transcript (no quote), a click
// in the prompt, a scroll, and every other chord (Command-H, Command-=, Command-V, Command-F). The host takes each.
// Plant: let the host pass text and pointers (the gate's default true).
void nothingElseReachesTheHeldTab() {
    Window w;
    w.type("kept");
    w.disconnect();
    const bool hide = w.view.hideMode;
    const int steps = w.view.askedTextSteps;
    const PrVec2 transcript = w.centre(w.view.transcript);
    const PrVec2 prompt = w.centre(w.view.promptBox);
    int passed = 0;
    passed += !w.type("xyz");
    passed += !w.paste("pasted");
    passed += !w.click(transcript);
    passed += !w.click(transcript, 2);
    passed += !w.click(prompt);
    passed += !w.scroll(transcript, -200);
    passed += !w.command('H', PrAppKeyCode_KeyH);
    passed += !w.command('=', PrAppKeyCode_Equal);
    passed += !w.command('V', PrAppKeyCode_KeyV);
    passed += !w.command('F', PrAppKeyCode_KeyF);
    passed += !w.key(PrAppKey_Backspace, PrAppKeyCode_Backspace);
    w.frames(0.2);
    if (passed) std::fprintf(stderr, "  %d inputs passed the card\n", passed);
    CHECK(passed == 0);  // behaviour: card-blocks-all-other-input
    CHECK(w.ai().draft == "kept");
    CHECK(w.view.hideMode == hide && w.view.askedTextSteps == steps && !w.view.find.open);
    CHECK(!w.promptFocused());
    CHECK(w.shows());
}

// What still works under the card, and nothing else: Escape hides the overlay (and does not take the card down);
// Command-digit and a click on the strip choose another tab; Command-T opens a terminal and Command-W closes it;
// Command-Escape goes on to its stop. Plant: let the gate take every key, or every pointer.
void theStripAndItsKeysStillWork() {
    Window w;
    w.type("kept");
    w.disconnect();
    const std::size_t ai = w.tabOf(TabKind::AI), dashboard = w.tabOf(TabKind::Dashboard);
    CHECK(dashboard < w.model.tab_count());
    CHECK(!w.key(PrAppKey_Escape, PrAppKeyCode_Escape));
    CHECK(w.hides == 1);
    CHECK(w.shows());  // behaviour: card-escape-hides-overlay-keeps-card
    CHECK(!w.commandDigit(int(dashboard) + 1));
    CHECK(w.model.active() == dashboard);  // behaviour: card-tab-keys-still-work
    CHECK(!w.commandDigit(int(ai) + 1));
    CHECK(w.model.active() == ai);
    if (dashboard < w.view.tabNodes.size()) {
        CHECK(!w.click(w.centre(w.view.tabNodes[dashboard])));
        CHECK(w.model.active() == dashboard);
        CHECK(!w.click(w.centre(w.view.tabNodes[ai])));
        CHECK(w.model.active() == ai);
    }
    CHECK(!w.command('T', PrAppKeyCode_KeyT));
    CHECK(w.model.tab(w.model.active()).kind == TabKind::Terminal && w.terminals.running.size() == 1);
    CHECK(!w.command('W', PrAppKeyCode_KeyW));
    CHECK(w.terminals.running.empty() && w.model.tab(w.model.active()).kind != TabKind::Terminal);
    w.model.select_tab(w.tabOf(TabKind::AI));
    w.frame();
    CHECK(!w.key(PrAppKey_Escape, PrAppKeyCode_Escape, style::kCommand));
    CHECK(w.ai().draft == "kept");
}

// The prompt's caret is not drawn and does not pulse under the card (the prompt has no focus), on every frame for two
// seconds; it is back with the focus the frame after the link is heard. Plant: keep the prompt's focus under the card.
void noCaretUnderTheCard() {
    Window w;
    w.type("kept");
    w.frames(0.2);
    CHECK(w.promptFocused() && w.caretDrawn());
    w.disconnect();
    int focused = 0, carets = 0;
    for (int i = 0; i < 240; ++i) {
        w.frame();
        focused += w.promptFocused();
        carets += w.caretDrawn();
    }
    if (focused || carets) std::fprintf(stderr, "  under the card: %d frames focused, %d with a caret\n", focused, carets);
    CHECK(focused == 0 && carets == 0);  // behaviour: card-no-caret
    w.publish();
    w.frames(0.05);
    CHECK(w.promptFocused() && w.caretDrawn());
}

// A dashboard under the card takes no press, scroll or key (Command-R among them) and holds the page it drew
// (Board::hold) until the link is heard. Plant: never hold the board, or pass its events.
void theDashboardHoldsUnderTheCard() {
    Window w;
    w.model.select_tab(w.tabOf(TabKind::Dashboard));
    w.frames(0.1);
    CHECK(!w.board.held);
    w.disconnect();
    CHECK(w.shows() && w.board.held);
    const PrVec2 middle{w.extent.x / 2, w.extent.y * 0.75f};
    int passed = 0;
    passed += !w.click(middle);
    passed += !w.scroll(middle, 300);
    passed += !w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    passed += !w.key(PrAppKey(' '), PrAppKeyCode_Space, 0, " ");
    passed += !w.command('R', PrAppKeyCode_KeyR);
    CHECK(passed == 0);
    CHECK(w.board.reloads == 0 && w.board.held);  // behaviour: card-dashboard-takes-no-input
    w.publish();
    w.frame();
    CHECK(!w.board.held && !w.shows());
}

// A terminal's tab is never held: under the card elsewhere, what is typed on it passes the host as ever, and its
// Escape is the terminal's. Plant: hold every tab.
void aTerminalIsNeverHeld() {
    Window w;
    w.disconnect();
    CHECK(!w.command('T', PrAppKeyCode_KeyT));
    CHECK(w.model.tab(w.model.active()).kind == TabKind::Terminal);
    CHECK(!disconnectedHolds(w.view));
    CHECK(!w.type("ls"));  // behaviour: card-terminal-keeps-working
    CHECK(!w.key(PrAppKey_Escape, PrAppKeyCode_Escape));
    CHECK(w.hides == 0);
    CHECK(!w.shows());
}

// The link back: the card goes, the prompt has its text and the focus, typing goes on where it was, and Enter acts
// as it always does (the draft leaves the prompt). Plant: leave the hold on (pickerInput) after the card.
void heardAgainEverythingWorks() {
    Window w;
    w.type("draft");
    w.disconnect();
    w.type("lost");
    w.publish();
    w.frames(0.05);
    CHECK(!w.shows() && !disconnectedHolds(w.view));
    CHECK(w.ai().draft == "draft");
    CHECK(w.promptFocused());
    CHECK(!w.type(" more"));
    CHECK(w.ai().draft == "draft more");
    const auto sent = w.link.sent.size();
    CHECK(!w.enter());
    w.frames(0.05);
    CHECK(w.ai().draft.empty());
    CHECK(w.ai().held == "draft more" || w.link.sent.size() > sent);
}

// No flicker and no jump going into Disconnected and out of it: the prompt's box, its text and the transcript stand
// still on every frame, the prompt's text never changes, and the card comes once and goes once. Plant: drop the prompt
// while held (promptGone), or build it disabled at another size.
void goingInAndOutDrawsStillFrames() {
    Window w;
    w.type("steady text");
    w.frames(0.2);
    struct Shot {
        PrRect box, text, transcript;
        bool operator==(const Shot& o) const {
            return std::memcmp(&box, &o.box, sizeof box) == 0 && std::memcmp(&text, &o.text, sizeof text) == 0 &&
                   std::memcmp(&transcript, &o.transcript, sizeof transcript) == 0;
        }
    };
    const auto shot = [&] {
        return Shot{w.bounds(w.view.promptBox), w.bounds(w.textIn(w.view.prompt)), w.bounds(w.view.transcript)};
    };
    const Shot first = shot();
    int moved = 0, changes = 0, texts = 0;
    bool last = w.shows();
    const auto step = [&] {
        w.frame();
        moved += !(shot() == first);
        changes += w.shows() != last;
        last = w.shows();
        texts += w.ai().draft != "steady text";
    };
    for (int i = 0; i < 60; ++i) step();
    w.lose();
    for (int i = 0; i < 360; ++i) step();
    w.publish();
    for (int i = 0; i < 120; ++i) step();
    if (moved || changes != 2 || texts)
        std::fprintf(stderr, "  in and out: %d frames moved, %d card changes, %d with other text\n", moved, changes, texts);
    CHECK(moved == 0 && changes == 2 && texts == 0);
    CHECK(first.box.bottom > first.box.top && first.transcript.bottom > first.transcript.top);
}

} // namespace

int main() {
    connectedShowsNothing();
    lostShowsTheCardOnTheAITab();
    stillFramesWhileDisconnectedAndConnected();
    reconnectClearsTheCard();
    handoverShowsNothing();
    dashboardYesTerminalNo();
    neverHeardShowsNoCard();
    aRefusalShowsItsLineCentred();
    aFailureThatIsNoRefusalShowsNoCard();
    enterUnderTheCardSendsNothing();
    nothingElseReachesTheHeldTab();
    theStripAndItsKeysStillWork();
    noCaretUnderTheCard();
    theDashboardHoldsUnderTheCard();
    aTerminalIsNeverHeld();
    heardAgainEverythingWorks();
    goingInAndOutDrawsStillFrames();
    if (failures) {
        std::fprintf(stderr, "disconnected window tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("disconnected window tests: all passed\n");
    return 0;
}
