// Unit tests of switching an AI's account (src/account_menu.h, docs/accounts.md "Switching accounts"): the /account,
// /select and /logout commands, and no account menu from a double-click on the AI's tab (Glenn, 2026-12-04: "remove the
// account selection double click on tab for AIs"). The window's real frame code (frame_host.h) over a kit with no window, the
// server's AIs and accounts through a fake link, the pointer and keys as the window gets them. Each test names the
// plant that turns it red.
//
// No clock (the frames' time is made up), no process, no socket, no network.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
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

#include "account_menu.h"
#include "ui_compositor.h"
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

constexpr sync::SessionId kRowan = 7, kStella = 8;
const std::string kLong = "a.person.with.a.really.long.work.address.for.the.menu@robotgamedevelopers-example.test";

PrAppEvent pointerEvent(PrAppEventKind kind, PrVec2 at) {
    PrAppEvent e{};
    e.kind = kind;
    e.pointer.position = at;
    e.pointer.primary = true;
    e.pointer.type = PrAppPointerType_Touch;
    return e;
}

PrAppEvent keyEvent(PrAppEventKind kind, PrAppKey key, PrAppKeyCode code) {
    PrAppEvent e{};
    e.kind = kind;
    e.keyboard.key = key;
    e.keyboard.code = code;
    return e;
}

// What a label looks like, as the layout has it: its text, font, size, weight, colour and frame.
struct Looks {
    std::string text;
    const void* font = nullptr;
    float size = 0, weight = 0;
    std::uint64_t color = 0;
    PrRect frame{};
    bool operator==(const Looks& o) const {
        return text == o.text && font == o.font && size == o.size && weight == o.weight && color == o.color &&
               frame.left == o.frame.left && frame.top == o.frame.top && frame.right == o.frame.right &&
               frame.bottom == o.frame.bottom;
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
    double time = 1000;
    PrVec2 extent;
    bool editing = false;
    bool wantsFrame = false;
    std::vector<sync::AccountChoice> rowan{
        {"a1", "Home", false, "person@home.test"},
        {"a2", "Work", false, kLong},
        {"a3", "Spare", true, "spare@example.test"},
    };
    std::string current = "a1";
    std::vector<sync::SignInOffer> offers;
    std::uint64_t next = 1;
    std::vector<sync::EntryRef> notices;
    sync::Credits credits;      // rowan's session: out of credits while `credits.out`

    explicit Window(PrVec2 size = PrVec2{1376, 1032}) : extent(size) {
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

    // The server's state: rowan's session on `current`, stella's with no accounts; the actions applied so far.
    void publish() {
        auto r = std::make_shared<sync::SessionView>();
        r->id = kRowan;
        r->entries = notices;
        r->credits = credits;
        r->info = {"rowan", "claude", current, "", ""};
        auto s = std::make_shared<sync::SessionView>();
        s->id = kStella;
        s->info = {"stella", "claude", "", "", ""};
        link.state.phase = sync::LinkPhase::Connected;
        link.state.sessions = sync::Sessions({r, s});
        link.state.sessions.setAIs({{"rowan", rowan}, {"stella", {}}});
        link.state.sessions.setOffers(offers);
        link.state.sessions.setNextAction(link.sent.size() + 1);
        link.changed = true;
    }

    void frame() {
        time += 1.0 / 120;
        host.beginFrame(kit, fonts, time, prAppDisplayDefault());
        PrUiFrameDesc desc{.time = time, .delta = 1.0 / 120, .extent = extent, .maxRounds = 4,
            .display = prAppDisplayDefault(), .preferences = {}};
        prUiFrame(ui, &desc, [](void* context, PrUi*, const PrUiRound*) {
            Window& w = *static_cast<Window*>(context);
            const PrLayoutNode root = prKitPanel(w.kit, kPrLayoutNodeNone, {}, PrKitPanelStyle{
                .box = {.overflow = PrKitOverflow_Clip, .place = {.width = prKitPercent(100),
                    .height = prKitPercent(100)}},
                .background = PrKitBackground(PrKitBackground_App)});
            w.host.buildAbove(w.kit, root, w.extent);
        }, this);
        presentUi(ui);
        const PrAppOutput out = prUiOutput(ui);
        editing = out.hasTextInput;
        wantsFrame = out.wantsFrame;
    }

    // An event as the window gets it: the host first, then the tree (main_ios.cpp event, Prax's studio window).
    void send(PrAppEvent e) {
        e.time = time;
        if (!host.event(e)) prUiPushEvent(ui, kPrUiViewportMain, &e);
    }
    void press(PrVec2 at) { send(pointerEvent(PrAppEventKind_PointerDown, at)); frame(); }
    void doublePress(PrVec2 at) {
        press(at);
        lift(at);
        auto second = pointerEvent(PrAppEventKind_PointerDown, at);
        second.pointer.clicks = 2;
        send(second);
        frame();
    }
    void slide(PrVec2 at) { send(pointerEvent(PrAppEventKind_PointerMove, at)); frame(); }
    void lift(PrVec2 at) { send(pointerEvent(PrAppEventKind_PointerUp, at)); frame(); }
    void enter() {
        send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Enter, PrAppKeyCode_Enter));
        send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Enter, PrAppKeyCode_Enter));
        frame();
    }
    void command(const std::string& text) {
        model.set_draft(model.active(), text);
        view.prompted = ~std::size_t(0);
        frame();
        enter();
    }

    std::size_t tabOf(const std::string& name) const {
        for (std::size_t i = 0; i < model.tab_count(); ++i) {
            if (model.tab(i).kind == TabKind::AI && model.tab(i).name == name) return i;
        }
        return model.tab_count();
    }
    PrRect bounds(PrLayoutNode node) const {
        if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, node)) return {};
        return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    }
    PrVec2 centre(PrLayoutNode node) const {
        const PrRect b = bounds(node);
        return PrVec2{(b.left + b.right) / 2, (b.top + b.bottom) / 2};
    }
    PrLayoutNode tabNode(const std::string& name) const {
        const auto i = tabOf(name);
        return i < view.tabNodes.size() ? view.tabNodes[i] : kPrLayoutNodeNone;
    }
    // The first text node under `node`.
    PrLayoutNode textIn(PrLayoutNode node) const {
        if (node == kPrLayoutNodeNone) return node;
        if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) return node;
        for (PrLayoutNode n = prLayoutNodeFirstChild(tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n)) {
            const auto found = textIn(n);
            if (found != kPrLayoutNodeNone) return found;
        }
        return kPrLayoutNodeNone;
    }
    Looks looks(PrLayoutNode node) const {
        Looks l;
        const PrLayoutNode text = textIn(node);
        if (text == kPrLayoutNodeNone) return l;
        const auto t = prLayoutNodeText(tree, text);
        l.text.assign(t.data, t.size);
        // A text run has no style of its own: its element (the parent) holds its font and colour.
        const auto record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, prLayoutNodeParent(tree, text)));
        const auto font = prLayoutFontStyleRecord(tree, record.groups[PrLayoutGroup_Font]);
        l.font = font.font;
        if (font.font) {
            const PrFontStyle s = prTextFontStyle(font.font);
            l.size = s.size;
            l.weight = s.weight;
        }
        const auto color = prLayoutColorStyleRecord(tree, record.groups[PrLayoutGroup_Color]);
        std::memcpy(&l.color, &color.color, std::min(sizeof l.color, sizeof color.color));
        l.frame = bounds(text);
        return l;
    }
    // The switches sent, as "session:account": the server's login switch, a SignInClaim with this window's token and no
    // request (src/sync/hub.cpp). A SetAccount shows as "set:session:account", so a test expecting claims fails on one.
    std::vector<std::string> switches() const {
        std::vector<std::string> out;
        for (const auto& a : link.sent) {
            if (a.kind == sync::ActionKind::SetAccount) out.push_back("set:" + std::to_string(a.session) + ":" + a.text);
            if (a.kind == sync::ActionKind::SignInClaim)
                out.push_back(std::to_string(a.session) + ":" + a.account + (a.request ? ":request" : "") +
                              (a.text.empty() ? ":no-token" : ""));
        }
        return out;
    }
    // A menu under the tab: the session menu, the only one there is (rowan has one session, so never).
    bool menuShows() const { return view.sessionMenu.node != kPrLayoutNodeNone; }
};

// A double-click on the selected AI's tab, held, opens no account menu: no menu, no dialog, no switch, in any frame,
// and the label never changes. The account picker is reached by /select, /account and the account keys. Plant: the
// old double-tap menu (open the account rows on clicks == 2).
void aDoubleClickOnTheTabOpensNoAccountMenu() {
    Window w;
    const PrLayoutNode tab = w.tabNode("rowan");
    const Looks before = w.looks(tab);
    const PrVec2 at = w.centre(tab);
    int shown = 0;
    w.doublePress(at);
    shown += w.menuShows();
    w.slide(PrVec2{at.x, at.y + 60});
    shown += w.menuShows();
    w.lift(PrVec2{at.x, at.y + 60});
    for (int i = 0; i < 10; ++i) {
        w.frame();
        shown += w.menuShows();
    }
    CHECK(shown == 0);
    CHECK(w.switches().empty());
    CHECK(w.view.accounts.dialog == AccountMenuView::Dialog::None);
    CHECK(w.looks(tab) == before);
}

// /account opens the dialog of rowan's signed-in accounts, the current one checked, then "Log in to a new account…";
// choosing a row switches. Plant: bind /account to nothing (window.star).
void accountCommandOpensTheSelector() {
    Window w;
    w.command("/account");
    CHECK(w.view.accounts.dialog == AccountMenuView::Dialog::Account);
    const auto& rows = w.view.accounts.dialogRows;
    CHECK(rows.size() == 3 && rows[0].account == "a1" && rows[0].current && rows[1].account == "a2" && rows[2].signIn);
    CHECK(w.model.tab(w.model.active()).draft.empty());
    // The long email is cut with "…" inside the dialog, never run out of it. Plant: no cut in accountDialog.
    w.frame();
    bool cut = false;
    const std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
        if (prLayoutNodeKind(w.tree, n) == PrLayoutNodeKind_Text) {
            const auto t = prLayoutNodeText(w.tree, n);
            const std::string text(t.data, t.size);
            if (text.ends_with("\xE2\x80\xA6") && kLong.starts_with(text.substr(0, text.size() - 3))) cut = true;
            CHECK(text != kLong);
        }
        for (PrLayoutNode c = prLayoutNodeFirstChild(w.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(w.tree, c))
            walk(c);
    };
    walk(prLayoutTreeRoot(w.tree));
    CHECK(cut);
    CHECK(w.switches().empty());
}

// The /select card lists all linked accounts, signed in or not, the current one marked. Plant: filter saved logins out.
void signInRowRunsLogin() {
    Window w;
    CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Select));
    w.frame();
    CHECK(w.view.accounts.dialog == AccountMenuView::Dialog::Select);
    const auto& rows = w.view.accounts.dialogRows;
    CHECK(rows.size() == 3 && rows[0].account == "a1" && rows[0].current && rows[1].account == "a2" &&
          rows[2].account == "a3" && !rows[2].current);
    CHECK(w.switches().empty());
}

// The sign-in dialog uses the centered account card and keeps keyboard and pointer selection working.
void loginCardUsesTheOriginalLayout() {
    for (const PrVec2 extent : {PrVec2{1376, 1032}, PrVec2{402, 874}}) {
        Window w(extent);
        w.rowan[0].needsSignIn = true; // also exercise the signed-out background page’s arrow bindings
        w.rowan[1].needsSignIn = true;
        w.publish();
        w.frame();
        // Leave the automatic sign-in picker before typing a command in the prompt.
        w.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Escape, PrAppKeyCode_Escape));
        w.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Escape, PrAppKeyCode_Escape));
        w.frame();
        w.command("/select");
        w.frame();
        CHECK(w.view.accounts.dialog == AccountMenuView::Dialog::Select);
        CHECK(w.view.accountMenu != kPrLayoutNodeNone);
        CHECK(w.view.accountRows.size() == 3);
        if (w.view.accountRows.size() != 3) continue;
        const auto card = w.bounds(w.view.accountMenu);
        CHECK(card.right > card.left && card.left >= 0 && card.right <= extent.x);
        if (std::abs((card.left + card.right) / 2 - extent.x / 2) >= 2)
            std::fprintf(stderr, "login card at %.1f, %.1f - %.1f, %.1f in %.1f x %.1f\n",
                         card.left, card.top, card.right, card.bottom, extent.x, extent.y);
        CHECK(std::abs((card.left + card.right) / 2 - extent.x / 2) < 2);
        CHECK(std::abs((card.top + card.bottom) / 2 - extent.y / 2) < 2);
        const auto first = w.bounds(w.view.accountRows[0]);
        const auto second = w.bounds(w.view.accountRows[1]);
        CHECK(first.bottom <= second.top);
        w.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Down, PrAppKeyCode_ArrowDown));
        w.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Down, PrAppKeyCode_ArrowDown));
        w.frame();
        CHECK(w.view.accounts.loginHighlighted == 1);
        w.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Up, PrAppKeyCode_ArrowUp));
        w.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Up, PrAppKeyCode_ArrowUp));
        w.frame();
        CHECK(w.view.accounts.loginHighlighted == 0);
        w.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Up, PrAppKeyCode_ArrowUp));
        w.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Up, PrAppKeyCode_ArrowUp));
        w.frame();
        CHECK(w.view.accounts.loginHighlighted == 2); // wraps to the last address
        CHECK(w.switches().empty());
        w.enter();
        CHECK(w.view.accounts.dialog == AccountMenuView::Dialog::None);
        CHECK(w.switches() == std::vector<std::string>{"7:a3"});
    }
    Window pointer;
    pointer.command("/select");
    pointer.frame();
    CHECK(pointer.view.accountRows.size() == 3);
    if (pointer.view.accountRows.size() == 3) {
        const auto at = pointer.centre(pointer.view.accountRows.back());
        pointer.press(at);
        pointer.lift(at);
        CHECK(pointer.switches() == std::vector<std::string>{"7:a3"});
    }
}

// Studio installs a native portal host on desktop. Overlay dialogs must remain in the main window so opening
// /select cannot hand keyboard focus to a child window and trigger the overlay's focus-loss dismissal.
void overlayKeepsDialogsInsideItsWindow() {
    const PrUiHost native{.window = [](void*, PrUiViewport) -> PrAppWindow* { return nullptr; }};
    Window normal;
    prUiSetHost(normal.ui, &native);
    normal.command("/select");
    normal.frame();
    CHECK(prUiViewports(normal.ui, nullptr, 0) == 1);

    Window overlay;
    overlay.look.overlay = true;
    prUiSetHost(overlay.ui, &native);
    overlay.command("/select");
    overlay.frame();
    CHECK(overlay.view.accounts.dialog == AccountMenuView::Dialog::Select);
    CHECK(overlay.view.accountMenu != kPrLayoutNodeNone);
    CHECK(prUiViewports(overlay.ui, nullptr, 0) == 0);
    overlay.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Escape, PrAppKeyCode_Escape));
    overlay.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Escape, PrAppKeyCode_Escape));
    overlay.frame();
    CHECK(overlay.view.accounts.dialog == AccountMenuView::Dialog::None);
    CHECK(overlay.switches().empty());
    CHECK(prUiFocus(overlay.ui) == overlay.view.prompt);
    overlay.command("/select");
    overlay.frame();
    overlay.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Up, PrAppKeyCode_ArrowUp));
    overlay.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Up, PrAppKeyCode_ArrowUp));
    overlay.frame();
    overlay.enter();
    CHECK(overlay.switches() == std::vector<std::string>{"7:a3"});
    CHECK(prUiViewports(overlay.ui, nullptr, 0) == 0);
}

// A mouse click belongs to the modal, even when a selectable transcript sits behind the account row.
void loginMouseClickDoesNotSelectTheTranscript() {
    Window w;
    for (int i = 0; i < 35; ++i)
        w.model.append(w.model.active(), {EntryKind::AI, "A transcript line underneath the sign-in card."});
    w.frame();
    w.command("/select");
    w.frame();
    CHECK(w.view.accountRows.size() == 3);
    if (w.view.accountRows.size() != 3) return;
    const auto at = w.centre(w.view.accountRows.back());
    auto down = pointerEvent(PrAppEventKind_PointerDown, at);
    down.pointer.type = PrAppPointerType_Mouse;
    auto up = down;
    up.kind = PrAppEventKind_PointerUp;
    // The app must let Prax route both events to its modal, not consume them in the background transcript.
    CHECK(!w.host.event(down));
    prUiPushEvent(w.ui, kPrUiViewportMain, &down);
    w.frame();
    CHECK(!w.host.event(up));
    prUiPushEvent(w.ui, kPrUiViewportMain, &up);
    w.frame();
    CHECK(w.switches() == std::vector<std::string>{"7:a3"});
}

// Up and Down switch no account in any state (Glenn, 2026-12-02: "I want to remove the fast up/down switching. It's too
// easy for a casual user to accidentally do it, unintended."): an empty prompt, a draft of one line or several. With a
// draft they move the caret as a text area does, and the draft is untouched; /select then still switches. Plant: put
// "account_switch_keys": {"ArrowUp": -1, "ArrowDown": 1} back in policy/rules/config.json.
void arrowsSwitchNoAccount() {
    Window w;
    auto arrow = [&](PrAppKey key, PrAppKeyCode code) {
        w.send(keyEvent(PrAppEventKind_KeyDown, key, code));
        w.send(keyEvent(PrAppEventKind_KeyUp, key, code));
        w.frame();
    };
    arrow(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    arrow(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(w.switches().empty());
    for (const char* draft : {"one line", "first line\nsecond line"}) {
        w.model.set_draft(w.model.active(), draft);
        w.view.prompted = ~std::size_t(0);
        w.frame();
        arrow(PrAppKey_Up, PrAppKeyCode_ArrowUp);
        arrow(PrAppKey_Up, PrAppKeyCode_ArrowUp);
        arrow(PrAppKey_Down, PrAppKeyCode_ArrowDown);
        arrow(PrAppKey_Down, PrAppKeyCode_ArrowDown);
        CHECK(w.switches().empty());
        CHECK(w.model.tab(w.model.active()).draft == draft);
    }
    w.model.set_draft(w.model.active(), "");
    w.frame();
    w.command("/select " + kLong);
    CHECK(w.switches() == std::vector<std::string>{"set:7:a2"});
}

void selectChoosesTheSessionSlot() {
    Window direct;
    direct.command("/select " + kLong);
    CHECK(direct.switches() == std::vector<std::string>{"set:7:a2"});

    // A signed-in row of the /select card switches at once.
    Window card;
    card.command("/select");
    card.frame();
    CHECK(card.view.accountRows.size() == 3);
    if (card.view.accountRows.size() == 3) {
        const auto at = card.centre(card.view.accountRows[1]);
        card.press(at);
        card.lift(at);
        card.frame();
        CHECK(card.switches() == std::vector<std::string>{"set:7:a2"});
    }

    Window invalid;
    invalid.command("/select unknown@example.test");
    CHECK(invalid.switches().empty());
    CHECK(!invalid.view.problem.empty());
    CHECK(invalid.model.tab(invalid.model.active()).draft == "/select unknown@example.test");

    Window picker;
    picker.command("/select");
    picker.frame();
    CHECK(picker.view.accounts.dialog == AccountMenuView::Dialog::Select);
    CHECK(picker.view.accountRows.size() == 3);
    if (picker.view.accountRows.size() != 3) return;
    // One card for every linked account (the /login card folded in): a signed-out row signs in, then switches.
    CHECK(picker.view.accounts.dialogRows.size() == 3 && picker.view.accounts.dialogRows.back().account == "a3");
    auto point = picker.centre(picker.view.accountRows.back());
    picker.press(point);
    picker.lift(point);
    picker.frame();
    CHECK(picker.view.accounts.dialog == AccountMenuView::Dialog::None);
    CHECK(picker.switches() == std::vector<std::string>{"7:a3"});
    picker.model.select_tab(picker.tabOf("stella"));
    picker.rowan.back().needsSignIn = false;
    picker.publish();
    picker.frame();
    CHECK((picker.switches() == std::vector<std::string>{"7:a3", "set:7:a3"}));
}

// Out of credits on a1, every way of choosing another account still sends the switch (Glenn, 2026-11-30: "I really need
// the ability to switch accounts while out of credits." and "switching did not work"): /select
// with an email, and /select alone (the keyboard list); Up/Down on an empty prompt switch nothing (Glenn,
// 2026-12-02: no fast up/down switching). The server then clears
// the credits and takes the queued prompts on the new account (Supervisor::setAccount, supervisor_unit_credits_switch).
// Plant: drop "/select" from the policy's command words, or from AccountMenu's match in view.cpp.
void switchWorksOutOfCredits() {
    auto outOfCredits = [](Window& w) {
        w.credits = sync::Credits{true, 1764720000, "person@home.test"};
        w.publish();
        w.frame();
    };
    for (const char* verb : {"/select"}) {
        Window direct;
        outOfCredits(direct);
        direct.command(std::string(verb) + " " + kLong);
        CHECK(direct.switches() == std::vector<std::string>{"set:7:a2"});
        CHECK(direct.model.tab(direct.model.active()).draft.empty());

        Window picker;
        outOfCredits(picker);
        picker.command(verb);
        picker.frame();
        CHECK(picker.view.accounts.dialog == AccountMenuView::Dialog::Select);
        CHECK(picker.model.tab(picker.model.active()).draft.empty());

        // An email that is not one of this AI's accounts: nothing is sent, the draft stays, and the problem says so in
        // plain words, naming the accounts that are.
        Window unknown;
        outOfCredits(unknown);
        unknown.command(std::string(verb) + " glenn@unknown.test");
        CHECK(unknown.switches().empty());
        CHECK(unknown.link.sent.empty() || unknown.link.sent.back().kind != sync::ActionKind::Send);
        CHECK(unknown.view.problem.find("glenn@unknown.test") != std::string::npos);
        CHECK(unknown.view.problem.find("person@home.test") != std::string::npos);
        CHECK(unknown.view.problem.find(kLong) != std::string::npos);
        CHECK(unknown.model.tab(unknown.model.active()).draft == std::string(verb) + " glenn@unknown.test");
    }
    Window arrows;
    outOfCredits(arrows);
    arrows.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Down, PrAppKeyCode_ArrowDown));
    arrows.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Down, PrAppKeyCode_ArrowDown));
    arrows.frame();
    CHECK(arrows.switches().empty());
}

// Out of credits on a1, /select <email> of an account that is signed out starts its sign-in, and once the server has it
// signed in the tab switches to it; with the sign-in card up over the tab too (a sign-in offer open for a1, as while
// its login was being renewed). Glenn, 2026-12-02, on v0.2.20: "/select glenn@spacegame.dev" + Enter in an
// out-of-credits tab did nothing at all: no sign-in, no switch, no line, the draft left as typed. The card's Enter was
// replaced by /select's (client/window.star binds the account commands over the card), and the window then dropped
// /select's binding because the card showed (view.cpp captureShortcuts), so Enter had no key. Plant: take
// WindowCommand::AccountMenu out of captureShortcuts' bindings that fire while the card shows; the card case goes red.
void selectSignedOutAccountOutOfCredits() {
    for (const bool cardUp : {false, true}) {
        Window w;
        w.credits = sync::Credits{true, 1764720000, "person@home.test"};
        if (cardUp) w.offers = {sync::SignInOffer{.id = 9, .account = "a1", .provider = "claude"}};
        w.publish();
        for (int i = 0; i < 3; ++i) w.frame();
        CHECK(w.view.selectorVisible() == cardUp);
        w.command("/select spare@example.test");
        w.frame();
        if (w.switches() != std::vector<std::string>{"7:a3"}) {
            std::string sent;
            for (const auto& s : w.switches()) sent += s + " ";
            std::fprintf(stderr, "out of credits%s, /select spare@example.test: sent [%s], problem \"%s\", draft \"%s\"\n",
                cardUp ? ", sign-in card up" : "", sent.c_str(), w.view.problem.c_str(),
                w.model.tab(w.model.active()).draft.c_str());
            ++failures;
        }
        CHECK(w.model.tab(w.model.active()).draft.empty());
        // The server signs a3 in: the tab switches to it.
        w.offers.clear();
        w.rowan.back().needsSignIn = false;
        w.publish();
        w.frame();
        w.frame();
        CHECK((w.switches() == std::vector<std::string>{"7:a3", "set:7:a3"}));
    }
}

// /select <email> or /select <name> of a signed-out account starts that account's sign-in at once, the one the /select
// card's row starts, and the card is that account's; nothing goes to the AI and no notice says it was a command (Glenn,
// 2026-12-01, of the generic line a typed "/login <email>" got: "Please do not show me noise like this"). An account
// that is not this AI's gets one short line naming the ones that are, and the draft stays; the line goes on the next
// key. Tab completes the email after /select. /login is gone (Glenn, 2026-12-02: "Maybe there is no need to have two
// separate commands. They both need to the same thing exactly"): typed, it sends nothing and says "Use /select
// <email>.". Plants: bind /select only alone (window.star): no claim is sent; drop the problem's clear in
// FrameHost::event: the line sticks; take "/login" out of _REMOVED_COMMANDS: the line goes.
void selectWithAnAccountStartsItsSignIn() {
    for (const std::string typed : {"spare@example.test", "SPARE@Example.test", "a3"}) {
        Window w;
        w.command("/select " + typed);
        w.frame();
        CHECK(w.switches() == std::vector<std::string>{"7:a3"});
        for (const auto& a : w.link.sent)
            CHECK(a.kind != sync::ActionKind::Send && a.kind != sync::ActionKind::Queue);
        CHECK(w.model.tab(w.model.active()).draft.empty());
        CHECK(w.view.accounts.dialog == AccountMenuView::Dialog::None);
        CHECK(w.host.signIn.activeAccount == "a3");
        CHECK(w.view.problem.find("nexus command") == std::string::npos);
    }
    Window unknown;
    unknown.command("/select glenn@x.dev");
    unknown.frame();
    CHECK(unknown.switches().empty());
    for (const auto& a : unknown.link.sent)
        CHECK(a.kind != sync::ActionKind::Send && a.kind != sync::ActionKind::Queue);
    CHECK(unknown.view.problem == "No account glenn@x.dev here. Accounts: person@home.test, " + kLong + ", spare@example.test");
    CHECK(unknown.model.tab(unknown.model.active()).draft == "/select glenn@x.dev");
    unknown.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Left, PrAppKeyCode_ArrowLeft));
    unknown.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Left, PrAppKeyCode_ArrowLeft));
    unknown.frame();
    CHECK(unknown.view.problem.empty());

    for (const char* text : {"/login", "/login spare@example.test"}) {
        Window gone;
        gone.command(text);
        gone.frame();
        CHECK(gone.switches().empty());
        for (const auto& a : gone.link.sent)
            CHECK(a.kind != sync::ActionKind::Send && a.kind != sync::ActionKind::Queue);
        CHECK(gone.view.problem == "Use /select <email>.");
        CHECK(gone.view.accounts.dialog == AccountMenuView::Dialog::None);
    }

    for (const char* verb : {"/select "}) {
        Window tab;
        tab.model.set_draft(tab.model.active(), std::string(verb) + "sp");
        tab.view.prompted = ~std::size_t(0);
        tab.frame();
        tab.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Tab, PrAppKeyCode_Tab));
        tab.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Tab, PrAppKeyCode_Tab));
        tab.frame();
        CHECK(tab.model.tab(tab.model.active()).draft == std::string(verb) + "spare@example.test");
        tab.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Tab, PrAppKeyCode_Tab));
        tab.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Tab, PrAppKeyCode_Tab));
        tab.frame();
        CHECK(tab.model.tab(tab.model.active()).draft == std::string(verb) + "person@home.test");
    }
}

// Every window command with a word after it, typed and Enter pressed: it does the obvious thing (a dialog, help, a stop,
// a setting) or shows one short line; nothing is ever sent to the AI and no line says it was a command. Plant: put back
// the generic was-not-sent answer in window.star prompt_key, or bind /account only alone.
void windowCommandsTakeAWordAfterThem() {
    using D = AccountMenuView::Dialog;
    for (const char* text : {"/help me", "/account x", "/select x", "/login x", "/logout x", "/quiet x",
                             "/quiet on", "/loud x", "/secrets a b c", "/stop now", "/close x", "/restart x", "/quit x"}) {
        Window w;
        int quits = 0, restarts = 0;
        w.view.quit = [&] { ++quits; };
        w.view.restartClient = [&] { ++restarts; };
        std::vector<bool> quiet;
        w.view.setQuiet = [&](bool q) { quiet.push_back(q); };
        const auto before = w.link.sent.size();
        w.command(text);
        w.frame();
        bool sends = false;
        for (auto i = before; i < w.link.sent.size(); ++i)
            sends |= w.link.sent[i].kind == sync::ActionKind::Send || w.link.sent[i].kind == sync::ActionKind::Queue;
        const std::string t = text;
        const auto draft = w.model.tab(w.model.active()).draft;
        bool ok = !sends && w.view.problem.find("nexus command") == std::string::npos &&
                  w.view.problem.find("not sent to the AI") == std::string::npos && quits == 0 && restarts == 0;
        if (t == "/help me") ok = ok && w.view.help.open && draft.empty();
        else if (t == "/account x") ok = ok && w.view.accounts.dialog == D::Account && draft.empty();
        else if (t == "/quiet on") ok = ok && quiet == std::vector<bool>{true} && draft.empty();
        else if (t == "/stop now") ok = ok && draft.empty() && w.link.sent.size() == before + 1 &&
                                       w.link.sent.back().kind == sync::ActionKind::Stop;
        else ok = ok && draft == t && !w.view.problem.empty() && w.view.problem.size() < 240 && quiet.empty();
        if (!ok) {
            std::fprintf(stderr, "%s: draft \"%s\", problem \"%s\", dialog %d\n", text, draft.c_str(),
                w.view.problem.c_str(), int(w.view.accounts.dialog));
            ++failures;
        }
    }
}

// Every Nexus slash command runs when the AI is out of credits and when its account is signed out (the sign-in card
// put aside, as the person must to type)
// (Glenn, 2026-11-30: "while i was stuck in out of credits, /info didn't work" and "you should think about all the slash
// commands and which ones MUST wowrk even when out of credits."). Each row of the command table (client/window.star _COMMANDS,
// docs/policy.md "The command table") is typed and Enter pressed: the window's own commands act here (a dialog, a
// picker, a setting, a stop, a close, a quit), the server's go up as the command for the server to answer (sync_unit
// every_command_answered_out_of_credits_and_signed_out), and nothing opens sign-in in a command's place. Plant: make
// prompt_command false (window.star), and the signed-out rows go red: Enter brings the sign-in card back instead.
void everyCommandRunsOutOfCreditsAndSignedOut() {
    enum class Does { Server, Help, Picker, Secrets, Dialog, Switch, Quiet, Stop, Close, Restart, Quit };
    struct Row {
        const char* text;
        Does does;
        AccountMenuView::Dialog dialog = AccountMenuView::Dialog::None;
    };
    using D = AccountMenuView::Dialog;
    const std::vector<Row> rows{
        {"/help", Does::Help},
        {"/info", Does::Server},
        {"/usage", Does::Server},
        {"/model", Does::Picker},
        {"/model m1", Does::Server},
        {"/effort", Does::Picker},
        {"/effort high", Does::Server},
        {"/goal", Does::Server},
        {"/goal ship it", Does::Server},
        {"/goal clear", Does::Server},
        {"/goal off", Does::Server},
        {"/compact", Does::Server},
        {"/clear", Does::Server},
        {"/secrets set TOKEN", Does::Secrets},
        {"/account", Does::Dialog, D::Account},
        {"/select", Does::Dialog, D::Select},
        {"/select EMAIL", Does::Switch},     // EMAIL: the other account, a1 out of credits on a2, a2 signed out of a1
        {"/logout", Does::Dialog, D::Logout},
        {"/quiet", Does::Quiet},
        {"/quiet off", Does::Quiet},
        {"/loud", Does::Quiet},
        {"/stop", Does::Stop},
        {"/close", Does::Close},
        {"/restart", Does::Restart},
        {"/quit", Does::Quit},
    };
    for (const bool signedOut : {false, true}) {
        for (const Row& row : rows) {
            Window w;
            if (signedOut) {
                w.rowan[0].needsSignIn = true;  // the session's own account: the sign-in card stands over the tab
            } else {
                w.credits = sync::Credits{true, 1764720000, "person@home.test"};
                w.current = "a2";               // out on a2, so /select person@home.test is a real switch
            }
            w.publish();
            for (int i = 0; i < 3; ++i) w.frame();
            if (signedOut) {
                // The card stands over the prompt and takes its keys until it is put aside (AGENTS.md: Enter on it
                // opens sign-in, the draft kept); Escape puts it aside, and the prompt is the person's again.
                w.send(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Escape, PrAppKeyCode_Escape));
                w.send(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Escape, PrAppKeyCode_Escape));
                w.frame();
            }
            std::vector<bool> quiet;
            int restarts = 0, quits = 0;
            w.view.setQuiet = [&](bool q) { quiet.push_back(q); };
            w.view.restartClient = [&] { ++restarts; };
            w.view.quit = [&] { ++quits; };
            const auto before = w.link.sent.size();
            std::string text = row.text;
            if (const auto at = text.find("EMAIL"); at != std::string::npos)
                text.replace(at, 5, signedOut ? kLong : std::string("person@home.test"));
            w.command(text);
            w.frame();
            const std::string draft = w.model.tab(w.model.active()).draft;
            std::vector<sync::Action> sent(w.link.sent.begin() + std::ptrdiff_t(before), w.link.sent.end());
            bool claim = false, sendsText = false;
            for (const auto& a : sent) {
                claim |= a.kind == sync::ActionKind::SignInClaim;
                sendsText |= (a.kind == sync::ActionKind::Send || a.kind == sync::ActionKind::Queue);
            }
            bool ok = !claim;
            switch (row.does) {
            case Does::Server:
                ok = ok && sent.size() == 1 && sent[0].kind == sync::ActionKind::Send && sent[0].text == text &&
                     draft.empty();
                if (signedOut && std::string(row.text) == "/clear")   // signed out, /clear clears the window's own copy
                    ok = !claim && !sendsText && draft.empty();
                break;
            case Does::Help: ok = ok && !sendsText && w.view.help.open && draft.empty(); break;
            case Does::Picker: ok = ok && !sendsText && w.view.choiceKind == std::string(row.text).substr(1); break;
            case Does::Secrets: ok = ok && !sendsText && draft.empty() && w.view.problem.empty(); break;
            case Does::Dialog:
                ok = ok && !sendsText && draft.empty() && w.view.accounts.dialog == row.dialog;
                break;
            case Does::Switch: ok = ok && !sendsText && draft.empty() && w.switches() == std::vector<std::string>{signedOut ? "set:7:a2" : "set:7:a1"}; break;
            case Does::Quiet: ok = ok && !sendsText && draft.empty() && quiet.size() == 1; break;
            case Does::Stop:
                ok = ok && !sendsText && draft.empty() && sent.size() == 1 && sent[0].kind == sync::ActionKind::Stop;
                break;
            case Does::Close: ok = ok && !sendsText && draft == "/close confirm"; break;
            case Does::Restart: ok = ok && !sendsText && draft.empty() && restarts == 1; break;
            case Does::Quit: ok = ok && !sendsText && draft.empty() && quits == 1; break;
            }
            if (!ok) {
                std::fprintf(stderr, "%s: %s did not run (draft \"%s\", %zu sent, problem \"%s\", dialog %d)\n",
                    signedOut ? "signed out" : "out of credits", text.c_str(), draft.c_str(), sent.size(),
                    w.view.problem.c_str(), int(w.view.accounts.dialog));
                ++failures;
            }
        }
    }
}

void loginEnrollsOnlyItsSlot() {
    Window w;
    w.view.loginAccount("a2"); // Already enrolled.
    CHECK(w.switches().empty());
    w.view.loginAccount("a3");
    w.view.loginAccount("a3");
    CHECK(w.switches() == std::vector<std::string>{"7:a3"});
    CHECK(w.link.sent.back().aiName == "rowan");
    w.rowan[2].needsSignIn = false;
    w.publish();
    w.frame();
    CHECK(w.current == "a1" && !w.rowan[0].needsSignIn && !w.rowan[1].needsSignIn);
    CHECK(w.host.signIn.activeAccount == "a1");
    for (const auto& action : w.link.sent) CHECK(action.kind != sync::ActionKind::SignOut);
}

// Even with another signed-in slot, confirmation only sends SignOut for the current session/account.
void logoutKeepsSelectedSlot() {
    Window w;
    w.command("/logout");
    CHECK(w.view.accounts.dialog == AccountMenuView::Dialog::Logout);
    CHECK(w.view.accounts.logoutShown == "person@home.test" && w.view.accounts.logoutNext.empty());
    const auto before = w.link.sent.size();
    CHECK(w.view.logout());
    CHECK(w.link.sent.size() == before + 1);
    CHECK(w.link.sent.back().kind == sync::ActionKind::SignOut && w.link.sent.back().account == "a1" &&
          w.link.sent.back().session == kRowan);
    CHECK(w.switches().empty());
}

// /logout of the only signed-in account: the AI is left to the sign-in prompt, with no move. Plant: move anyway.
void logoutOfTheLastAccountMovesNowhere() {
    Window w;
    w.rowan[1].needsSignIn = true;
    w.publish();
    w.frame();
    w.command("/logout");
    CHECK(w.view.accounts.dialog == AccountMenuView::Dialog::Logout && w.view.accounts.logoutNext.empty());
    CHECK(w.view.logout());
    CHECK(w.switches().empty());
}

// The rows from a roster, pure: signed-in accounts only, the current marked, the sign-in row last; and where /logout
// sends the AI.
void rowsFromTheRoster() {
    sync::ServerAI roster{"rowan", {{"a1", "Home", false, "h@x"}, {"+cmd"}, {"a2", "", true}, {"a3", "Lab", false}}};
    const auto rows = accountMenuRows(roster, "a3");
    CHECK(rows.size() == 3 && rows[0].text == "h@x" && !rows[0].current && rows[1].text == "Lab" && rows[1].current &&
          rows[2].signIn);
    CHECK(accountLoginRows(roster).size() == 3 && accountLoginRows(roster)[0].account == "a1" &&
          accountLoginRows(roster)[1].account == "a2" && accountLoginRows(roster)[2].account == "a3");

}

} // namespace

// The sign-in card is a new person's first screen, and help opens over it (the cold runs, 2026-12-02: Command-? did
// nothing there). Escape closes help and leaves the card up; Enter on the card then still starts the sign-in, and
// Escape still puts the card aside.
void helpOpensOverTheSignInCard() {
    constexpr auto kCommandShift = PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift);
    auto key = [](Window& w, PrAppKey k, PrAppKeyCode code, PrAppModifierFlags modifiers = 0) {
        PrAppEvent down = keyEvent(PrAppEventKind_KeyDown, k, code);
        down.modifiers = modifiers;
        PrAppEvent up = keyEvent(PrAppEventKind_KeyUp, k, code);
        up.modifiers = modifiers;
        w.send(down);
        w.send(up);
        w.frame();
    };
    for (const PrAppKey help : {PrAppKey('?'), PrAppKey('/')}) {
        Window w;
        w.rowan[0].needsSignIn = true;
        w.publish();
        for (int i = 0; i < 3; ++i) w.frame();
        CHECK(w.view.selectorVisible());
        key(w, help, PrAppKeyCode_Slash, kCommandShift);
        if (!w.view.help.open) std::fprintf(stderr, "help did not open over the sign-in card (key '%c')\n", char(help));
        CHECK(w.view.help.open);
        CHECK(w.switches().empty());
        // Escape closes help, and the card is still there, its keys its own.
        key(w, PrAppKey_Escape, PrAppKeyCode_Escape);
        CHECK(!w.view.help.open && w.view.selectorVisible() && w.switches().empty());
        // Help again: modal until Escape (the help key again does nothing), Enter not reaching the card under it.
        key(w, help, PrAppKeyCode_Slash, kCommandShift);
        CHECK(w.view.help.open);
        key(w, help, PrAppKeyCode_Slash, kCommandShift);
        w.enter();
        CHECK(w.view.help.open && w.switches().empty());
        key(w, PrAppKey_Escape, PrAppKeyCode_Escape);
        CHECK(!w.view.help.open && w.view.selectorVisible());
        if (help == PrAppKey('?')) {
            // Enter on the card starts the sign-in, as before.
            w.enter();
            CHECK(!w.switches().empty());
        } else {
            // Escape on the card puts it aside, as before.
            key(w, PrAppKey_Escape, PrAppKeyCode_Escape);
            CHECK(!w.view.selectorVisible() && !w.view.help.open && w.switches().empty());
        }
    }
}

int main() {
    helpOpensOverTheSignInCard();
    rowsFromTheRoster();
    aDoubleClickOnTheTabOpensNoAccountMenu();
    accountCommandOpensTheSelector();
    signInRowRunsLogin();
    loginCardUsesTheOriginalLayout();
    overlayKeepsDialogsInsideItsWindow();
    loginMouseClickDoesNotSelectTheTranscript();
    arrowsSwitchNoAccount();
    selectChoosesTheSessionSlot();
    switchWorksOutOfCredits();
    selectSignedOutAccountOutOfCredits();
    selectWithAnAccountStartsItsSignIn();
    windowCommandsTakeAWordAfterThem();
    everyCommandRunsOutOfCreditsAndSignedOut();
    loginEnrollsOnlyItsSlot();
    logoutKeepsSelectedSlot();
    logoutOfTheLastAccountMovesNowhere();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("account menu: ok");
    return 0;
}
