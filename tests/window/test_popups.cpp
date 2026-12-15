// Unit tests of where every popup stands (src/view.cpp centreOverWholeWindow, THE placement of every modal, and Prax's
// centred dialogs; Glenn, 2026-12-03: "I want ALL modal popups to have code that makes them centered horizontally and
// vertically across the ENTIRE SCREEN"; owner, 2026-11-29: "Please make sure \"Disconnected\" is vertically aligned in
// the whole screen y middle", "all popups should be that way"): each popup the window draws, walked one kind at a time,
// has its card's centre at the window's middle, across and down, within a pixel, at three window sizes, with a long
// transcript scrolled away from its end; and stands in a layer that covers the entire window, (0, 0) to its extent,
// that centreOverWholeWindow placed (or Prax's overlay, for its typed dialogs), never a band of it such as the part
// below the strip. A popup that places itself any other way has no such layer and fails here; a kind added to
// kPopupKinds without a walk here fails everyKindWalked. The window's real frame code, built as the desktop app builds
// it (FrameHost::build), over a kit with no window and a fake link. Anchored menus (the account menu under a tab, the
// model and effort pickers on the prompt) are not popups and are not walked. Each test names the plant that turns it
// red.
//
// No clock (the frames' time is made up), no process, no socket, no network.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "pr/draw_commands.h"
#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/kit_panel.h"
#include "pr/layout_query.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/text.h"
#if defined(NEXUS_PRAX_UPSTREAM) && NEXUS_PRAX_UPSTREAM
#include "pr/font_select.h"
#include "pr/text_select.h"
#endif
#include "pr/ui.h"
#include "pr/ui_text_edit.h"

#include "frame_host.h"
#include "ui_compositor.h"
#include "model.h"
#include "scanner_glow.h"
#include "test_link_port.h"
#include "view.h"
#ifdef NEXUS_POPUPS_SHOT
#include "offscreen.h"
#endif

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
    std::string text;                   // what the field holds
    std::vector<std::string> given;     // each value submitted: it goes nowhere, and nothing ever answers
    const SecretAsk* showing() override { return on ? &ask : nullptr; }
    std::string_view typed() override { return text; }
    void type(std::string_view t) override { text = t; }
    void submit() override { given.push_back(text); text.clear(); on = false; }
    void cancel() override { text.clear(); on = false; ++cancels; }
    std::vector<std::string> opened;    // each vault page asked for, as "action:name"
    int cancels = 0;
    bool openVault(std::string_view action, std::string_view name) override {
        opened.push_back(std::string(action) + ":" + std::string(name));
        return true;
    }
};

struct FakeServerChoice final : ServerChoice {
    bool on = false;
    std::string text = "me@server.test";
    bool asking() override { return on; }
    std::string_view current() override { return "me@server.test"; }
    std::string_view typed() override { return text; }
    std::string why;                    // the reason the last Enter was not taken
    int submits = 0, cancels = 0;
    std::string_view problem() override { return why; }
    void type(std::string_view t) override { text = t; }
    void submit() override { on = false; ++submits; }
    void change() override { on = true; }
    void cancel() override { on = false; ++cancels; }
};

struct SharedFonts {
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    SharedFonts() {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
    }
    ~SharedFonts() {
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }
};

SharedFonts& sharedFonts() {
    static SharedFonts shared;
    return shared;
}

struct Window {
    PrFontSet* fonts = sharedFonts().fonts;
    PrTextShaper* shaper = sharedFonts().shaper;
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
    bool limit = false;     // publish an out-of-Fable limit offer
    std::string catalog;

    explicit Window(PrVec2 size, bool scrolledTranscript = true) : extent(size) {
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
        publish(scrolledTranscript ? 200 : 2);
        for (int i = 0; i < 2; ++i) frame();
        for (std::size_t i = 0; i < model.tab_count(); ++i)
            if (model.tab(i).kind == TabKind::AI) model.select_tab(i);
        for (int i = 0; i < 2; ++i) frame();
        if (scrolledTranscript) {
            // Away from the transcript's end: a popup's place never follows the scroll.
            PrAppEvent s{};
            s.kind = PrAppEventKind_Scroll;
            s.time = time;
            s.scroll.position = PrVec2{extent.x / 2, extent.y / 2};
            s.scroll.delta = PrVec2{0, 4000};
            s.scroll.unit = PrAppScrollUnit_Pixel;
            if (!host.event(s)) prUiPushEvent(ui, kPrUiViewportMain, &s);
            frames(2);
        }
    }

    ~Window() {
        prKitDestroy(kit);
        destroyUi(ui);
        prLayoutTreeDestroy(tree);
    }

    // rowan's session on `current`, with a transcript far longer than the window; a dashboard.
    void publish(int entryCount = 200) {
        auto r = std::make_shared<sync::SessionView>();
        r->id = kRowan;
        for (int i = 0; i < entryCount; ++i) {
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
        PrUiFrameDesc desc{.time = time, .delta = kFrame, .extent = extent,
            .display = prAppDisplayDefault(), .preferences = preferences};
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

    void push(PrAppEvent e) {
        e.time = time;
        if (!host.event(e)) prUiPushEvent(ui, kPrUiViewportMain, &e);
    }
    void paste(const std::string& text) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_Paste;
        e.input.text = PrStringView{text.data(), text.size()};
        push(e);
    }
    void typeText(const std::string& text) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_Text;
        e.input.text = PrStringView{text.data(), text.size()};
        push(e);
    }
    void key(PrAppKey k, PrAppKeyCode code) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.keyboard.key = k;
        e.keyboard.code = code;
        push(e);
        e.kind = PrAppEventKind_KeyUp;
        push(e);
    }
    // A text node anywhere in the tree holds `text`.
    bool holds(PrLayoutNode node, const std::string& text) const {
        if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
            const PrStringView t = prLayoutNodeText(tree, node);
            if (std::string_view(t.data, t.size).find(text) != std::string_view::npos) return true;
        }
        for (PrLayoutNode c = prLayoutNodeFirstChild(tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(tree, c))
            if (holds(c, text)) return true;
        return false;
    }
    // Under the viewport's root, and under the top of the ask card's field (the kit places a modal in a layer of its own).
    bool holdsText(const std::string& text) const {
        if (holds(prLayoutTreeRoot(tree), text)) return true;
        PrLayoutNode top = view.secretField;
        if (top == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, top)) return false;
        while (prLayoutNodeParent(tree, top) != kPrLayoutNodeNone) top = prLayoutNodeParent(tree, top);
        return holds(top, text);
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
        return ok && placedOverWholeWindow(kind);
    }
    // The popup of `kind` stands in a layer from centreOverWholeWindow (or Prax's overlay) that covers the entire
    // window, edge to edge, the strip included.
    bool placedOverWholeWindow(const std::string& kind) const {
        PrLayoutNode layer = kPrLayoutNodeNone;
        for (const auto& p : view.popups)
            if (p.kind == kind) layer = p.layer;
        if (layer == kPrLayoutNodeNone) {
            std::fprintf(stderr, "%gx%g: %s is not placed by centreOverWholeWindow\n", extent.x, extent.y, kind.c_str());
            return false;
        }
        const PrRect l = bounds(layer);
        const bool ok = std::fabs(l.left) <= 1 && std::fabs(l.top) <= 1 && std::fabs(l.right - extent.x) <= 1 &&
            std::fabs(l.bottom - extent.y) <= 1;
        if (!ok)
            std::fprintf(stderr, "%gx%g: %s's layer at (%g, %g)-(%g, %g), not the whole window\n", extent.x, extent.y,
                kind.c_str(), l.left, l.top, l.right, l.bottom);
        return ok;
    }
};

const PrVec2 kSizes[] = {{1376, 1032}, {2560, 1440}, {900, 700}};

// Disconnected, on the AI's tab and on the dashboard's. Plant: place it beneath the strip instead (the band from the
// strip's bottom to the window's bottom: centred there, it stands half the strip's height low), or in a layer of its
// own rather than popupLayer's, or absolute in the page rather than fixed to the viewport.
void disconnected() {
    for (const auto size : kSizes) {
        Window w(size);
        w.link.state.phase = sync::LinkPhase::Connecting;
        w.link.changed = true;
        w.frame();
        w.time += 1.2;
        w.frames(2);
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

// The signed-in accounts dialog, the /account modal, the secret dialog, the server dialog and the policy's modals: centred. Plant: modalStyle at the top
// on the desktop (PrKitModalPlacement_Top).
void dialogs() {
    for (const auto size : kSizes) {
        Window w(size);
        CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Account));
        w.frames(3);
        CHECK(w.centred("account_dialog"));
        w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        w.frames(2);

        CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Select));
        w.frames(3);
        CHECK(w.centred("account_modal"));
        w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        w.frames(2);

        w.secrets.on = true;
        w.frames(3);
        CHECK(w.centred("secret"));
        w.secrets.on = false;
        w.frames(2);

        w.server.on = true;
        w.frames(3);
        CHECK(w.centred("server"));
        w.server.on = false;
        w.frames(2);

        CHECK(openModalCard(w.view, "archive_session", kRowan));   // Command-W's modal (view.cpp modalCard)
        w.frames(3);
        CHECK(w.centred("modal"));
        w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        w.frames(2);

        CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Logout));   // /logout's, the same modal
        w.frames(3);
        CHECK(w.centred("modal"));
        w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        w.frames(2);

        w.limit = true;     // the limit offer's choices, the selection dialog
        w.publish();
        w.frames(3);
        CHECK(w.centred("limit"));
    }
}

// The server dialog says what to type, in one plain line, and its empty field shows an example in full (the owner,
// 2026-12-03: "I have no idea what to put in."): X// on an iPhone's narrower card, and the placeholder, you@your-mac.your-tailnet.ts.net, is drawn whole inside the field
// at both sizes (whole where the font allows, else cut with "…" inside the field: never half an address with no mark;
// the old text, cut at the field's edge, showed "ts.n"). Plants: the
// four-line description of PR 812 (policy/rules/config.json server_description), a field in the body type, which cuts the placeholder
// at the field's edge.
void serverDialogSaysWhatToType() {
    for (const auto& [size, name] : {std::pair{PrVec2{1032, 1376}, "iPad"}, std::pair{PrVec2{402, 874}, "iPhone"}}) {
        Window w(size);
        w.view.askedTextSteps = -2;      // the text scale an iOS window starts at (style.h kDefaultTextSteps)
        w.server.text.clear();
        w.server.on = true;
        w.frames(4);
        const PrLayoutNode card = w.popup("server");
        CHECK(card != kPrLayoutNodeNone);
        if (card == kPrLayoutNodeNone) continue;
        const PrRect box = w.bounds(card);
        PrLayoutNode about = kPrLayoutNodeNone, hint = kPrLayoutNodeNone;
        const std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
            if (prLayoutNodeKind(w.tree, n) == PrLayoutNodeKind_Text) {
                const auto t = prLayoutNodeText(w.tree, n);
                const std::string_view text(t.data, t.size);
                if (text == w.look.words.server_description) about = n;
                // Whole, or cut with "…" where the system's font is too wide for the field (view.cpp serverDialog).
                if (text == w.look.words.server_placeholder ||
                    (text.ends_with("\xE2\x80\xA6") && text.size() > 12 &&
                     std::string_view(w.look.words.server_placeholder).starts_with(text.substr(0, text.size() - 3))))
                    hint = n;
            }
            for (PrLayoutNode c = prLayoutNodeFirstChild(w.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(w.tree, c))
                walk(c);
        };
        walk(card);
        CHECK(about != kPrLayoutNodeNone && hint != kPrLayoutNodeNone);
        if (about == kPrLayoutNodeNone || hint == kPrLayoutNodeNone) continue;
        const PrRect a = w.bounds(about), h = w.bounds(hint);
        // The description is the modal's title (window.star "server"), in the body type (title_size "body").
        const float line = w.kit->theme.types[PrKitTextRole_Body].lineHeight;
        const int lines = int(std::lround((a.bottom - a.top) / line));
        std::fprintf(stderr, "%s: description %d line(s) of %.1f; placeholder %.1f..%.1f in the card %.1f..%.1f\n", name,
                     lines, line, h.left, h.right, box.left, box.right);
        CHECK(lines <= 2);
        CHECK(h.left >= box.left && h.right <= box.right);
        CHECK(!w.view.textFields.empty());
        if (!w.view.textFields.empty()) {
            const PrRect field = w.bounds(w.view.textFields.back());
            CHECK(h.left >= field.left && h.right <= field.right);
        }
    }
}

// The ask card (view.cpp askCard; Glenn, 2026-12-03: "It could be just a simple wide rounded box with one text and a big
// entry dialog.", "you actually HIDE the select/sign in dialog, then immediately show this as a full model with bright
// orange pulsing outline", "as soon as you paste the code in, the modal disappears", "There should not be things where
// we sit and wait for a RTT before closing a dialog on some input"), for the sign-in code over a signed-out account's
// selector. The secrets here never answer: nothing the card does waits for a reply. The code is made up: "4/0A" and 71
// x's, the length and shape of a real one.
// A length in pixels (a px word: 26.6 fixed point above its low bit).
float lengthPx(PrLayoutLength l) { return float(int32_t(l.bits) >> 1) / 64; }

const std::string kFakeCode = "4/0A" + std::string(71, 'x');

void askOverSelector(Window& w) {
    w.current = "a3";
    w.publish();
    w.frames(4);
    w.secrets.ask = SecretAsk{LinkSecrets::kCodeAsk | 3, "a3", "sign-in code", "", "Paste the code here", VaultPage::None, {}};
}

// The selector goes in the very frame the card comes. Plant: draw the selector or the sign-in card while a value is
// asked (accountPanel without `asking != nullptr`).
void askHidesTheSelector() {
    for (const auto size : kSizes) {
        Window w(size);
        askOverSelector(w);
        CHECK(w.popup("account_selector") != kPrLayoutNodeNone || w.popup("sign_in") != kPrLayoutNodeNone);
        w.secrets.on = true;
        w.frame();
        CHECK(w.popup("secret") != kPrLayoutNodeNone);
        CHECK(w.popup("account_selector") == kPrLayoutNodeNone && w.popup("sign_in") == kPrLayoutNodeNone);
        CHECK(w.centred("secret"));
    }
}

// The card is the /account card's (Part::SelectorCard: its fill and corners), wide, one centred line and one pill, and
// nothing else: no title bar, no close button, no "asked by", no reveal, no quote marks. Plants: draw it as Prax's
// dialog (modalStyle) again; put back the reveal or the "asked by" line; quote the line.
void askCardLook() {
    for (const auto size : kSizes) {
        Window w(size);
        askOverSelector(w);
        w.secrets.on = true;
        w.frames(3);
        const PrLayoutNode card = w.popup("secret");
        CHECK(card != kPrLayoutNodeNone);
        if (card == kPrLayoutNodeNone) continue;
        const float k = w.look.ui.scale(w.view.askedTextSteps);
        const PrLayoutStyle record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, card));
        const auto d = prLayoutDecorationStyleRecord(w.tree, record.groups[PrLayoutGroup_Decoration]);
        const PrColor fill = prColor16FromColor(PrColor{((w.look.messageCard.fill >> 16) & 255) / 255.0f,
            ((w.look.messageCard.fill >> 8) & 255) / 255.0f, (w.look.messageCard.fill & 255) / 255.0f, 1});
        const PrColor got = d.background;
        CHECK(got.r == fill.r && got.g == fill.g && got.b == fill.b && got.a == fill.a);
        CHECK(std::fabs(lengthPx(d.radii[0]) - w.look.messageCard.radius * k) < 0.5f);
        // Wide: the ask width, or the window less its margins.
        const PrRect b = w.bounds(card);
        const float wide = std::min(w.look.messageCard.askWidthEm * w.look.ui.body_size * k,
                                    size.x - 2 * w.look.ui.dialog_margin * k);
        CHECK(std::fabs((b.right - b.left) - wide) < 1);
        CHECK(w.holdsText("Paste the code here"));
        CHECK(!w.holdsText("\xe2\x80\x9c") && !w.holdsText("Hold to reveal") && !w.holdsText("asked by") &&
              !w.holdsText("sign-in code"));
        // One pill: the field spans the card's content, its ends round.
        const PrLayoutNode field = w.view.secretField;
        CHECK(field != kPrLayoutNodeNone);
        if (field == kPrLayoutNodeNone) continue;
        const PrRect f = w.bounds(field);
        const auto fd = prLayoutDecorationStyleRecord(w.tree,
            prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, field)).groups[PrLayoutGroup_Decoration]);
        CHECK(std::fabs(lengthPx(fd.radii[0]) - (f.bottom - f.top) / 2) < 1);
        CHECK((f.right - f.left) > 0.8f * (b.right - b.left));
    }
}

// The card takes every input: what is typed goes to its field and nowhere else (the prompt keeps its draft), and the
// window's own keys do nothing behind it. Plant: let the window's shortcuts or the prompt take keys while it shows.
void askTakesAllInput() {
    Window w(kSizes[0]);
    askOverSelector(w);
    w.secrets.on = true;
    w.frames(3);
    const std::string draft = w.model.tab(w.model.active()).draft;
    const std::size_t tabs = w.model.tab_count(), active = w.model.active();
    w.typeText("abc");
    w.frame();
    CHECK(w.secrets.text == "abc" && w.model.tab(w.model.active()).draft == draft);
    // The window's own chord for another tab, as the profile binds it: the tab stays as it was behind the card; once
    // the card is gone the same chord moves (so the check is not empty).
    const Shortcut* other = nullptr;
    for (const auto& binding : w.view.windowApp.shortcuts)
        if (binding.command == WindowCommand::SelectTab && std::size_t(binding.argument) < tabs &&
                std::size_t(binding.argument) != active && other == nullptr)
            other = &binding;
    CHECK(other != nullptr);
    if (other == nullptr) return;
    const Shortcut chord = *other;
    const auto press = [&] {
        PrAppEvent t{};
        t.kind = PrAppEventKind_KeyDown;
        t.keyboard.key = chord.key;
        t.modifiers = chord.modifiers;
        w.push(t);
        t.kind = PrAppEventKind_KeyUp;
        w.push(t);
        w.frame();
    };
    press();
    CHECK(w.model.tab_count() == tabs && w.model.active() == active && w.popup("secret") != kPrLayoutNodeNone);
    CHECK(w.secrets.given.empty());
    w.secrets.on = false;
    w.frames(2);
    press();
    CHECK(w.model.active() == std::size_t(chord.argument));
}

// A paste gives itself at once, cut of the spaces, line breaks and quote marks around it, and the card is gone in that
// same frame, with nothing answering; a paste of nothing (spaces and quotes alone) gives nothing and the card stays;
// Enter gives what is typed, the card gone in that frame. Plants: no paste submit (askCard ignores secretPasted); close
// only on the secrets' reply (keep the card until showing() is null at the next frame's start); submit an empty paste.
void askPasteGivesAtOnce() {
    // Paste displays centered masked dots without auto-submitting; Enter submits, closes, and returns focus to prompt.
    for (const std::string& pasted : {"  \"" + kFakeCode + "\"\n", kFakeCode, "\xe2\x80\x9c" + kFakeCode + "\xe2\x80\x9d"}) {
        Window w(kSizes[0]);
        askOverSelector(w);
        w.secrets.on = true;
        w.frames(3);
        const std::uint64_t shown = w.view.secretShown;
        CHECK(shown != 0);
        w.paste(pasted);
        w.frame();
        CHECK(w.secrets.given.empty() && w.view.secretShown == shown && w.popup("secret") != kPrLayoutNodeNone);
        const PrLayoutNode value = prLayoutNodeFirstChild(w.tree, w.view.secretField);
        CHECK(value != kPrLayoutNodeNone);
        if (value != kPrLayoutNodeNone) {
            const auto style = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, value));
            const auto font = prLayoutFontStyleRecord(w.tree, style.groups[PrLayoutGroup_Font]);
            CHECK(font.textAlign == PrLayoutTextAlign_Center && font.textAlignLast == PrLayoutTextAlign_Center);
        }
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.frame();
        CHECK(w.secrets.given.size() == 1 && askValue(w.secrets.given.empty() ? "" : w.secrets.given[0]) == kFakeCode);
        CHECK(w.view.secretShown == 0 && w.popup("secret") == kPrLayoutNodeNone);
    }
    {
        // With no underlying selector open, Enter on secret card closes it and returns focus to prompt.
        Window w(kSizes[0]);
        w.secrets.on = true;
        w.frames(3);
        w.paste(kFakeCode);
        w.frame();
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.frame();
        CHECK(w.secrets.given.size() == 1 && askValue(w.secrets.given[0]) == kFakeCode);
        CHECK(w.view.secretShown == 0 && w.popup("secret") == kPrLayoutNodeNone);
        CHECK(w.view.prompt != kPrLayoutNodeNone && prUiFocus(w.ui) == w.view.prompt);
    }
    {
        Window w(kSizes[0]);
        askOverSelector(w);
        w.secrets.on = true;
        w.frames(3);
        w.paste("  \"\" \n");
        w.frame();
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.frame();
        CHECK(w.secrets.given.empty() && w.popup("secret") != kPrLayoutNodeNone);
    }
    {
        // Vault Write/Saving flow: stays open on failure with reason, closes on success with focus returned to prompt.
        struct VaultFlow final : Secrets {
            SecretAsk ask{10, "a1", "MINIMAX_API_KEY", "", "MINIMAX_API_KEY: Enter secret value", VaultPage::Write, {}};
            bool open = true;
            std::string value;
            bool nextFail = true;
            const SecretAsk* showing() override { return open ? &ask : nullptr; }
            std::string_view typed() override { return value; }
            void type(std::string_view t) override { value = t; }
            void submit() override { ask.page = VaultPage::Saving; ask.why.clear(); }
            void cancel() override { open = false; }
        } flow;
        Window w(kSizes[0]);
        w.view.secrets = &flow;
        w.frames(3);
        w.paste("sk-secret-123");
        w.frame();
        CHECK(flow.ask.page == VaultPage::Write && w.popup("secret") != kPrLayoutNodeNone);
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.frame();
        CHECK(flow.ask.page == VaultPage::Saving && w.popup("secret") != kPrLayoutNodeNone);
        // Failure returns to Write with error reason; modal stays open.
        flow.ask.page = VaultPage::Write;
        flow.ask.why = "Could not save secret";
        w.frames(2);
        CHECK(w.popup("secret") != kPrLayoutNodeNone && w.holdsText("Could not save secret"));
        // Retry Enter -> Saving -> success closes dialog without follow-up confirmation and focuses prompt.
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.frame();
        CHECK(flow.ask.page == VaultPage::Saving);
        flow.open = false;
        w.frames(2);
        CHECK(w.view.secretShown == 0 && w.popup("secret") == kPrLayoutNodeNone);
        CHECK(w.view.prompt != kPrLayoutNodeNone && prUiFocus(w.ui) == w.view.prompt);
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
    for (const auto size : kSizes) {
        Window w(size, false);
        FailedBoard board;
        BrokenShell shell;
        for (const int steps : kScaleSteps) {
            w.view.askedTextSteps = steps;
            w.link.state.phase = sync::LinkPhase::Connected;
            w.link.changed = true;
            w.view.board = &board;
            showDashboard(w);
            w.frames(3);
            CHECK(w.centred("dashboard_failed"));

            w.view.board = nullptr;
            w.frames(3);
            CHECK(w.centred("dashboard_failed"));

            w.link.state.phase = sync::LinkPhase::Connecting;
            w.link.changed = true;
            w.frames(3);
            CHECK(w.centred("connecting"));

            w.view.terminals = &shell;
            w.model.add_terminal();
            w.frames(3);
            CHECK(w.centred("terminal_problem"));
        }
    }
}

// Every kind the window names (view.h kPopupKinds) is walked above: a popup added without a walk here fails. Plant: a
// new kind in kPopupKinds. ("no_tabs", the window with no tab at all, is the model's own state, not reachable here.)
void everyKindWalked() {
    const std::set<std::string> walked = {"disconnected", "refusal", "account_selector", "sign_in",
        "account_dialog", "account_modal", "secret", "server", "lock", "dashboard_failed", "connecting",
        "terminal_problem", "no_tabs", "help", "modal", "limit",
        "archived"};  // Command-L's list: walked in tests/window/test_session_menu.cpp archivedListLoads
    std::set<std::string> named;
    for (const char* kind : kPopupKinds) named.insert(kind);
    CHECK(walked == named);
}


// --- The golden outline (Glenn, 2026-12-03: "Please give the select and login pages the golden outline treatment") ---
//
// The help sheet's thick pulsing outline (view.cpp modalOutline: the caret's lamp, its pulse modal_pulse_slowdown times
// slower, held lit when idle animation is off) is on every select page and the login page too, through the same code:
// the /account modal ("account_modal"), the signed-out selector and the model and effort choices ("account_selector"),
// the signed-in accounts dialog, and the sign-in card ("sign_in"). Each is checked on the outline's own box: over the popup's card
// (or the face drawn on it), as big and with its corners, at the outermost edge any fill in the card reaches, in the lamp, and stacked so nothing inside the card can paint
// over it (Prax paints an outline with its box, so a box painted later covers it: the signed-in accounts dialog's
// title bar, a selector's face). Plants: draw the outline on the card's own decoration (the title bar and the face
// cover it); leave the sign-in card without one; give a page a lamp of its own; let it take the pointer.

struct Outlined {
    bool drawn = false;
    PrColor ink{};
    int level = -1;
};

// The stack level a node takes, if it is positioned with one.
std::optional<int32_t> level(const Window& w, PrLayoutNode node) {
    if (!(prLayoutNodeKind(w.tree, node) & PrLayoutNodeKindFlag_Box)) return std::nullopt;   // text: no style of its own
    const PrLayoutStyle record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, node));
    const auto box = prLayoutBoxStyleRecord(w.tree, record.groups[PrLayoutGroup_Box]);
    if (box.position == PrLayoutPosition_Static || !box.zIndexed) return std::nullopt;
    return prLayoutEffectStyleRecord(w.tree, record.groups[PrLayoutGroup_Effect]).zIndex;
}

// A box inside `node`, at any depth, but `except`, stacked at or above `top`: it could paint over the outline.
bool stackedOver(const Window& w, PrLayoutNode node, PrLayoutNode except, int32_t top) {
    for (PrLayoutNode c = prLayoutNodeFirstChild(w.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(w.tree, c)) {
        if (c == except) continue;
        const auto z = level(w, c);
        if (z && *z >= top) {
            const PrRect b = w.bounds(c);
            std::fprintf(stderr, "a box at level %d, (%g, %g)-(%g, %g), stacks over the outline\n", *z, b.left, b.top, b.right, b.bottom);
            return true;
        }
        if (stackedOver(w, c, except, top)) return true;
    }
    return false;
}

// A box in `node` (or `node`) that paints a fill outside `edge`: past the outline, where the card's face shows.
bool fillsPast(const Window& w, PrLayoutNode node, const PrRect& edge) {
    if (prLayoutNodeKind(w.tree, node) & PrLayoutNodeKindFlag_Box) {
        const PrLayoutStyle record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, node));
        const PrColor fill = prLayoutDecorationStyleRecord(w.tree, record.groups[PrLayoutGroup_Decoration]).background;
        const PrRect b = w.bounds(node);
        if (fill.a > 0 && b.right > b.left && (b.left < edge.left - 0.5f || b.top < edge.top - 0.5f ||
                b.right > edge.right + 0.5f || b.bottom > edge.bottom + 0.5f)) {
            std::fprintf(stderr, "a fill at (%g, %g)-(%g, %g) reaches past the outline (%g, %g)-(%g, %g)\n", b.left, b.top,
                b.right, b.bottom, edge.left, edge.top, edge.right, edge.bottom);
            return true;
        }
    }
    for (PrLayoutNode c = prLayoutNodeFirstChild(w.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(w.tree, c))
        if (fillsPast(w, c, edge)) return true;
    return false;
}

// The popup of `kind` is drawn with the modal outline: its own box over the card (or over the face drawn on it), as
// big as it and with its corners, in the lamp, never the pointer's target, stacked above everything in the card.
Outlined outlined(Window& w, const std::string& kind) {
    Outlined out;
    const PrLayoutNode card = w.popup(kind);
    const auto& drawn = w.view.modalOutlineDrawn;
    if (card == kPrLayoutNodeNone || drawn.node == kPrLayoutNodeNone || !prLayoutNodeIsValid(w.tree, drawn.node)) {
        std::fprintf(stderr, "%s: no popup (%d) or no outline drawn\n", kind.c_str(), card != kPrLayoutNodeNone);
        return out;
    }
    const PrLayoutNode over = prLayoutNodeParent(w.tree, drawn.node);
    const bool onCard = over == card || prLayoutNodeParent(w.tree, over) == card;
    const PrLayoutStyle record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, drawn.node));
    const auto d = prLayoutDecorationStyleRecord(w.tree, record.groups[PrLayoutGroup_Decoration]);
    const PrColor color = d.outlineColor;
    const PrColor ink = prColor16FromColor(drawn.ink);
    const bool lamp = d.outlineStyle == PrDrawBorderStyle_Solid && std::fabs(prLayoutUnitToPx(d.outlineWidth) - drawn.width) < 0.01f &&
        color.r == ink.r && color.g == ink.g && color.b == ink.b && color.a == ink.a;
    const PrLayoutStyle overRecord = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, over));
    const auto overDecoration = prLayoutDecorationStyleRecord(w.tree, overRecord.groups[PrLayoutGroup_Decoration]);
    bool corners = true;
    for (int i = 0; i < 8; ++i) corners = corners && d.radii[i].bits == overDecoration.radii[i].bits;
    const PrRect a = w.bounds(drawn.node), b = w.bounds(over);
    const bool covers = std::fabs(a.left - b.left) < 0.5f && std::fabs(a.top - b.top) < 0.5f && std::fabs(a.right - b.right) < 0.5f &&
        std::fabs(a.bottom - b.bottom) < 0.5f && a.right - a.left > 1;
    const bool through = prLayoutColorStyleRecord(w.tree, record.groups[PrLayoutGroup_Color]).pointerEvents == PrLayoutPointerEvents_None;
    const bool outermost = !fillsPast(w, card, a);
    const auto top = level(w, drawn.node);
    const bool above = top && !stackedOver(w, card, drawn.node, *top);
    if (!covers)
        std::fprintf(stderr, "%s: outline box (%g, %g)-(%g, %g), card (%g, %g)-(%g, %g)\n", kind.c_str(), a.left, a.top, a.right,
            a.bottom, b.left, b.top, b.right, b.bottom);
    if (!onCard || !lamp || !corners || !covers || !outermost || !through || !above)
        std::fprintf(stderr, "%s: on the card %d, the lamp %d, its corners %d, its size %d, at the face's edge %d, pointer "
            "through %d, on top %d\n", kind.c_str(), onCard, lamp, corners, covers, outermost, through, above);
    out.drawn = onCard && lamp && corners && covers && outermost && through && above;
    out.ink = drawn.ink;
    out.level = drawn.level;
    return out;
}

// Each page's window made once by `open`, then stepped across frame times `at`.
struct OutlinePage {
    std::string kind;
    std::unique_ptr<Window> window;
};

template <class Open>
OutlinePage makeOutlinePage(const std::string& kind, Open open) {
    auto w = std::make_unique<Window>(kSizes[0]);
    open(*w);
    w->frames(3);
    return {kind, std::move(w)};
}

Outlined sampleAt(OutlinePage& page, double at, bool reducedMotion = false) {
    page.window->preferences.reducedMotion = reducedMotion;
    page.window->time = at - kFrame;
    page.window->frame();
    return outlined(*page.window, page.kind);
}

void goldenOutlines() {
    const Look look;
    const auto& style = look.transcriptStyle;
    const PipPulse pulse{&style.scannerCurve, style.scannerSeconds * std::max(1.0f, style.modalPulseSlowdown),
        style.scannerPulseFloor, style.scannerMotion};
    const auto choice = [](const char* kind) {
        return [kind](Window& w) {
            w.catalog = R"({"default":"model-a","models":{"model-a":["low","high"],"model-b":["high"]}})";
            w.publish();
            w.frames(2);
            w.view.choiceKind = kind;
            w.view.choiceTab = w.model.tab(w.model.active()).id;
        };
    };
    OutlinePage pages[] = {
        makeOutlinePage("help", [](Window& w) { CHECK(openHelp(w.view)); }),
        makeOutlinePage("account_modal", [](Window& w) { CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Select)); }),
        makeOutlinePage("account_dialog", [](Window& w) { CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Account)); }),
        makeOutlinePage("account_selector", [](Window& w) { w.current = "a3"; w.publish(); }),
        makeOutlinePage("account_selector", choice("model")),
        makeOutlinePage("account_selector", choice("effort")),
        makeOutlinePage("secret", [](Window& w) { askOverSelector(w); w.secrets.on = true; }),
    };
    for (const double at : {1000.0, 1000.375, 1000.75, 1001.5}) {
        const auto expected = int(std::lround(pulse.opposite(at) * 255));
        Outlined sampled[7];
        for (int i = 0; i < 7; ++i) sampled[i] = sampleAt(pages[i], at);
        for (const auto& page : sampled) {
            CHECK(page.drawn);
            // The same lamp: the help sheet's colour and light, the slowed pulse at the frame's time.
            CHECK(page.level == expected);
            CHECK(page.ink.r == sampled[0].ink.r && page.ink.g == sampled[0].ink.g && page.ink.b == sampled[0].ink.b);
        }
    }
    // No idle animation (reduced motion: view.cpp idleAnimation): every page holds the lamp lit, at any time.
    for (const double at : {1000.0, 1000.375}) {
        for (const int idx : {0, 1, 2, 3, 6}) {
            const Outlined page = sampleAt(pages[idx], at, true);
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

// --- Rounded, never square (Glenn, 2026-12-04: "Always rounded rectangle dialog. not square.") ---
//
// Every popup card the window can build, walked: the card's corners are all round, the pulsing outline (when it is on
// this card) has the card's corners, and every box in the card that paints (a fill, a border or an outline: the title
// bar, the close box, a button and its selected fill, a field, a row) has every corner round, but the title bar, the
// card's first box, whose top corners are round and whose bottom meets the body. Plants: drop roundPopups from
// buildWindow, or the corners from dialogCard or modalOutline; the modal, the server, account and secret dialogs fail.

bool round(const PrLayoutDecorationStyle& d, int from = 0, int to = 8) {
    for (int i = from; i < to; ++i)
        if (lengthPx(d.radii[i]) <= 0) return false;
    return true;
}

PrLayoutDecorationStyle decorationOf(const Window& w, PrLayoutNode node) {
    return prLayoutDecorationStyleRecord(w.tree,
        prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, node)).groups[PrLayoutGroup_Decoration]);
}

int squareBoxes(const Window& w, PrLayoutNode card, PrLayoutNode node, const std::string& kind) {
    int square = 0;
    for (PrLayoutNode c = prLayoutNodeFirstChild(w.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(w.tree, c)) {
        if (!(prLayoutNodeKind(w.tree, c) & PrLayoutNodeKindFlag_Box)) continue;
        const auto d = decorationOf(w, c);
        bool paints = d.background.a > 0 || d.outlineStyle != PrDrawBorderStyle_None;
        for (int side = 0; side < PrRectSide_Count; ++side) paints = paints || d.borderStyle[side] != PrDrawBorderStyle_None;
        const bool bar = node == card && c == prLayoutNodeFirstChild(w.tree, card);
        if (paints && !(bar ? round(d, 0, 4) : round(d))) {
            const PrRect b = w.bounds(c);
            std::fprintf(stderr, "%s: a square box at (%g, %g)-(%g, %g)\n", kind.c_str(), b.left, b.top, b.right, b.bottom);
            ++square;
        }
        square += squareBoxes(w, card, c, kind);
    }
    return square;
}

bool roundedCard(Window& w, const std::string& kind) {
    const PrLayoutNode card = w.popup(kind);
    if (card == kPrLayoutNodeNone) {
        std::fprintf(stderr, "%s: no popup\n", kind.c_str());
        return false;
    }
    const auto d = decorationOf(w, card);
    bool ok = round(d);
    if (!ok) std::fprintf(stderr, "%s: the card is square\n", kind.c_str());
    const auto& outline = w.view.modalOutlineDrawn;
    if (outline.node != kPrLayoutNodeNone && prLayoutNodeIsValid(w.tree, outline.node) &&
            prLayoutNodeParent(w.tree, outline.node) == card) {
        const auto o = decorationOf(w, outline.node);
        bool same = round(o);
        for (int i = 0; i < 8; ++i) same = same && o.radii[i].bits == d.radii[i].bits;
        if (!same) std::fprintf(stderr, "%s: the outline's corners are not the card's\n", kind.c_str());
        ok = ok && same;
    }
    return squareBoxes(w, card, card, kind) == 0 && ok;
}

// The shipped modals are the question alone (Glenn, 2026-12-04: "no rounded yes/no buttons", "just the question.",
// "enter/esc are implicit.", "we are MINIMAL here"; 2026-12-05: "There is not any YES or NO buttons."): every modal
// window.star declares has no line, the policy reader takes no buttons, and the card it draws holds its title alone.
// Plant: give the logout modal its lines.
void shippedModalsAreTheQuestion() {
    Window w(kSizes[0]);
    const auto& modals = w.view.windowApp.surface.modals;
    CHECK(modals.count("archive_session") == 1 && modals.count("logout") == 1);
    for (const auto& [id, spec] : modals) {
        // The questions (the confirms; the window's own dialogs, server, secret and vault, are no question).
        if (spec.action != "archive_session" && spec.action != "logout") continue;
        if (!spec.lines.empty()) std::fprintf(stderr, "%s: %zu line(s)\n", id.c_str(), spec.lines.size());
        CHECK(spec.lines.empty() && !spec.field);
    }
    CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Logout));
    w.frames(4);
    CHECK(w.holds(w.popup("modal"), "Log out of person@home.test?"));
}

void roundedEverywhere() {
    Window w(kSizes[0]);
    const auto checkOn = [&](const std::string& kind, auto open, auto close) {
        open();
        w.frames(3);
        CHECK(roundedCard(w, kind));
        close();
        w.frames(2);
    };
    const auto esc = [&] { w.key(PrAppKey_Escape, PrAppKeyCode_Escape); };
    checkOn("modal", [&] { CHECK(openModalCard(w.view, "archive_session", kRowan)); }, esc);
    checkOn("modal", [&] { CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Logout)); }, esc);
    checkOn("account_dialog", [&] { CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Account)); }, esc);
    checkOn("account_modal", [&] { CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Select)); }, esc);
    checkOn("limit", [&] { w.limit = true; w.publish(); }, [&] { w.limit = false; w.publish(); });
    checkOn("server", [&] { w.server.on = true; }, [&] { w.server.on = false; });
    checkOn("secret", [&] { w.secrets.on = true; }, [&] { w.secrets.on = false; });
    checkOn("secret", [&] {
        w.secrets.ask.page = VaultPage::Names;
        w.secrets.ask.names = {"one", "two"};
        w.secrets.on = true;
    }, [&] {
        w.secrets.on = false;
        w.secrets.ask.page = VaultPage::None;
        w.secrets.ask.names.clear();
    });
    checkOn("help", [&] { CHECK(openHelp(w.view)); }, esc);
    checkOn("lock", [&] { w.view.lockScreen = View::LockScreen{"Locked", "Press Enter to unlock."}; },
            [&] { w.view.lockScreen.reset(); });
    checkOn("disconnected", [&] {
        w.link.state.phase = sync::LinkPhase::Connecting;
        w.link.changed = true;
        w.frame();
        w.time += 1.2;
    }, [&] {
        w.link.state.phase = sync::LinkPhase::Connected;
        w.link.changed = true;
    });
    w.current = "a3";
    w.publish();
    w.frames(3);
    CHECK(roundedCard(w, "account_selector"));
}

int promptCaretNodeCount(const Window& w) {
    if (w.view.promptBox == kPrLayoutNodeNone || !prLayoutNodeIsValid(w.tree, w.view.promptBox)) return 0;
    int count = 0;
    for (PrLayoutNode n = prLayoutNodeFirstChild(w.tree, w.view.promptBox); n != kPrLayoutNodeNone;
         n = prLayoutNodeNextSibling(w.tree, n)) {
        const auto record = prLayoutStyleRecord(w.tree, prLayoutNodeStyle(w.tree, n));
        if (prLayoutBoxStyleRecord(w.tree, record.groups[PrLayoutGroup_Box]).position != PrLayoutPosition_Absolute)
            continue;
        if (record.groups[PrLayoutGroup_Decoration] == 0) continue;
        const auto dec = prLayoutDecorationStyleRecord(w.tree, record.groups[PrLayoutGroup_Decoration]);
        if (dec.background.a > 0) ++count;
    }
    return count;
}

void walkPromptTextLeaves(PrLayoutTree* tree, PrLayoutNode node, const std::function<void(PrLayoutNode)>& fn) {
    if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, node)) return;
    if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
        fn(node);
        return;
    }
    for (PrLayoutNode c = prLayoutNodeFirstChild(tree, node); c != kPrLayoutNodeNone;
         c = prLayoutNodeNextSibling(tree, c))
        walkPromptTextLeaves(tree, c, fn);
}

int promptSelectionHighlightCount(const Window& w) {
    if (w.view.prompt == kPrLayoutNodeNone || !prLayoutNodeIsValid(w.tree, w.view.prompt)) return 0;
    int count = 0;
    walkPromptTextLeaves(w.tree, w.view.prompt, [&](PrLayoutNode leaf) {
        const uint32_t n = prLayoutNodeHighlights(w.tree, leaf, nullptr, 0);
        std::vector<PrLayoutHighlight> hs(n);
        if (n) prLayoutNodeHighlights(w.tree, leaf, hs.data(), n);
        for (const auto& h : hs)
            if (h.background.a > 0) ++count;
    });
    return count;
}

void countPromptOverlayQuadsInList(const PrDrawList* list, PrDAffine2 xform, PrRect promptTargetPx, int& count) {
    if (!list) return;
    const uint32_t n = prDrawListCommandCount(list);
    const PrDrawCommand* cmds = prDrawListCommands(list);
    std::vector<PrDAffine2> stack;
    PrDAffine2 cur = xform;
    auto compose = [](PrDAffine2 u, PrDAffine2 v) {
        return PrDAffine2{
            u.a * v.a + u.c * v.b,
            u.b * v.a + u.d * v.b,
            u.a * v.c + u.c * v.d,
            u.b * v.c + u.d * v.d,
            u.a * v.e + u.c * v.f + u.e,
            u.b * v.e + u.d * v.f + u.f,
        };
    };
    auto checkBox = [&](PrRect r) {
        const double mx = (r.left + r.right) * 0.5;
        const double my = (r.top + r.bottom) * 0.5;
        const double cx = cur.a * mx + cur.c * my + cur.e;
        const double cy = cur.b * mx + cur.d * my + cur.f;
        const double w = std::fabs(cur.a * (r.right - r.left));
        const double h = std::fabs(cur.d * (r.bottom - r.top));
        // Strictly inside prompt area and smaller than the outer prompt box itself.
        if (w > 0.5 && h > 0.5 && w < (promptTargetPx.right - promptTargetPx.left) * 0.98 &&
                cx >= promptTargetPx.left && cx <= promptTargetPx.right &&
                cy >= promptTargetPx.top && cy <= promptTargetPx.bottom) {
            ++count;
        }
    };
    for (uint32_t i = 0; i < n; ++i) {
        const PrDrawCommand& c = cmds[i];
        switch (c.kind) {
            case PrDrawCommandKind_PushTransformAffine2:
                stack.push_back(cur);
                cur = compose(cur, c.affine);
                break;
            case PrDrawCommandKind_PopTransform:
                if (!stack.empty()) { cur = stack.back(); stack.pop_back(); }
                break;
            case PrDrawCommandKind_Embed: {
                PrDAffine2 sub = compose(cur, PrDAffine2{1, 0, 0, 1, c.embed.offset.x, c.embed.offset.y});
                countPromptOverlayQuadsInList(c.embed.list, sub, promptTargetPx, count);
                break;
            }
            case PrDrawCommandKind_Rect:
                if (c.color.a > 0 || c.brush != nullptr) checkBox(c.rect);
                break;
            case PrDrawCommandKind_CornerRect:
                if (c.cornerRect && (c.color.a > 0 || c.brush != nullptr)) checkBox(c.cornerRect->rect);
                break;
            case PrDrawCommandKind_DropShadow:
                if (c.shadow && (c.color.a > 0 || c.brush != nullptr)) checkBox(c.shadow->shape.rect);
                break;
            default:
                break;
        }
    }
}

int promptPaintedOverlayQuadCount(const Window& w) {
    if (w.view.prompt == kPrLayoutNodeNone || !prLayoutNodeIsValid(w.tree, w.view.prompt)) return 0;
    const PrRect b = w.bounds(w.view.prompt);
    const float ratio = std::max(1.0f, prUiDisplay(w.ui).pixelRatio);
    const PrRect targetPx{b.left * ratio - 2.0f, b.top * ratio - 2.0f, b.right * ratio + 2.0f, b.bottom * ratio + 2.0f};
    PrDrawList* list = prDrawListCreate();
    prLayoutCompositorPlay(prUiCompositor(w.ui), 0, list);
    int count = 0;
    countPromptOverlayQuadsInList(list, PrDAffine2{1, 0, 0, 1, 0, 0}, targetPx, count);
    prDrawListRelease(list);
    return count;
}

void publishTwoSessions(Window& w) {
    auto r1 = std::make_shared<sync::SessionView>();
    r1->id = kRowan;
    r1->info = {"rowan", "claude", w.current, "", ""};
    auto e1 = std::make_shared<sync::SessionEntry>();
    e1->kind = EntryKind::Person;
    e1->text = "first session";
    r1->entries.push_back(e1);

    auto r2 = std::make_shared<sync::SessionView>();
    r2->id = kRowan + 1;
    r2->info = {"rowan", "claude", w.current, "", ""};
    auto e2 = std::make_shared<sync::SessionEntry>();
    e2->kind = EntryKind::Person;
    e2->text = "second session";
    r2->entries.push_back(e2);

    w.link.state.phase = sync::LinkPhase::Connected;
    w.link.state.heardMsAgo = 0;
    w.link.state.sessions = sync::Sessions({r1, r2});
    w.link.state.sessions.setAIs({{"rowan", {{"a1", "Home", false, "person@home.test"},
                                             {"a2", "Work", false, "work@example.test"}}}});
    w.link.state.sessions.setNextAction(w.link.sent.size() + 1);
    w.link.changed = true;
    w.frames(3);
}

void clickAt(Window& w, PrVec2 p, int clicks = 1) {
    PrAppEvent down{};
    down.kind = PrAppEventKind_PointerDown;
    down.pointer.position = p;
    down.pointer.button = 0;
    down.pointer.clicks = clicks;
    w.push(down);
    PrAppEvent up = down;
    up.kind = PrAppEventKind_PointerUp;
    w.push(up);
}

// While a menu or modal popup is open on a tab, zero selection highlight and zero cursor/caret are drawn in the
// prompt window; dismissing the menu/popup restores focus, caret and prior selection without losing draft state.
void menuAndPopupSuppressPromptCaretAndSelection() {
    Window w(kSizes[0], false);
    publishTwoSessions(w);
    const auto active = w.model.active();
    CHECK(w.model.tab(active).kind == TabKind::AI);

    // 1. Tab session menu with active plain-text selection: dismissed via Escape and via click outside.
    w.typeText("hello world");
    w.frame();
    prUiTextEditSetSelection(w.ui, w.view.prompt, PrUiTextSelection{6, 11});
    w.frames(2);
    CHECK(prUiFocus(w.ui) == w.view.prompt);
    CHECK(promptSelectionHighlightCount(w) > 0);
    CHECK(promptPaintedOverlayQuadCount(w) > 0);

    const PrRect tabRect = w.bounds(w.view.tabNodes[active]);
    const PrVec2 tabCenter{(tabRect.left + tabRect.right) * 0.5f, (tabRect.top + tabRect.bottom) * 0.5f};
    clickAt(w, tabCenter);
    w.frame();
    CHECK(w.view.sessionMenu.gesture.open() && w.view.sessionMenu.node != kPrLayoutNodeNone);
    CHECK(promptCaretNodeCount(w) == 0);
    CHECK(prLayoutTreeCarets(w.tree, nullptr, 0) == 0);
    CHECK(promptSelectionHighlightCount(w) == 0);
    CHECK(promptPaintedOverlayQuadCount(w) == 0);

    // Escape dismisses session menu and restores focus + prior selection immediately.
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frame();
    CHECK(!w.view.sessionMenu.gesture.open() && w.view.sessionMenu.node == kPrLayoutNodeNone);
    CHECK(prUiFocus(w.ui) == w.view.prompt);
    CHECK(w.model.tab(active).draft == "hello world");
    const auto selAfterEsc = prUiTextEditSelection(w.ui, w.view.prompt);
    CHECK(selAfterEsc.anchor == 6 && selAfterEsc.caret == 11);
    CHECK(promptSelectionHighlightCount(w) > 0);
    CHECK(promptPaintedOverlayQuadCount(w) > 0);

    // Re-open and dismiss by clicking outside the menu.
    clickAt(w, tabCenter);
    w.frame();
    CHECK(w.view.sessionMenu.gesture.open());
    CHECK(promptCaretNodeCount(w) == 0 && prLayoutTreeCarets(w.tree, nullptr, 0) == 0);
    CHECK(promptSelectionHighlightCount(w) == 0 && promptPaintedOverlayQuadCount(w) == 0);

    clickAt(w, PrVec2{w.extent.x * 0.5f, w.extent.y * 0.5f});
    w.frame();
    CHECK(!w.view.sessionMenu.gesture.open());
    CHECK(prUiFocus(w.ui) == w.view.prompt);
    CHECK(w.model.tab(active).draft == "hello world");
    const auto selAfterClick = prUiTextEditSelection(w.ui, w.view.prompt);
    CHECK(selAfterClick.anchor == 6 && selAfterClick.caret == 11);
    CHECK(promptSelectionHighlightCount(w) > 0 && promptPaintedOverlayQuadCount(w) > 0);

    // 2. Tab session menu with collapsed caret, and with Markdown styled buffer + active selection.
    prUiTextEditSetSelection(w.ui, w.view.prompt, PrUiTextSelection{0, 11});
    w.typeText("hello *world* again");
    w.frame();
    prUiTextEditSetSelection(w.ui, w.view.prompt, PrUiTextSelection{5, 5});
    w.frames(2);
    CHECK(promptCaretNodeCount(w) == 1 && promptPaintedOverlayQuadCount(w) > 0);

    CHECK(commandSessionMenu(w.view, w.tree, 1));
    w.frame();
    CHECK(w.view.sessionMenu.gesture.open());
    CHECK(promptCaretNodeCount(w) == 0);
    CHECK(prLayoutTreeCarets(w.tree, nullptr, 0) == 0);
    CHECK(promptSelectionHighlightCount(w) == 0);
    CHECK(promptPaintedOverlayQuadCount(w) == 0);

    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frame();
    CHECK(!w.view.sessionMenu.gesture.open());
    const auto caretBack = prUiTextEditSelection(w.ui, w.view.prompt);
    CHECK(caretBack.anchor == 5 && caretBack.caret == 5);
    CHECK(promptCaretNodeCount(w) == 1 && promptPaintedOverlayQuadCount(w) > 0);

    // Select "*world*" (6..13) in Markdown prompt -> open session menu -> zero selection highlight -> Escape restores.
    prUiTextEditSetSelection(w.ui, w.view.prompt, PrUiTextSelection{6, 13});
    w.frames(2);
    CHECK(promptSelectionHighlightCount(w) > 0 && promptPaintedOverlayQuadCount(w) > 0);

    CHECK(commandSessionMenu(w.view, w.tree, 1));
    w.frame();
    CHECK(w.view.sessionMenu.gesture.open());
    CHECK(promptCaretNodeCount(w) == 0 && prLayoutTreeCarets(w.tree, nullptr, 0) == 0);
    CHECK(promptSelectionHighlightCount(w) == 0 && promptPaintedOverlayQuadCount(w) == 0);

    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frame();
    const auto mdSel = prUiTextEditSelection(w.ui, w.view.prompt);
    CHECK(mdSel.anchor == 6 && mdSel.caret == 13);
    CHECK(promptSelectionHighlightCount(w) > 0 && promptPaintedOverlayQuadCount(w) > 0);

    // 3. Modal card, touch tab account menu, and compact phone menu preserve selection and hide caret/selection.
    prUiTextEditSetSelection(w.ui, w.view.prompt, PrUiTextSelection{0, 6});
    w.frames(2);
    CHECK(promptSelectionHighlightCount(w) > 0 && promptPaintedOverlayQuadCount(w) > 0);

    // Modal card (archive_session) over tab: hides selection & caret, Escape restores focus and {0, 6} selection.
    CHECK(openModalCard(w.view, "archive_session", kRowan));
    w.frames(2);
    CHECK(w.popup("modal") != kPrLayoutNodeNone);
    CHECK(promptCaretNodeCount(w) == 0 && prLayoutTreeCarets(w.tree, nullptr, 0) == 0);
    CHECK(promptSelectionHighlightCount(w) == 0 && promptPaintedOverlayQuadCount(w) == 0);

    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.frames(2);
    CHECK(w.popup("modal") == kPrLayoutNodeNone);
    CHECK(prUiFocus(w.ui) == w.view.prompt);
    const auto afterModal = prUiTextEditSelection(w.ui, w.view.prompt);
    CHECK(afterModal.anchor == 0 && afterModal.caret == 6);
    CHECK(promptSelectionHighlightCount(w) > 0 && promptPaintedOverlayQuadCount(w) > 0);

    // Touch tab account menu (double-tap hold on active AI tab).
    w.view.touchScreen = true;
    w.frame();
    const PrRect anchorRect = w.bounds(w.view.menuAnchor);
    const PrVec2 anchorCenter{(anchorRect.left + anchorRect.right) * 0.5f, (anchorRect.top + anchorRect.bottom) * 0.5f};
    PrAppEvent down2{};
    down2.kind = PrAppEventKind_PointerDown;
    down2.pointer.position = anchorCenter;
    down2.pointer.button = 0;
    down2.pointer.clicks = 2;
    w.push(down2);
    w.frame();
    CHECK(w.view.accounts.gesture.open() && w.view.accounts.node != kPrLayoutNodeNone);
    CHECK(promptCaretNodeCount(w) == 0 && prLayoutTreeCarets(w.tree, nullptr, 0) == 0);
    CHECK(promptSelectionHighlightCount(w) == 0 && promptPaintedOverlayQuadCount(w) == 0);

    PrAppEvent up2 = down2;
    up2.kind = PrAppEventKind_PointerUp;
    w.push(up2);
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    w.view.touchScreen = false;
    w.frames(2);
    CHECK(!w.view.accounts.gesture.open());
    const auto afterTouchMenu = prUiTextEditSelection(w.ui, w.view.prompt);
    CHECK(afterTouchMenu.anchor == 0 && afterTouchMenu.caret == 6);
    CHECK(promptSelectionHighlightCount(w) > 0 && promptPaintedOverlayQuadCount(w) > 0);

    // Compact phone menu (menuShown): zero prompt caret or selection while menuShown is active.
    w.view.idiom = "phone";
    w.view.phoneMenu = true;
    w.view.menuShown = false;
    w.frames(2);
    CHECK(w.view.menuShown);
    CHECK(promptCaretNodeCount(w) == 0 && prLayoutTreeCarets(w.tree, nullptr, 0) == 0);
    CHECK(promptSelectionHighlightCount(w) == 0 && promptPaintedOverlayQuadCount(w) == 0);
}

// --- No toolkit dialogs (Glenn, 2026-12-05, of the Load dialog, a Prax dialog with a title bar and a close box: "Are
// there any other dialogs that look like the yuck load dialog. I want these to stop being created. They are gross.",
// "They do not match the style of nexus.") ---
//
// Every dialog stands where the one modal builder (view.cpp modalLayer) puts its card, as the policy's modal does (the
// same number of boxes up to Prax's overlay: a titled dialog's card sits deeper, under its title bar's frame), and a
// rounded modal holds its declared words and field alone: no title bar's word ("Server"), no button's ("Hold to
// reveal"). A list is the selection dialog: its rows are the selector's. Plants: draw the server dialog or a vault page
// with dialogCard again; the reference depth is the archive modal's.

int depthToOverlay(const Window& w, PrLayoutNode card) {
    int depth = 0;
    for (PrLayoutNode n = card; n != kPrLayoutNodeNone; n = prLayoutNodeParent(w.tree, n)) ++depth;
    return depth;
}

std::vector<std::string> textsIn(const Window& w, PrLayoutNode node) {
    std::vector<std::string> out;
    const std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
        if (prLayoutNodeKind(w.tree, n) == PrLayoutNodeKind_Text) {
            const auto t = prLayoutNodeText(w.tree, n);
            // A field's own empty text (a space) is the field's, not words on the card.
            const std::string_view text(t.data, t.size);
            if (text.find_first_not_of(" ") != std::string_view::npos) out.emplace_back(text);
        }
        for (PrLayoutNode c = prLayoutNodeFirstChild(w.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(w.tree, c))
            walk(c);
    };
    walk(node);
    return out;
}

constexpr std::uint64_t kVault = std::uint64_t{1} << 62;

void openVaultPage(Window& w, VaultPage page, std::string what, std::string why, std::vector<std::string> names = {}) {
    w.secrets.ask = SecretAsk{kVault | 1, "a1", std::move(what), "", std::move(why), page, std::move(names)};
    w.secrets.on = true;
}

void noToolkitDialogs() {
    int reference = 0;
    {
        Window w(kSizes[0]);
        CHECK(openModalCard(w.view, "archive_session", kRowan));
        w.frames(4);
        reference = depthToOverlay(w, w.popup("modal"));
        CHECK(reference > 0);
    }
    struct Case {
        const char* name;
        const char* kind;
        std::function<void(Window&)> open;
        std::vector<std::string> words;     // a rounded modal's texts, all of them; empty: a selection dialog
        std::size_t rows;                   // a selection dialog's rows
    };
    const Look look;
    const Case cases[] = {
        {"server", "server", [](Window& w) { w.server.text.clear(); w.server.on = true; },
         {look.words.server_description, look.words.server_placeholder}, 0},
        {"vault entry", "secret", [](Window& w) { openVaultPage(w, VaultPage::Read, "GH_GATE_TOKEN", ""); },
         {"a1: GH_GATE_TOKEN", "\u2022\u2022\u2022\u2022\u2022\u2022\u2022\u2022"}, 0},
        {"vault wait", "secret", [](Window& w) { openVaultPage(w, VaultPage::Waiting, "GH_GATE_TOKEN", ""); },
         {"a1: GH_GATE_TOKEN"}, 0},
        {"vault message", "secret", [](Window& w) { openVaultPage(w, VaultPage::Message, "GH_GATE_TOKEN", "It failed."); },
         {"a1: GH_GATE_TOKEN", "It failed."}, 0},
        {"vault empty", "secret", [](Window& w) { openVaultPage(w, VaultPage::Names, "Vault", "No secrets yet."); },
         {"a1: Vault", "No secrets yet."}, 0},
        {"vault names", "secret", [](Window& w) { openVaultPage(w, VaultPage::Names, "Vault", "", {"one", "two"}); }, {}, 2},
        {"signed-in accounts", "account_dialog",
         [](Window& w) { CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Account)); }, {}, 3},
        {"/account", "account_modal",
         [](Window& w) { CHECK(openAccountDialog(w.view, AccountMenuView::Dialog::Select)); }, {}, 3},
        {"secret", "secret", [](Window& w) { w.secrets.on = true; }, {}, 0},
        {"limit offer", "limit", [](Window& w) { w.limit = true; w.publish(); }, {}, 2},
    };
    for (const auto& c : cases) {
        Window w(kSizes[0]);
        c.open(w);
        w.frames(4);
        const PrLayoutNode card = w.popup(c.kind);
        CHECK(card != kPrLayoutNodeNone);
        if (card == kPrLayoutNodeNone) continue;
        const int depth = depthToOverlay(w, card);
        if (depth != reference) std::fprintf(stderr, "%s: the card is %d boxes deep, the modal's %d\n", c.name, depth, reference);
        CHECK(depth == reference);
        if (!c.words.empty()) {
            const auto texts = textsIn(w, card);
            for (const auto& t : texts)
                if (std::find(c.words.begin(), c.words.end(), t) == c.words.end())
                    std::fprintf(stderr, "%s: \"%s\" is on the card\n", c.name, t.c_str());
            CHECK(texts == c.words);
        } else if (c.rows) {
            if (w.view.accountRows.size() != c.rows)
                std::fprintf(stderr, "%s: %zu selector rows, not %zu\n", c.name, w.view.accountRows.size(), c.rows);
            CHECK(w.view.accountRows.size() == c.rows && w.view.accountMenu == card);
        }
    }
}

// The vault's list of names is the selection dialog: Down and Up step the lit name, wrapping, and Enter opens the lit
// one (its entry is asked for: openVault "show"), with the accept cue. Plant: drop the wrap.
void vaultNamesKeys() {
    Window w(kSizes[0]);
    openVaultPage(w, VaultPage::Names, "Vault", "", {"one", "two", "three"});
    w.frames(4);
    CHECK(w.view.vaultSelection == 0);
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    w.frames(2);
    CHECK(w.view.vaultSelection == 1);
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    w.frames(2);
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    w.frames(2);
    CHECK(w.view.vaultSelection == 2);                  // wraps from the first to the last
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    w.frames(2);
    CHECK(w.view.vaultSelection == 0);                  // and from the last to the first
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    w.frames(2);
    CHECK(w.secrets.opened.empty());
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
    CHECK((w.secrets.opened == std::vector<std::string>{"show:two"}));
}

// A stored entry shows masked; a press held on the masked value shows it, and it is masked again when the press lifts
// (docs/secrets.md: reveal by holding). Nothing else on the card reveals it, and Enter does nothing. Plant: show the
// value unheld; or reveal on a button of its own again (a press on the dots then shows nothing).
void vaultEntryRevealsWhileHeld() {
    Window w(kSizes[0]);
    openVaultPage(w, VaultPage::Read, "GH_GATE_TOKEN", "");
    w.secrets.text = "ghp_madeup";
    w.frames(4);
    const PrLayoutNode card = w.popup("secret");
    CHECK(card != kPrLayoutNodeNone);
    PrLayoutNode dots = kPrLayoutNodeNone;
    const std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
        if (prLayoutNodeKind(w.tree, n) == PrLayoutNodeKind_Text) {
            const auto t = prLayoutNodeText(w.tree, n);
            if (std::string_view(t.data, t.size).starts_with("\u2022")) dots = n;
        }
        for (PrLayoutNode c = prLayoutNodeFirstChild(w.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(w.tree, c))
            walk(c);
    };
    if (card != kPrLayoutNodeNone) walk(card);
    CHECK(dots != kPrLayoutNodeNone);
    CHECK(!w.holds(card, "ghp_madeup"));
    if (dots == kPrLayoutNodeNone) return;
    const PrRect b = w.bounds(dots);
    PrAppEvent e{};
    e.pointer.position = PrVec2{(b.left + b.right) / 2, (b.top + b.bottom) / 2};
    e.pointer.primary = true;
    e.pointer.clicks = 1;
    e.pointer.type = PrAppPointerType_Mouse;
    e.kind = PrAppEventKind_PointerMove;
    w.push(e);
    w.frame();
    e.kind = PrAppEventKind_PointerDown;
    w.push(e);
    w.frames(2);
    CHECK(w.holds(w.popup("secret"), "ghp_madeup"));
    e.kind = PrAppEventKind_PointerUp;
    w.push(e);
    w.frames(2);
    CHECK(w.popup("secret") != kPrLayoutNodeNone && !w.holds(w.popup("secret"), "ghp_madeup"));
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    w.frames(2);
    CHECK(w.secrets.on && w.secrets.given.empty() && w.secrets.cancels == 0);
}

// The server dialog: what is typed goes to the choice, Enter gives it (with its reason under the field when it was not
// taken), Escape keeps the server there was. Plant: drop answer.typed from serverDialog.
void serverDialogKeys() {
    {
        Window w(kSizes[0]);
        w.server.text.clear();
        w.server.on = true;
        w.frames(4);
        w.typeText("me@studio");
        w.frames(2);
        CHECK(w.server.text == "me@studio");
        w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
        w.frames(2);
        CHECK(w.server.submits == 1 && w.server.cancels == 0);
    }
    {
        Window w(kSizes[0]);
        w.server.on = true;
        w.server.why = "No such host.";
        w.frames(4);
        CHECK(w.holds(w.popup("server"), "No such host."));
        w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        w.frames(2);
        CHECK(w.server.cancels == 1 && w.server.submits == 0 && w.popup("server") == kPrLayoutNodeNone);
    }
}

#ifdef NEXUS_POPUPS_SHOT
// `nexus_popups_shot DIR`: every dialog the window draws, each opened over an AI's tab at 1376x1032 and drawn at 2x as
// the window draws it (offscreen.h), one PNG each in DIR, to look at. A program of its own, run by hand and by no test.
int dialogsShot(const std::string& dir) {
    struct Shot {
        const char* name;
        std::function<void(Window&)> open;
    };
    const Shot shots[] = {
        {"account-signed-in", [](Window& w) { openAccountDialog(w.view, AccountMenuView::Dialog::Account); }},
        {"account-select", [](Window& w) { openAccountDialog(w.view, AccountMenuView::Dialog::Select); }},
        {"logout", [](Window& w) { openAccountDialog(w.view, AccountMenuView::Dialog::Logout); }},
        {"archive-session", [](Window& w) { openModalCard(w.view, "archive_session", kRowan); }},
        {"secret-ask", [](Window& w) { w.secrets.on = true; }},
        {"vault-names", [](Window& w) {
            w.secrets.ask = SecretAsk{(std::uint64_t{1} << 62) | 1, "a1", "Vault", "", "", VaultPage::Names,
                                      {"GH_GATE_TOKEN", "OPENAI_KEY", "STRIPE_TEST"}};
            w.secrets.on = true;
        }},
        {"vault-empty", [](Window& w) {
            w.secrets.ask = SecretAsk{(std::uint64_t{1} << 62) | 2, "a1", "Vault", "", "No secrets yet.",
                                      VaultPage::Names, {}};
            w.secrets.on = true;
        }},
        {"vault-read", [](Window& w) {
            w.secrets.ask = SecretAsk{(std::uint64_t{1} << 62) | 3, "a1", "GH_GATE_TOKEN", "", "", VaultPage::Read, {}};
            w.secrets.text = "ghp_madeup";
            w.secrets.on = true;
        }},
        {"vault-waiting", [](Window& w) {
            w.secrets.ask = SecretAsk{(std::uint64_t{1} << 62) | 4, "a1", "GH_GATE_TOKEN", "", "", VaultPage::Waiting, {}};
            w.secrets.on = true;
        }},
        {"vault-message", [](Window& w) {
            w.secrets.ask = SecretAsk{(std::uint64_t{1} << 62) | 5, "a1", "GH_GATE_TOKEN", "",
                                      "The vault could not be read.", VaultPage::Message, {}};
            w.secrets.on = true;
        }},
        {"server", [](Window& w) { w.server.text.clear(); w.server.on = true; }},
        {"server-typed", [](Window& w) { w.server.on = true; }},
        {"limit-offer", [](Window& w) { w.limit = true; w.publish(); for (int i = 0; i < 3; ++i) w.frame(); w.view.limitShown = false; }},
    };
    int failed = 0;
    for (const auto& shot : shots) {
        Window w(kSizes[0]);
        OffscreenFrame frame(w.view, w.fonts, w.extent, 2, false);
        shot.open(w);
        for (int i = 0; i < 6; ++i) frame.frame();
        const std::string path = dir + "/" + shot.name + ".png";
        if (!frame.write(path.c_str(), false)) ++failed;
        else std::printf("%s\n", path.c_str());
    }
    return failed ? 1 : 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
#ifdef NEXUS_POPUPS_SHOT
    if (argc == 2) return dialogsShot(argv[1]);
    std::fprintf(stderr, "usage: nexus_popups_shot DIR\n");
    return 2;
#else
    (void)argc;
    (void)argv;
#endif
    disconnected();
    refusal();
    signIn();
    dialogs();
    serverDialogSaysWhatToType();
    askHidesTheSelector();
    askCardLook();
    askTakesAllInput();
    askPasteGivesAtOnce();
    lock();
    help();
    lines();
    everyKindWalked();
    goldenOutlines();
    loginOutline();
    roundedEverywhere();
    shippedModalsAreTheQuestion();
    menuAndPopupSuppressPromptCaretAndSelection();
    noToolkitDialogs();
    vaultNamesKeys();
    vaultEntryRevealsWhileHeld();
    serverDialogKeys();
    if (failures) {
        std::fprintf(stderr, "popup tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("popup tests: all passed\n");
    return 0;
}
