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
#include "model.h"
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

// What the card looks like, as the layout has it: its text, font, size, colour and frame; and the card's own frame.
struct Looks {
    bool shows = false;
    std::string text;
    const void* font = nullptr;
    float size = 0;
    std::uint64_t color = 0;
    PrRect frame{}, card{};
    bool operator==(const Looks& o) const {
        return shows == o.shows && text == o.text && font == o.font && size == o.size && color == o.color &&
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
    double time = 1000;
    PrVec2 extent{1376, 1032};

    // `heard`: the server is heard before the first frame, as at a launch that reached it.
    explicit Window(bool heard = true) {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
        PrLayoutTreeDesc desc{.shaper = shaper, .targetPixelRatio = 2};
        tree = prLayoutTreeCreate(&desc);
        ui = prUiCreate(tree);
        PrKitTheme theme = windowTheme(fonts, false);
        kit = prKitCreate(ui, &theme);
        view.model = &model;
        view.look = &look;
        view.extent = extent;
        view.terminals = &terminals;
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
        prUiDestroy(ui);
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
            w.host.buildAbove(w.kit, root, w.extent);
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
    bool shows() const {
        return view.disconnectedCard != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view.disconnectedCard);
    }
    Looks looks() const {
        Looks l;
        l.shows = shows();
        if (!l.shows) return l;
        l.card = bounds(view.disconnectedCard);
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
    CHECK(w.shows());
    const Looks l = w.looks();
    CHECK(l.text == "Disconnected");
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
    CHECK(changed == 0 && missing == 0);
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
    CHECK(!w.shows());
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
        CHECK(w.shows());
        CHECK(w.looks().text == "Disconnected");
    }
    w.model.add_terminal();
    CHECK(w.model.tab(w.model.active()).kind == TabKind::Terminal);
    int shown = 0;
    for (int i = 0; i < 120; ++i) {
        w.frame();
        shown += w.shows();
    }
    CHECK(shown == 0);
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
// line in the same centred card, at once and before the window ever heard its server, on the AI's and the dashboard's
// tabs and never on a terminal's; it is still from frame to frame, and goes once the link is heard. Plant: drop the
// refusal from View's card (it never shows), or show it on every failure.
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
    w.model.add_terminal();
    w.frame();
    CHECK(!w.shows());
    w.model.select_tab(w.tabOf(TabKind::AI));
    w.frame();
    CHECK(w.shows());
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
    if (failures) {
        std::fprintf(stderr, "disconnected window tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("disconnected window tests: all passed\n");
    return 0;
}
