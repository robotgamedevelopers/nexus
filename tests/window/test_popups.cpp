// Unit tests of where every popup stands (src/view.cpp popupLayer and Prax's centred dialogs; owner, 2026-11-29:
// "Please make sure \"Disconnected\" is vertically aligned in the whole screen y middle", "all popups should be that
// way"): each popup the window draws, walked one kind at a time, has its card's centre at the window's middle, across
// and down, within a pixel, at two window sizes, with a long transcript scrolled away from its end. The window's real
// frame code, built as the desktop app builds it (FrameHost::build), over a kit with no window and a fake link. Anchored
// menus (the account menu under a tab, the model and effort pickers on the prompt) are not popups and are not walked.
// Each test names the plant that turns it red.
//
// No clock (the frames' time is made up), no process, no socket, no network.

#include <algorithm>
#include <cmath>
#include <cstdio>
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
#include "pr/ui.h"

#include "frame_host.h"
#include "ui_compositor.h"
#include "model.h"
#include "scanner_glow.h"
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

struct FakeSecrets final : Secrets {
    SecretAsk ask{1, "a1", "oauth-token", "rowan", "to sign in", VaultPage::None, {}};
    bool on = false;
    const SecretAsk* showing() override { return on ? &ask : nullptr; }
    std::string_view typed() override { return {}; }
    void type(std::string_view) override {}
    void submit() override { on = false; }
    void cancel() override { on = false; }
};

struct FakeServerChoice final : ServerChoice {
    bool on = false;
    bool asking() override { return on; }
    std::string_view current() override { return "me@server.test"; }
    std::string_view typed() override { return "me@server.test"; }
    std::string_view problem() override { return {}; }
    void type(std::string_view) override {}
    void submit() override { on = false; }
    void change() override { on = true; }
    void cancel() override { on = false; }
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
    FakeSecrets secrets;
    FakeServerChoice server;
    double time = 1000;
    PrAppUserPreferences preferences{};
    PrVec2 extent;
    std::string current = "a1";
    std::string catalog;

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
        host.model = &model;
        host.view = &view;
        host.ui = ui;
        host.connect(&link, "server.test");
        view.secrets = &secrets;
        view.serverChoice = &server;
        publish();
        for (int i = 0; i < 3; ++i) frame();
        for (std::size_t i = 0; i < model.tab_count(); ++i)
            if (model.tab(i).kind == TabKind::AI) model.select_tab(i);
        for (int i = 0; i < 3; ++i) frame();
        // Away from the transcript's end: a popup's place never follows the scroll.
        for (int i = 0; i < 20; ++i) {
            PrAppEvent s{};
            s.kind = PrAppEventKind_Scroll;
            s.time = time;
            s.scroll.position = PrVec2{extent.x / 2, extent.y / 2};
            s.scroll.delta = PrVec2{0, 200};
            s.scroll.unit = PrAppScrollUnit_Pixel;
            if (!host.event(s)) prUiPushEvent(ui, kPrUiViewportMain, &s);
            frame();
        }
    }

    ~Window() {
        prKitDestroy(kit);
        destroyUi(ui);
        prLayoutTreeDestroy(tree);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }

    // rowan's session on `current`, with a transcript far longer than the window; a dashboard.
    void publish() {
        auto r = std::make_shared<sync::SessionView>();
        r->id = kRowan;
        for (int i = 0; i < 200; ++i) {
            auto e = std::make_shared<sync::SessionEntry>();
            e->kind = EntryKind::AI;
            e->text = "Line " + std::to_string(i) + " of a long reply that wraps across the column more than once, so "
                "that the transcript is many screens tall.";
            r->entries.push_back(e);
        }
        r->info = {"rowan", "claude", current, "", ""};
        r->info.catalog = catalog;
        link.state.phase = sync::LinkPhase::Connected;
        link.state.heardMsAgo = 0;
        link.state.sessions = sync::Sessions({r});
        link.state.sessions.setAIs({{"rowan", {{"a1", "Home", false, "person@home.test"},
                                               {"a2", "Work", false, "work@example.test"},
                                               {"a3", "Spare", true, "spare@example.test"}}}});
        link.state.sessions.setDashboards({{"Dashboard", "http://100.64.0.10:8080/"}});
        link.state.sessions.setNextAction(link.sent.size() + 1);
        link.changed = true;
    }

    void frame() {
        time += kFrame;
        host.beginFrame(kit, fonts, time, prAppDisplayDefault());
        PrUiFrameDesc desc{.time = time, .delta = kFrame, .extent = extent, .maxRounds = 4,
            .display = prAppDisplayDefault(), .preferences = preferences};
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
    // The popup of `kind` drawn in the last round, or none.
    PrLayoutNode popup(const std::string& kind) const {
        for (const auto& p : view.popups)
            if (p.kind == kind) return p.card;
        return kPrLayoutNodeNone;
    }
    // The popup of `kind` shows, with a card of some size whose centre is the window's middle within a pixel.
    bool centred(const std::string& kind) const {
        const PrLayoutNode card = popup(kind);
        if (card == kPrLayoutNodeNone) {
            std::fprintf(stderr, "%gx%g: no %s popup\n", extent.x, extent.y, kind.c_str());
            return false;
        }
        const PrRect b = bounds(card);
        const float x = (b.left + b.right) / 2, y = (b.top + b.bottom) / 2;
        const bool ok = b.right - b.left > 1 && b.bottom - b.top > 1 && std::fabs(x - extent.x / 2) <= 1 &&
            std::fabs(y - extent.y / 2) <= 1;
        if (!ok)
            std::fprintf(stderr, "%gx%g: %s card at (%g, %g)-(%g, %g), centre (%g, %g), window middle (%g, %g)\n",
                extent.x, extent.y, kind.c_str(), b.left, b.top, b.right, b.bottom, x, y, extent.x / 2, extent.y / 2);
        return ok;
    }
};

const PrVec2 kSizes[] = {{1376, 1032}, {2560, 1440}, {900, 700}};

// Disconnected, on the AI's tab and on the dashboard's. Plant: place it beneath the strip instead (the band from the
// strip's bottom to the window's bottom), or absolute in the page rather than fixed to the viewport.
void disconnected() {
    for (const auto size : kSizes) {
        Window w(size);
        w.link.state.phase = sync::LinkPhase::Connecting;
        w.link.changed = true;
        w.frames(int(1.2 / kFrame));
        CHECK(w.centred("disconnected"));
        for (std::size_t i = 0; i < w.model.tab_count(); ++i)
            if (w.model.tab(i).kind == TabKind::Dashboard) w.model.select_tab(i);
        CHECK(w.model.tab(w.model.active()).kind == TabKind::Dashboard);
        w.frames(2);
        CHECK(w.centred("disconnected"));
    }
}

// A link refused for its wire format (t-wire-version): its line in the same card, before the server was ever heard.
// Plant: draw the refusal's card beneath the strip.
void refusal() {
    for (const auto size : kSizes) {
        Window w(size);
        w.link.state.phase = sync::LinkPhase::Failed;
        w.link.state.problem = "nexus-server is too old for this window (it sends state format 5, and the window "
            "reads 6 or later): update nexus-server, then run `nexus-server stop` so the next window starts the new one.";
        w.link.state.refused = true;
        w.link.changed = true;
        w.frames(2);
        CHECK(w.centred("refusal"));
    }
}

// The session on an account that needs signing in: its sign-in card (the centred account menu in the shipped
// profile, else the sign-in action). Plant: put the card back in the row above the prompt.
void signIn() {
    for (const auto size : kSizes) {
        Window w(size);
        w.current = "a3";
        w.publish();
        w.frames(4);
        const bool selector = w.popup("account_selector") != kPrLayoutNodeNone;
        CHECK(selector || w.popup("sign_in") != kPrLayoutNodeNone);
        CHECK(w.centred(selector ? "account_selector" : "sign_in"));
    }
}

// The /account dialog, the /select modal, the secret dialog and the server dialog: Prax's, centred. Plant: typedDialogStyle at the top
// on the desktop (PrKitModalPlacement_Top).
void dialogs() {
    for (const auto size : kSizes) {
        {
            Window w(size);
            CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Account));
            w.frames(4);
            CHECK(w.centred("account_dialog"));
        }
        {
            Window w(size);
            CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Select));
            w.frames(4);
            CHECK(w.centred("account_modal"));
        }
        {
            Window w(size);
            w.secrets.on = true;
            w.frames(4);
            CHECK(w.centred("secret"));
        }
        {
            Window w(size);
            w.server.on = true;
            w.frames(4);
            CHECK(w.centred("server"));
        }
    }
}

// The lock screen's card (the retained fixture). Plant: lay it out in the page's column.
void lock() {
    for (const auto size : kSizes) {
        Window w(size);
        w.view.lockScreen = View::LockScreen{"Locked", "Press Enter to unlock."};
        w.frames(4);
        CHECK(w.centred("lock"));
    }
}

// The help popup (/help): a card centred in the whole window, smaller than it, the dim behind it over the whole window
// edge to edge, the strip included (test_help_overlay.cpp popupOverADimmedWindow). Plant: lay it out in the page's
// column, or beneath the strip; dim beneath the strip only.
void help() {
    for (const auto size : kSizes) {
        Window w(size);
        CHECK(openHelp(w.view));
        w.frames(4);
        CHECK(w.centred("help"));
        const PrRect b = w.bounds(w.popup("help"));
        CHECK(b.right - b.left < size.x && b.bottom - b.top < size.y);
        const PrRect dim = w.bounds(w.view.help.layer);
        CHECK(dim.left <= 0.5f && dim.top <= 0.5f && dim.right >= size.x - 0.5f && dim.bottom >= size.y - 0.5f);
    }
}

struct FailedBoard final : Board {
    bool show(PrLayoutNode, PrVec2, std::string* problem) override { *problem = "long and farty"; return false; }
    bool loadFailed() const override { return true; }
    void hidden() override {}
    void setTextScale(float) override {}
    void home() override {}
};
struct BrokenShell final : Terminals {
    bool open(std::size_t) override { return true; }
    void close(std::size_t) override {}
    void show(std::size_t, PrLayoutNode) override {}
    void update(std::size_t) override {}
    bool ended(std::size_t) override { return false; }
    std::string problem(std::size_t) override { return "WSL2 is missing"; }
    std::string title(std::size_t) override { return {}; }
    void setTextScale(float) override {}
};

const int kScaleSteps[] = {0, 3};

void showDashboard(Window& w) {
    for (std::size_t i = 0; i < w.model.tab_count(); ++i)
        if (w.model.tab(i).kind == TabKind::Dashboard) w.model.select_tab(i);
    CHECK(w.model.tab(w.model.active()).kind == TabKind::Dashboard);
}

// A lone centred line is in the whole window's middle, not the content area's under the strip (owner, 2026-11-29: "IT IS
// NOT VERTICALLY CENTERED"): the dashboard's failure line (a board that failed to load) and its wait line (no board),
// the connecting word, and a shell that cannot run; at three window sizes and two text scales. Plant: put any back in
// the tab's column (Part::BoardBox, Part::Column) instead of wholeWindowLine.
void lines() {
    for (const auto size : kSizes) for (const int steps : kScaleSteps) {
        { Window w(size); FailedBoard board; w.view.board = &board; w.view.askedTextSteps = steps;
          showDashboard(w); w.frames(4); CHECK(w.centred("dashboard_failed")); }
        { Window w(size); w.view.askedTextSteps = steps; showDashboard(w); w.frames(4);
          CHECK(w.centred("dashboard_failed")); }
        { Window w(size); w.view.askedTextSteps = steps; showDashboard(w);
          w.link.state.phase = sync::LinkPhase::Connecting; w.link.changed = true; w.frames(4);
          CHECK(w.centred("connecting")); }
        { Window w(size); BrokenShell shell; w.view.terminals = &shell; w.view.askedTextSteps = steps;
          w.model.add_terminal(); w.frames(4); CHECK(w.centred("terminal_problem")); }
    }
}

// Every kind the window names (view.h kPopupKinds) is walked above: a popup added without a walk here fails. Plant: a
// new kind in kPopupKinds. ("no_tabs", the window with no tab at all, is the model's own state, not reachable here.)
void everyKindWalked() {
    const std::set<std::string> walked = {"disconnected", "refusal", "account_selector", "sign_in",
        "account_dialog", "account_modal", "secret", "server", "lock", "dashboard_failed", "connecting",
        "terminal_problem", "no_tabs", "help"};
    std::set<std::string> named;
    for (const char* kind : kPopupKinds) named.insert(kind);
    CHECK(walked == named);
}


// --- The golden outline (Glenn, 2026-12-03: "Please give the select and login pages the golden outline treatment") ---
//
// The help sheet's thick pulsing outline (view.cpp modalOutline: the caret's lamp, its pulse modal_pulse_slowdown times
// slower, held lit when idle animation is off) is on every select page and the login page too, through the same code:
// the /select modal ("account_modal"), the signed-out selector and the model and effort choices ("account_selector"),
// the /account dialog, and the sign-in card ("sign_in"). Each is checked on the node the outline is on: that node is the
// popup's card face (the popup's own card or the face drawn over it), its decoration holds the lamp, and nothing inside
// it that paints a fill reaches into the outline's band, which would cover it (Prax paints an outline with its box, so
// a box painted later covers it). Plants: outline the selector's card rather than its face (SelectorBackground covers
// it); leave the sign-in card without one; give a page a lamp of its own.

struct Outlined {
    bool drawn = false;
    PrColor ink{};
    int level = -1;
};

// Whether a node paints a fill of its own.
bool paintsFill(const Window& w, PrLayoutNode node) {
    const PrLayoutStyle record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, node));
    const PrColor fill = prLayoutDecorationStyleRecord(w.tree, record.groups[PrLayoutGroup_Decoration]).background;
    return fill.a > 0;
}

// A fill inside `node`, at any depth, that reaches into the band `width` wide inside node's edge.
bool coversBand(const Window& w, PrLayoutNode node, const PrRect& edge, float width) {
    for (PrLayoutNode c = prLayoutNodeFirstChild(w.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(w.tree, c)) {
        const PrRect b = w.bounds(c);
        const bool reaches = b.right > b.left && b.bottom > b.top && (b.left < edge.left + width - 0.5f ||
            b.top < edge.top + width - 0.5f || b.right > edge.right - width + 0.5f || b.bottom > edge.bottom - width + 0.5f);
        if (reaches && paintsFill(w, c)) {
            std::fprintf(stderr, "a fill at (%g, %g)-(%g, %g) covers the outline band of (%g, %g)-(%g, %g)\n", b.left, b.top,
                b.right, b.bottom, edge.left, edge.top, edge.right, edge.bottom);
            return true;
        }
        if (coversBand(w, c, edge, width)) return true;
    }
    return false;
}

// The popup of `kind` is drawn with the modal outline, on its card face, uncovered.
Outlined outlined(Window& w, const std::string& kind) {
    Outlined out;
    const PrLayoutNode card = w.popup(kind);
    const auto& drawn = w.view.modalOutlineDrawn;
    if (card == kPrLayoutNodeNone || drawn.node == kPrLayoutNodeNone || !prLayoutNodeIsValid(w.tree, drawn.node)) {
        std::fprintf(stderr, "%s: no popup (%d) or no outline drawn\n", kind.c_str(), card != kPrLayoutNodeNone);
        return out;
    }
    // On the card or the face drawn over it (a child of the card).
    const bool onCard = drawn.node == card || prLayoutNodeParent(w.tree, drawn.node) == card;
    const PrLayoutStyle record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, drawn.node));
    const auto d = prLayoutDecorationStyleRecord(w.tree, record.groups[PrLayoutGroup_Decoration]);
    const PrColor color = d.outlineColor;
    const PrColor ink = prColor16FromColor(drawn.ink);
    const bool lamp = d.outlineStyle == PrDrawBorderStyle_Solid && std::fabs(prLayoutUnitToPx(d.outlineWidth) - drawn.width) < 0.01f &&
        color.r == ink.r && color.g == ink.g && color.b == ink.b && color.a == ink.a;
    const PrRect edge = w.bounds(drawn.node);
    const bool face = paintsFill(w, drawn.node);
    if (!face) std::fprintf(stderr, "%s: the outlined node paints no fill\n", kind.c_str());
    const bool shows = face && !coversBand(w, drawn.node, edge, drawn.width);
    if (!onCard || !lamp || !shows)
        std::fprintf(stderr, "%s: outline on the card %d, the lamp %d, uncovered on a face %d\n", kind.c_str(), onCard, lamp, shows);
    out.drawn = onCard && lamp && shows;
    out.ink = drawn.ink;
    out.level = drawn.level;
    return out;
}

// Each page, its window made by `open`, at a frame time `at`.
template <class Open>
Outlined pageAt(const std::string& kind, double at, Open open, bool reducedMotion = false) {
    Window w(kSizes[0]);
    w.preferences.reducedMotion = reducedMotion;
    open(w);
    w.frames(4);
    w.time = at - kFrame;
    w.frame();
    return outlined(w, kind);
}

void goldenOutlines() {
    const Look look;
    const auto& style = look.transcriptStyle;
    const PipPulse pulse{&style.scannerCurve, style.scannerSeconds * std::max(1.0f, style.modalPulseSlowdown),
        style.scannerPulseFloor, style.scannerMotion};
    const auto help = [](Window& w) { CHECK(openHelp(w.view)); };
    const auto select = [](Window& w) { CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Select)); };
    const auto account = [](Window& w) { CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Account)); };
    const auto signedOut = [](Window& w) { w.current = "a3"; w.publish(); };
    const auto choice = [](const char* kind) {
        return [kind](Window& w) {
            w.catalog = R"({"default":"model-a","models":{"model-a":["low","high"],"model-b":["high"]}})";
            w.publish();
            w.frames(2);
            w.view.choiceKind = kind;
            w.view.choiceTab = w.model.tab(w.model.active()).id;
        };
    };
    for (const double at : {1000.0, 1000.375, 1000.75, 1001.5}) {
        const auto expected = int(std::lround(pulse.opposite(at) * 255));
        const Outlined pages[] = {
            pageAt("help", at, help),
            pageAt("account_modal", at, select),
            pageAt("account_dialog", at, account),
            pageAt("account_selector", at, signedOut),
            pageAt("account_selector", at, choice("model")),
            pageAt("account_selector", at, choice("effort")),
        };
        for (const auto& page : pages) {
            CHECK(page.drawn);
            // The same lamp: the help sheet's colour and light, the slowed pulse at the frame's time.
            CHECK(page.level == expected);
            CHECK(page.ink.r == pages[0].ink.r && page.ink.g == pages[0].ink.g && page.ink.b == pages[0].ink.b);
        }
    }
    // No idle animation (reduced motion: view.cpp idleAnimation): every page holds the lamp lit, at any time.
    for (const double at : {1000.0, 1000.375}) {
        for (const auto& page : {pageAt("help", at, help, true), pageAt("account_modal", at, select, true),
                                 pageAt("account_selector", at, signedOut, true), pageAt("account_dialog", at, account, true)}) {
            CHECK(page.drawn);
            CHECK(page.level == 255);
        }
    }
}

// The login page: a signed-out account's sign-in, which the shipped profile draws as the signed-out selector
// ("account_selector"), and a profile with no selector as the sign-in card ("sign_in", accountPanel). Whichever shows
// draws the outline.
void loginOutline() {
    Window w(kSizes[0]);
    w.current = "a3";
    w.publish();
    w.frames(4);
    const bool card = w.popup("sign_in") != kPrLayoutNodeNone;
    CHECK(card || w.popup("account_selector") != kPrLayoutNodeNone);
    CHECK(outlined(w, card ? "sign_in" : "account_selector").drawn);
}

} // namespace

int main() {
    disconnected();
    refusal();
    signIn();
    dialogs();
    lock();
    help();
    lines();
    everyKindWalked();
    goldenOutlines();
    loginOutline();
    if (failures) {
        std::fprintf(stderr, "popup tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("popup tests: all passed\n");
    return 0;
}
