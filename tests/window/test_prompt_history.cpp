// The prompt's history (src/prompt_history.h; view.cpp routePromptHistory; AGENTS.md "AI tabs"): in an AI tab's empty
// prompt Up recalls what the person sent in the session the tab shows, newest first, and Up and Down step through it
// while the prompt holds the unedited entry (Glenn, 2026-12-04: "In the prompt window, if the prompt is empty, can you
// plesae make up/down select through a list (with repeat) of things I have typed", "no wrap", "history is per-AI tab,
// per-session."). The pure history first, then the real FrameHost, View and layout over a fake link, the keys given
// as the platform gives them (host.event, then the tree for what it does not take):
//
//   - the list: the server's queue newest first, then the transcript's person entries newest first, a run once;
//   - Up from empty recalls the newest, Up steps older and stops at the oldest, Down steps newer and past the newest
//     gives the empty prompt; Down on an empty prompt does nothing; an empty history recalls nothing;
//   - the text shows in the frame of the press with the caret at its end, and stays still;
//   - held Up repeats on the OS's repeat (ui_flags prompt_history_repeat; off, one step a press);
//   - a draft is never replaced; an edit, deleting to empty, a caret moved in a multi-line entry, Escape and a session
//     switch end the browse, and Up and Down are the caret's again;
//   - Enter sends the recalled text as typed text would go;
//   - no step plays a cue; ui_flags prompt_history off leaves Up and Down to the caret; the keys are config's.
//
// No clock (the frames' time is made up), no process, no socket, no network.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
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
#include "pr/text_font.h"
#include "pr/ui.h"
#include "pr/ui_text_edit.h"

#include "frame_host.h"
#include "model.h"
#include "prompt_history.h"
#include "style.h"
#include "test_link_port.h"
#include "ui_compositor.h"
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
constexpr sync::SessionId kFirst = 1, kSecond = 2, kStella = 100;

using Key = PromptHistory::Key;

// --- The pure history ----------------------------------------------------------------------------------------------

// The list: the queue (newest last there) before the transcript, each newest first, a run of one text once, and only the
// person's entries. Plant: read the transcript oldest first; the order check fails.
void listIsNewestFirstAndRunsOnce() {
    Tab tab{};
    tab.transcript = {{EntryKind::Person, "one"}, {EntryKind::AI, "reply"}, {EntryKind::Person, "two"},
                      {EntryKind::Person, "two"}, {EntryKind::Notice, "note"}, {EntryKind::Person, "/info"}};
    tab.queue = {"queued old", "queued new"};
    CHECK(promptHistoryOf(tab) == (std::vector<std::string>{"queued new", "queued old", "/info", "two", "one"}));
    CHECK(promptHistoryOf(Tab{}).empty());
}

// Up from empty, Up to the oldest and no further, Down back and past the newest to empty, Down on empty nothing; each
// press that changes nothing says so. Plants: wrap at the oldest; Down on empty recall the oldest.
void stepsAndStopsAtBothEnds() {
    PromptHistory h;
    const std::vector<std::string> list{"c", "b", "a"};
    std::string draft;
    const auto press = [&](Key k) {
        const auto s = h.key(k, {1, 1, draft, true}, list);
        if (s.changed) draft = s.draft;
        return s;
    };
    auto s = press(Key::Newer);
    CHECK(!s.taken && !s.changed && draft.empty());
    s = press(Key::Older);
    CHECK(s.taken && s.changed && draft == "c" && h.browsing() && h.index() == 0);
    press(Key::Older);
    press(Key::Older);
    CHECK(draft == "a" && h.index() == 2);
    s = press(Key::Older);              // the oldest: taken, nothing moves
    CHECK(s.taken && !s.changed && draft == "a" && h.index() == 2);
    press(Key::Newer);
    CHECK(draft == "b");
    press(Key::Newer);
    CHECK(draft == "c");
    s = press(Key::Newer);              // past the newest: the empty prompt, the browse over
    CHECK(s.taken && s.changed && draft.empty() && !h.browsing());
    s = press(Key::Newer);
    CHECK(!s.taken && !s.changed);
}

// An empty history recalls nothing and takes nothing. Plant: take Up anyway; the check fails.
void emptyHistoryRecallsNothing() {
    PromptHistory h;
    const auto s = h.key(Key::Older, {1, 1, "", true}, {});
    CHECK(!s.taken && !s.changed && !h.browsing());
}

// A draft is never replaced; an edit, deleting to empty, another tab or session end the browse; a caret moved ends a
// multi-line entry's browse and not a one-line one's. Plants: drop the draft check; keep a browse through an edit.
void draftsAndEditsAreKept() {
    const std::vector<std::string> list{"two\nlines", "one"};
    PromptHistory h;
    auto s = h.key(Key::Older, {1, 1, "mine", true}, list);
    CHECK(!s.taken && !s.changed);
    s = h.key(Key::Older, {1, 1, "", true}, list);
    CHECK(s.draft == "two\nlines");
    s = h.key(Key::Older, {1, 1, "two\nlines", false}, list);     // the caret moved in a multi-line entry
    CHECK(!s.taken && !h.browsing());
    s = h.key(Key::Older, {1, 1, "", true}, list);
    s = h.key(Key::Older, {1, 1, s.draft, true}, list);
    CHECK(s.draft == "one");
    s = h.key(Key::Older, {1, 1, "one", false}, list);            // a one-line entry: the caret's place is no edit
    CHECK(s.taken && h.browsing());
    s = h.key(Key::Newer, {1, 1, "one!", true}, list);           // edited
    CHECK(!s.taken && !h.browsing());
    for (const auto& other : {PromptHistory::Place{2, 1, "two\nlines", true}, PromptHistory::Place{1, 2, "two\nlines", true},
                              PromptHistory::Place{1, 1, "", true}}) {
        PromptHistory g;
        (void)g.key(Key::Older, {1, 1, "", true}, list);
        g.observe(other);
        CHECK(!g.browsing());
    }
}

// --- The window ----------------------------------------------------------------------------------------------------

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
    PrVec2 extent{1600, 1000};
    // Rowan's two sessions, each the person's prompts in it, oldest first; stella has one session with none.
    std::map<sync::SessionId, std::vector<std::string>> sessions;
    int cues = 0;

    explicit Window(std::map<sync::SessionId, std::vector<std::string>> s) : sessions(std::move(s)) {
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
        view.idiom = "desktop";
        host.model = &model;
        host.view = &view;
        host.ui = ui;
        host.connect(&link, "server.test");
        view.playChirp = [this](const Chirp&) { ++cues; };
        publish();
        frames(3);
        model.select_tab(tabOf("rowan"));
        frames(3);
        view.showSession(kFirst);
        frames(3);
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
        for (const auto& [id, prompts] : sessions) {
            auto v = std::make_shared<sync::SessionView>();
            v->id = id;
            v->info = {"rowan", "claude", "", "", ""};
            for (const auto& p : prompts) {
                v->entries.push_back(std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::Person, p, true}));
                v->entries.push_back(std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::AI, "ok", true}));
            }
            views.push_back(v);
        }
        auto stella = std::make_shared<sync::SessionView>();
        stella->id = kStella;
        stella->info = {"stella", "claude", "", "", ""};
        views.push_back(stella);
        link.state.phase = sync::LinkPhase::Connected;
        link.state.heardMsAgo = 0;
        link.state.sessions = sync::Sessions(views);
        link.state.sessions.setAIs({{"rowan", {}}, {"stella", {}}});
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
    std::size_t tabOf(const std::string& name) const {
        for (std::size_t i = 0; i < model.tab_count(); ++i)
            if (model.tab(i).kind == TabKind::AI && model.tab(i).name == name) return i;
        return model.tab_count();
    }
    const Tab& ai() const { return model.tab(model.active()); }
    std::string textOf(PrLayoutNode node) const {
        if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, node)) return {};
        if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
            const auto t = prLayoutNodeText(tree, node);
            return std::string(t.data, t.size);
        }
        std::string out;
        for (PrLayoutNode n = prLayoutNodeFirstChild(tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            out += textOf(n);
        return out;
    }
    // What the prompt shows this frame, and whether its caret stands at the end with nothing selected.
    // An empty prompt's text area holds one space for its line's height.
    std::string shown() const {
        const auto t = textOf(view.prompt);
        return t == " " ? std::string() : t;
    }
    bool caretAtEnd() const {
        const auto s = prUiTextEditSelection(ui, view.prompt);
        return s.anchor == s.caret && s.caret == shown().size();
    }
    bool input(PrAppEvent e) {
        e.time = time;
        const bool taken = host.event(e);
        if (!taken) prUiPushEvent(ui, kPrUiViewportMain, &e);
        return taken;
    }
    // A key's press (and `repeats` repeats, a frame each) with a frame, then its lift with a frame.
    void key(PrAppKey k, PrAppKeyCode code, int repeats = 0, PrAppModifierFlags modifiers = 0) {
        PrAppEvent e{};
        e.kind = PrAppEventKind_KeyDown;
        e.modifiers = modifiers;
        e.keyboard.key = k;
        e.keyboard.code = code;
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
    void up(int repeats = 0) { key(PrAppKey_Up, PrAppKeyCode_ArrowUp, repeats); }
    void down(int repeats = 0) { key(PrAppKey_Down, PrAppKeyCode_ArrowDown, repeats); }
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
    void backspace(int n) {
        for (int i = 0; i < n; ++i) key(PrAppKey_Backspace, PrAppKeyCode_Backspace);
    }
    void layer(const std::string& settings) {
        std::string why;
        CHECK(view.application->adoptLayer("./prompt-history-test.bundle.json",
                                           R"({"version":1,"settings":)" + settings + "}", why) != 0 && why.empty());
        if (!why.empty()) std::fprintf(stderr, "adoptLayer: %s\n", why.c_str());
        frames(2);
    }
};

std::map<sync::SessionId, std::vector<std::string>> twoSessions() {
    return {{kFirst, {"first", "second", "second", "third"}}, {kSecond, {"other session"}}};
}

// Up, Up, Up, Up through the session's prompts (the repeated one once), stopping at the oldest; Down back and past the
// newest to the empty prompt; each text in the prompt and the draft in the frame of the press, the caret at its end,
// and no cue on any press. Plants: recall on the lift (the text a frame late); wrap at the oldest; play the step cue on
// a step.
void upAndDownStepThroughTheSession() {
    Window w(twoSessions());
    CHECK(w.ai().name == "rowan" && w.ai().draft.empty());
    const int cues = w.cues;
    const auto at = [&](const std::string& want) {
        const bool ok = w.ai().draft == want && w.shown() == want && w.caretAtEnd();
        if (!ok) std::fprintf(stderr, "want \"%s\", draft \"%s\", shown \"%s\"\n", want.c_str(), w.ai().draft.c_str(),
                              w.shown().c_str());
        return ok;
    };
    // The frame of the press, before the lift.
    PrAppEvent e{};
    e.kind = PrAppEventKind_KeyDown;
    e.keyboard.key = PrAppKey_Up;
    e.keyboard.code = PrAppKeyCode_ArrowUp;
    CHECK(w.input(e));
    w.frame();
    CHECK(at("third"));
    e.kind = PrAppEventKind_KeyUp;
    w.input(e);
    w.frame();
    CHECK(at("third"));
    w.up();
    CHECK(at("second"));
    w.up();
    CHECK(at("first"));
    w.up();                              // the oldest: nothing moves
    CHECK(at("first"));
    w.up(3);
    CHECK(at("first"));
    w.down();
    CHECK(at("second"));
    w.down();
    CHECK(at("third"));
    w.down();                            // past the newest
    CHECK(at(""));
    w.down();
    CHECK(at(""));
    CHECK(w.cues == cues);
}

// Still frames: from the press on, the prompt shows the recalled text on every frame, the same text in the same box.
// Plant: recall on the lift; the press's frames show the empty prompt.
void theRecallIsStill() {
    Window w(twoSessions());
    PrAppEvent e{};
    e.kind = PrAppEventKind_KeyDown;
    e.keyboard.key = PrAppKey_Up;
    e.keyboard.code = PrAppKeyCode_ArrowUp;
    w.input(e);
    w.frame();
    const auto box = prLayoutRectToPx(prLayoutNodeBounds(w.tree, w.view.promptBox, PrLayoutCoordinates_Viewport));
    int changed = 0;
    for (int i = 0; i < 20; ++i) {
        if (i == 1) {
            e.kind = PrAppEventKind_KeyUp;
            w.input(e);
        }
        const auto now = prLayoutRectToPx(prLayoutNodeBounds(w.tree, w.view.promptBox, PrLayoutCoordinates_Viewport));
        changed += w.shown() != "third" || !w.caretAtEnd() || std::memcmp(&now, &box, sizeof(PrRect)) != 0;
        w.frame();
    }
    CHECK(changed == 0);
}

// A held Up steps on each repeat; with ui_flags prompt_history_repeat off a held key steps once. Plant: ignore repeats
// (bindings fire on press only); the first check fails.
void heldKeysRepeat() {
    Window w(twoSessions());
    w.up(2);                             // the press and two repeats: third, second, first
    CHECK(w.ai().draft == "first");
    w.down(1);
    CHECK(w.ai().draft == "third");
    w.down();
    CHECK(w.ai().draft.empty());
    w.layer(R"({"ui_flags":{"prompt_history_repeat":false}})");
    w.up(2);
    CHECK(w.ai().draft == "third" && w.view.promptHistory.browsing());
}

// A draft is never replaced: Up and Down in a prompt with text move its caret. Plant: drop the empty-prompt check.
void aDraftIsNeverReplaced() {
    Window w(twoSessions());
    w.type('h');
    w.type('i');
    w.up();
    w.down();
    CHECK(w.ai().draft == "hi" && !w.view.promptHistory.browsing());
}

// Editing the recalled text ends the browse, and Up then moves the caret: the edited text is kept. Deleting it to
// empty ends it too, and the next Up starts again at the newest. Plant: keep browsing through an edit (no observe).
void anEditEndsTheBrowse() {
    Window w(twoSessions());
    w.up();
    w.up();
    CHECK(w.ai().draft == "second");
    w.type('!');
    CHECK(w.ai().draft == "second!" && !w.view.promptHistory.browsing());
    w.up();
    w.down();
    CHECK(w.ai().draft == "second!");
    w.backspace(7);
    CHECK(w.ai().draft.empty());
    w.up();
    CHECK(w.ai().draft == "third");
}

// A multi-line entry: a caret moved in it ends the browse and Up is the caret's; a one-line entry keeps browsing after
// Left. Plant: ignore the caret; the multi-line check fails.
void aCaretMovedInAMultiLineEntryEndsIt() {
    Window w({{kFirst, {"one line", "two\nlines"}}});
    w.up();
    CHECK(w.ai().draft == "two\nlines");
    w.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    w.up();
    CHECK(w.ai().draft == "two\nlines" && !w.view.promptHistory.browsing());
    Window v({{kFirst, {"older", "one line"}}});
    v.up();
    v.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    v.up();
    CHECK(v.ai().draft == "older");
}

// Switching the session the tab shows while browsing ends the browse; each session has its own list (and its own
// draft, sync/mirror.h), the recalled text staying with the session it was recalled in, as the person's draft; an AI
// whose session holds nothing recalls nothing. The switch brings the session's own draft, which ends the browse by
// itself; the session in the browse's key is planted in draftsAndEditsAreKept. Plant: a list of the queue alone (no
// transcript); the second session's Up recalls nothing.
void eachSessionHasItsOwnHistory() {
    Window w(twoSessions());
    w.up();
    CHECK(w.ai().draft == "third");
    w.view.showSession(kSecond);
    w.frames(3);
    CHECK(!w.view.promptHistory.browsing() && w.ai().draft.empty());
    w.up();
    CHECK(w.ai().draft == "other session");
    w.up();
    CHECK(w.ai().draft == "other session");
    w.down();
    CHECK(w.ai().draft.empty());
    w.view.showSession(kFirst);
    w.frames(3);
    CHECK(w.ai().draft == "third" && !w.view.promptHistory.browsing());
    w.up();
    CHECK(w.ai().draft == "third");
    // Stella's session holds nothing: Up recalls nothing.
    w.model.select_tab(w.tabOf("stella"));
    w.frames(3);
    w.up();
    CHECK(w.ai().name == "stella" && w.ai().draft.empty() && !w.view.promptHistory.browsing());
}

// Escape ends the browse and leaves the text. Plant: let Escape pass without ending it; the browse check fails.
void escapeEndsTheBrowse() {
    Window w(twoSessions());
    w.up();
    w.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    CHECK(!w.view.promptHistory.browsing() && w.ai().draft == "third");
}

// Enter sends the recalled text as typed text goes (Enter queues it in the bubble, the empty Enter sends it), and the
// prompt is empty after. Plant: swallow Enter while browsing; the draft check fails.
void enterSendsTheRecalledText() {
    Window w(twoSessions());
    w.up();
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    CHECK(w.ai().draft.empty() && !w.view.promptHistory.browsing());
    CHECK(w.ai().held == "third" || (!w.link.sent.empty() && w.link.sent.back().text == "third"));
}

// Submit an actual server command between two messages. Its answer does not add a Person entry. Recall may
// edit the draft only: it must neither send the command again nor add another history entry.
void submittedCommandStaysBetweenMessages() {
    Window w({{kFirst, {"before"}}, {kSecond, {"elsewhere"}}});
    w.model.set_draft(w.model.active(), "/info");
    w.view.prompted = ~std::size_t(0);
    w.frames(2);
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    CHECK(w.ai().draft.empty());
    CHECK(!w.link.sent.empty() && w.link.sent.back().text == "/info");
    w.sessions[kFirst].push_back("after");
    w.publish();
    w.frames(3);
    const auto sent = w.link.sent.size();
    w.up();
    CHECK(w.ai().draft == "after");
    w.up();
    CHECK(w.ai().draft == "/info" && w.shown() == "/info");
    w.up();
    CHECK(w.ai().draft == "before");
    w.down();
    CHECK(w.ai().draft == "/info" && w.link.sent.size() == sent);
    w.view.showSession(kSecond);
    w.frames(3);
    w.up();
    CHECK(w.ai().draft == "elsewhere");
    w.up();
    CHECK(w.ai().draft == "elsewhere");
    w.view.showSession(kFirst);
    w.frames(3);
    CHECK(w.ai().draft == "/info" && !w.view.promptHistory.browsing());
}

void secretDialogSubmissionStaysOutOfHistory() {
    struct TestSecrets final : Secrets {
        SecretAsk ask{1, "fixture", "fixture", "", ""};
        bool open = false, submitted = false;
        bool openVault(std::string_view action, std::string_view name) override {
            open = action == "set" && name == "fixture";
            return open;
        }
        const SecretAsk* showing() override { return open ? &ask : nullptr; }
        std::string_view typed() override { return "fixture-only"; }
        void type(std::string_view) override {}
        void submit() override { submitted = true; open = false; }
        void cancel() override { open = false; }
    } secrets;
    Window w(twoSessions());
    w.view.secrets = &secrets;
    w.model.set_draft(w.model.active(), "/secrets set fixture");
    w.view.prompted = ~std::size_t(0);
    w.frames(2);
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    CHECK(secrets.open);
    w.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    CHECK(secrets.submitted && w.ai().draft.empty());
    const auto history = w.view.promptCommands.entries(w.ai(), kFirst);
    CHECK(history == (std::vector<std::string>{"/secrets set fixture", "third", "second", "first"}));
}

void commandsKeepTheirPlaceAcrossQueueDelivery() {
    Tab tab{};
    tab.transcript = {{EntryKind::Person, "first", 0, 10}};
    tab.queue = {"queued"};
    PromptCommands commands;
    commands.add(tab.id, kFirst, PromptCommands::position(tab, 1), "/account");
    // A previously undisplayed older page and the queued and in-flight messages arrive, then a newer prompt.
    tab.queue.clear();
    tab.transcript = {{EntryKind::Person, "old page", 0, 2}, {EntryKind::Person, "first", 0, 10},
                      {EntryKind::Person, "queued", 0, 12}, {EntryKind::Person, "sending", 0, 14},
                      {EntryKind::Person, "new", 0, 16}};
    commands.add(tab.id, kFirst, PromptCommands::position(tab, 0), "/goal investigate", "investigate");
    tab.queue = {"investigate"};
    CHECK(commands.entries(tab, kFirst) == (std::vector<std::string>{
        "/goal investigate", "new", "/account", "sending", "queued", "first", "old page"}));
    CHECK(commands.entries(tab, kSecond) == promptHistoryOf(tab));
}

// ui_flags prompt_history off: Up in the empty prompt recalls nothing. And the keys are config's: bound to Page Up/Down
// the arrows recall nothing and Page Up does. Plants: ignore the flag; read the arrows from code.
void flagAndKeysAreConfig() {
    Window w(twoSessions());
    w.layer(R"({"ui_flags":{"prompt_history":false}})");
    w.up();
    CHECK(w.ai().draft.empty());
    Window v(twoSessions());
    v.layer(R"({"ui_keys":{"history_previous":"PageUp","history_next":"PageDown"}})");
    v.up();
    CHECK(v.ai().draft.empty());
    v.key(PrAppKey_PageUp, PrAppKeyCode_PageUp);
    CHECK(v.ai().draft == "third");
}

} // namespace

int main() {
    listIsNewestFirstAndRunsOnce();
    stepsAndStopsAtBothEnds();
    emptyHistoryRecallsNothing();
    draftsAndEditsAreKept();
    upAndDownStepThroughTheSession();
    theRecallIsStill();
    heldKeysRepeat();
    aDraftIsNeverReplaced();
    anEditEndsTheBrowse();
    aCaretMovedInAMultiLineEntryEndsIt();
    eachSessionHasItsOwnHistory();
    escapeEndsTheBrowse();
    enterSendsTheRecalledText();
    submittedCommandStaysBetweenMessages();
    commandsKeepTheirPlaceAcrossQueueDelivery();
    secretDialogSubmissionStaysOutOfHistory();
    flagAndKeysAreConfig();
    if (failures) {
        std::fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    std::printf("prompt history: all passed\n");
    return 0;
}
