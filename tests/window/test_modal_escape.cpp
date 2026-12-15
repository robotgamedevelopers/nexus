// Unit tests of Escape out of a modal (src/view.h kModalKinds, dismissModal; Glenn, 2026-12-03: "Feels like we should
// have a consistent sound when you esc backout of a modal popup"): every modal kind the window names, opened over the
// real frame code as the desktop app builds it (FrameHost::build), closes on Escape and plays `sounds.cancel` exactly
// once, on the key event itself (before any frame), and nothing else. A modal whose Escape bypasses the one path
// (dismissModal) plays no cue, or a second one, and fails; a modal kind added without a walk here fails. A popup with no
// cancel (the Disconnected card) plays nothing on Escape. Each test names the plant that turns it red.
//
// No clock (the frames' time is made up), no process, no socket, no network.

#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/kit_panel.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/text.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/font_select.h"
#include "pr/text_select.h"
#endif
#include "pr/ui.h"

#include "frame_host.h"
#include "ui_compositor.h"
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
    std::vector<Chirp> heard;   // every cue the window played (View::playChirp)
    double time = 1000;
    PrVec2 extent;
    std::string current = "a1";
    bool limit = false;     // publish an out-of-Fable limit offer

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
        view.playChirp = [this](const Chirp& cue) { heard.push_back(cue); };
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
        if (limit) {    // out of Fable: the limit offer (view.cpp limitPanel), its choices the selection dialog
            r->info.limitRequest = 87;
            r->info.limitAccount = "a2";
            r->info.limitModel = "opus";
        }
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
        PrUiFrameDesc desc{.time = time, .delta = kFrame, .extent = extent,
            .display = prAppDisplayDefault(), .preferences = {}};
        praxUiSetMaxRounds(ui, desc, 4);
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

    // Escape as the app hands it on (main.cpp): to the host first, then, unless the host took it, to the tree. The
    // cues heard on the key down, before its lift and before any frame, go into `onKey`.
    // Enter as the app hands it on, then frames.
    void enter() {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.time = time;
        e.keyboard.key = PrAppKey_Enter;
        e.keyboard.code = PrAppKeyCode_Enter;
        if (!host.event(e)) prUiPushEvent(ui, kPrUiViewportMain, &e);
        e.kind = PrAppEventKind_KeyUp;
        if (!host.event(e)) prUiPushEvent(ui, kPrUiViewportMain, &e);
        frames(4);
    }
    // A primary click at a point, then frames.
    void clickAt(PrVec2 at) {
        PrAppEvent e{};
        e.time = time;
        e.pointer.position = at;
        e.pointer.clicks = 1;
        e.pointer.primary = true;
        for (const PrAppEventKind kind : {PrAppEventKind{PrAppEventKind_PointerMove}, PrAppEventKind{PrAppEventKind_PointerDown}, PrAppEventKind{PrAppEventKind_PointerUp}}) {
            e.kind = kind;
            if (!host.event(e)) prUiPushEvent(ui, kPrUiViewportMain, &e);
            frame();
        }
        frames(3);
    }
    void escape(std::vector<Chirp>& onKey) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.time = time;
        e.keyboard.key = PrAppKey_Escape;
        e.keyboard.code = PrAppKeyCode_Escape;
        if (!host.event(e)) prUiPushEvent(ui, kPrUiViewportMain, &e);
        onKey = heard;
        e.kind = PrAppEventKind_KeyUp;
        if (!host.event(e)) prUiPushEvent(ui, kPrUiViewportMain, &e);
        frames(4);
    }
    // A finger's tap at `at`, as the app hands it on: down and up, to the host first, then the tree.
    void tap(PrVec2 at) {
        for (const auto kind : {PrAppEventKind_PointerDown, PrAppEventKind_PointerUp}) {
            PrAppEvent e{};
            e.kind = kind;
            e.time = time;
            e.pointer.position = at;
            e.pointer.primary = true;
            e.pointer.type = PrAppPointerType_Touch;
            e.pointer.clicks = 1;
            if (!host.event(e)) prUiPushEvent(ui, kPrUiViewportMain, &e);
            frames(2);
        }
        frames(4);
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


bool sameCue(const Chirp& a, const Chirp& b) {
    return a.startHz == b.startHz && a.endHz == b.endHz && a.durationMs == b.durationMs && a.gain == b.gain &&
        a.synth == b.synth && a.notes == b.notes;
}

std::set<std::string> walked;
std::set<std::string> walkedByTouch;

// The modal of `kind` shows in `w`; Escape closes it, with the cancel cue played once on the key down and nothing else
// after. `popup`: the card's kind in View::popups, which must be gone (empty: an anchored menu, none).
void backsOut(Window& w, const std::string& kind, const std::string& popup) {
    walked.insert(kind);
    const char* open = openModal(w.view);
    CHECK(open != nullptr && kind == open);
    if (open == nullptr || kind != open) {
        std::fprintf(stderr, "%s: modal open is %s\n", kind.c_str(), open ? open : "none");
        return;
    }
    if (!popup.empty()) CHECK(w.popup(popup) != kPrLayoutNodeNone);
    const Chirp cancel = w.view.windowApp.surface.cancelChirp;
    CHECK(cancel.gain > 0);
    w.heard.clear();
    std::vector<Chirp> onKey;
    w.escape(onKey);
    if (onKey.size() != 1 || w.heard.size() != 1)
        std::fprintf(stderr, "%s: %zu cue(s) on the key, %zu in all\n", kind.c_str(), onKey.size(), w.heard.size());
    CHECK(onKey.size() == 1 && sameCue(onKey[0], cancel));      // on the key event, before any frame
    CHECK(w.heard.size() == 1);                                  // once: no second cue as the modal goes
    const char* after = openModal(w.view);
    if (after != nullptr) std::fprintf(stderr, "%s: still open after Escape (%s)\n", kind.c_str(), after);
    CHECK(after == nullptr);
    if (!popup.empty()) CHECK(w.popup(popup) == kPrLayoutNodeNone);
}

const PrVec2 kSize{1376, 1032};

// Plants: close the help sheet on Escape with closeHelp alone (helpInput), as before.
void help() {
    Window w(kSize);
    CHECK(openHelp(w.view));
    w.frames(4);
    backsOut(w, "help", "help");
}

// Plants: route no Escape through dismissModal while the secret or server dialog shows (FrameHost::route), leaving Prax's
// close to cancel it silently.
void secretAndServer() {
    {
        Window w(kSize);
        w.secrets.on = true;
        w.frames(4);
        backsOut(w, "secret", "secret");
        CHECK(!w.secrets.on);
    }
    {
        Window w(kSize);
        w.server.on = true;
        w.frames(4);
        backsOut(w, "server", "server");
        CHECK(!w.server.on);
    }
}

// the signed-in accounts dialog and /account. Plant: leave the account dialog out of openModal.
void accountDialogs() {
    {
        Window w(kSize);
        CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Account));
        w.frames(4);
        backsOut(w, "account_dialog", "account_dialog");
    }
    Window w(kSize);
    CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Select));
    w.frames(4);
    backsOut(w, "account_modal", "account_modal");
    {
        // The limit offer's choices (the selection dialog): Escape closes it, nothing chosen.
        Window l(kSize);
        l.limit = true;
        l.publish();
        l.frames(4);
        backsOut(l, "limit", "limit");
        CHECK(l.link.sent.empty() || l.link.sent.back().kind != sync::ActionKind::ResolveLimit);
    }
}

// The policy's modals (view.cpp modalCard; window.star _modals): Command-W's "Archive <session name>?" and /logout's. Plant:
// leave "modal" out of openModal; Escape no longer reaches them.
void archive() {
    {
        Window w(kSize);
        CHECK(openModalCard(w.view, "archive_session", kRowan));
        w.frames(4);
        backsOut(w, "modal", "modal");
        CHECK(!w.view.modal);
    }
    Window w(kSize);
    CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Logout));
    w.frames(4);
    backsOut(w, "modal", "modal");
    CHECK(!w.view.modal);
}

// The modals' one pair of cues (view.cpp modalCue; Glenn, 2026-12-04: "there should be a standard sound when pressing
// enter on the accept close session, and the esc close session, shared across all dialogs when you go enter, vs. esc"):
// every way to accept a modal (Enter; the server dialog's Enter) plays sounds.confirm once, and every way to back out
// (Escape, a press outside the card) sounds.cancel once; the same pair for every modal. Plants: drop the cue from
// answerModal (the logout Enter and the outside checks fail), or play it in modalCard as well (twice: the count checks
// fail).
void modalCues() {
    const auto once = [](Window& w, const Chirp& cue, const char* what) {
        const bool ok = w.heard.size() == 1 && sameCue(w.heard[0], cue);
        if (!ok) std::fprintf(stderr, "%s: %zu cue(s)\n", what, w.heard.size());
        CHECK(ok);
    };
    for (const char* id : {"archive_session", "logout"}) {
        Window w(kSize);
        const Chirp confirm = w.view.windowApp.surface.confirmChirp, cancel = w.view.windowApp.surface.cancelChirp;
        CHECK(confirm.gain > 0 && !sameCue(confirm, cancel));
        const auto open = [&] {
            if (std::string(id) == "logout") CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Logout));
            else CHECK(openModalCard(w.view, id, kRowan));
            w.frames(4);
            w.heard.clear();
        };
        // Enter on "Archive <session name>?" plays the generic selection sound alone, the tab's bloop (accept_cue "select"; Glenn,
        // 2026-12-05: "it just plays the same \"bloop\" as tab selection? This is our generic \"selection\" sound
        // see."), never the close cue: the cue chosen for archive-confirm is sounds.select, which sounds.tab names.
        const Chirp accepted = std::string(id) == "archive_session" ? w.view.windowApp.surface.selectChirp : confirm;
        if (std::string(id) == "archive_session") {
            CHECK(sameCue(w.view.windowApp.surface.selectChirp, w.view.windowApp.surface.tabChirp));
            CHECK(!sameCue(accepted, w.view.windowApp.surface.sessionCloseChirp));
            CHECK(w.view.windowApp.surface.modals.at(id).acceptCue == "select" &&
                  !w.view.windowApp.surface.modals.at(id).ownCue);
        }
        open();
        w.enter();
        once(w, accepted, "Enter");
        CHECK(!w.view.modal);
        open();
        std::vector<Chirp> onKey;
        w.escape(onKey);
        once(w, cancel, "Escape");
        CHECK(!w.view.modal);
        open();
        w.clickAt(PrVec2{4, kSize.y - 4});      // a press outside the card: no
        once(w, cancel, "outside");
        CHECK(!w.view.modal);
    }
    Window w(kSize);
    w.server.on = true;
    w.frames(4);
    w.heard.clear();
    w.enter();
    once(w, w.view.windowApp.surface.confirmChirp, "server Enter");
}

// The model and effort pickers (Command-M, Command-E). Plant: play the cancel cue again in selectorAction's picker:close.
void choicePickers() {
    for (const char* kind : {"model", "effort"}) {
        Window w(kSize);
        w.view.choiceKind = kind;
        w.view.choiceTab = w.model.tab(w.model.active()).id;
        w.frames(4);
        backsOut(w, "account_selector", "account_selector");
        CHECK(w.view.choiceKind.empty());
    }
}

// The signed-out sign-in card, and the account picker opened on a signed-in AI. Plant: skip the cue for the selector.
void accountSelector() {
    {
        Window w(kSize);
        w.current = "a3";
        w.publish();
        w.frames(4);
        if (w.popup("account_selector") != kPrLayoutNodeNone) backsOut(w, "account_selector", "account_selector");
        else {
            std::fprintf(stderr, "the signed-out account shows no selector card\n");
            CHECK(false);
        }
    }
    {
        Window w(kSize);
        CHECK(w.view.pickerCommand != nullptr);
        if (w.view.pickerCommand) w.view.pickerCommand("open");
        w.frames(4);
        backsOut(w, "account_selector", "");
        CHECK(!w.view.accountPicker);
    }
}

// A modal that Escape closes can be closed by touch: a tap outside its card, on the dimmed window, does what Escape
// does, so that no modal is a trap on a screen with no keyboard (the owner, 2026-12-03; t-ios-modal-touch-exit). The
// help sheet is the one the owner made fully modal ("fully model. nothing until you esc."): a tap outside its card
// does nothing, and it is left by the esc key in its corner (test_help_overlay theEscKeyIsATouchScreensEscape). A tap
// inside a card closes nothing. Each is tried at an iPad's and an iPhone's size. Plants: a modal whose layer takes no
// press outside its card.
void tapOutsideCloses() {
    walkedByTouch.clear();
    for (const auto size : {PrVec2{1376, 1032}, PrVec2{402, 874}}) {
        const auto outside = [&](Window& w, const std::string& popup) {
            const PrRect card = w.bounds(w.popup(popup));
            // The card's side with the most room, a few points in from the window's edge.
            return card.left > size.x - card.right ? PrVec2{card.left / 2, size.y - 6}
                                                   : PrVec2{(card.right + size.x) / 2, size.y - 6};
        };
        const auto inside = [&](Window& w, const std::string& popup) {
            const PrRect card = w.bounds(w.popup(popup));
            return PrVec2{(card.left + card.right) / 2, card.top + 4};
        };
        struct Case {
            const char* kind;
            const char* popup;
            std::function<void(Window&)> open;
        };
        const std::vector<Case> cases{
            {"secret", "secret", [](Window& w) { w.secrets.on = true; }},
            {"server", "server", [](Window& w) { w.server.on = true; }},
            {"account_dialog", "account_dialog",
                [](Window& w) { openAccountDialog(w.view, AccountMenuView::Dialog::Account); }},
            {"account_modal", "account_modal",
                [](Window& w) { openAccountDialog(w.view, AccountMenuView::Dialog::Select); }},
            {"account_selector", "account_selector", [](Window& w) {
                 w.view.choiceKind = "model";
                 w.view.choiceTab = w.model.tab(w.model.active()).id;
             }},
            {"account_selector", "account_selector", [](Window& w) {     // the signed-out sign-in card
                 w.current = "a3";
                 w.publish();
             }},
            {"account_selector", "account_selector", [](Window& w) {     // the account picker of a signed-in AI
                 if (w.view.pickerCommand) w.view.pickerCommand("open");
             }},
            {"modal", "modal", [](Window& w) { CHECK(openModalCard(w.view, "archive_session", kRowan)); }},     // a policy modal's question
            {"limit", "limit", [](Window& w) { w.limit = true; w.publish(); }},     // the limit offer's choices
            {"archived", "account_selector", [](Window& w) {     // Command-L's list, the model picker's selector
                 w.view.archived = ArchivedListView{};
                 w.view.archived.tab = w.model.tab(w.model.active()).id;
                 w.view.choiceKind = "load";
                 w.view.choiceTab = w.view.archived.tab;
             }},
        };
        for (const auto& c : cases) {
            walkedByTouch.insert(c.kind);
            {
                Window w(size);
                c.open(w);
                w.frames(4);
                const char* open = openModal(w.view);
                CHECK(open != nullptr && std::string_view(open) == c.kind);
                if (w.popup(c.popup) == kPrLayoutNodeNone) { CHECK(false); continue; }
                w.tap(inside(w, c.popup));
                const char* still = openModal(w.view);
                if (still == nullptr) std::fprintf(stderr, "%gx%g: a tap inside the %s card closed it\n", size.x, size.y, c.kind);
                CHECK(still != nullptr);
            }
            Window w(size);
            c.open(w);
            w.frames(4);
            if (w.popup(c.popup) == kPrLayoutNodeNone) { CHECK(false); continue; }
            const PrVec2 at = outside(w, c.popup);
            w.tap(at);
            const char* after = openModal(w.view);
            if (after != nullptr)
                std::fprintf(stderr, "%gx%g: a tap outside the %s card at (%g, %g) left it open\n", size.x, size.y, c.kind,
                             at.x, at.y);
            CHECK(after == nullptr);
        }
        {
            // A mouse's click and a finger that moved are not a tap: the picker stays.
            Window w(size);
            w.view.choiceKind = "model";
            w.view.choiceTab = w.model.tab(w.model.active()).id;
            w.frames(4);
            const PrVec2 at = outside(w, "account_selector");
            for (const auto kind : {PrAppEventKind_PointerDown, PrAppEventKind_PointerUp}) {
                PrAppEvent e{};
                e.kind = kind;
                e.time = w.time;
                e.pointer.position = at;
                e.pointer.primary = true;
                e.pointer.type = PrAppPointerType_Mouse;
                if (!w.host.event(e)) prUiPushEvent(w.ui, kPrUiViewportMain, &e);
                w.frames(2);
            }
            CHECK(openModal(w.view) != nullptr);
            PrAppEvent e{};
            e.time = w.time;
            e.pointer.primary = true;
            e.pointer.type = PrAppPointerType_Touch;
            e.kind = PrAppEventKind_PointerDown;
            e.pointer.position = at;
            if (!w.host.event(e)) prUiPushEvent(w.ui, kPrUiViewportMain, &e);
            e.kind = PrAppEventKind_PointerMove;
            e.pointer.position = PrVec2{at.x - 40, at.y};
            if (!w.host.event(e)) prUiPushEvent(w.ui, kPrUiViewportMain, &e);
            e.kind = PrAppEventKind_PointerUp;
            if (!w.host.event(e)) prUiPushEvent(w.ui, kPrUiViewportMain, &e);
            w.frames(4);
            CHECK(openModal(w.view) != nullptr);
        }
        {
            Window w(size);
            CHECK(openHelp(w.view));
            w.frames(4);
            w.tap(outside(w, "help"));
            CHECK(openModal(w.view) != nullptr);     // fully modal: only Escape, or the esc key in its corner
        }
    }
    // Every modal kind but the help sheet was tried by touch.
    for (const char* kind : kModalKinds) {
        const bool tried = walkedByTouch.contains(kind) || std::string_view(kind) == "help";
        if (!tried) std::fprintf(stderr, "modal kind %s not tried by touch\n", kind);
        CHECK(tried);
    }
}

// A popup with no cancel: Escape over the Disconnected card plays no cue and leaves it up. Plant: count the
// Disconnected card as a modal.
void noCancelNoCue() {
    Window w(kSize);
    w.link.state.phase = sync::LinkPhase::Connecting;
    w.link.changed = true;
    w.frames(int(1.2 / kFrame));
    CHECK(w.popup("disconnected") != kPrLayoutNodeNone);
    CHECK(openModal(w.view) == nullptr);
    w.heard.clear();
    std::vector<Chirp> onKey;
    w.escape(onKey);
    CHECK(w.heard.empty());
    CHECK(w.popup("disconnected") != kPrLayoutNodeNone);
}

// Every modal kind the window names (view.h kModalKinds) was walked above, each is a popup kind (kPopupKinds: one list,
// one name per modal for its placement, outline and Escape), and every popup kind is either one of them or a popup with
// no cancel. Plants: a new kind in kModalKinds, or a new popup kind in kPopupKinds, with no walk here; a modal kind that
// is no popup kind.
void everyKindWalked() {
    walked.insert("archived");  // Command-L's list: its Escape walked in tests/window/test_session_menu.cpp
    std::set<std::string> named, popups;
    for (const char* kind : kPopupKinds) popups.insert(kind);
    for (const char* kind : kModalKinds) {
        named.insert(kind);
        if (!popups.contains(kind)) std::fprintf(stderr, "modal kind %s is not a popup kind (view.h kPopupKinds)\n", kind);
        CHECK(popups.contains(kind));
    }
    if (walked != named) {
        for (const auto& k : named) if (!walked.contains(k)) std::fprintf(stderr, "modal kind %s not walked\n", k.c_str());
    }
    CHECK(walked == named);
    const std::set<std::string> noCancel = {"disconnected", "refusal", "sign_in", "lock", "dashboard_failed",
        "connecting", "terminal_problem", "no_tabs"};
    for (const char* kind : kPopupKinds) {
        const bool known = named.contains(kind) || noCancel.contains(kind);
        if (!known) std::fprintf(stderr, "popup kind %s is neither a modal nor a popup with no cancel\n", kind);
        CHECK(known);
    }
}

} // namespace

int main() {
    help();
    secretAndServer();
    accountDialogs();
    archive();
    modalCues();
    choicePickers();
    accountSelector();
    tapOutsideCloses();
    noCancelNoCue();
    everyKindWalked();
    if (failures) {
        std::fprintf(stderr, "modal escape tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("modal escape tests: all passed\n");
    return 0;
}
