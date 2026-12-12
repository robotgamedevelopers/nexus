// Unit tests of the help sheet (/help; src/help_sheet.h, drawn by src/view.cpp Builder::helpSheet, its input taken by
// FrameHost::event through helpInput; Glenn, 2026-12-01: "I suggest a full screen popup over the whole page, with cancel
// on ESC to leave it. And separate out a nice display of the slash commands and the keyboard commands, grouped nicely
// by function if possible."). The window's real frame code over a kit with no window, the server's state through a
// fake link:
//
//   - /help opens it, Escape alone closes it, and no key opens it (Command-? was the help key until 2026-12-05).
//   - It is modal: no key, text, paste, click or scroll reaches the prompt, the transcript, the strip or the dashboard.
//   - It opens, holds and closes with no blank or partial frame: the first frame after the key has the whole sheet (or
//     the whole page again), and every frame it holds is the same.
//   - It scrolls by line, page and end on the keys, and by the scroll's pixels, within its range.
//   - A resize lays it out again the very frame it lands, with no blank frame and no row clipped.
//   - planHelp: the columns follow the width, and the breakpoints follow the policy's layout numbers.
//   - Every key the window binds, in every state below, is on the sheet, and every row is in a group.
//   - A rebound key shows as rebound, and a group changed in the person's layer shows, with no rebuild.
//
// Each test names the plant that turns it red. No clock (the frames' time is made up), no process, no socket, no
// network.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "pr/font.h"
#include "pr/font_set.h"
#include "pr/raw_string.h"
#include "pr/kit.h"
#include "pr/kit_panel.h"
#include "pr/layout_query.h"
#include "pr/locale_common.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/text.h"
#include "pr/text_font.h"
#include "pr/ui.h"

#include "frame_host.h"
#include "ui_compositor.h"
#include "help_sheet.h"
#include "model.h"
#include "policy/application.h"
#include "policy/host.h"
#include "style.h"
#include "test_link_port.h"
#include "view.h"
#include "window_app.h"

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
constexpr PrAppModifierFlags kCommandShift = PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift);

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

// One text the sheet draws, where it is drawn.
struct Drawn {
    std::string text;
    PrRect frame{};
    bool operator==(const Drawn& o) const {
        return text == o.text && std::memcmp(&frame, &o.frame, sizeof frame) == 0;
    }
};

// What a frame shows of the sheet: its layer's frame, its scroll, and every text in it where it is drawn.
struct Shot {
    bool shows = false;
    PrRect layer{};
    float scroll = 0;
    std::vector<Drawn> texts;
    bool operator==(const Shot& o) const {
        return shows == o.shows && std::memcmp(&layer, &o.layer, sizeof layer) == 0 && scroll == o.scroll &&
               texts == o.texts;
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
    int hides = 0;
    double time = 1000;
    PrVec2 extent{1728, 1117};

    explicit Window(PrVec2 size = {1728, 1117}, std::shared_ptr<policy::Host> application = nullptr) : extent(size) {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
        PrLayoutTreeDesc desc{.shaper = shaper, .targetPixelRatio = 2};
        tree = prLayoutTreeCreate(&desc);
        ui = createUi(tree);
        PrKitTheme theme = windowTheme(fonts, false);
        kit = prKitCreate(ui, &theme);
        if (application) view.application = std::move(application);
        view.model = &model;
        view.look = &look;
        view.extent = extent;
        view.terminals = &terminals;
        view.board = &board;
        view.hide = [this] { ++hides; };
        // The banner's picture loads at once, inside the round that wants it (the app loads it off the frame thread).
        view.pictureLoads.runner = [](std::function<void()> job) { job(); };
        host.model = &model;
        host.view = &view;
        host.ui = ui;
        host.connect(&link, "server.test");
        publish();
        for (int i = 0; i < 3; ++i) frame();
        model.select_tab(tabOf(TabKind::AI));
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

    void frame() {
        time += kFrame;
        view.extent = extent;   // as main.cpp gives the view the window's size each frame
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

    std::size_t tabOf(TabKind kind) const {
        for (std::size_t i = 0; i < model.tab_count(); ++i)
            if (model.tab(i).kind == kind) return i;
        return model.tab_count();
    }
    const Tab& ai() const { return model.tab(tabOf(TabKind::AI)); }
    PrRect bounds(PrLayoutNode node) const {
        if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, node)) return {};
        return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    }
    bool valid(PrLayoutNode node) const { return node != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, node); }

    // Input as the app hands it on (main.cpp): to the host first, then, unless the host took it, to the tree.
    bool input(PrAppEvent e) {
        e.time = time;
        const bool taken = host.event(e);
        if (!taken) prUiPushEvent(ui, kPrUiViewportMain, &e);
        return taken;
    }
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
    // A finger's tap: down and up by a touch pointer at one place; `cancel` ends it as a pan would (the system took it).
    bool tap(PrVec2 at, bool cancel = false) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_PointerDown;
        e.pointer.position = at;
        e.pointer.type = PrAppPointerType_Touch;
        e.pointer.primary = true;
        e.pointer.clicks = 1;
        bool taken = input(e);
        frame();
        e.kind = cancel ? PrAppEventKind_PointerCancel : PrAppEventKind_PointerUp;
        taken = input(e) && taken;
        frame();
        return taken;
    }
    bool enter(PrAppModifierFlags modifiers = 0) { return key(PrAppKey_Enter, PrAppKeyCode_Enter, modifiers); }
    bool escape() { return key(PrAppKey_Escape, PrAppKeyCode_Escape); }
    // Command-? as macOS reports it: "?" with Command and Shift held. It was the help key; no key opens the sheet now.
    bool commandQuestion() { return key(PrAppKey('?'), PrAppKeyCode_Slash, kCommandShift); }
    // The sheet opened as /help's plan opens it (openHelp), over whatever draft there is, and one frame drawn: what the
    // tests below need open without typing /help over their draft.
    bool openSheet() {
        const bool opened = openHelp(view);
        frame();
        return opened;
    }
    bool click(PrVec2 at) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_PointerDown;
        e.pointer.position = at;
        e.pointer.primary = true;
        e.pointer.clicks = 1;
        bool taken = input(e);
        frame();
        e.kind = PrAppEventKind_PointerUp;
        taken = input(e) && taken;
        frame();
        return taken;
    }
    PrAppEvent scrollEvent(float dy) const {
        PrAppEvent e{};
        e.kind = PrAppEventKind_Scroll;
        e.scroll.position = PrVec2{extent.x / 2, extent.y / 2};
        e.scroll.delta = PrVec2{0, dy};
        e.scroll.unit = PrAppScrollUnit_Pixel;
        return e;
    }
    bool scroll(float dy) {
        const bool taken = input(scrollEvent(dy));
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
    bool promptFocused() const { return valid(view.prompt) && prUiFocus(ui) == view.prompt; }

    // The sheet's scroll and its range, in px.
    struct Scroll { float offset = 0, top = 0, bottom = 0, port = 0; };
    Scroll scrollInfo() const {
        Scroll s;
        PrLayoutScrollInfo info{};
        if (!valid(view.help.scroller) || !prLayoutNodeScrollInfo(tree, view.help.scroller, &info)) return s;
        s.offset = prLayoutUnitToPx(info.offset.y);
        s.top = prLayoutUnitToPx(info.range.top);
        s.bottom = prLayoutUnitToPx(info.range.bottom);
        s.port = prLayoutUnitToPx(info.portExtent.y);
        return s;
    }

    void texts(PrLayoutNode node, std::vector<Drawn>& out) const {
        if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
            const auto t = prLayoutNodeText(tree, node);
            out.push_back({std::string(t.data, t.size), bounds(node)});
            return;
        }
        for (PrLayoutNode n = prLayoutNodeFirstChild(tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            texts(n, out);
    }
    Shot shot() const {
        Shot s;
        s.shows = view.help.open && valid(view.help.layer);
        if (!s.shows) return s;
        s.layer = bounds(view.help.layer);
        s.scroll = scrollInfo().offset;
        texts(view.help.layer, s.texts);
        return s;
    }
    // Every text the sheet holds, the row descriptions and keys included: what a whole sheet draws.
    std::size_t sheetTexts() const {
        // The title (unless the banner stands in its place), the intro, the close keys and their text, the version.
        std::size_t n = (view.help.plan.banner.shown ? 0 : 1) + 1 + view.help.sheet.closeKeys.size() + 1 +
                        (view.help.sheet.version.empty() ? 0 : 1);
        for (const auto& section : view.help.sheet.sections) {
            n += section.title.empty() ? 0 : 1;   // a section with no title draws no heading
            for (const auto& group : section.groups) {
                n += 1;
                for (const auto& row : group.rows) n += row.keys.size() + 1;
            }
        }
        return n;
    }
};

bool within(const PrRect& inner, const PrRect& outer) {
    return inner.left >= outer.left - 0.5f && inner.right <= outer.right + 0.5f;
}

// /help opens the sheet; Escape closes it, the overlay staying up. No key opens it (Glenn, 2026-12-05: "I don't believe
// the help hotkey works. or at least, I can't get it to work. I don't think we need a hotkey for help anyway so please
// remove it."): Command-?, in either spelling, over a draft opens nothing and leaves the draft as it was. Opened over a
// draft, the help key again and Escape leave the draft too. Plants: open nothing on Delivery::Help; let Escape through
// to hide the overlay; bind help_keys again in window.star.
void opensAndCloses() {
    Window w;
    const auto sent = w.link.sent.size();
    w.type("/help");
    w.enter();
    CHECK(w.view.help.open && w.ai().draft.empty() && w.link.sent.size() == sent);
    w.escape();
    CHECK(!w.view.help.open && w.hides == 0);
    w.frame();
    CHECK(w.promptFocused());
    w.type("half a thought");
    // Neither spelling of the old help key opens it ("?" as macOS reports Command-Shift-/, "/" as Linux does).
    w.commandQuestion();
    CHECK(!w.view.help.open);
    w.key(PrAppKey('/'), PrAppKeyCode_Slash, kCommandShift);
    CHECK(!w.view.help.open && w.ai().draft == "half a thought");
    if (w.view.help.open) w.escape();
    // Open over the draft, only Escape closes it (Glenn, 2026-12-02: "fully model. nothing until you esc."): the old
    // help key does nothing, and the draft stays.
    CHECK(w.openSheet());
    w.commandQuestion();
    CHECK(w.view.help.open && w.ai().draft == "half a thought");
    w.escape();
    w.frame();
    CHECK(!w.view.help.open && w.ai().draft == "half a thought" && w.promptFocused());
    CHECK(w.link.sent.size() == sent);
}

// While it is open nothing reaches what it covers: typing, Enter, a paste, a click, Command-1, Command-Escape. The
// prompt has no focus. Plant: return false from helpInput for text, or for a key it does not scroll with.
void modal() {
    Window w;
    w.type("keep");
    w.openSheet();
    CHECK(w.view.help.open);
    const auto sent = w.link.sent.size();
    const auto active = w.model.active();
    CHECK(w.type("abc"));
    CHECK(w.enter());
    CHECK(w.enter(style::kCommand));
    CHECK(w.paste("pasted"));
    CHECK(w.click(PrVec2{w.extent.x / 2, w.extent.y - 40}));
    CHECK(w.key(PrAppKey('1'), PrAppKeyCode_Digit1, style::kCommand));
    CHECK(w.key(PrAppKey_Escape, PrAppKeyCode_Escape, style::kCommand));
    // Fully modal (Glenn, 2026-12-02: "fully model. nothing until you esc."): the help key, Command-T and Command-W, a
    // click outside the card (the window's corners, the tab strip) change nothing and close
    // nothing. Plants: close on the help key; close on a click outside the card.
    const auto tabs = w.model.tab_count();
    CHECK(w.commandQuestion());
    CHECK(w.key(PrAppKey('T'), PrAppKeyCode_KeyT, style::kCommand));
    CHECK(w.key(PrAppKey('W'), PrAppKeyCode_KeyW, style::kCommand));
    CHECK(w.click(PrVec2{4, w.extent.y - 4}));
    CHECK(w.click(PrVec2{w.extent.x / 2, 10}));
    CHECK(w.click(PrVec2{w.extent.x - 4, 4}));
    CHECK(w.view.help.open && w.model.tab_count() == tabs);
    CHECK(w.view.help.open && w.ai().draft == "keep" && w.link.sent.size() == sent && w.model.active() == active);
    CHECK(!w.promptFocused());
    CHECK(w.board.held || w.model.tab(w.model.active()).kind != TabKind::Dashboard);
    w.escape();
    CHECK(!w.view.help.open);
    w.frame();
    CHECK(w.promptFocused() && w.ai().draft == "keep");
}

// A touch screen with no keyboard has no Escape: there the esc key in the card's corner is Escape, a finger's tap on it
// closing the sheet. Fully modal otherwise (Glenn, 2026-12-02: "fully model. nothing until you esc."): a tap outside the
// card or on it elsewhere, a press taken for a pan, a mouse's click on the key, and a tap on the key while a keyboard
// is attached close nothing. Plants: the key closes on a mouse's click; it closes with a keyboard attached; a tap
// outside closes; the key never closes.
void theEscKeyIsATouchScreensEscape() {
    Window w;
    w.openSheet();
    w.frame();
    CHECK(w.view.help.open && w.valid(w.view.help.card) && w.valid(w.view.help.closeKey));
    const PrRect card = w.bounds(w.view.help.card), key = w.bounds(w.view.help.closeKey);
    const PrVec2 onKey{(key.left + key.right) / 2, (key.top + key.bottom) / 2};
    CHECK(key.left >= card.left && key.right <= card.right && key.top >= card.top && key.bottom <= card.bottom);
    CHECK(w.tap(PrVec2{4, w.extent.y - 4}));
    CHECK(w.view.help.open);                                                   // outside: nothing
    CHECK(w.tap(PrVec2{(card.left + card.right) / 2, (card.top + card.bottom) / 2}));
    CHECK(w.view.help.open);                                                   // on the card elsewhere: nothing
    CHECK(w.click(onKey));
    CHECK(w.view.help.open);                                                   // a mouse: nothing
    CHECK(w.tap(onKey, true));
    CHECK(w.view.help.open);                                                   // a pan: nothing
    w.view.device.hardwareKeyboard = true;
    CHECK(w.tap(onKey));
    CHECK(w.view.help.open);                                                   // a keyboard attached: Escape is its own
    w.view.device.hardwareKeyboard = false;
    CHECK(w.tap(onKey));
    CHECK(!w.view.help.open);                                                  // no keyboard: the key is Escape
    w.frame();
    CHECK(w.promptFocused());
}

// The popup (Glenn, 2026-12-02: "Maybe just fit it in as a popup over the overlay?", "it does 50% darken the rest of
// the app", "so greys out everything, even tabs"): a card in the window's middle, smaller than the window, a margin
// clear of each edge; behind it one layer over the whole window, the tab strip included, black at help.dim (0.5
// shipped, a person's layer changes it). Plants: dim from the strip's bottom down (popupLayer); a full-window card; the
// dim fixed at 0.5. The dim is the one the last round drew: the layout tree's styles are read only while a frame is
// open (Prax asserts it, layout_frame.cpp; CI's macOS build checks assertions), so the view keeps what it drew.
float helpDim(const Window& w) { return w.view.help.dimDrawn; }

void popupOverADimmedWindow() {
    for (const PrVec2 size : {PrVec2{1728, 1117}, PrVec2{860, 600}}) {
        Window w(size);
        w.openSheet();
        w.frame();
        CHECK(w.view.help.open && w.valid(w.view.help.layer) && w.valid(w.view.help.card));
        const PrRect layer = w.bounds(w.view.help.layer), card = w.bounds(w.view.help.card);
        CHECK(layer.left <= 0.5f && layer.top <= 0.5f && layer.right >= size.x - 0.5f && layer.bottom >= size.y - 0.5f);
        CHECK(std::fabs(helpDim(w) - 0.5f) < 0.01f);
        // The tab strip is under the dim: the layer starts above it.
        CHECK(w.view.headerHeight > 0 && layer.top <= 0.5f);
        const float margin = w.view.help.plan.margin;
        CHECK(card.left >= margin - 1 && card.top >= margin - 1 && card.right <= size.x - margin + 1 &&
              card.bottom <= size.y - margin + 1);
        CHECK(std::fabs((card.left + card.right) / 2 - size.x / 2) <= 1 && std::fabs((card.top + card.bottom) / 2 - size.y / 2) <= 1);
        // Every row drawn is inside the card.
        std::vector<Drawn> drawn;
        w.texts(w.view.help.card, drawn);
        CHECK(drawn.size() == w.sheetTexts());
        // Three columns of nearly one height at the default size (the balance): Essentials, AI and Sound; Prompt and
        // Tabs; Conversation and Model and account; no column more than two rows taller than another. Plant: the old
        // order (Prompt before AI), which leaves the last column four rows taller. Where three columns fit depends on the
        // system's face (help_sheet.cpp: the room is the window less four margins): SF's fit 1728, DejaVu Sans's (Linux's
        // default) do not, and there the sheet takes the columns that fit, as the plan's own count says.
        const auto& fit = w.view.help.plan;
        const bool threeFit = size.x - 4 * fit.margin + fit.columnGap >= 3 * (fit.column + fit.columnGap);
        if (size.x > 1000 && !threeFit)
            CHECK(fit.columns == std::clamp(int(std::floor((size.x - 4 * fit.margin + fit.columnGap) /
                (fit.column + fit.columnGap))), 1, 3));
        if (size.x > 1000 && threeFit) {
            const auto& plan = w.view.help.plan;
            CHECK(plan.columns == 3 && plan.groupColumn.size() == 1);
            CHECK(plan.groupColumn.at(0) == (std::vector<int>{0, 0, 0, 1, 1, 2, 2}));
            const auto& sheetGroups = w.view.help.sheet.sections.at(0).groups;
            const auto& style = w.view.help.sheet.layout;
            std::vector<float> heights(3, 0);
            for (std::size_t g = 0; g < sheetGroups.size() && g < plan.groupColumn.at(0).size(); ++g) {
                auto& h = heights.at(std::size_t(plan.groupColumn[0][g]));
                h += (h > 0 ? style.groupGap * plan.type.em : 0) + helpGroupHeight(sheetGroups[g], plan, style);
            }
            const float row = plan.type.line(std::max(plan.type.text, plan.type.key), style) + style.rowGap * plan.type.em;
            const auto [low, high] = std::minmax_element(heights.begin(), heights.end());
            CHECK(*high - *low <= 2 * row + 0.5f);
            if (*high - *low > 2 * row + 0.5f)
                std::fprintf(stderr, "help columns %g %g %g, a row %g\n", heights[0], heights[1], heights[2], row);
        }
        if (size.x > 1000) std::printf("help popup at %gx%g: %gx%g\n", size.x, size.y, card.right - card.left, card.bottom - card.top);
    }
    auto host = std::make_shared<policy::Host>("client");
    std::string why;
    CHECK(host->adoptLayer("./help-overlay-test.bundle.json", R"({"version":1,"settings":{"help":{"dim":0.8}}})", why) != 0);
    Window w(PrVec2{1728, 1117}, host);
    w.openSheet();
    CHECK(w.view.help.open && std::fabs(helpDim(w) - 0.8f) < 0.01f);
}

// The sheet is full modal, and says so with the modal outline (Glenn, 2026-12-02: "Please do a pulsing orange thick
// outline, like the cursor OK?" / "This indicates full modal."): transcript_style.modal_outline_width, shipped and by
// default 3 points, drawn in the prompt caret's orange, breathing modal_pulse_slowdown times slower than the caret. The time is the frame's, made up. Plants: the old one-pixel rule outline; a
// pulse on a clock or curve of its own; a colour of its own.
void modalOutlineIsTheCaret() {
    CHECK(TranscriptStyle{}.modalOutlineWidth == 3);
    Window w(PrVec2{1728, 1117});
    const auto& style = w.look.transcriptStyle;
    CHECK(style.modalOutlineWidth == 3);
    w.openSheet();
    w.frame();
    CHECK(w.view.help.open);
    // Its own breath, modal_pulse_slowdown (default 5) times the caret's cycle (Glenn, 2026-12-02: "make the nexus help
    // thick outline pulse MUCH slower" / "maybe 5X"), on the frame's clock.
    CHECK(TranscriptStyle{}.modalPulseSlowdown == 5 && style.modalPulseSlowdown == 5);
    const PipPulse pulse{&style.scannerCurve, style.scannerSeconds * style.modalPulseSlowdown, style.scannerPulseFloor,
        style.scannerMotion};
    std::set<int> levels;
    for (const double at : {1000.0, 1000.375, 1000.75}) {
        w.time = at;
        w.frame();
        const auto& drawn = w.view.modalOutlineDrawn;
        // Thick: 3 points times the scale, never the one-pixel rule.
        CHECK(drawn.width >= 3);
        // The slowed pulse's light at the frame's time.
        const auto expected = int(std::lround(pulse.opposite(w.view.time) * 255));
        CHECK(drawn.level == expected);
        levels.insert(drawn.level);
        // The caret's orange: red over green over blue, as the caret's ink #ff801f is, at any light.
        CHECK(drawn.ink.r >= drawn.ink.g && drawn.ink.g >= drawn.ink.b && drawn.ink.r > drawn.ink.b);
    }
    CHECK(levels.size() >= 2);   // it pulses
    w.escape();
    w.frame();
    CHECK(!w.view.help.open);
}

// Open, held, closed: the first frame after the key shows the whole sheet, every frame while it is held is that frame
// again, and the first frame after Escape shows the page again, with no sheet. Plants: build the sheet's rows a frame
// after its layer; plan it a frame late; let a held frame move (a scroll reset each frame).
void stillFrames() {
    for (const PrVec2 size : {PrVec2{1728, 1117}, PrVec2{1280, 800}, PrVec2{860, 1117}}) {
        Window w(size);
        CHECK(!w.shot().shows);
        w.openSheet();
        const Shot first = w.shot();
        CHECK(first.shows);
        CHECK(first.layer.left <= 0.5f && first.layer.top <= 0.5f && first.layer.right >= size.x - 0.5f &&
              first.layer.bottom >= size.y - 0.5f);
        CHECK(first.texts.size() == w.sheetTexts());
        for (int i = 0; i < 6; ++i) {
            w.frame();
            CHECK(w.shot() == first);
        }
        w.escape();
        CHECK(!w.shot().shows && !w.valid(w.view.help.layer));
        CHECK(w.valid(w.view.prompt));
        const PrRect prompt = w.bounds(w.view.prompt);
        for (int i = 0; i < 3; ++i) {
            w.frame();
            const PrRect again = w.bounds(w.view.prompt);
            CHECK(std::memcmp(&prompt, &again, sizeof prompt) == 0);
        }
    }
}

// Down and Up move a line, Page Down and Space a page less a line, End and Command-Down to the bottom, Home and
// Command-Up to the top; a trackpad's scroll moves by its pixels; none goes past the range, and a scrolled sheet is
// still. Plants: scroll by a fixed 40 px; let End scroll past the range; drop the scroll event.
void scrolling() {
    Window w(PrVec2{640, 420});   // one column: the popup overflows
    w.openSheet();
    w.frame();
    const auto start = w.scrollInfo();
    CHECK(start.offset == start.top && start.bottom > start.top + start.port / 2);   // it overflows: there is somewhere to go
    const auto& plan = w.view.help.plan;
    const float line = plan.type.line(std::max(plan.type.text, plan.type.key), w.view.help.sheet.layout) +
                       w.view.help.sheet.layout.rowGap * plan.type.em;
    auto near = [](float a, float b) { return std::fabs(a - b) <= 1; };
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    CHECK(near(w.scrollInfo().offset, start.top + line));
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(near(w.scrollInfo().offset, start.top));
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    CHECK(near(w.scrollInfo().offset, start.top));                          // never above the top
    w.key(PrAppKey_PageDown, PrAppKeyCode_PageDown);
    const float page = std::max(line, start.port - line);
    CHECK(near(w.scrollInfo().offset, std::min(start.bottom, start.top + page)));
    w.key(PrAppKey(' '), PrAppKeyCode_Space, PrAppModifierFlag_Shift);
    CHECK(near(w.scrollInfo().offset, start.top));
    w.key(PrAppKey_End, PrAppKeyCode_End);
    CHECK(near(w.scrollInfo().offset, start.bottom));
    w.key(PrAppKey_PageDown, PrAppKeyCode_PageDown);
    CHECK(near(w.scrollInfo().offset, start.bottom));                       // never below the bottom
    const Shot bottom = w.shot();
    for (int i = 0; i < 4; ++i) {
        w.frame();
        CHECK(w.shot() == bottom);
    }
    w.key(PrAppKey_Up, PrAppKeyCode_ArrowUp, style::kCommand);
    CHECK(near(w.scrollInfo().offset, start.top));
    w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown, style::kCommand);
    CHECK(near(w.scrollInfo().offset, start.bottom));
    w.key(PrAppKey_Home, PrAppKeyCode_Home);
    CHECK(near(w.scrollInfo().offset, start.top));
    // A trackpad: by the event's pixels, as the window reads them.
    for (const float dy : {120.0f, -120.0f}) {
        w.key(PrAppKey_Home, PrAppKeyCode_Home);
        w.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
        const float before = w.scrollInfo().offset;
        const PrAppEvent e = w.scrollEvent(dy);
        const float by = prAppEventScrollPixels(&e, line).y;
        CHECK(by != 0);
        CHECK(w.scroll(dy));
        CHECK(near(w.scrollInfo().offset, std::clamp(before + by, start.top, start.bottom)));
    }
    // The page under it never moved.
    CHECK(w.view.help.open);
}

// A resize lands on a frame with the whole sheet laid out for the new size: the layer covers the new window, every text
// is drawn, none is clipped at the sheet's edges, and the columns follow the width. Plants: keep the plan of the last
// size for a frame; plan from the old extent.
void resize() {
    Window w(PrVec2{1728, 1117});
    w.openSheet();
    w.frame();
    // Three columns from the start, so that the narrow sizes below take columns away. How wide three are depends on the
    // system's font: SF's fit 1728, DejaVu Sans's (Linux's default, a 595-pixel column against Liberation's 514) need
    // more, so the window starts as wide as three of its measured columns, its gaps and its margins.
    {
        const auto& p = w.view.help.plan;
        const float three = std::ceil(4 * p.margin + 3 * p.column + 2 * p.columnGap + 1);   // the plan's room: four margins
        if (three > w.extent.x) {
            w.extent = PrVec2{three, w.extent.y};
            w.frame();
        }
    }
    const int wide = w.view.help.plan.columns;
    CHECK(wide >= 3 && !w.view.help.plan.stacked);
    for (const PrVec2 size : {PrVec2{860, 1117}, PrVec2{2560, 1440}, PrVec2{1280, 800}, PrVec2{620, 900}}) {
        w.extent = size;
        w.frame();
        const Shot s = w.shot();
        CHECK(s.shows && s.layer.right >= size.x - 0.5f && s.layer.bottom >= size.y - 0.5f);
        CHECK(s.texts.size() == w.sheetTexts());
        const PrRect content = w.bounds(w.view.help.content);
        CHECK(content.left >= -0.5f && content.right <= size.x + 0.5f);
        for (const auto& t : s.texts) {
            if (!within(t.frame, content) || t.frame.right - t.frame.left < 1)
                std::fprintf(stderr, "%gx%g: \"%s\" at %g..%g, the sheet %g..%g\n", size.x, size.y, t.text.c_str(),
                    t.frame.left, t.frame.right, content.left, content.right);
            CHECK(within(t.frame, content) && t.frame.right - t.frame.left >= 1);
        }
        // 860 wide holds two columns of the short lines (2026-12-02); 620 holds one.
        if (size.x < 700) CHECK(w.view.help.plan.stacked && w.view.help.plan.columns == 1);
        if (size.x >= 700 && size.x < 1000) CHECK(w.view.help.plan.columns <= 2);
        if (size.x > 2000) CHECK(w.view.help.plan.columns >= wide);
        w.frame();
        CHECK(w.shot() == s);
    }
}

// The shipped sheet fits a common window whole, nothing below the fold: the type shrinks until the plan is no taller
// than the window, the sections side by side. At 2560x1440 it fits everywhere; at the reference 1728x1117 it fits on
// a Mac, and elsewhere (wider key names, three columns) it fits or the type is at min_scale and the sheet scrolls.
// Plant: plan at the window's type scale alone (no shrink to fit): both sizes overflow on a Mac.
void wholeSheetFits() {
    for (const PrVec2 size : {PrVec2{1728, 1117}, PrVec2{2560, 1440}}) {
        Window w(size);
        w.openSheet();
        w.frame();
        const auto& plan = w.view.help.plan;
        CHECK(w.view.help.open);
        CHECK(!plan.stacked);
        bool fits = plan.height <= size.y - 2 * plan.margin + 0.5f;   // the card, a margin clear of top and bottom
#if !defined(__APPLE__)
        const auto& style = w.view.help.sheet.layout;
        if (size.x < 2000) fits |= plan.type.text <= style.textSize * style.minScale + 0.01f;
#endif
        CHECK(fits);
        if (!fits)
            std::fprintf(stderr, "  %gx%g: plan %g tall, %d columns, text %g\n", size.x, size.y, plan.height,
                         plan.columns, plan.type.text);
    }
}

// planHelp: as the window widens the columns never fall, two or more stand the sections side by side, and the count
// follows the policy's numbers: a wider gap or a lower max_columns moves the breakpoints. Plants: a fixed column count;
// ignore column_gap.

void breakpoints() {
    HelpSheet sheet;
    std::string why;
    policy::Host host("client");
    CHECK(helpSheetOf(host, sheet, why));
    CHECK(sheet.sections.size() == 1);
    auto plan = [&](const HelpSheet& s, float width) {
        const HelpType type = helpType(s.layout, PrVec2{width, 1117}, 1);
        HelpMeasure m;
        for (std::size_t i = 0; i < s.sections.size(); ++i) {
            m.keyWidth.push_back(6 * type.em);
            m.textWidth.push_back(14 * type.em);
        }
        return planHelp(s, m, PrVec2{width, 1117}, 1);
    };
    int last = 0;
    for (float width = 500; width <= 3600; width += 20) {
        const HelpPlan p = plan(sheet, width);
        CHECK(p.columns >= last && p.columns >= 1 && p.columns <= int(sheet.layout.maxColumns));
        CHECK(p.stacked == (p.columns < 2));
        CHECK(p.left >= p.margin - 0.5f && p.left + p.width <= width - p.margin + 0.5f);
        if (!p.stacked) {
            int taken = 0;
            for (const int c : p.sectionColumns) taken += c;
            CHECK(taken == p.columns);
        }
        last = p.columns;
    }
    CHECK(plan(sheet, 600).stacked && plan(sheet, 3000).columns >= 3);
    // The breakpoints are the policy's: the first width with three columns moves out with a wider gap.
    auto firstWith = [&](const HelpSheet& s, int columns) {
        for (float width = 500; width <= 4000; width += 10)
            if (plan(s, width).columns >= columns) return width;
        return 0.0f;
    };
    HelpSheet wider = sheet;
    wider.layout.columnGap *= 2;
    CHECK(firstWith(wider, 3) > firstWith(sheet, 3));
    HelpSheet two = sheet;
    two.layout.maxColumns = 2;
    CHECK(plan(two, 3600).columns == 2);
}

// The shipped profile: every key the window binds, on every kind of tab, with a picker open, with output focused, with
// a draft and without, is on the sheet; every row is in a group, and every row says what it does. Plants: a binding
// added to the window event with no help row; a row id in no group.
void everyBindingOnTheSheet() {
    policy::Host host("client");
    HelpSheet sheet;
    std::string why;
    CHECK(helpSheetOf(host, sheet, why));
    if (!sheet.ungrouped.empty())
        for (const auto& id : sheet.ungrouped) std::fprintf(stderr, "in no help group: %s\n", id.c_str());
    CHECK(sheet.ungrouped.empty());
    std::set<std::pair<int, unsigned>> listed;
    for (const auto& section : sheet.sections)
        for (const auto& group : section.groups) {
            CHECK(group.title != "More");
            for (const auto& row : group.rows) {
                CHECK(!row.text.empty() && !row.keys.empty());
                // The overlay's hotkey is the system's (a key code, registered with the OS), not a window binding.
                if (row.id == "overlay") continue;
                for (const auto& chord : row.chords) {
                    PrAppKey key{};
                    PrAppModifierFlags modifiers{};
                    if (!uiChord(chord, key, modifiers)) std::fprintf(stderr, "not a chord: %s\n", chord.c_str());
                    CHECK(uiChord(chord, key, modifiers));
                    listed.insert({int(key), unsigned(modifiers)});
                }
            }
        }
    // A key the sheet leaves out as one anyone would guess (help.unlisted) is still accounted for, by the policy.
    for (const auto& chord : sheet.unlisted) {
        PrAppKey key{};
        PrAppModifierFlags modifiers{};
        CHECK(uiChord(chord, key, modifiers));
        listed.insert({int(key), unsigned(modifiers)});
    }
    const char* catalog = R"("catalog":{"order":["opus","sonnet"],"models":{"opus":["low","high"],"sonnet":[]}},)"
        R"("model":"opus","effort":"high")";
    for (const char* tab : {"ai"})
        for (const char* extra : {R"("draft":"")", R"("draft":"half")", R"("draft":"","output_focused":true)",
                 R"("draft":"","signed_in_accounts":["a1","a2"],"current":"a1","ai_selection":false)",
                 R"("draft":"","choice_kind":"model")", R"("draft":"","goal_active":true)"})
            for (const bool picker : {false, true}) {
                WindowApplication window;
                const std::string ui = std::string(R"({"tabs":[{"kind":")") + tab +
                    R"(","label":"rowan","group":"","type":""}],"dismissed":false,"help_visible":false,)" +
                    R"("logout":false,)" + catalog + "," + extra + "}";
                window.update(host, tab, "", std::string(tab) == "ai", false, 0, 3, "", {}, picker, {}, ui);
                for (const auto& s : window.shortcuts) {
                    const bool found = listed.count({int(s.key), unsigned(s.modifiers)}) != 0;
                    if (!found)
                        std::fprintf(stderr, "%s tab, %s%s: key %d modifiers %u (command %d) is not on the help sheet\n",
                            tab, extra, picker ? ", picker open" : "", int(s.key), unsigned(s.modifiers), int(s.command));
                    CHECK(found);
                }
            }
}

// The person's layer (ui-layer.json, as `nexus_ui` set writes it) reaches the sheet the next time it opens, with no
// rebuild: a rebound key (hide mode, on Command-Shift-J) shows its new chord, and a regrouped sheet shows the new groups,
// what they leave out in a last group. Plants: read hide_mode_keys from the shipped default only; read groups from
// _HELP_GROUPS only.
void reboundAndRegrouped() {
    auto host = std::make_shared<policy::Host>("client");
    std::string why;
    const std::string layer = R"({"version":1,"settings":{"hide_mode_keys":["Command+Shift+J"],)"
        R"("help":{"groups":[{"title":"Most used","items":["stop","send_now"]},)"
        R"({"title":"Everything","items":["/clear","/help"]}]}}})";
    CHECK(host->adoptLayer("./help-overlay-test.bundle.json", layer, why) != 0 && why.empty());
    if (!why.empty()) std::fprintf(stderr, "adoptLayer: %s\n", why.c_str());
    Window w(PrVec2{1728, 1117}, host);
    CHECK(w.openSheet());
    const auto& sheet = w.view.help.sheet;
    bool rebound = false;
    for (const auto& section : sheet.sections)
        for (const auto& group : section.groups)
            for (const auto& row : group.rows)
                if (row.id == "hide_mode" && !row.chords.empty())
                    rebound = row.chords == std::vector<std::string>{"Command+Shift+J"} && row.keys.size() == 1 &&
                              row.keys[0].find('J') != std::string::npos;
    CHECK(rebound);
    CHECK(sheet.sections.size() == 1);
    if (sheet.sections.size() == 1) {
        const auto& groups = sheet.sections[0].groups;
        CHECK(groups.size() >= 3 && groups[0].title == "Most used" && groups[0].rows.size() == 2 &&
              groups[0].rows[0].id == "stop");
        CHECK(groups.size() >= 3 && groups[1].title == "Everything" && groups[1].rows.at(0).id == "/clear");
        CHECK(groups.back().title == "More");
    }
    CHECK(std::find(sheet.ungrouped.begin(), sheet.ungrouped.end(), "hide_mode") != sheet.ungrouped.end());
    // Drawn as it says: the new heading is on the sheet.
    std::vector<Drawn> drawn;
    w.texts(w.view.help.layer, drawn);
    CHECK(std::any_of(drawn.begin(), drawn.end(), [](const Drawn& d) { return d.text == "Most used"; }));
}


// helpBanner: the image keeps its ratio; at most a fifth of the window's height; scaled to the content where it fits,
// its word on the sheet's left edge; cropped from the right, never shrunk, while its word fits; shrunk only when the word
// would not; the fades never reach the word. Plants: fit the image to the width (Contain) at every size; drop the cap;
// centre the crop.
void bannerPlan() {
    HelpLayoutStyle s;
    const PrVec2 image{2172, 724};
    const float em = 20;
    auto wordLeft = [&](const HelpBannerPlan& b) { return b.left + s.bannerWordLeft * b.imageWidth; };
    auto wordRight = [&](const HelpBannerPlan& b) { return b.left + s.bannerWordRight * b.imageWidth; };
    auto sane = [&](const HelpBannerPlan& b, PrVec2 window, float content) {
        CHECK(b.shown && b.height >= 1);
        CHECK(std::fabs(b.imageWidth / b.height - image.x / image.y) < 0.01f);
        CHECK(b.height <= s.bannerMaxHeight * window.y + 0.5f);
        CHECK(b.left <= 0 && b.left + b.width <= content + 0.5f && b.width <= b.imageWidth + 0.5f);
        CHECK(wordRight(b) <= b.width + 0.5f);                                     // the whole word shows
        CHECK(b.fadeLeft <= s.bannerWordLeft * b.imageWidth + 0.5f);              // no fade reaches it
        CHECK(b.width - b.fadeRight >= wordRight(b) - 0.5f);
    };
    // A MacBook: the whole image, a fifth of the height, the word on the edge.
    {
        const PrVec2 window{1728, 1117};
        const auto b = helpBanner(s, image, window, em, 1560, 84);
        sane(b, window, 1560);
        CHECK(!b.cropped() && std::fabs(b.height - std::floor(0.2f * 1117)) <= 1);
        CHECK(std::fabs(wordLeft(b)) <= 1);
    }
    // Short: the cap is a fifth of the height.
    {
        const PrVec2 window{1728, 600};
        const auto b = helpBanner(s, image, window, em, 1560, 84);
        sane(b, window, 1560);
        CHECK(b.height <= 120.5f && !b.cropped());
    }
    // Narrow, where the whole image would be shorter than the minimum: as tall as the minimum, cropped from the right.
    {
        const PrVec2 window{240, 900};
        const float content = 200;
        const auto b = helpBanner(s, image, window, 16, content, 20);
        sane(b, window, content);
        CHECK(b.cropped() && b.height >= std::min(s.bannerMinHeight * 16, s.bannerMaxHeight * window.y) - 1);
        // Scaling the whole image into the width would have made it shorter than this: it was cropped instead.
        CHECK(b.height > content / (image.x / image.y) + 1);
    }
    // Very narrow: the word and what follows it set the height.
    {
        const PrVec2 window{120, 900};
        const float content = 90;
        const auto b = helpBanner(s, image, window, 16, content, 16);
        sane(b, window, content);
        CHECK(b.height < s.bannerMinHeight * 16);
    }
    // No image, no banner.
    CHECK(!helpBanner(s, PrVec2{0, 0}, PrVec2{1728, 1117}, em, 1560, 84).shown);
}

// The banner in the window, for a person who turns it on (help.banner true; off by default since the sheet became a
// popup): drawn at its plan in the sheet's first frame, in place of the title, the close pill over it,
// and every row of each section's first group on the first screen at 1728x1117; while the sheet is closed it is drawn
// too small to see, so its texture is ready before the sheet opens. Plants: open the source on the sheet's first frame
// only; draw the title too.
void bannerDrawn() {
    for (const PrVec2 size : {PrVec2{1728, 1117}, PrVec2{1280, 800}, PrVec2{2560, 1440}, PrVec2{860, 1117},
                              PrVec2{480, 900}, PrVec2{1728, 600}}) {
        auto host = std::make_shared<policy::Host>("client");
        std::string why;
        CHECK(host->adoptLayer("./help-overlay-test.bundle.json", R"({"version":1,"settings":{"help":{"banner":true}}})",
                               why) != 0);
        Window w(size, host);
        CHECK(w.valid(w.view.help.bannerNode));                      // warming before the sheet opens
        const PrRect warm = w.bounds(w.view.help.bannerNode);
        CHECK(warm.right - warm.left <= 1.5f && warm.bottom - warm.top <= 1.5f);
        w.openSheet();
        const auto& plan = w.view.help.plan;
        CHECK(plan.banner.shown && w.valid(w.view.help.bannerNode));
        const PrRect b = w.bounds(w.view.help.bannerNode);
        CHECK(std::fabs((b.bottom - b.top) - plan.banner.height) <= 1);
        CHECK(std::fabs((b.right - b.left) - plan.banner.width) <= 1);
        const PrRect card = w.bounds(w.view.help.card);
        CHECK(b.left >= card.left - 0.5f && b.right <= card.right + 0.5f);
        CHECK(b.left >= -0.5f && b.right <= size.x + 0.5f);
        std::vector<Drawn> drawn;
        w.texts(w.view.help.layer, drawn);
        CHECK(std::none_of(drawn.begin(), drawn.end(), [&](const Drawn& d) { return d.text == w.view.help.sheet.title; }));
        CHECK(std::any_of(drawn.begin(), drawn.end(), [&](const Drawn& d) { return d.text == w.view.help.sheet.closeText; }));
        if (size.x == 1728 && size.y == 1117) {
            // Each section's first group, whole, above the window's foot.
            for (const auto& section : w.view.help.sheet.sections) {
                const auto& first = section.groups.front();
                for (const auto& row : first.rows)
                    for (const auto& d : drawn)
                        if (d.text == row.text) {
                            if (d.frame.bottom > size.y) std::fprintf(stderr, "below the first screen: %s\n", row.text.c_str());
                            CHECK(d.frame.bottom <= size.y);
                        }
            }
        }
        w.escape();
        CHECK(w.valid(w.view.help.bannerNode));                      // warming again
    }
}

// The shipped sheet (help.banner false: Glenn, 2026-12-02, "Maybe even cut out the logo at the top."): the title text, no
// banner. Plant: default help.banner to true.
void bannerOff() {
    Window w(PrVec2{1728, 1117});
    w.openSheet();
    CHECK(w.view.help.open && !w.view.help.sheet.banner && !w.view.help.plan.banner.shown);
    std::vector<Drawn> drawn;
    w.texts(w.view.help.layer, drawn);
    CHECK(std::any_of(drawn.begin(), drawn.end(), [&](const Drawn& d) { return d.text == w.view.help.sheet.title; }));
}

// A layer of settings (as `nexus_ui` set writes them) over the shipped client policy, and the sheet it gives.
HelpSheet sheetWith(const std::string& settings) {
    policy::Host host("client");
    std::string why;
    CHECK(host.adoptLayer("./help-overlay-test.bundle.json", R"({"version":1,"settings":)" + settings + "}", why) != 0 &&
          why.empty());
    if (!why.empty()) std::fprintf(stderr, "adoptLayer: %s\n", why.c_str());
    HelpSheet sheet;
    CHECK(helpSheetOf(host, sheet, why));
    return sheet;
}

// The running version on the sheet (Glenn, 2026-12-03: "Can you please put the version in the help", "nexus
// v1.0.2"): the policy words it, "nexus v" and CMake's PROJECT_VERSION by default, and the card draws it in its bottom
// right, below every other line of the sheet. help.version_format changes the words; "" shows none.
void versionShown() {
    // The title is the running version, top left (Glenn, 2026-12-03: "It should be in the top left mate", "or just nexus
    // v.1.0.4", "we know its help dude", "less is more").
    const std::string expected = std::string("nexus v") + NEXUS_TEST_VERSION;
    CHECK(sheetWith("{}").title == expected && sheetWith("{}").version.empty());
    CHECK(sheetWith(R"({"help":{"version_format":"build {version}"}})").title == std::string("build ") + NEXUS_TEST_VERSION);
    CHECK(sheetWith(R"({"help":{"version_format":""}})").title == "nexus help");
    Window w(PrVec2{1728, 1117});
    w.openSheet();
    CHECK(w.view.help.open && w.view.help.sheet.title == expected);
    std::vector<Drawn> drawn;
    w.texts(w.view.help.layer, drawn);
    const auto at = std::find_if(drawn.begin(), drawn.end(), [&](const Drawn& d) { return d.text == expected; });
    CHECK(at != drawn.end());
    if (at == drawn.end()) {
        std::fprintf(stderr, "the sheet does not draw \"%s\"\n", expected.c_str());
        return;
    }
    const PrRect card = w.bounds(w.view.help.card);
    CHECK(at->frame.left < (card.left + card.right) / 2);
    for (const auto& d : drawn) CHECK(d.frame.top >= at->frame.top - 0.5f);
}

const HelpRow* rowOf(const HelpSheet& sheet, std::string_view id) {
    for (const auto& section : sheet.sections)
        for (const auto& group : section.groups)
            for (const auto& row : group.rows)
                if (row.id == id) return &row;
    return nullptr;
}

// A person who binds keys of their own: every named key the window takes (Prax's key names, the punctuation, a
// letter and a digit), under every modifier at once, on the stop row. Each draws a key with a name (never a blank), and
// the glyph test reads them all.
std::string everyKeySettings() {
    std::string keys;
    const char* names[] = {"ArrowLeft", "ArrowRight", "ArrowUp", "ArrowDown", "Home", "End", "PageUp", "PageDown",
        "Enter", "Escape", "Backspace", "Delete", "Tab", "Insert", "Help", "Clear", "ContextMenu", "F1", "F12", "F20",
        "A", "Z", "0", "9", "`", "-", "=", "[", "]", ";", "'", ",", ".", "/", "?", "+"};
    for (const char* name : names)
        keys += std::string(keys.empty() ? "" : ",") + R"("Control+Alt+Shift+Super+Command+)" + name + R"(":"stop")";
    return R"({"window_keys":{)" + keys + "}}";
}

// Every key the sheet names comes from what is configured (Glenn, 2026-12-02: "you should assume somebody taking nexus
// may customize it", "including changing hotkeys, slash commands etc.", "will the help still update? :)"): a rebound
// stop, send and overlay hotkey show rebound; a window key unbound leaves the sheet; a command line added in
// command_help shows; every chord a person may bind reads as a key with a name. Plants: the old literal rows (stop,
// terminal, zoom, the digits); show the overlay's code ("KeyK"); a row with no key drawn as an empty chip.
void sheetFollowsTheConfig() {
    const HelpSheet custom = sheetWith(R"({"ui_keys":{"submit":"Enter","queue":"Control+Enter"},)"
        R"("overlay_hotkey":{"modifiers":"Command+Shift","code":"KeyK"},)"
        R"("window_keys":{"Command+Shift+S":"stop","Command+1":"tab_1","Command+2":"tab_2","Command+=":"zoom_in"},)"
        R"("command_help":{"/standup":"Post the standup"}})");
    const std::string text = helpText(custom);
    CHECK(text.find("Stop AI  (Command+Shift+S)") != std::string::npos);
    CHECK(text.find("Command+Escape") == std::string::npos);
    CHECK(text.find("Open terminal") == std::string::npos && text.find("Close terminal") == std::string::npos);
    CHECK(text.find("Go to tab by number  (Command+1, Command+2)") != std::string::npos);
    CHECK(text.find("Post the standup") != std::string::npos);
    const HelpRow* overlay = rowOf(custom, "overlay");
    CHECK(overlay && overlay->chords == std::vector<std::string>{"Command+Shift+K"});
    const HelpRow* send = rowOf(custom, "send_now");
    CHECK(send && send->chords == std::vector<std::string>{"Control+Enter"} && custom.intro.find(send->keys[0] + " sends") != std::string::npos);
    if (text.find("Stop AI  (Command+Shift+S)") == std::string::npos) std::fprintf(stderr, "%s\n", text.c_str());
#if defined(__APPLE__)
    CHECK(overlay && overlay->keys == std::vector<std::string>{"⌘⇧K"});
    CHECK(send && send->keys == std::vector<std::string>{"⌃ return"});
#endif
    // No row is drawn with an empty key, and every key a person may bind has a name.
    for (const auto& sheet : {custom, sheetWith(everyKeySettings())})
        for (const auto& section : sheet.sections)
            for (const auto& group : section.groups)
                for (const auto& row : group.rows) {
                    CHECK(!row.keys.empty());
                    for (const auto& key : row.keys) {
                        if (key.empty() || key.back() == ' ') std::fprintf(stderr, "%s draws a blank key\n", row.id.c_str());
                        CHECK(!key.empty() && key.back() != ' ');
                    }
                }
    const HelpSheet everyKey = sheetWith(everyKeySettings());
    const HelpRow* every = rowOf(everyKey, "stop");
    // 36 keys, Backspace and Delete one key on a Mac ("delete"). On a PC keyboard, with Shift held, "?" is the "/" key
    // and "+" the "=" key (window.star _HELP_PC_SHIFTED), so those two pairs are one key each.
#if defined(__APPLE__)
    CHECK(every && every->keys.size() == 35);
#else
    CHECK(every && every->keys.size() == 34);
#endif
}

// The shipped sheet: the overlay's hotkey first in Essentials (Glenn, 2026-12-02: "Show or hide nexus should be top of
// essentials"), and no dashboard reload (Glenn: "Remove the \"reload this dashboard' it's not really necessary."): its
// key is unbound by default, and a person who binds it sees it. Plants: Essentials in the old order; default
// reload_dashboard_keys to Command+R.
void shippedEssentialsAndNoReload() {
    const HelpSheet sheet = sheetWith("{}");
    CHECK(sheet.sections.size() == 1 && sheet.sections.at(0).title.empty());
    const auto& all = sheet.sections.at(0);
    CHECK(all.groups.at(0).title == "Essentials");
    CHECK(all.groups.at(0).rows.at(0).id == "overlay");
    CHECK(all.groups.at(0).rows.at(0).chords == std::vector<std::string>{"Command+Backquote"});
    CHECK(rowOf(sheet, "dashboard_reload") == nullptr);
    CHECK(helpText(sheet).find("Reload") == std::string::npos);
    // /loud is the one way listed to turn sounds back on (Glenn: "Please remove duplicate /quiet off. /loud is fine").
    CHECK(helpText(sheet).find("/quiet off") == std::string::npos && rowOf(sheet, "/loud") != nullptr);
    // One row a command, its argument shown, the optional effort too (Glenn: "don't duplicate model", "make sure to
    // document /model <model> <effort>"); /account is the account command (2026-12-04: change "/switch" to "/account",
    // "which is a much better name"), listed.
    const std::string text = helpText(sheet);
    CHECK(text.find("/model <model> <effort>  Switch model") != std::string::npos);
    // /goal alone shows what is already on the screen (Glenn, 2026-12-02: "show goal is not needed.... it's on the
    // screen dummy."), and the set row says no more than it sets ("Remove (repeated every 5m)").
    CHECK(text.find("/goal <text>  Set goal\n") != std::string::npos && text.find("/goal clear  Clear goal") != std::string::npos);
    CHECK(text.find("Show goal") == std::string::npos && text.find("repeated") == std::string::npos);
    // The account row is /account (Glenn, 2026-12-04: "Make sure the help is updated."), and the groups below put it
    // first in "Model and account". Plant: put "/select <email>" back in _COMMAND_HELP, or move "/account" down its group.
    CHECK(text.find("/account <email>  Switch account") != std::string::npos);
    // /select, /switch and /login are gone (Glenn: "Standardize on /select <account>", "remove switch"; "Maybe there is
    // no need to have two separate commands"; /select renamed /account on 2026-12-04); /secrets is configuration
    // ("Secrets are handled by talking with you. That's configuration.").
    for (const char* gone : {"/select", "/switch", "/login", "/secrets"}) {
        if (text.find(gone) != std::string::npos) std::fprintf(stderr, "the sheet lists %s\n", gone);
        CHECK(text.find(gone) == std::string::npos);
    }
    int models = 0;
    for (const auto& section : sheet.sections)
        for (const auto& group : section.groups)
            for (const auto& row : group.rows) models += row.id == "/model";
    CHECK(models == 1);
    if (text.find("/model <model> <effort>  Switch model") == std::string::npos) std::fprintf(stderr, "%s\n", text.c_str());
    // The groups, each row in its place (Glenn, 2026-12-02: "OK so maybe essentials are just window things then.
    // hotkey and ESC and show help.", "So maybe \"Prompt\" and \"AI\" is better.", "cmd-H and double click are the
    // only real things to do in output window mate", "and click drag."), in one section with no heading ("Slash
    // commands" and "Keyboard" are gone: the balance). The selection keys and the copy key stay bound, off the sheet.
    // No account-switch row: no key is bound to it by default (Glenn, 2026-12-02: no fast up/down switching).
    // Plants: the old Essentials; "Reading the conversation" back; a section heading back.
    const std::vector<std::pair<std::string, std::vector<std::string>>> groups{
        {"Essentials", {"overlay", "escape", "/help"}},
        {"AI", {"model", "effort", "/update", "stop", "prompt_history", "hide_mode", "quote_click", "scroll_top", "scroll_bottom"}},
        {"Sound", {"/quiet", "/loud"}},
        {"Prompt", {"hold", "send_now", "force_send", "newline", "clear_draft"}},
        // /new and /terminal after the keys they type (Glenn, 2026-12-08).
        {"Tabs", {"tab_select", "tab_step", "session_new", "/new", "session_archive", "session_step", "terminal_open",
                  "/terminal", "tab_close", "terminal_reopen", "tab_move"}},
        // /merge after /compact (docs/merge.md; Glenn, 2026-12-08).
        // /restart after /stop: the tab's AI's driver restarted (2026-12-11: "Maybe there should be a new slash command
        // /restart"); the window's own restart, /restart window, stays off the sheet with /close and /quit.
        {"Conversation", {"session_load", "/load", "/clear", "/compact", "/merge", "/goal", "/goal", "/name", "/stop",
                          "/restart"}},
        {"Model and account", {"/account", "/model", "/effort", "/logout", "/usage", "/agents", "/info"}},
    };
    std::vector<std::pair<std::string, std::vector<std::string>>> drawn;
    for (const auto& group : all.groups) {
        drawn.push_back({group.title, {}});
        for (const auto& row : group.rows) drawn.back().second.push_back(row.id);
    }
    CHECK(drawn == groups);
    if (drawn != groups)
        for (const auto& [title, ids] : drawn)
            for (const auto& id : ids) std::fprintf(stderr, "%s: %s\n", title.c_str(), id.c_str());
    const HelpRow* quote = rowOf(sheet, "quote_click");
    const HelpRow* chatter = rowOf(sheet, "hide_mode");
    CHECK(chatter && chatter->text == "Hide or show AI chatter");
    CHECK(quote && quote->keys == std::vector<std::string>{"double-click"} && quote->text == "Quote in prompt");
    // Click-drag is off the sheet (Glenn, 2026-12-02: "Remove click drag from help. that's obvious.").
    for (const char* gone : {"select_drag", "select_message", "quote_selected", "copy_message"}) CHECK(rowOf(sheet, gone) == nullptr);
    CHECK(std::find(sheet.unlisted.begin(), sheet.unlisted.end(), "Command+Shift+C") != sheet.unlisted.end());
    // Nothing closes or quits but the terminal's row (Glenn: "like closing session, quit window -- these are just ESC",
    // "there is no close tab!", "only the fucking terminal", "cmd-w"): no Window commands; ⌘W "Close terminal" sits
    // with the terminal's rows. Plants: the Window group back; "Close tab".
    for (const char* gone : {"/close", "/quit"}) CHECK(rowOf(sheet, gone) == nullptr);
    const HelpRow* restartAI = rowOf(sheet, "/restart");
    CHECK(restartAI && restartAI->text == "Restart AI" && restartAI->keys == std::vector<std::string>{"/restart"});
    CHECK(text.find("/restart window") == std::string::npos && text.find("Restart window") == std::string::npos);
    // /help is Essentials' "show help" since the help key went (2026-12-05): the one way to open the sheet, listed.
    CHECK(rowOf(sheet, "/help") != nullptr && rowOf(sheet, "help") == nullptr);
    for (const auto& group : sheet.sections.at(0).groups) CHECK(group.title != "Window");
    CHECK(text.find("Close tab") == std::string::npos && text.find("Close session") == std::string::npos &&
          text.find("Quit") == std::string::npos);
    const HelpRow* closeTerminal = rowOf(sheet, "tab_close");
    CHECK(closeTerminal && closeTerminal->text == "Close terminal" &&
          closeTerminal->chords == std::vector<std::string>{"Command+W"});
    // Command-Shift-T brings back the terminal Command-W closed (src/terminal_undo.h; Glenn, 2026-12-05: "Let's learn
    // what we can from rex and incorporate its good ideas"). Plant: the row unbound.
    const HelpRow* reopenTerminal = rowOf(sheet, "terminal_reopen");
    CHECK(reopenTerminal && reopenTerminal->text == "Reopen terminal" &&
          reopenTerminal->chords == std::vector<std::string>{"Command+Shift+T"});
    // Command-N makes a new session of the AI in front (AGENTS.md "Sessions"). Plant: the row unbound.
    const HelpRow* newSession = rowOf(sheet, "session_new");
    CHECK(newSession && newSession->text == "New session with this AI" &&
          newSession->chords == std::vector<std::string>{"Command+N"});
    // Command-Up/Down open the session menu and move its light; the scroll to the ends is Command-Option-Up/Down.
    const HelpRow* stepSession = rowOf(sheet, "session_step");
    CHECK(stepSession && stepSession->text == "Session menu: previous or next" &&
          stepSession->chords == (std::vector<std::string>{"Command+ArrowUp", "Command+ArrowDown"}));
    // Both are listed: the scroll moved to a chord nobody would guess. Plant: scroll_top back in _HELP_UNLISTED.
    const HelpRow* top = rowOf(sheet, "scroll_top");
    const HelpRow* bottom = rowOf(sheet, "scroll_bottom");
    CHECK(top && std::find(top->chords.begin(), top->chords.end(), "Command+Option+ArrowUp") != top->chords.end());
    CHECK(bottom && std::find(bottom->chords.begin(), bottom->chords.end(), "Command+Option+ArrowDown") !=
          bottom->chords.end());
    const HelpSheet bound = sheetWith(R"({"reload_dashboard_keys":["Command+R"]})");
    CHECK(rowOf(bound, "dashboard_reload") != nullptr);
}

// Every string the sheet holds, with where it is drawn: the title, the intro, the close key and its text, the
// sections', groups' and rows' titles, every key and every row's text.
std::vector<std::pair<std::string, std::string>> sheetStrings(const HelpSheet& sheet) {
    std::vector<std::pair<std::string, std::string>> out{{"title", sheet.title}, {"intro", sheet.intro},
        {"close", sheet.closeText}};
    for (const auto& key : sheet.closeKeys) out.push_back({"close key", key});
    for (const auto& section : sheet.sections) {
        out.push_back({"section", section.title});
        for (const auto& group : section.groups) {
            out.push_back({"group", group.title});
            for (const auto& row : group.rows) {
                out.push_back({row.id, row.text});
                for (const auto& key : row.keys) out.push_back({row.id + " key", key});
            }
        }
    }
    return out;
}

// The sheet in the shipped config (hold_on_enter on) and with hold_on_enter off, in the person's layer.
std::vector<std::pair<const char*, HelpSheet>> sheetsInBothModes() {
    std::vector<std::pair<const char*, HelpSheet>> out;
    for (const bool hold : {true, false}) {
        policy::Host host("client");
        std::string why;
        const std::string layer = std::string(R"({"version":1,"settings":{"hold_on_enter":)") +
            (hold ? "true" : "false") + ",\"help\":{\"unlisted\":[]}}}";
        CHECK(host.adoptLayer("./help-overlay-test.bundle.json", layer, why) != 0 && why.empty());
        HelpSheet sheet;
        CHECK(helpSheetOf(host, sheet, why));
        out.push_back({hold ? "hold_on_enter" : "Enter sends", std::move(sheet)});
    }
    return out;
}

// The next code point of UTF-8 `s` at `at`, which it moves past (U+FFFD for a bad byte).
uint32_t nextCodePoint(const std::string& s, std::size_t& at) {
    const auto b = static_cast<unsigned char>(s[at]);
    const int n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 0;
    if (n == 0 || at + n > s.size()) { ++at; return 0xFFFD; }
    uint32_t cp = n == 1 ? b : b & (0xFF >> (n + 1));
    for (int i = 1; i < n; ++i) cp = (cp << 6) | (static_cast<unsigned char>(s[at + i]) & 0x3F);
    at += n;
    return cp;
}

// A glyph drawn as a picture (sbix or CBDT bitmap, OpenType SVG): an emoji, not text.
bool hasImage(const PrFont* face, uint16_t glyph) {
    PrFontGlyphImage image{};
    PrFontGlyphSvg svg{};
    return prFontGlyphImage(face, glyph, 40, &image) || prFontGlyphSvg(face, glyph, &svg);
}

// Every character of the sheet draws, in the fonts the window sets it in (the system UI family, the system's
// fallbacks behind it, at each weight the sheet uses), as a text glyph with ink: a glyph the matched font maps (not
// .notdef), that has an outline (not a space, not a color or bitmap emoji, which drew nothing before PR #575 and is not
// a key's look). Glenn, 2026-12-02, of the send key drawn as ⌘ and a blank: "This doesn't make a lot of sense". Plants:
// name Enter "↩" (blank wherever only a color face serves it); put a private-use or unassigned code point in a row.
void everyCharacterDraws() {
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    prFontSetSetSystem(fonts, system);
    prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
    const PrFontFamily family = prFontFamilyGeneric(PrFontGeneric_SystemUi);
    auto sheets = sheetsInBothModes();
    sheets.push_back({"every key bound", sheetWith(everyKeySettings())});
    for (const auto& [mode, sheet] : sheets)
        for (const float weight : {sheet.layout.textWeight, sheet.layout.keyWeight, sheet.layout.titleWeight}) {
            PrFontStyle style = prFontStyleDefault();
            style.weight = weight;
            PrTextFontDesc desc{.set = fonts, .families = &family, .familyCount = 1, .style = style};
            PrTextFont* font = prTextFontCreate(&desc);
            for (const auto& [where, text] : sheetStrings(sheet))
                for (std::size_t at = 0; at < text.size();) {
                    const std::size_t start = at;
                    const uint32_t cp = nextCodePoint(text, at);
                    // A variation selector that follows is part of the cluster.
                    while (at + 3 <= text.size() && text.compare(at, 2, "\xEF\xB8") == 0 &&
                           (static_cast<unsigned char>(text[at + 2]) & 0xF0) == 0x80)
                        at += 3;
                    if (cp == ' ' || cp == 0xA0) continue;
                    const PrStringView cluster{text.data() + start, at - start};
                    const uint32_t match = prTextFontMatch(font, cluster, PrScript_Latn);
                    const PrFont* face = match == kPrTextMatchNone ? nullptr : prTextFontMatchedFont(font, match);
                    const uint16_t glyph = face ? prFontCodePointGlyph(face, cp) : 0;
                    const PrRect ink = face && glyph ? prFontGlyphInkBounds(face, glyph) : PrRect{};
                    const bool draws = glyph != 0 && ink.right > ink.left && ink.bottom > ink.top &&
                                       !prFontGlyphHasColor(face, glyph) && !hasImage(face, glyph);
                    if (!draws) {
                        std::string name = "no font";
                        if (face) {
                            const PrRawString n = prFontFamilyName(face);
                            const PrStringView v = prRawStringView(&n);
                            name.assign(v.data, v.size);
                        }
                        std::fprintf(stderr, "%s, weight %g: U+%04X in %s \"%s\" does not draw as text (%s, glyph %u)\n",
                            mode, weight, unsigned(cp), where.c_str(), text.c_str(), name.c_str(), unsigned(glyph));
                    }
                    CHECK(draws);
                }
            prTextFontRelease(font);
        }
    prFontSetDestroy(fonts);
    prFontSystemDestroy(system);
}

// The intro tells the truth where it is read: the sheet covers the whole window, so it names no box below it (Glenn:
// "there is also no box below. :)"); and it names, as the rows draw them, the key that sends in this mode, and with
// hold_on_enter the key that holds (Glenn: "press cmd-? to send?"). Plants: the old intro; name the submit key in both
// modes.
void introIsTrue() {
    for (const auto& [mode, sheet] : sheetsInBothModes()) {
        const std::string& intro = sheet.intro;
        CHECK(intro.find("below") == std::string::npos && intro.find("box") == std::string::npos);
        std::string send, hold;
        for (const auto& section : sheet.sections)
            for (const auto& group : section.groups)
                for (const auto& row : group.rows) {
                    if (row.id == "send_now" && !row.keys.empty()) send = row.keys[0];
                    if (row.id == "hold" && !row.keys.empty()) hold = row.keys[0];
                }
        const bool holding = std::string(mode) == "hold_on_enter";
        CHECK(!send.empty() && intro.find(send + " sends") != std::string::npos);
        if (holding) CHECK(!hold.empty() && intro.find(hold + " queues") != std::string::npos);
        else CHECK(intro.find("queues") == std::string::npos);
        if (intro.find(send + " sends") == std::string::npos)
            std::fprintf(stderr, "%s: the intro \"%s\" does not say %s sends\n", mode, intro.c_str(), send.c_str());
    }
    // help.intro still replaces it.
    policy::Host host("client");
    std::string why;
    CHECK(host.adoptLayer("./help-overlay-test.bundle.json", R"({"version":1,"settings":{"help":{"intro":"Hello."}}})",
        why) != 0);
    HelpSheet sheet;
    CHECK(helpSheetOf(host, sheet, why) && sheet.intro == "Hello.");
}

#if defined(__APPLE__)
// On a Mac, keys read as a Mac keyboard prints them (Glenn, 2026-12-02: "When you are on a mac, you should show keys as
// on a mac.", "or on mac, shift-return :)", "again cmd-delete", "i have to whatever that key is on the left on my mac
// keyboard mate"): modifiers by their symbols, every other key by the word on it, never a menu glyph; send is
// "⌘ return", a new line "⇧ return", clearing the prompt one key "⌘ delete" (a Mac has no forward-delete key).
// Plants: Enter as "↩"; Backspace as "⌫"; Delete as "⌦" (two keys on the clear row).
void keysAsOnAMac() {
    for (const auto& [mode, sheet] : sheetsInBothModes()) {
        const bool holding = std::string(mode) == "hold_on_enter";
        for (const auto& [where, text] : sheetStrings(sheet))
            for (const char* glyph : {"↩", "↵", "⏎", "⌫", "⌦", "⎋", "⇥", "⌤"})
                if (text.find(glyph) != std::string::npos) {
                    std::fprintf(stderr, "%s: %s \"%s\" draws the menu glyph %s\n", mode, where.c_str(), text.c_str(), glyph);
                    CHECK(false);
                }
        auto keys = [&](const char* id) {
            for (const auto& section : sheet.sections)
                for (const auto& group : section.groups)
                    for (const auto& row : group.rows)
                        if (row.id == id) return row.keys;
            return std::vector<std::string>{};
        };
        CHECK(keys("send_now") == std::vector<std::string>{holding ? "⌘ return" : "return"});
        CHECK(keys("newline") == std::vector<std::string>{"⇧ return"});
        CHECK(keys("clear_draft") == std::vector<std::string>{"⌘ delete"});
        CHECK(keys("word_delete") == std::vector<std::string>{"⌥ delete"});
        CHECK(keys("stop") == std::vector<std::string>{"⌘ esc"});
        CHECK(sheet.closeKeys == std::vector<std::string>{"esc"});
    }
}
#endif

// On Linux and Windows keys read as a PC keyboard prints them (Glenn, 2026-12-02: "Make sure the windows help and linux
// help are translated to the actual typical PC keyboards, not mac."): words joined by "+", Command as Alt (style.h, by
// key position), never a Mac symbol or the Mac's "return", "delete" or "esc", every row listed back (help.unlisted []);
// the word keys are the Windows (Super) key's with mac mode (Option's place; Alt's arrows and Backspace are the
// window's) and Ctrl's without, the clipboard keys Alt's with mac mode and Ctrl's without (edit_keys.h), the help key is
// the "/" key, and the Mac's Command-Q row, which nothing binds on a PC, is not shown. macOS and iPad get the very
// sheet the window had before it named its platform. Plants: one table of names for every platform; join PC keys with
// nothing between them; drop _HELP_PC_SHIFTED; word keys on Alt on a PC; hide_app on a PC; "ios" read as a PC; mac
// mode's word or clipboard keys swapped for the other mode's.
void keysNamedForPlatform() {
    auto sheetOn = [](const char* platform, bool macMode = true) {
        policy::Host host("client");
        std::string why;
        CHECK(host.adoptLayer("./help-overlay-test.bundle.json", std::string(R"({"version":1,"settings":{"help":{"unlisted":[]},)") +
            R"("ui_flags":{"mac_mode":)" + (macMode ? "true" : "false") + "}}}", why) != 0 && why.empty());
        HelpSheet sheet;
        CHECK(helpSheetOf(host, sheet, why, platform));
        return sheet;
    };
    for (const char* platform : {"linux", "windows"}) {
        using Keys = std::vector<std::string>;
        const HelpSheet pc = sheetOn(platform, false);
        CHECK(rowOf(pc, "word_move") && rowOf(pc, "word_move")->keys == (Keys{"Ctrl+←", "Ctrl+→"}));
        CHECK(rowOf(pc, "word_delete") && rowOf(pc, "word_delete")->keys == (Keys{"Ctrl+Backspace", "Ctrl+Del"}));
        CHECK(rowOf(pc, "clipboard") && rowOf(pc, "clipboard")->keys == (Keys{"Ctrl+C", "Ctrl+X", "Ctrl+V"}));
        CHECK(rowOf(pc, "clear_draft") && rowOf(pc, "clear_draft")->keys == (Keys{"Alt+Backspace", "Alt+Del"}));
        const HelpSheet sheet = sheetOn(platform);
        for (const auto& [where, text] : sheetStrings(sheet)) {
            const bool key = where == "intro" || (where.size() > 4 && where.compare(where.size() - 4, 4, " key") == 0);
            if (!key) continue;
            for (const char* mac : {"⌘", "⌥", "⇧", "⌃", "◆", "↩", "⌫", "⌦", "⎋", "return", "delete", "esc", "page "})
                if (text.find(mac) != std::string::npos) {
                    std::fprintf(stderr, "%s: %s \"%s\" draws the Mac's %s\n", platform, where.c_str(), text.c_str(), mac);
                    CHECK(false);
                }
        }
        auto keys = [&](const char* id) {
            const HelpRow* row = rowOf(sheet, id);
            return row ? row->keys : std::vector<std::string>{};
        };
        CHECK(keys("overlay") == Keys{"Alt+`"});
        CHECK(rowOf(sheet, "help") == nullptr);   // no key opens help (2026-12-05)
        CHECK(keys("stop") == Keys{"Alt+Esc"});
        CHECK(keys("hold") == Keys{"Enter"} && keys("send_now") == Keys{"Alt+Enter"});
        CHECK(keys("newline") == Keys{"Shift+Enter"});
        CHECK(keys("clear_draft") == (Keys{"Alt+Backspace", "Alt+Del"}));
        CHECK(keys("word_move") == (Keys{"Super+←", "Super+→"}));
        CHECK(keys("word_delete") == (Keys{"Super+Backspace", "Super+Del"}));
        CHECK(keys("tab_select") == Keys{"Alt+1 … Alt+0"});
        CHECK(keys("tab_move") == (Keys{"Alt+Shift+PgUp", "Alt+Shift+PgDn"}));
        CHECK(keys("clipboard") == (Keys{"Alt+C", "Alt+X", "Alt+V"}));
        CHECK(keys("scroll_page") == (Keys{"PgUp", "PgDn"}));
        CHECK(rowOf(sheet, "hide_app") == nullptr);
        CHECK(sheet.closeKeys == Keys{"Esc"});
        CHECK(sheet.intro == "Type to talk to this tab's AI: Enter queues, Alt+Enter sends.");
    }
    // The Mac's sheet is the one asked for with no platform, on macOS and on iPad alike.
    policy::Host host("client");
    std::string why;
    const std::string none = host.decide({}, "app.help", "{}", why);
    CHECK(why.empty() && !none.empty());
    for (const char* platform : {"macos", "ios"})
        CHECK(host.decide({}, "app.help", std::string(R"({"platform":")") + platform + R"("})", why) == none);
    const HelpSheet mac = sheetOn("macos");
    CHECK(rowOf(mac, "help") == nullptr);   // no key opens help (2026-12-05)
    CHECK(rowOf(mac, "word_move") && rowOf(mac, "word_move")->keys == (std::vector<std::string>{"⌥←", "⌥→"}));
    CHECK(rowOf(mac, "hide_app") != nullptr && mac.closeKeys == std::vector<std::string>{"esc"});
    // Mac mode changes nothing on a Mac.
    const HelpSheet macOff = sheetOn("macos", false);
    CHECK(helpText(macOff) == helpText(mac));
}

} // namespace

int main(int argc, char** argv) {
    // --print [PLATFORM]: the shipped sheet as text, for a person or a log to read, its keys named for this machine's
    // keyboard or PLATFORM's (macos, ios, linux, windows).
    if ((argc == 2 || argc == 3) && std::strcmp(argv[1], "--print") == 0) {
        policy::Host host("client");
        HelpSheet sheet;
        std::string why;
        if (!helpSheetOf(host, sheet, why, argc == 3 ? argv[2] : style::kKeyboardPlatform)) return 1;
        std::printf("%s\n%s\n", sheet.intro.c_str(), helpText(sheet).c_str());
        return 0;
    }
    opensAndCloses();
    modal();
    theEscKeyIsATouchScreensEscape();
    popupOverADimmedWindow();
    stillFrames();
    scrolling();
    resize();
    wholeSheetFits();
    breakpoints();
    everyBindingOnTheSheet();
    reboundAndRegrouped();
    bannerPlan();
    bannerDrawn();
    bannerOff();
    everyCharacterDraws();
    introIsTrue();
    sheetFollowsTheConfig();
    versionShown();
    shippedEssentialsAndNoReload();
    modalOutlineIsTheCaret();
#if defined(__APPLE__)
    keysAsOnAMac();
#endif
    keysNamedForPlatform();
    if (failures) {
        std::fprintf(stderr, "help overlay tests: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("help overlay tests: all passed\n");
    return 0;
}
