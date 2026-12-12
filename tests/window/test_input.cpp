// The window's input, headless: the nexus view built over a Prax UI context and Studio Kit with no window and no GPU,
// fed events as the window would feed them, with the model checked after each. Frames carry a
// made-up clock (from 1000 s), never the real one. Text is set in the system's fonts, so these are functional tests.

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <sstream>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <regex>
#include <thread>
#include <initializer_list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "pr/compress_select.h"
#include "pr/font_set.h"
#include "pr/kit.h"
#include "pr/kit_panel.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/png.h"
#include "pr/draw.h"
#include "pr/path.h"
#include "pr/path_stroke.h"
#include "pr/text.h"
#include "pr/ui.h"
#include "pr/ui_text_edit.h"

#include "test_link_port.h"
#include "ui_compositor.h"

#include "model.h"
#include "style.h"
#include "tab_order.h"
#include "offscreen.h"
#include "frame_host.h"
#include "view.h"
#include "bus_line.h"
#include "peer_talk.h"
#include "credits_bubble.h"
#include "pending_dash.h"
#include "policy/stale.h"
#ifdef NEXUS_TAKE_QUEUE_SHOT
#include "policy/host.h"
#include "server/supervisor.h"
#endif

namespace {

using namespace nexus;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

std::string shown(const std::string& s) {
    std::string out = "\"";
    for (char c : s)
        out += c == '\n' ? std::string("\\n") : std::string(1, c);
    return out + "\"";
}

// Events as the window gets them: a key (KeyDown, KeyUp), text (Text, CompositionUpdate, CompositionEnd), a pointer at
// `at`, and a scroll by `delta` px at `at`.
PrAppEvent keyEvent(PrAppEventKind kind, PrAppKey key, PrAppKeyCode code = 0, PrAppModifierFlags modifiers = 0) {
    PrAppEvent e{};
    e.kind = kind;
    e.modifiers = modifiers;
    e.keyboard.key = key;
    e.keyboard.code = code;
    return e;
}

PrAppEvent textEvent(PrAppEventKind kind, PrStringView text, PrAppModifierFlags modifiers = 0) {
    PrAppEvent e{};
    e.kind = kind;
    e.modifiers = modifiers;
    e.input.text = text;
    return e;
}

PrAppEvent pointerEvent(PrAppEventKind kind, PrVec2 at) {
    PrAppEvent e{};
    e.kind = kind;
    e.pointer.position = at;
    return e;
}

PrAppEvent scrollEvent(PrVec2 at, PrVec2 delta) {
    PrAppEvent e{};
    e.kind = PrAppEventKind_Scroll;
    e.scroll.position = at;
    e.scroll.delta = delta;
    e.scroll.unit = PrAppScrollUnit_Pixel;
    return e;
}

std::vector<AIInfo> aisNamed(std::size_t count) {
    std::vector<AIInfo> out;
    for (std::size_t i = 0; i < count; ++i)
        out.push_back(AIInfo{"f" + std::to_string(i + 1), "m"});
    return out;
}

// An AI's tab title in the shipped profile: its name with the first letter capitalised (policy/rules/config.json
// centered_account_menu, policy/rules/client/window.star tab_titles).
std::string titled(const std::string& name) {
    std::string out = name;
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = char(out[0] - 'a' + 'A');
    return out;
}

// The terminal tabs' shells with no process: it records what the view asks of it.
struct FakeTerminals final : Terminals {
    std::set<std::size_t> running;              // opened and not closed
    std::vector<std::size_t> closed;            // in the order closed
    std::vector<std::size_t> shown;             // the ids shown, one per round
    std::map<std::size_t, int> updates;         // rounds each was serviced without showing
    std::set<std::size_t> finished;             // ids whose shell has ended
    std::map<std::size_t, std::string> titles;
    PrLayoutNode parent = kPrLayoutNodeNone;    // the parent the last show was given
    float scale = 1;
    bool refuse = false;                        // open fails

    bool open(std::size_t id) override {
        if (refuse)
            return false;
        running.insert(id);
        return true;
    }
    void close(std::size_t id) override {
        running.erase(id);
        closed.push_back(id);
    }
    // With `ui`, the one that shows takes the focus as a terminal does (terminals.cpp PraxTerminals::show, then Prax's
    // terminal.cpp prTerminalFrame): one not focused asks for the focus; its view is the first element under the
    // parent, with key 0; the request stands until the focus is within the view; and it counts itself focused, so that
    // what is typed goes to it (PraxTerminals::hold, deliver), while the focus is within the view.
    PrUi* ui = nullptr;
    PrLayoutNode node = kPrLayoutNodeNone;
    bool focused = false;
    bool asked = false;

    void show(std::size_t id, PrLayoutNode p) override {
        shown.push_back(id);
        parent = p;
        if (ui == nullptr)
            return;
        if (!focused)
            asked = true;
        const PrLayoutStyle style = prLayoutStyleDefault();
        node = prUiElement(ui, p, 0, prLayoutStyleIntern(prUiTree(ui), &style), PrUiFlag_Pressable | PrUiFlag_Focusable);
        if (asked) {
            if (prUiIsFocusWithin(ui, node))
                asked = false;
            else
                prUiSetFocus(ui, node);
        }
        focused = prUiIsFocusWithin(ui, node);
    }
    void update(std::size_t id) override { ++updates[id]; }
    bool ended(std::size_t id) override { return finished.count(id) != 0; }
    std::map<std::size_t, std::string> problems;    // tabs whose shell cannot run here (on Windows: no WSL2)
    std::string problem(std::size_t id) override { return problems.count(id) ? problems[id] : std::string(); }
    std::string title(std::size_t id) override { return titles.count(id) ? titles[id] : std::string(); }
    void setTextScale(float k) override { scale = k; }
    // Undo close (terminal_undo.h): with `reopens`, a running shell is kept when its tab closes, as the Mac's and the
    // server's are; without it, Command-W ends it at once, as the fake did before.
    bool reopens = false;
    std::vector<std::pair<std::size_t, std::size_t>> rekeys;   // each rekey, from and to, in order
    bool reopenable(std::size_t id) override {
        return reopens && running.count(id) != 0 && finished.count(id) == 0 && problems.count(id) == 0;
    }
    bool rekey(std::size_t from, std::size_t to) override {
        if (running.erase(from) == 0) return false;
        running.insert(to);
        if (auto t = titles.find(from); t != titles.end()) {
            titles[to] = t->second;
            titles.erase(from);
        }
        if (finished.erase(from) != 0) finished.insert(to);
        rekeys.emplace_back(from, to);
        return true;
    }
};

// The sprint tab's page with no page: it records what the view asks of it, and shows a page or gives `problem`.
struct FakeBoard final : Board {
    bool page = true;                           // show() declares a page; otherwise it gives `problem`
    std::string problem = "the board is down; run `nova-sprint up`";
    int shows = 0;                              // rounds the sprint tab showed
    int hiddens = 0;                            // rounds it did not
    PrVec2 extent{};                            // the extent the last show was given
    float scale = 1;
    bool ready = true;
    bool prepared() override { return ready; }
    bool failedLoad = false;                    // the problem is a page that failed to load
    bool loadFailed() const override { return failedLoad; }
    int homes = 0;                              // times the sprint tab was chosen (Board::home)
    int reloads = 0;                            // reloads asked for (Board::reload, Command-R)

    bool show(PrLayoutNode, PrVec2 e, std::string* why) override {
        ++shows;
        extent = e;
        if (!page)
            *why = problem;
        return page;
    }
    void hidden() override { ++hiddens; }
    void setTextScale(float k) override { scale = k; }
    void home() override { ++homes; }
    void reload() override { ++reloads; }
};

// A window with no window: the view, its model of two AIs (or as many as asked), and a kit over a UI context over
// a layout tree. With `sprint`, the sprint tab stands first, as in the app.
struct Harness {
    Model model;
    PrFontSystem* system = prFontSystemCreate(PrFontSystemBackend_Default);
    PrFontSet* fonts = prFontSetCreate(nullptr);
    PrTextShaper* shaper = prTextShaperCreate(PrTextShaperBackend_Default);
    PrLayoutTree* tree = nullptr;
    PrUi* ui = nullptr;
    PrKit* kit = nullptr;
    Look look;
    FakeTerminals terminals;
    FakeBoard board;
    View view;
    PrAppDisplay display = prAppDisplayDefault();
    PrAppUserPreferences preferences{};
    double time = 1000;
    PrVec2 extent{1000, 780};
    int hides = 0;      // hide requests reaching the host seam (View::hide), which the overlay connects to hideOverlay
    int stops = 0;      // stop requests (View::stop)
    int stopAlls = 0;   // /stop all requests (View::stopAll)
    int quits = 0;      // /quit requests (View::quit), which main.cpp connects to stopping the app loop
    int saves = 0;      // tab order saves asked for after a move (View::moved)
    uint32_t rounds = 8; // the most rounds a frame runs

    Harness() : Harness(std::vector<AIInfo>{AIInfo{"alex", "m1"}, AIInfo{"emma", "m2"}}) {}

    // With `overlay`, the window is drawn as the see-through overlay is.
    explicit Harness(const std::vector<AIInfo>& ais, bool overlay = false, bool sprint = false)
            : model(ais, sprint ? std::vector<std::string>{"Dashboard"} : std::vector<std::string>{}) {
        prFontSetSetSystem(fonts, system);
        prFontSetSetDefaultFamily(fonts, prFontFamilyGeneric(PrFontGeneric_SystemUi));
        PrLayoutTreeDesc desc{.shaper = shaper, .targetPixelRatio = 1};
        tree = prLayoutTreeCreate(&desc);
        ui = createUi(tree);
        look.overlay = overlay;
        PrKitTheme theme = windowTheme(fonts, overlay);
        kit = prKitCreate(ui, &theme);
        view.model = &model;
        view.look = &look;
        view.terminals = &terminals;
        view.board = &board;
        view.extent = PrVec2{1000, 780};
        view.hide = [this] { ++hides; };
        view.stop = [this] { ++stops; };
        view.stopAll = [this] { ++stopAlls; };
        view.quit = [this] { ++quits; };
        view.moved = [this] { ++saves; };
        // Pictures load at once, inside the round that wants them, so that a test that is not about loads sees each
        // one by its next frame; the tests of loads keep them (HandPictures).
        view.pictureLoads.runner = [](std::function<void()> job) { job(); };
        frame();
        frame();
    }

    ~Harness() {
        prKitDestroy(kit);
        destroyUi(ui);
        prLayoutTreeDestroy(tree);
        prTextShaperDestroy(shaper);
        prFontSetDestroy(fonts);
        prFontSystemDestroy(system);
    }

    // Writes `from` over the watched policy file `to`, waits on the clock for the watcher to adopt it (its thread reads
    // every 250 ms), then runs one frame, which reads it; false when the watcher did not adopt it in time. No frames
    // while it waits: the window's clock is the frames' (1/60 s each), and a wait that drew frames as fast as the host
    // ran them moved it by a different amount each run, by minutes on an idle host, so what the test did next met a
    // different window each time (window_group_drag, 2026-12-03: at 1434 s on the window's clock the first of four
    // shortcuts opened no tab, 1 run in 2 on a Linux bench with the wait's sleep taken out, 1 in 3 on captain at -j 32).
    bool rewriteWatched(const std::string& from, const std::string& to,
        std::chrono::milliseconds limit = std::chrono::seconds(3)) {
        const auto before = view.application->refresh();
        std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing);
        const auto until = std::chrono::steady_clock::now() + limit;
        while (view.application->refresh() == before) {
            if (std::chrono::steady_clock::now() >= until) {
                std::fprintf(stderr, "  the policy watcher did not adopt %s within %lld ms\n", from.c_str(),
                    static_cast<long long>(limit.count()));
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        frame();
        return true;
    }

    void conversationOn(const char* idiom) {
        view.idiom = idiom;
        view.phoneMenu = false;    // a phone opens on its list of AIs until a conversation is selected
    }

    void frame() {
        beginWindowFrame(view, kit, fonts);
        time += 1.0 / 60;
        view.time = time;   // as the window's beginFrame gives it the frame's time
        PrUiFrameDesc desc{
            .time = time,
            .delta = 1.0 / 60,
            .extent = extent,
            .maxRounds = rounds,
            .display = display,
            .preferences = preferences,
        };
        // Under a surface that fills the viewport, as Prax's studio window builds the app's round (studio_window.cpp
        // build), so that the window is not the tree's root, as in the app.
        prUiFrame(ui, &desc, [](void* context, PrUi*, const PrUiRound*) {
            Harness& h = *static_cast<Harness*>(context);
            PrKitPanelStyle style{
                .box = {.overflow = PrKitOverflow_Clip, .place = {.width = prKitPercent(100), .height = prKitPercent(100)}},
                .background = PrKitBackground(h.look.overlay ? PrKitBackground_None : PrKitBackground_App),
            };
            buildWindow(h.view, h.kit, prKitPanel(h.kit, kPrLayoutNodeNone, {}, style));
        }, this);
    }

    // Queues an event as the window does: to the context's main viewport, as it arrives (Caps Lock and all), a key for a
    // focused text field read as mac mode has it first (frame_host.h editKeyTaken, FrameHost::event's last step).
    void push(PrAppEvent e) {
        e.time = time;
        if (editKeyTaken(view, ui, e)) return;
        prUiPushEvent(ui, kPrUiViewportMain, &e);
    }

    void key(PrAppKey k, PrAppKeyCode code, PrAppModifierFlags modifiers = 0, const char* text = nullptr) {
        PrStringView typed = text != nullptr ? PrStringView{text, std::char_traits<char>::length(text)} : PrStringView{};
        push(keyEvent(PrAppEventKind_KeyDown, k, code, modifiers));
        if (typed.size != 0)
            push(textEvent(PrAppEventKind_Text, typed, modifiers));
        push(keyEvent(PrAppEventKind_KeyUp, k, code, modifiers));
        frame();
    }

    void type(const char* text, PrAppModifierFlags modifiers = 0) {
        for (const char* c = text; *c != 0; ++c) {
            push(keyEvent(PrAppEventKind_KeyDown, PrAppKey(*c), 0, modifiers));
            push(textEvent(PrAppEventKind_Text, PrStringView{c, 1}, modifiers));
            push(keyEvent(PrAppEventKind_KeyUp, PrAppKey(*c), 0, modifiers));
            frame();
        }
    }

    void enter(PrAppModifierFlags modifiers = 0) {
        key(PrAppKey_Enter, PrAppKeyCode_Enter, modifiers);
    }

    // Command-digit as macOS sends it: the digit as the key, its code, and no text (a Command chord types none).
    void commandDigit(int digit, PrAppModifierFlags extra = 0) {
        PrAppKeyCode code = digit == 0 ? PrAppKeyCode_Digit0 : PrAppKeyCode(PrAppKeyCode_Digit1 + digit - 1);
        key(PrAppKey('0' + digit), code, PrAppModifierFlags(style::kCommand | extra));
    }

    const Tab& active() const {
        return model.tab(model.active());
    }

    // The transcript's entries, at the last layout: the children of its column.
    std::vector<PrLayoutNode> entries() const {
        std::vector<PrLayoutNode> out;
        PrLayoutNode column = view.conversation ? view.conversation : prLayoutNodeFirstChild(tree, view.transcript);
        for (PrLayoutNode n = prLayoutNodeFirstChild(tree, column); n != kPrLayoutNodeNone;
                n = prLayoutNodeNextSibling(tree, n))
            out.push_back(n);
        return out;
    }

    PrRect bounds(PrLayoutNode node) const {
        return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    }

    float height(PrLayoutNode node) const {
        PrRect b = bounds(node);
        return b.bottom - b.top;
    }

    // The height of the prompt's text, and of the transcript's first entry, at the last layout.
    float promptTextHeight() const {
        return height(prLayoutNodeFirstChild(tree, view.prompt));
    }
    float firstEntryHeight() const {
        std::vector<PrLayoutNode> e = entries();
        return e.empty() ? 0 : height(e.front());
    }

    // The window: the surface's one child (frame).
    PrLayoutNode window() const {
        return prLayoutNodeFirstChild(tree, prLayoutTreeRoot(tree));
    }
    // The native tab nodes from the last layout, in model order across all strips.
    std::vector<PrLayoutNode> tabs() const { return view.tabNodes; }

    // The actual text leaf, which inherits the Prax label's foreground.
    PrLayoutNode findText(PrLayoutNode node, const std::string& text) const {
        if (node == kPrLayoutNodeNone) return kPrLayoutNodeNone;
        if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
            const PrStringView t = prLayoutNodeText(tree, node);
            return t.data && std::string_view(t.data, t.size) == text ? node : kPrLayoutNodeNone;
        }
        for (PrLayoutNode n = prLayoutNodeFirstChild(tree, node); n != kPrLayoutNodeNone;
             n = prLayoutNodeNextSibling(tree, n)) {
            const auto found = findText(n, text);
            if (found != kPrLayoutNodeNone) return found;
        }
        return kPrLayoutNodeNone;
    }
    bool hasText(PrLayoutNode node, const std::string& text) const { return findText(node, text) != kPrLayoutNodeNone; }
    // The limit offer's dialog card (view.cpp limitPanel), drawn in Prax's overlay, or none.
    PrLayoutNode limitCard() const {
        for (const auto& p : view.popups)
            if (p.kind == "limit") return p.card;
        return kPrLayoutNodeNone;
    }
    // `text` on the page or on the limit offer's dialog.
    PrLayoutNode findOffer(const std::string& text) const {
        const auto found = findText(window(), text);
        return found != kPrLayoutNodeNone ? found : findText(limitCard(), text);
    }
    bool hasOffer(const std::string& text) const { return findOffer(text) != kPrLayoutNodeNone; }
    // The first text leaf that starts with `prefix`.
    PrLayoutNode findTextStarting(PrLayoutNode node, const std::string& prefix) const {
        if (node == kPrLayoutNodeNone) return kPrLayoutNodeNone;
        if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
            const PrStringView t = prLayoutNodeText(tree, node);
            return t.data && std::string_view(t.data, t.size).starts_with(prefix) ? node : kPrLayoutNodeNone;
        }
        for (PrLayoutNode n = prLayoutNodeFirstChild(tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            if (const auto found = findTextStarting(n, prefix)) return found;
        return kPrLayoutNodeNone;
    }
    PrVec2 centre(PrLayoutNode node) const {
        PrRect b = bounds(node);
        return PrVec2{(b.left + b.right) / 2, (b.top + b.bottom) / 2};
    }

    void pointer(PrAppEventKind kind, PrVec2 at) {
        push(pointerEvent(kind, at));
        frame();
    }

    // Presses the tab at `from`, drags it past the kit's threshold and on over the tab at `to`, near its far edge (its
    // right edge moving right, its left edge moving left, so that it lands at `to`), and, if `release`, releases it.
    void dragTab(std::size_t from, std::size_t to, bool release = true) {
        std::vector<PrLayoutNode> t = tabs();
        PrVec2 start = centre(t[from]);
        PrVec2 end{to > from ? bounds(t[to]).right - 2 : bounds(t[to]).left + 2, start.y};
        pointer(PrAppEventKind_PointerDown, start);
        pointer(PrAppEventKind_PointerMove, PrVec2{start.x + (end.x < start.x ? -10.0f : 10.0f), start.y});
        pointer(PrAppEventKind_PointerMove, end);
        if (release)
            pointer(PrAppEventKind_PointerUp, end);
    }

    // The AIs' names in tab order.
    std::string order() const {
        std::string out;
        for (std::size_t j = 0; j < model.tab_count(); ++j)
            out += (j ? " " : "") + model.tab(j).name;
        return out;
    }

    // The tabs' ids in order.
    std::string ids() const {
        std::string out;
        for (std::size_t j = 0; j < model.tab_count(); ++j)
            out += (j ? " " : "") + std::to_string(model.tab(j).id);
        return out;
    }

    // Command-T and Command-W, as macOS sends them: the letter's key, its code, and no text.
    void commandT() {
        key(PrAppKey('T'), PrAppKeyCode_KeyT, style::kCommand);
    }
    void commandW() {
        key(PrAppKey('W'), PrAppKeyCode_KeyW, style::kCommand);
    }
    // Command-Shift-T, as macOS sends it: the letter's key with Shift held, its code, and no text.
    void commandShiftT() {
        key(PrAppKey('T'), PrAppKeyCode_KeyT, PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift));
    }

    // The tab labels' texts, in order.
    std::vector<std::string> labels() const {
        std::vector<std::string> out;
        for (PrLayoutNode t : tabs()) {
            PrLayoutNode only = prLayoutNodeFirstChild(tree, t);
            while (only != kPrLayoutNodeNone && prLayoutNodeKind(tree, only) != PrLayoutNodeKind_Text)
                only = prLayoutNodeFirstChild(tree, only);
            PrStringView text = only != kPrLayoutNodeNone ? prLayoutNodeText(tree, only) : PrStringView{};
            out.emplace_back(text.data != nullptr ? text.data : "", text.size);
        }
        return out;
    }

    // Command-= (larger), Command-+ (Shift-=, larger) and Command-minus (smaller), as macOS sends them: no text. Then a
    // frame more, whose start applies the scale.
    void larger(PrAppModifierFlags extra = 0) {
        key(PrAppKey('='), PrAppKeyCode_Equal, PrAppModifierFlags(style::kCommand | extra));
        frame();
    }
    void largerWithShift() {
        key(PrAppKey('+'), PrAppKeyCode_Equal, PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift));
        frame();
    }
    void smaller(PrAppModifierFlags extra = 0) {
        key(PrAppKey('-'), PrAppKeyCode_Minus, PrAppModifierFlags(style::kCommand | extra));
        frame();
    }
};

void typingFillsTheActiveDraft() {
    Harness h;
    h.type("hello");
    CHECK(h.active().draft == "hello");
    CHECK(h.model.tab(1).draft.empty());
}

// The shipped profile holds on Enter (policy/rules/config.json hold_on_enter): Enter keeps the line in the tab, held,
// and Enter on an empty draft sends what is held, exactly as typed.
void enterHoldsAndEmptyEnterSendsExactlyTheText() {
    Harness h;
    h.type("hello");
    h.enter();
    CHECK(h.active().held == "hello" && h.active().draft.empty() && h.active().transcript.empty());
    h.enter();
    if (h.active().transcript.size() == 1 && h.active().transcript[0].text != "hello")
        std::fprintf(stderr, "  sent %s\n", shown(h.active().transcript[0].text).c_str());
    CHECK(h.active().transcript.size() == 1);
    CHECK(h.active().transcript.size() == 1 && h.active().transcript[0].kind == EntryKind::Person);
    CHECK(h.active().transcript.size() == 1 && h.active().transcript[0].text == "hello");
    CHECK(h.active().held.empty() && h.active().queue.empty());
    if (!h.active().draft.empty())
        std::fprintf(stderr, "  draft after send %s\n", shown(h.active().draft).c_str());
    CHECK(h.active().draft.empty());
    // The prompt is empty after the send, and the next message starts clean.
    h.type("again");
    CHECK(h.active().draft == "again");
    // Messages held one after another go as one message, in order, a blank line between each: a paragraph apiece, in
    // the held bubble and in what is sent alike (Glenn, 2026-12-07: "if I do two paragraphs in bubble queue (dashed
    // line), they get joined without any paragraph space together into one bubble. I would prefer it if they had a
    // paragraph spacing between them.").
    h.enter();
    h.type("and more");
    h.enter();
    CHECK(h.active().held == "again\n\nand more" && h.active().transcript.size() == 1);
    h.enter();
    CHECK(h.active().transcript.size() == 2 && h.active().transcript[1].text == "again\n\nand more");
    CHECK(h.active().held.empty() && h.active().draft.empty());
    // A message's own line breaks (Shift-Enter) stay as typed: only the join between messages is a blank line.
    h.type("one");
    h.enter(PrAppModifierFlag_Shift);
    h.type("two");
    h.enter();
    h.type("three");
    h.enter();
    CHECK(h.active().held == "one\ntwo\n\nthree");
    h.enter();
    CHECK(h.active().transcript.size() == 3 && h.active().transcript[2].text == "one\ntwo\n\nthree");
}

// An empty Enter while the AI works (Glenn, 2026-12-02, in steps: "When I press enter, and messages are queued up in
// the bubble with the orange dashed outline. send them.", "enter again, NUDGES IT", "If there is NOTHING to interrupt
// the AI for. play the fucking sound and thing and make it cosmetic. but doen't interrupt the AI"). With prompts sent
// and waiting on the server, nothing held, it is the interrupt: the take (View::takeQueue), with the nudge's sound,
// the beep-boop, and the scanner's flash (its merged prompt makes no blip: test_frame_host.cpp). With nothing waiting,
// the nudge as feedback only: its sound and flash, nothing sent, nothing stopped, every press again (three presses,
// three nudges). Each is one press: holding Enter (the key's repeats) does it once ("it should correspond to a press,
// not a hold of enter"). Something held: the empty Enter sends it, and no more. Idle: nothing.
void emptyEnterWhileWorkingTakesTheQueue() {
    Harness h;
    int takes = 0;
    h.view.takeQueue = [&] { ++takes; };
    const auto& sounds = h.view.windowApp.surface;
    std::vector<std::string> played;
    h.view.playChirp = [&](const Chirp& cue) {
        played.push_back(&cue == &sounds.nudgeChirp ? "nudge" : &cue == &sounds.sendChirp ? "send" :
            &cue == &sounds.holdChirp ? "hold" : "other");
    };
    CursorState cursor = CursorState::Working;
    h.view.cursor = [&](std::size_t) { return cursor; };
    // Enter held down: its press, then the key's repeats, then its release.
    const auto holdEnter = [&](int repeats) {
        h.push(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Enter, PrAppKeyCode_Enter));
        h.frame();
        for (int i = 0; i < repeats; ++i) {
            auto repeat = keyEvent(PrAppEventKind_KeyDown, PrAppKey_Enter, PrAppKeyCode_Enter);
            repeat.keyboard.repeat = true;
            h.push(repeat);
            h.frame();
        }
        h.push(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Enter, PrAppKeyCode_Enter));
        h.frame();
    };
    const auto tab = h.active().id;
    h.view.scanners[h.view.scannerKey(tab)].started = 1;
    for (int press = 0; press < 3; ++press) {       // working, nothing waiting: the nudge, every press, nothing else
        played.clear();
        const double before = h.view.scanners[h.view.scannerKey(tab)].nudged;
        for (int i = 0; i < 3; ++i) h.frame();
        h.enter();
        CHECK(takes == 0 && h.stops == 0 && h.active().transcript.empty());
        CHECK((played == std::vector<std::string>{"nudge"}));
        CHECK(h.view.scanners[h.view.scannerKey(tab)].nudged > before);    // the scanner flashes again, its sweep from the left
    }
    played.clear();
    holdEnter(4);                                   // held: one nudge, however long
    CHECK(takes == 0 && h.stops == 0 && (played == std::vector<std::string>{"nudge"}));
    played.clear();
    h.model.set_draft(0, "q1");
    CHECK(h.model.queue(0));
    h.model.set_draft(0, "q2");
    CHECK(h.model.queue(0));
    CHECK(h.active().queue.size() == 2 && h.active().draft.empty());
    for (int i = 0; i < 3; ++i) h.frame();
    double nudgedBefore = h.view.scanners[h.view.scannerKey(tab)].nudged;
    h.enter();                                      // working, two waiting: the take, with the nudge's sound and flash
    CHECK(h.view.scanners[h.view.scannerKey(tab)].nudged > nudgedBefore);
    CHECK(takes == 1 && h.stops == 0 && h.active().transcript.empty() && h.active().held.empty());
    CHECK((played == std::vector<std::string>{"nudge"}));
    played.clear();
    holdEnter(4);                                   // held: one take, however long
    CHECK(takes == 2 && h.stops == 0 && (played == std::vector<std::string>{"nudge"}));
    played.clear();
    h.type("   ");
    h.enter();                                      // whitespace only is empty
    CHECK(takes == 3 && h.active().draft.empty() && h.active().held.empty() &&
          (played == std::vector<std::string>{"nudge"}));
    played.clear();
    h.type("later");
    h.enter();                                      // text is held, as ever: the orange dashed bubble
    CHECK(takes == 3 && h.active().held == "later");
    CHECK((played == std::vector<std::string>{"hold"}));
    for (int i = 0; i < 3; ++i) h.frame();
    nudgedBefore = h.view.scanners[h.view.scannerKey(tab)].nudged;
    h.enter();                                      // something held: the empty Enter sends it, its blip on the press
    CHECK(takes == 3 && h.stops == 0 && h.active().held.empty() &&
          (played == std::vector<std::string>{"hold", "send"}));
    CHECK(h.view.scanners[h.view.scannerKey(tab)].nudged == nudgedBefore);
    cursor = CursorState::Idle;
    played.clear();
    h.enter();                                      // idle: the cosmetic nudge, no take ("ai is not working")
    CHECK(takes == 3 && h.stops == 0 && (played == std::vector<std::string>{"nudge"}));
    while (!h.active().queue.empty()) h.model.take_queued(0);
    played.clear();
    h.enter();
    CHECK(takes == 3 && h.stops == 0 && (played == std::vector<std::string>{"nudge"}));
}

// /logout signs out on each send key, as every slash command runs on Enter, Command-Enter and Command-Shift-Enter
// (Glenn, 2026-12-08: "please make sure any slash command can do enter, cmd-enter, cmd-shift-enter"; with a server the
// window asks first, naming the account: view.cpp SignOut), and it never becomes chat.
void logoutRequiresAnExplicitEnterAndNeverBecomesChat() {
    Harness h;
    int commands = 0;
    h.view.signOut = [&] { ++commands; return true; };
    h.view.activateSignIn = [] { return true; };
    const PrAppModifierFlags keys[] = {0, style::kCommand, PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift)};
    for (const auto modifiers : keys) {
        const int before = commands;
        h.type("/logout");
        h.enter(modifiers);
        CHECK(commands == before + 1 && h.active().draft.empty() && h.active().queue.empty() &&
              h.active().transcript.empty() && h.active().held.empty());
    }
    h.view.activateSignIn = {};
    h.type("Explain /logout");
    h.enter();
    CHECK(commands == 3 && h.active().held == "Explain /logout" && h.active().transcript.empty());
    h.enter();
    CHECK(commands == 3 && h.active().transcript.size() == 1);
    CHECK(!h.active().transcript.empty() && h.active().transcript.front().text == "Explain /logout");

    Harness offline;
    offline.type("/logout");
    offline.enter();
    CHECK(offline.active().transcript.empty() && offline.active().queue.empty() && !offline.view.problem.empty());
}

// In the shipped profile the account surface is the policy's (centered_account_menu: policy/rules/client/accounts.star),
// so Enter in the prompt never goes to the sign-in hook: signing in is the account menu's Enter or click
// (window_application, --centered-accounts). Enter keeps the draft, untrimmed, held for the person, and the empty
// Enter that follows sends it as it was typed.
void enterInThePromptLeavesSignInToTheAccountMenu() {
    Harness h;
    int attempts = 0;
    h.view.activateSignIn = [&] { ++attempts; return true; };
    h.enter();
    CHECK(attempts == 0 && h.active().draft.empty() && h.active().held.empty() && h.active().transcript.empty());
    h.type("  ready after login  ");
    h.enter();
    CHECK(attempts == 0 && h.active().held == "  ready after login  " && h.active().draft.empty());
    CHECK(h.active().transcript.empty());
    h.enter();
    CHECK(attempts == 0 && h.active().draft.empty() && h.active().held.empty());
    CHECK(h.active().transcript.size() == 1 && !h.active().transcript.empty() &&
          h.active().transcript.front().text == "  ready after login  ");
}

// Command-Enter puts the current draft last after what is held and sends them at once, as one message: nothing is left
// held or queued in the tab.
void commandEnterSendsTheHeldAndTheDraft() {
    Harness h;
    h.type("later");
    h.enter(style::kCommand);
    CHECK(h.active().transcript.size() == 1 && !h.active().transcript.empty() && h.active().transcript[0].text == "later");
    CHECK(h.active().queue.empty() && h.active().held.empty() && h.active().draft.empty());
    CHECK(h.model.tab(1).queue.empty() && h.model.tab(1).transcript.empty());
    h.type("first");
    h.enter();
    h.type("then this");
    h.enter(style::kCommand);
    CHECK(h.active().transcript.size() == 2);
    CHECK(h.active().transcript.size() == 2 && h.active().transcript[1].text == "first\n\nthen this");
    CHECK(h.active().queue.empty() && h.active().held.empty() && h.active().draft.empty());
}

void commandShiftArrowsSelectPromptEdges() {
    Harness h;
    h.type("first");
    h.enter(PrAppModifierFlag_Shift);
    h.type("second");
    const auto tab = h.model.active();
    const auto shiftCommand = PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift);
    prUiTextEditSetSelection(h.ui, h.view.prompt, {8, 8});
    h.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft, shiftCommand);
    auto selection = prUiTextEditSelection(h.ui, h.view.prompt);
    CHECK(selection.anchor == 8 && selection.caret == 0);
    CHECK(h.model.active() == tab && h.active().draft == "first\nsecond");
    h.key(PrAppKey_Right, PrAppKeyCode_ArrowRight, shiftCommand);
    selection = prUiTextEditSelection(h.ui, h.view.prompt);
    CHECK(selection.anchor == 8 && selection.caret == 12);
    h.type("!");
    CHECK(h.active().draft == "first\nse!");
    CHECK(h.model.active() == tab);
}

void shiftEnterInsertsOneLineFeed() {
    Harness h;
    h.type("a");
    h.enter(PrAppModifierFlag_Shift);
    h.type("b");
    if (h.active().draft != "a\nb")
        std::fprintf(stderr, "  draft %s\n", shown(h.active().draft).c_str());
    CHECK(h.active().draft == "a\nb");
    CHECK(h.active().transcript.empty());
    // The prompt grows to the two lines, and back to one once they are sent.
    h.frame();
    CHECK(h.view.promptRows == 2);
    h.enter();
    h.frame();
    CHECK(h.view.promptRows == 1);
}

void blankDraftsSendNothing() {
    Harness h;
    h.enter();
    CHECK(h.active().transcript.empty());
    h.type("   ");
    // A plain Enter on a blank draft is the empty Enter (window.star prompt_key, LOCKED: AGENTS.md, Stopping): the
    // nudge, cosmetic here, which sends and queues nothing and leaves the blank draft cleared (FrameHost promptKey).
    h.enter();
    CHECK(h.active().transcript.empty());
    CHECK(h.active().queue.empty());
    CHECK(h.active().draft.empty());
    // Command-Enter on a blank draft, nothing held, is the cosmetic nudge, never a take or an interrupt (LOCKED:
    // AGENTS.md "Prompts and sending", the row "empty | no | any | Command-Enter"; Glenn, 2026-12-03: "cmd-enter on
    // nothing." "--> cosmetic nudge."): the nudge's sound alone, nothing sent, queued, held or stopped, and the blank
    // draft cleared as the empty Enter's nudge clears it.
    std::vector<std::string> played;
    const auto& sounds = h.view.windowApp.surface;
    h.view.playChirp = [&](const Chirp& cue) {
        played.push_back(&cue == &sounds.nudgeChirp ? "nudge" : &cue == &sounds.sendChirp ? "send" : "other");
    };
    int takes = 0;
    h.view.takeQueue = [&] { ++takes; };
    h.type("   ");
    h.enter(style::kCommand);
    CHECK(h.active().transcript.empty());
    CHECK(h.active().queue.empty());
    CHECK(h.active().held.empty());
    CHECK(h.active().draft.empty());
    CHECK(takes == 0 && h.stops == 0);
    CHECK((played == std::vector<std::string>{"nudge"}));
}

void commandDigitSelectsATabAndTypesNothing() {
    Harness h;
    h.commandDigit(2);
    CHECK(h.model.active() == 1);
    h.commandDigit(1);
    CHECK(h.model.active() == 0);
    for (int d : {3, 4, 5, 6, 7, 8, 9, 0}) {   // no such tab: nothing changes
        h.commandDigit(d);
        CHECK(h.model.active() == 0);
    }
    CHECK(h.model.tab(0).draft.empty());
    CHECK(h.model.tab(1).draft.empty());
}

void commandZeroSelectsTheTenthTab() {
    Harness ten(aisNamed(10));
    ten.commandDigit(0);
    CHECK(ten.model.active() == 9);
    ten.commandDigit(9);
    CHECK(ten.model.active() == 8);
    Harness eleven(aisNamed(11));
    eleven.commandDigit(0);
    CHECK(eleven.model.active() == 9);   // the eleventh tab has no key
    Harness nine(aisNamed(9));
    nine.commandDigit(9);
    CHECK(nine.model.active() == 8);
    nine.commandDigit(0);
    CHECK(nine.model.active() == 8);     // no tenth tab: nothing changes
    for (std::size_t j = 0; j < nine.model.tab_count(); ++j)
        CHECK(nine.model.tab(j).draft.empty());
}

void capsLockKeepsTheBindings() {
    Harness h;
    h.type("hi", PrAppModifierFlag_CapsLock);
    h.enter(PrAppModifierFlag_CapsLock);
    CHECK(h.active().held == "hi" && h.active().transcript.empty());
    h.enter(PrAppModifierFlag_CapsLock);
    CHECK(h.active().transcript.size() == 1 && h.active().transcript[0].text == "hi");
    h.type("x", PrAppModifierFlag_CapsLock);
    h.enter(PrAppModifierFlags(style::kCommand | PrAppModifierFlag_CapsLock));
    CHECK(h.active().transcript.size() == 2 && h.active().transcript[1].text == "x");
    CHECK(h.active().queue.empty() && h.active().held.empty());
    h.commandDigit(2, PrAppModifierFlag_CapsLock);
    CHECK(h.model.active() == 1);
    h.commandDigit(1, PrAppModifierFlag_CapsLock);
    CHECK(h.model.active() == 0);
}

void eachTabKeepsItsDraft() {
    Harness h;
    h.type("one");
    h.commandDigit(2);
    h.type("two");
    h.commandDigit(1);
    CHECK(h.model.tab(0).draft == "one");
    CHECK(h.model.tab(1).draft == "two");
    h.type("!");            // the caret comes back at the draft's end
    CHECK(h.model.tab(0).draft == "one!");
    h.commandDigit(2);
    h.enter();
    CHECK(h.model.tab(1).held == "two" && h.model.tab(0).held.empty());
    h.enter();
    CHECK(h.model.tab(1).transcript.size() == 1 && h.model.tab(1).transcript[0].text == "two");
    CHECK(h.model.tab(0).transcript.empty() && h.model.tab(0).held.empty());
    CHECK(h.model.tab(0).draft == "one!");
}

void enterWhileComposingCommitsOnly() {
    Harness h;
    const char* kana = "\xE3\x81\x8B";
    h.push(keyEvent(PrAppEventKind_KeyDown, 'K', PrAppKeyCode_KeyK));
    h.push(textEvent(PrAppEventKind_CompositionUpdate, PrStringView{kana, 3}));
    h.push(keyEvent(PrAppEventKind_KeyUp, 'K', PrAppKeyCode_KeyK));
    h.frame();
    // macOS sends the KeyDown first, then the input method's commit: CompositionEnd, then the text.
    h.push(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Enter, PrAppKeyCode_Enter));
    h.push(textEvent(PrAppEventKind_CompositionEnd, PrStringView{kana, 3}));
    h.push(textEvent(PrAppEventKind_Text, PrStringView{kana, 3}));
    h.push(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Enter, PrAppKeyCode_Enter));
    h.frame();
    CHECK(h.active().transcript.empty() && h.active().held.empty());
    CHECK(h.active().draft == kana);
    h.enter();
    CHECK(h.active().held == kana && h.active().transcript.empty());
    h.enter();
    CHECK(h.active().transcript.size() == 1 && h.active().transcript[0].text == kana);
}

bool near(float a, float b) {
    return a > b - 0.5f && a < b + 0.5f;
}

void textKeysScaleTheTranscriptAndThePrompt() {
    Harness h;
    h.model.append(0, Entry{EntryKind::AI, "a reply"});
    h.type("hello");
    h.frame();
    const float prompt1 = h.promptTextHeight();
    const float entry1 = h.firstEntryHeight();
    CHECK(prompt1 > 0 && entry1 > 0);
    CHECK(h.look.textSteps == 0);

    h.larger();
    CHECK(h.look.textSteps == 1);
    CHECK(h.promptTextHeight() > prompt1 + 1);
    CHECK(h.firstEntryHeight() > entry1 + 1);
    h.smaller();
    CHECK(h.look.textSteps == 0);
    CHECK(near(h.promptTextHeight(), prompt1));
    CHECK(near(h.firstEntryHeight(), entry1));
    h.largerWithShift();
    CHECK(h.look.textSteps == 1);
    h.smaller();
    h.smaller();
    CHECK(h.look.textSteps == -1);
    CHECK(h.promptTextHeight() < prompt1 - 1);
    CHECK(h.firstEntryHeight() < entry1 - 1);

    // Neither key types a character, and the draft and transcript are as they were.
    CHECK(h.active().draft == "hello");
    CHECK(h.active().transcript.size() == 1);
}

void textScaleIsClamped() {
    Harness h;
    for (int i = 0; i < style::kTextStepsUp + 5; ++i)
        h.larger();
    CHECK(h.look.textSteps == style::kTextStepsUp);
    CHECK(near(style::textScale(h.look.textSteps), style::kTextScaleMax));
    for (int i = 0; i < style::kTextStepsUp + style::kTextStepsDown + 5; ++i)
        h.smaller();
    CHECK(h.look.textSteps == -style::kTextStepsDown);
    CHECK(near(style::textScale(h.look.textSteps), style::kTextScaleMin));
    CHECK(h.active().draft.empty());
}

// Each text scale applied, and only a change, asks for it to be saved, with the scale applied; a scale restored at
// launch is applied at the first frame, terminals and page too, and saved like any other.
void textScaleChangesAreSaved() {
    Harness h;
    std::vector<int> saved;
    h.view.scaled = [&h, &saved] { saved.push_back(h.look.textSteps); };
    h.larger();
    h.larger();
    h.smaller();
    CHECK((saved == std::vector<int>{1, 2, 1}));
    h.frame();
    CHECK(saved.size() == 3);
    for (int i = 0; i < style::kTextStepsUp + 5; ++i)
        h.larger();
    CHECK(saved.back() == style::kTextStepsUp && saved.size() == 3 + std::size_t(style::kTextStepsUp - 1));
    Harness relaunched;
    std::vector<int> again;
    relaunched.view.scaled = [&relaunched, &again] { again.push_back(relaunched.look.textSteps); };
    relaunched.view.askedTextSteps = 3;     // as main.cpp sets it from the saved file
    relaunched.frame();
    CHECK(relaunched.look.textSteps == 3 && (again == std::vector<int>{3}));
    CHECK(near(relaunched.terminals.scale, style::textScale(3)) && near(relaunched.board.scale, style::textScale(3)));
}

void textKeysWorkWithCapsLock() {
    Harness h;
    h.larger(PrAppModifierFlag_CapsLock);
    CHECK(h.look.textSteps == 1);
    h.smaller(PrAppModifierFlag_CapsLock);
    h.smaller(PrAppModifierFlag_CapsLock);
    CHECK(h.look.textSteps == -1);
    CHECK(h.active().draft.empty());
}

void typedStopTargetsActiveTurn() {
    Harness h;
    h.type(" /stop ");
    h.enter();
    h.frame();
    CHECK(h.stops == 1 && h.active().draft.empty());
    h.type("/stop");
    h.enter(style::kCommand);
    h.frame();
    CHECK(h.stops == 2 && h.active().queue.empty() && h.active().transcript.empty());
    h.type("/stopping");
    h.enter();
    h.frame();
    CHECK(h.stops == 2);
    // /stop all stops every session of the AI (View::stopAll), never only the shown one; other words stay /stop.
    h.type(" /stop  all ");
    h.enter();
    h.frame();
    CHECK(h.stopAlls == 1 && h.stops == 2 && h.active().draft.empty());
    h.type("/stop now");
    h.enter();
    h.frame();
    CHECK(h.stopAlls == 1 && h.stops == 3);
}

// /quit asks this window alone to quit (View::quit): no message is sent or held, the draft is cleared, and it is
// listed by /help. Typed text that only starts with it is an ordinary message and does not quit.
void quitCommandQuitsTheClientOnly() {
    Harness h;
    h.type("/quit");
    h.enter();
    h.frame();
    CHECK(h.quits == 1);
    CHECK(h.active().draft.empty() && h.active().transcript.empty() && h.active().queue.empty() && h.active().held.empty());
    h.type("/quit");
    h.enter(style::kCommand);
    h.frame();
    CHECK(h.quits == 2);
    h.type("/quitter");
    h.enter();
    h.frame();
    CHECK(h.quits == 2);
    h.type("/help");
    h.enter();
    h.frame();
    CHECK(h.view.help.open && helpText(h.view.help.sheet).find("/quit") == std::string::npos);   // off the sheet: "just ESC"
    CHECK(h.quits == 2);
}

// Escape asks for the overlay to hide and does not stop; Command-Escape stops and does not hide. With Caps Lock on, both
// still do. Neither types anything or changes a draft, what is held, the transcript, queue or the active tab.
void escapeHidesAndCommandEscapeStops() {
    Harness h;
    h.type("draft");
    h.enter();              // held (hold_on_enter)
    h.type("more");
    h.model.append(0, Entry{EntryKind::AI, "a reply"});
    h.commandDigit(2);
    h.type("other");
    h.commandDigit(1);
    const Tab before0 = h.model.tab(0);
    const Tab before1 = h.model.tab(1);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    CHECK(h.hides == 1 && h.stops == 0);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape, PrAppModifierFlag_CapsLock);
    CHECK(h.hides == 2 && h.stops == 0);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape, style::kCommand);
    CHECK(h.hides == 2 && h.stops == 1);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape, PrAppModifierFlags(style::kCommand | PrAppModifierFlag_CapsLock));
    CHECK(h.hides == 2 && h.stops == 2);
    CHECK(h.model.active() == 0);
    for (std::size_t i = 0; i < 2; ++i) {
        const Tab& was = i == 0 ? before0 : before1;
        const Tab& now = h.model.tab(i);
        CHECK(now.draft == was.draft);
        CHECK(now.held == was.held);
        CHECK(now.queue == was.queue);
        CHECK(now.transcript.size() == was.transcript.size());
    }
    CHECK(h.model.tab(0).draft == "more");
    CHECK(h.model.tab(0).held == "draft" && h.model.tab(0).transcript.size() == 1);
    // The prompt still has focus and takes typing after them.
    h.type("!");
    CHECK(h.model.tab(0).draft == "more!");
}

// Command-Escape handed over by the platform (View::forwardedChords; on macOS AppKit never gives the view the key,
// key_forward.h) runs the binding as a press would: one stop, no hide, the draft kept; once, not again next round; and
// nothing while the account dialog owns the keys.
void forwardedCommandEscapeStops() {
    Harness h;
    h.type("draft");
    h.view.forwardedChords.emplace_back(PrAppKey_Escape, style::kCommand);
    h.frame();
    CHECK(h.stops == 1 && h.hides == 0);
    CHECK(h.active().draft == "draft");
    h.frame();
    CHECK(h.stops == 1 && h.view.forwardedChords.empty());
    h.view.forwardedChords.emplace_back(PrAppKey_Escape, PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift));
    h.frame();
    CHECK(h.stops == 1);      // no binding for Command-Shift-Escape
}

// Windowed, nothing is connected to hide: Escape requests no hide and changes nothing.
void escapeWindowedHidesNothing() {
    Harness h;
    h.view.hide = nullptr;
    h.type("draft");
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    CHECK(h.hides == 0 && h.stops == 0);
    CHECK(h.active().draft == "draft");
    CHECK(h.model.active() == 0);
}

void hideModeTranscript(Model& model, std::size_t tab);

// A key binding fires on the physical press only (Glenn, 2026-12-04: "holding cmd-H toggles rapidly between hide and
// not hide AI stuffs", then "it really should be keyed only on PRESS"): for every chord of the shipped key table, one
// press, a dozen of the platform's repeats (PrAppKeyboardEvent::repeat, NSEvent isARepeat), each in a frame of its own
// as a held key's arrive, and the release run the binding exactly once; a second press runs it again. The one
// exception is tab switching ("for tab switching, it's OK to let them race"): the policy's repeating_keys, by default
// every chord bound to select_tab, run at each repeat. The key table is policy, so whatever chord a person binds holds
// the same. Plant: drop `&& (binding.repeats || !prUiKeyRepeated(ui))` in captureShortcuts and every binding runs
// thirteen times; drop repeating_keys from window.star and tab switching runs once.
void heldKey(Harness& h, PrAppKey key, PrAppModifierFlags modifiers, int repeats,
             const std::function<void()>& eachFrame = {}) {
    h.push(keyEvent(PrAppEventKind_KeyDown, key, 0, modifiers));
    h.frame();
    if (eachFrame) eachFrame();
    for (int i = 0; i < repeats; ++i) {
        PrAppEvent repeat = keyEvent(PrAppEventKind_KeyDown, key, 0, modifiers);
        repeat.keyboard.repeat = true;
        h.push(repeat);
        h.frame();
        if (eachFrame) eachFrame();
    }
    h.push(keyEvent(PrAppEventKind_KeyUp, key, 0, modifiers));
    h.frame();
    if (eachFrame) eachFrame();
}

const Shortcut* bindingOf(const Harness& h, WindowCommand command, std::string_view type = {}) {
    for (const auto& s : h.view.windowApp.shortcuts)
        if (s.command == command && (type.empty() || s.type == type)) return &s;
    return nullptr;
}

void everyBindingRunsOncePerPress() {
    std::vector<Shortcut> table;
    {
        Harness h;
        table = h.view.windowApp.shortcuts;
        // The keys Glenn named are press-only: Command-W, Command-T, Command-Escape, Command-H, and stepping through an
        // AI's sessions (Command-Up/Down); tab switching alone repeats. On an AI's tab, as here, Command-W asks to archive
        // the session (ArchiveSession) rather than closing a tab.
        for (const auto command : {WindowCommand::ArchiveSession, WindowCommand::OpenTerminal, WindowCommand::Stop,
                 WindowCommand::HideMode, WindowCommand::Zoom, WindowCommand::StepSession}) {
            const Shortcut* s = bindingOf(h, command);
            CHECK(s != nullptr && !s->repeats);
        }
        // No key opens help (Glenn, 2026-12-05: "I don't think we need a hotkey for help anyway so please remove it.").
        CHECK(bindingOf(h, WindowCommand::Help) == nullptr);
        std::size_t tabKeys = 0;
        for (const auto& s : table) {
            CHECK(s.repeats == (s.command == WindowCommand::SelectTab));
            tabKeys += s.command == WindowCommand::SelectTab ? 1 : 0;
        }
        CHECK(tabKeys >= 12);   // Command-1 to Command-0, Command-Left and Command-Right
    }
    CHECK(table.size() > 10);
    std::size_t tried = 0;
    constexpr int kRepeats = 12;
    for (const auto& binding : table) {
        if (binding.key == PrAppKey(0)) continue;
        Harness h;
        h.frame();
        const auto before = h.view.bindingsRun;
        heldKey(h, binding.key, binding.modifiers, kRepeats);
        const auto held = h.view.bindingsRun - before;
        if (held == 0) continue;    // not bound in this state (the tab, a picker): nothing to repeat
        ++tried;
        const std::uint64_t want = binding.repeats ? 1 + kRepeats : 1;
        if (held != want)
            std::fprintf(stderr, "binding key %d modifiers %u ran %llu times for one held press, not %llu\n",
                int(binding.key), unsigned(binding.modifiers), static_cast<unsigned long long>(held),
                static_cast<unsigned long long>(want));
        CHECK(held == want);
    }
    // The table's bindings in an AI's tab: the hide key, the tab keys, find, zoom and the rest all ran.
    CHECK(tried * 2 > table.size());
    {
        // A second press is a press: it runs again.
        Harness h;
        const Shortcut* hide = bindingOf(h, WindowCommand::HideMode);
        CHECK(hide != nullptr);
        if (hide == nullptr) return;
        const auto [key, modifiers] = std::pair{hide->key, hide->modifiers};
        const auto before = h.view.bindingsRun;
        heldKey(h, key, modifiers, 5);
        heldKey(h, key, modifiers, 5);
        CHECK(h.view.bindingsRun - before == 2);
    }
    {
        // Tab switching races: a held Command-Right steps a tab at each repeat, round past the last to the first
        // (tab_navigation_wrap, shipped true since 2026-12-09), and Command-Left back round past the first.
        Harness h(std::vector<AIInfo>{{"a", "m"}, {"b", "m"}, {"c", "m"}, {"d", "m"}, {"e", "m"}});
        CHECK(h.model.active() == 0);
        heldKey(h, PrAppKey_Right, style::kCommand, 2);
        CHECK(h.model.active() == 3);
        heldKey(h, PrAppKey_Right, style::kCommand, 6);         // seven steps from the fourth of five: the first
        CHECK(h.model.active() == 0);
        heldKey(h, PrAppKey_Left, style::kCommand, 1);          // two steps back from the first: the fourth
        CHECK(h.model.active() == 3);
    }
    {
        // Command-W held closes one tab, not one per repeat; Command-T held opens one terminal.
        Harness h;
        const auto tabs = h.model.tab_count();
        heldKey(h, PrAppKey('T'), style::kCommand, 8);
        CHECK(h.model.tab_count() == tabs + 1);
        heldKey(h, PrAppKey('T'), style::kCommand, 8);
        CHECK(h.model.tab_count() == tabs + 2);
        heldKey(h, PrAppKey('W'), style::kCommand, 8);
        CHECK(h.model.tab_count() == tabs + 1);
    }
    // The prompt's own keys and the pickers' (ui_keys, model_effort_keys): a held key does what one tap does, in a
    // twin window given the same draft. Enter (send or hold), Command-Enter (queue), Command-Shift-Enter (the nudge),
    // Escape (hide), Command-M and Command-E (the model and effort pickers, whose own key steps a choice per press).
    struct Seen {
        std::string draft, held, choice;
        std::size_t queue = 0, transcript = 0, active = 0, tabs = 0;
        int hides = 0, stops = 0;
        bool hideMode = false;
        bool operator==(const Seen&) const = default;
    };
    const auto seen = [](const Harness& h) {
        return Seen{h.active().draft, h.active().held, h.view.choiceKind, h.active().queue.size(),
            h.active().transcript.size(), h.model.active(), h.model.tab_count(), h.hides, h.stops, h.view.hideMode};
    };
    const std::pair<PrAppKey, PrAppModifierFlags> keys[] = {
        {PrAppKey_Enter, 0}, {PrAppKey_Enter, style::kCommand},
        {PrAppKey_Enter, PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift)}, {PrAppKey_Escape, 0},
        {PrAppKey('M'), style::kCommand}, {PrAppKey('E'), style::kCommand}};
    for (const auto& [key, modifiers] : keys) {
        for (const char* draft : {"hello", ""}) {
            Harness tapped, held;
            for (Harness* h : {&tapped, &held}) {
                if (*draft) h->type(draft);
            }
            tapped.key(key, 0, modifiers);
            heldKey(held, key, modifiers, 10);
            for (Harness* h : {&tapped, &held}) {
                h->frame();
                h->frame();
            }
            if (!(seen(tapped) == seen(held)))
                std::fprintf(stderr, "held key %d modifiers %u with draft \"%s\" did more than one press\n", int(key),
                    unsigned(modifiers), draft);
            CHECK(seen(tapped) == seen(held));
        }
    }
}

// Still frames over a held hide key: hide mode turns once at the press and every frame after draws the same mode,
// through the repeats and the release; nothing alternates (Glenn's rule: no flicker, ever). Each frame's drawn
// transcript is read, not only the flag. The same for Escape, which hides the overlay once however long it is held.
void heldHideKeyNeverFlickers() {
    Harness h;
    hideModeTranscript(h.model, 0);
    for (int i = 0; i < 3; ++i) h.frame();
    const Shortcut* hide = bindingOf(h, WindowCommand::HideMode);
    CHECK(hide != nullptr);
    if (hide == nullptr) return;
    const auto [key, modifiers] = std::pair{hide->key, hide->modifiers};
    int saved = 0;
    h.view.hideModeChanged = [&] { ++saved; };
    const bool was = h.view.hideMode;
    const std::size_t drawnBefore = h.entries().size();
    std::vector<std::pair<bool, std::size_t>> frames;   // each frame's mode and the transcript entries it drew
    heldKey(h, key, modifiers, 20, [&] { frames.emplace_back(h.view.hideMode, h.entries().size()); });
    h.frame();
    frames.emplace_back(h.view.hideMode, h.entries().size());
    CHECK(saved == 1 && h.view.hideMode != was);
    // The two modes draw differently, so a frame that went back would show.
    CHECK(frames.back().second != drawnBefore);
    std::size_t changes = 0;
    for (std::size_t i = 1; i < frames.size(); ++i) changes += frames[i] != frames[i - 1] ? 1 : 0;
    CHECK(changes <= 1);
    for (const auto& frame : frames) CHECK(frame.first != was);
    // Escape held: the overlay is asked to hide once.
    Harness e;
    e.type("draft");
    heldKey(e, PrAppKey_Escape, 0, 12);
    CHECK(e.hides == 1 && e.active().draft == "draft");
}

// While an input method composes, Escape is the input method's (it cancels the composition): no hide.
void escapeWhileComposingDoesNotHide() {
    Harness h;
    const char* kana = "\xE3\x81\x8B";
    h.push(keyEvent(PrAppEventKind_KeyDown, 'K', PrAppKeyCode_KeyK));
    h.push(textEvent(PrAppEventKind_CompositionUpdate, PrStringView{kana, 3}));
    h.push(keyEvent(PrAppEventKind_KeyUp, 'K', PrAppKeyCode_KeyK));
    h.frame();
    // macOS sends the KeyDown first, then the input method's cancel: CompositionEnd with no text.
    h.push(keyEvent(PrAppEventKind_KeyDown, PrAppKey_Escape, PrAppKeyCode_Escape));
    h.push(textEvent(PrAppEventKind_CompositionEnd, PrStringView{}));
    h.push(keyEvent(PrAppEventKind_KeyUp, PrAppKey_Escape, PrAppKeyCode_Escape));
    h.frame();
    CHECK(h.hides == 0);
    CHECK(h.active().draft.empty());
    // Composition over, Escape hides again.
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    CHECK(h.hides == 1);
}

// Four AIs: f1 f2 f3 f4.
std::vector<AIInfo> fourAIs() {
    return aisNamed(4);
}

// A drag of the tab at position 3 to position 1 reorders the strip, keeps the active AI, and Command-1 then selects
// the moved tab. Each tab shows its AI's name only.
void dragMovesATab() {
    Harness h(fourAIs());
    h.commandDigit(2);                       // f2 active
    CHECK(h.model.active() == 1);
    CHECK(h.saves == 0);
    h.dragTab(2, 0);
    CHECK(h.order() == "f3 f1 f2 f4");
    CHECK(h.saves == 1);                     // a move asks for the order to be saved, once
    CHECK(h.active().name == "f2");          // the same AI, now at position 3
    CHECK(h.model.active() == 2);
    CHECK(h.hides == 0);
    h.frame();
    std::vector<PrLayoutNode> t = h.tabs();
    CHECK(t.size() == 4);
    for (std::size_t j = 0; j < t.size() && j < h.model.tab_count(); ++j) {
        PrLayoutNode only = prLayoutNodeFirstChild(h.tree, t[j]);
        CHECK(only != kPrLayoutNodeNone && prLayoutNodeNextSibling(h.tree, only) == kPrLayoutNodeNone);
        CHECK(h.hasText(t[j], titled(h.model.tab(j).name)));
    }
    // The tabs stand left to right in the new order.
    CHECK(t.size() == 4 && h.bounds(t[0]).right <= h.bounds(t[1]).left + 0.5f);
    h.commandDigit(1);
    CHECK(h.active().name == "f3");
    h.commandDigit(3);
    CHECK(h.active().name == "f2");
    // And back to the end.
    h.dragTab(0, 3);
    CHECK(h.order() == "f1 f2 f4 f3");
    CHECK(h.active().name == "f2");
}

// A press and release that does not pass the threshold is a click: it selects the tab and moves nothing.
void clickBelowThresholdSelects() {
    Harness h(fourAIs());
    PrVec2 at = h.centre(h.tabs()[2]);
    h.pointer(PrAppEventKind_PointerDown, at);
    h.pointer(PrAppEventKind_PointerMove, PrVec2{at.x + 2, at.y});
    h.pointer(PrAppEventKind_PointerUp, PrVec2{at.x + 2, at.y});
    h.frame();
    CHECK(h.order() == "f1 f2 f3 f4");
    CHECK(h.model.active() == 2);
    CHECK(h.saves == 0);                     // a click moves nothing and saves nothing
}

// A click without any movement selects the tab.
void clickSelectsATab() {
    Harness h(fourAIs());
    PrVec2 at = h.centre(h.tabs()[3]);
    h.pointer(PrAppEventKind_PointerDown, at);
    h.pointer(PrAppEventKind_PointerUp, at);
    h.frame();
    CHECK(h.model.active() == 3);
    CHECK(h.order() == "f1 f2 f3 f4");
    CHECK(h.saves == 0);
}

// A relaunch: the AIs come in the saved order (tab_order.h), so Command-1 selects the first saved AI.
void savedOrderOnRelaunch() {
    std::vector<AIInfo> saved = applyTabOrder(fourAIs(), {"f3", "f1"});
    Harness h(saved);
    CHECK(h.order() == "f3 f1 f2 f4");
    h.commandDigit(2);
    h.commandDigit(1);
    CHECK(h.active().name == "f3");
}

// Escape during a drag cancels it: the order stays, the release drops nothing, and no hide is requested.
void escapeCancelsADrag() {
    Harness h(fourAIs());
    h.dragTab(3, 0, false);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    PrVec2 end{h.bounds(h.tabs()[0]).left + 2, h.centre(h.tabs()[0]).y};
    h.pointer(PrAppEventKind_PointerUp, end);
    h.frame();
    CHECK(h.order() == "f1 f2 f3 f4");
    CHECK(h.hides == 0);
    CHECK(h.saves == 0);                     // a cancelled drag saves nothing
    CHECK(h.model.active() == 0);
    // After the drag, Escape hides again.
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    CHECK(h.hides == 1);
}

// Each AI's unsent text and transcript scroll go with its tab, not its position.
void draftAndScrollStayWithTheirAI() {
    Harness h(fourAIs());
    for (int i = 0; i < 40; ++i)
        h.model.append(0, Entry{EntryKind::AI, "line " + std::to_string(i)});
    h.frame();
    h.frame();
    h.type("for f1");
    PrRect port = h.bounds(h.view.transcript);
    PrVec2 middle{(port.left + port.right) / 2, (port.top + port.bottom) / 2};
    h.push(pointerEvent(PrAppEventKind_PointerMove, middle));
    h.push(scrollEvent(middle, PrVec2{0, -400}));
    h.frame();
    h.frame();
    const float scrolled = prLayoutUnitToPx(prLayoutNodeScroll(h.tree, h.view.transcript).y);
    CHECK(scrolled < -100 || scrolled > 100);
    // Overflow reaches the divider, including both upper corners, its top edge under the divider's last row. The bottom
    // corners stay rounded.
    CHECK(near(port.top + h.look.ui.output_border_width, h.bounds(prLayoutNodeParent(h.tree, h.view.transcript)).top));
    auto hitsConversation = [&](float x, float y) {
        PrLayoutNode hits[64]{};
        auto count = prLayoutTreeHitTest(h.tree, {prLayoutUnitFromPx(x), prLayoutUnitFromPx(y)}, hits, 64);
        return std::find(hits, hits + std::min(count, 64u), h.view.conversation) != hits + std::min(count, 64u);
    };
    CHECK(hitsConversation(port.left + 1, port.top + 1));
    CHECK(hitsConversation(port.right - 2, port.top + 1));
    CHECK(hitsConversation(middle.x, port.bottom - 2));
    CHECK(!hitsConversation(port.left + 1, port.bottom - 2));
    CHECK(!hitsConversation(port.right - 2, port.bottom - 2));
    h.commandDigit(2);
    h.type("for f2");
    h.dragTab(0, 3);                         // f1 to the end
    CHECK(h.order() == "f2 f3 f4 f1");
    CHECK(h.active().name == "f2" && h.active().draft == "for f2");
    // f2, never scrolled, shows its end (with no entries, the top), as laid out.
    PrLayoutScrollInfo info{};
    CHECK(prLayoutNodeScrollInfo(h.tree, h.view.transcript, &info) && info.offset.y.raw == info.range.bottom.raw);
    CHECK(info.offset.y.raw == 0);
    h.commandDigit(4);
    h.frame();
    CHECK(h.active().name == "f1" && h.active().draft == "for f1");
    const float back = prLayoutUnitToPx(prLayoutNodeScroll(h.tree, h.view.transcript).y);
    CHECK(back > scrolled - 0.5f && back < scrolled + 0.5f);
    h.type("!");                             // the prompt edits f1's draft, at its end
    CHECK(h.active().draft == "for f1!");
    const auto position = [&] {
        PrLayoutScrollInfo result{};
        CHECK(prLayoutNodeScrollInfo(h.tree, h.view.transcript, &result));
        return result;
    };
    h.key(PrAppKey_Up, PrAppKeyCode_ArrowUp, PrAppModifierFlag_Control);
    CHECK(position().offset.y.raw == position().range.top.raw);
    h.key(PrAppKey_PageDown, PrAppKeyCode_PageDown, 0);
    CHECK(position().offset.y.raw > position().range.top.raw);
    h.key(PrAppKey_PageUp, PrAppKeyCode_PageUp, 0);
    CHECK(position().offset.y.raw == position().range.top.raw);
    h.key(PrAppKey_Down, PrAppKeyCode_ArrowDown, PrAppModifierFlag_Control);
    CHECK(position().offset.y.raw == position().range.bottom.raw);
    h.key(PrAppKey_Up, PrAppKeyCode_ArrowUp, style::kCommand | style::kOption);
    CHECK(position().offset.y.raw == position().range.top.raw);
    h.key(PrAppKey_Down, PrAppKeyCode_ArrowDown, style::kCommand | style::kOption);
    CHECK(position().offset.y.raw == position().range.bottom.raw);
    CHECK(h.model.tab(0).draft == "for f2");
}

// With one tab there is nowhere to move it: a drag changes nothing.
void dragWithOneTabDoesNothing() {
    Harness h(aisNamed(1));
    h.type("x");
    h.dragTab(0, 0);
    PrRect b = h.bounds(h.tabs()[0]);
    h.pointer(PrAppEventKind_PointerDown, h.centre(h.tabs()[0]));
    h.pointer(PrAppEventKind_PointerMove, PrVec2{b.right + 200, (b.top + b.bottom) / 2});
    h.pointer(PrAppEventKind_PointerUp, PrVec2{b.right + 200, (b.top + b.bottom) / 2});
    CHECK(h.order() == "f1");
    CHECK(h.model.active() == 0);
    CHECK(h.active().draft == "x");
    CHECK(h.saves == 0);
}

// All text under `node`, with each text node's text on its own.
void textsUnder(const Harness& h, PrLayoutNode node, std::vector<std::string>& out) {
    if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) {
        PrStringView t = prLayoutNodeText(h.tree, node);
        out.emplace_back(t.data, t.size);
    }
    for (PrLayoutNode c = prLayoutNodeFirstChild(h.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
        textsUnder(h, c, out);
}

// The empty prompt shows no text (no placeholder), and an empty tab's transcript shows nothing (no hint). The prompt's
// one text node is the edit's own: Prax shows an empty value as a single space, so the caret has a line
// (ui_text_edit.cpp, "a space after it if it is empty").
void insertionCaretAndPromptMargins() {
    Harness h;
    h.type("Wide iii");
    h.frame();
    const auto width = [&] {
        const auto rect = h.bounds(prLayoutNodeNextSibling(h.tree, h.view.prompt));
        return rect.right - rect.left;
    };
    const auto block = width();
    h.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    h.frame();
    const auto thin = width();
    CHECK(thin >= 2 && thin < block);
    for (int i = 0; i < 7; ++i) {
        h.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
        h.frame();
        CHECK(std::abs(width() - thin) < 0.1f);
    }
    for (int i = 0; i < 8; ++i) {
        h.key(PrAppKey_Right, PrAppKeyCode_ArrowRight);
        h.frame();
        CHECK(std::abs(width() - (i == 7 ? block : thin)) < 0.1f);
    }
    const auto panel = h.bounds(h.view.promptBox);
    const auto from = PrVec2{panel.right - 4, panel.top + 1};
    const auto to = PrVec2{panel.left + 4, panel.bottom - 1};
    const auto pointer = [&](PrAppEventKind kind, PrVec2 pos) {
        const auto event = pointerEvent(kind, pos);
        if (!routePromptPointer(h.view, h.ui, event)) h.push(event);
        h.frame();
    };
    pointer(PrAppEventKind_PointerDown, from);
    pointer(PrAppEventKind_PointerMove, to);
    pointer(PrAppEventKind_PointerUp, to);
    auto selection = prUiTextEditSelection(h.ui, h.view.prompt);
    if (selection.anchor || selection.caret != 8) std::fprintf(stderr, "margin drag selected %u..%u\n", selection.anchor, selection.caret);
    CHECK(selection.anchor == 0 && selection.caret == 8);
    pointer(PrAppEventKind_PointerDown, {panel.left, panel.top - 8});
    selection = prUiTextEditSelection(h.ui, h.view.prompt);
    CHECK(selection.anchor == selection.caret);
    pointer(PrAppEventKind_PointerUp, {panel.left, panel.top - 8});
    const auto leaf = h.findText(h.view.prompt, "Wide iii");
    PrLayoutRect caret{};
    CHECK(prLayoutNodeTextCaret(h.tree, leaf, 4, PrLayoutTextAffinity_Downstream, PrLayoutCoordinates_Viewport, &caret));
    const auto r = prLayoutRectToPx(caret);
    pointer(PrAppEventKind_PointerDown, {r.left, (r.top + r.bottom) / 2});
    pointer(PrAppEventKind_PointerMove, to);
    pointer(PrAppEventKind_PointerUp, to);
    selection = prUiTextEditSelection(h.ui, h.view.prompt);
    CHECK(selection.anchor == 4 && selection.caret == 8);
}

void emptyPromptAndTranscriptShowNoText() {
    Harness h;
    h.frame();
    std::vector<std::string> texts;
    textsUnder(h, h.view.promptBox, texts);
    CHECK(texts.size() == 1);
    for (const std::string& t : texts) {
        if (t != " ")
            std::fprintf(stderr, "  text in the empty prompt: %s\n", shown(t).c_str());
        CHECK(t == " ");
    }
    CHECK(h.entries().empty());
}

bool inside(PrRect inner, PrRect outer) {
    return inner.left >= outer.left && inner.right <= outer.right && inner.top >= outer.top &&
        inner.bottom <= outer.bottom;
}

// The prompt's box at the current text scale: its corners rounded by the scaled radius, with the plus (its first child)
// and the text area inside it, the plus at its left, and the insertion segment over the edit.
void checkPromptBox(const Harness& h) {
    const float k = style::textScale(h.look.textSteps);
    PrLayoutNode box = h.view.promptBox;
    CHECK(box != kPrLayoutNodeNone);
    PrLayoutStyle record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, box));
    PrLayoutDecorationStyle d = prLayoutDecorationStyleRecord(h.tree, record.groups[PrLayoutGroup_Decoration]);
    const PrLayoutLength radius = prLayoutLengthPx(style::kPromptRadius * k);
    for (PrLayoutLength r : d.radii)
        CHECK(r.bits == radius.bits);
    PrRect outer = h.bounds(box);
    // The prompt's plus is removed (owner, 2026-11-29): the text area is the box's first child, no icon before it.
    CHECK(prLayoutNodeFirstChild(h.tree, box) == h.view.prompt);
    const auto segment = prLayoutNodeNextSibling(h.tree, h.view.prompt);
    CHECK(segment != kPrLayoutNodeNone);
    if (segment != kPrLayoutNodeNone) {
        const auto cell = h.bounds(segment);
        CHECK(inside(cell, h.bounds(h.view.prompt)));
        CHECK(near(cell.right - cell.left, 0.618034f * (cell.bottom - cell.top)));
        const auto cellStyle = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, segment));
        const PrColor orange = prLayoutDecorationStyleRecord(h.tree, cellStyle.groups[PrLayoutGroup_Decoration]).background;
        CHECK(orange.a == 1 && orange.r > orange.g && orange.g > orange.b);
        CHECK(prLayoutTreeCarets(h.tree, nullptr, 0) == 0);
    }
    PrRect area = h.bounds(h.view.prompt);
    CHECK(inside(area, outer));
    // The text, and so the caret, starts at the box's text inset.
    CHECK(near(area.left - outer.left, style::kPromptPadX * k + 1));
    // One line: the box is kPromptHeight tall. It is the shipped prompt_style width (98%) of the window wide, centred,
    // and so is the transcript's column.
    CHECK(near(outer.bottom - outer.top, style::kPromptHeight * k));
    CHECK(h.look.prompt.width == 98);
    PrRect window = h.bounds(prLayoutNodeParent(h.tree, h.view.transcript));
    const float width = window.right - window.left;
    CHECK(near(outer.right - outer.left, width * 98 / 100));
    CHECK(near(outer.left - window.left, window.right - outer.right));
    PrRect column = h.bounds(prLayoutNodeFirstChild(h.tree, h.view.transcript));
    CHECK(near(column.right - column.left, width * h.look.prompt.width / 100));
    // The area draws no frame of its own: no fill, no border, no focus ring.
    PrLayoutStyle areaRecord = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, h.view.prompt));
    CHECK(areaRecord.groups[PrLayoutGroup_Decoration] == 0);
}

// Nothing is shown under the prompt: no model name (the owner 2026-11-10; choosing an AI's model and effort by hotkey
// is roadmap work). The footer holds the prompt's box alone, one unit above the window's bottom.
void noModelUnderThePrompt() {
    Harness h;
    h.frame();
    CHECK(!h.hasText(prLayoutTreeRoot(h.tree), "m1"));
    PrLayoutNode footer = prLayoutNodeParent(h.tree, h.view.promptBox);
    CHECK(prLayoutNodeFirstChild(h.tree, footer) == h.view.promptBox);
    CHECK(prLayoutNodeNextSibling(h.tree, h.view.promptBox) == kPrLayoutNodeNone);
    PrRect window = h.bounds(prLayoutNodeParent(h.tree, footer));
    CHECK(near(window.bottom - h.bounds(h.view.promptBox).bottom, style::kU));
    h.commandDigit(2);
    CHECK(h.active().name == "emma" && !h.hasText(prLayoutTreeRoot(h.tree), "m2"));
}

void promptIsARoundedBoxHoldingThePlus() {
    Harness h;
    h.frame();
    checkPromptBox(h);
    h.larger();
    h.frame();
    CHECK(h.look.textSteps == 1);
    checkPromptBox(h);
}

// The fill of a node's own decoration, at the last layout.
PrColor fillOf(const Harness& h, PrLayoutNode node) {
    PrLayoutStyle record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
    return prLayoutDecorationStyleRecord(h.tree, record.groups[PrLayoutGroup_Decoration]).background;
}
void promptSegmentTracksInsertionAndUsesHeadroom() {
    Harness h({AIInfo{"alex", "m1"}}, true);
    h.display.headroom = h.display.potentialHeadroom = 4;
    auto cell = [&] { return prLayoutNodeNextSibling(h.tree, h.view.prompt); };
    const auto start = h.bounds(cell());
    h.type("abc");
    h.frame();
    CHECK(h.bounds(cell()).left > start.left);
    auto redAt = [&](double at) {
        h.time = at - 1.0 / 60;
        h.frame();
        return fillOf(h, cell()).r;
    };
    // The caret is the one-pip scanner's lamp in orange (caretIsTheBluePipOutOfPhase): over a cycle its light falls
    // below the plain ink and burns past it into the headroom; the same time draws the same.
    float low = 10, high = 0;
    for (int f = 0; f < 120; ++f) {
        const float r = redAt(10 + f / 60.0);
        low = std::min(low, r);
        high = std::max(high, r);
    }
    CHECK(low < 1 && high > 1);
    CHECK(redAt(10.3) == redAt(10.3));
    prUiTextEditSetSelection(h.ui, h.view.prompt, {0, 2});
    h.frame();
    CHECK(cell() == kPrLayoutNodeNone);
}

void newGlyphsFadeWithoutRelightingOldText() {
    Harness h({AIInfo{"alex", "m1"}}, true);
    h.display.headroom = h.display.potentialHeadroom = 4;
    auto settings = [&] {
        h.view.windowApp.transcriptStyle.glyphPeak = 3;
        h.view.windowApp.surface.prompt.bold = true;
        h.view.windowApp.surface.prompt.textPeak = 1.8f;
    };
    h.type("old");
    h.time += 1;
    settings();
    h.type("!");
    auto checkGlow = [&](PrLayoutNode root, const char* text, unsigned start, unsigned end) {
        auto leaf = h.findText(root, text);
        CHECK(leaf != kPrLayoutNodeNone);
        if (leaf == kPrLayoutNodeNone) return;
        PrLayoutHighlight lit{};
        const auto count = prLayoutNodeHighlights(h.tree, leaf, &lit, 1);
        if (count != 1) std::fprintf(stderr, "%s has %u glow ranges (%u..%u)\n", text, count, lit.start, lit.end);
        CHECK(count == 1);
        CHECK(lit.start == start && lit.end == end && prColorFromColor16(lit.color).r > 1);
    };
    CHECK(prLayoutNodeHighlights(h.tree, h.findText(h.view.prompt, "old!"), nullptr, 0) == 0);
    const auto value = prLayoutNodeFirstChild(h.tree, h.view.prompt);
    const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, value));
    const auto font = prLayoutFontStyleRecord(h.tree, record.groups[PrLayoutGroup_Font]).font;
    CHECK(font && prTextFontStyle(font).weight == 700);
    CHECK(prColorFromColor16(prLayoutColorStyleRecord(h.tree, record.groups[PrLayoutGroup_Color]).color).r > 1);
    std::string reply = "abc";
    h.view.growing = [&](std::size_t) { return &reply; };
    settings();
    h.frame();
    h.time += 1;
    settings();
    h.frame();
    reply += "d";
    settings();
    h.frame();
    checkGlow(h.window(), "abcd", 3, 4);
    h.time += 1;
    settings();
    h.frame();
    CHECK(prLayoutNodeHighlights(h.tree, h.findText(h.window(), "abcd"), nullptr, 0) == 0);
}

PrColor borderOf(const Harness& h, PrLayoutNode node, PrRectSide side) {
    PrLayoutStyle record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
    return prLayoutDecorationStyleRecord(h.tree, record.groups[PrLayoutGroup_Decoration]).borderColor[side];
}

bool colorMatches(PrColor color, unsigned rgb) {
    const auto expected = style::rgb(rgb);
    // Layout stores 16-bit floats. The tolerance is narrower than one 8-bit channel step.
    return std::abs(color.r - expected.r) < 0.001f && std::abs(color.g - expected.g) < 0.001f &&
           std::abs(color.b - expected.b) < 0.001f && color.a == 1.0f;
}

// Check the rendered text foreground and its nearest painted surface. Return the latter so a test can distinguish
// a tag inside a bubble from a tag somewhere else on the same-colored background.
PrLayoutNode checkTextPaint(const Harness& h, const std::string& text, unsigned ink, unsigned fill) {
    const auto leaf = h.findText(h.window(), text);
    if (leaf == kPrLayoutNodeNone) std::fprintf(stderr, "no text %s\n", shown(text).c_str());
    CHECK(leaf != kPrLayoutNodeNone);
    if (leaf == kPrLayoutNodeNone) return leaf;
    const auto label = prLayoutNodeParent(h.tree, leaf);
    const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, label));
    const auto foreground = prLayoutColorStyleRecord(h.tree, record.groups[PrLayoutGroup_Color]).color;
    if (!colorMatches(prColorFromColor16(foreground), ink)) {
        const auto color = prColorFromColor16(foreground);
        std::fprintf(stderr, "unexpected foreground for %s (%.2f,%.2f,%.2f wanted #%06x)\n",
                     text.c_str(), color.r, color.g, color.b, ink);
    }
    CHECK(colorMatches(prColorFromColor16(foreground), ink));
    for (auto n = label; n != kPrLayoutNodeNone; n = prLayoutNodeParent(h.tree, n)) {
        const auto background = fillOf(h, n);
        if (background.a > 0) {
            if (!colorMatches(background, fill))
                std::fprintf(stderr, "unexpected background for %s (%.2f,%.2f,%.2f wanted #%06x)\n",
                             text.c_str(), background.r, background.g, background.b, fill);
            CHECK(colorMatches(background, fill));
            return n;
        }
    }
    CHECK(false);
    return kPrLayoutNodeNone;
}

// In the see-through overlay only the window background and the tab strip's fill let what is behind show through:
// the prompt box, its border, the bubbles (the queued one too) and all text are opaque.
void hideModeTranscript(Model& model, std::size_t tab);

// An account switch, automatic or the person's (Glenn, 2026-11-30: "If you auto switch to another account, show it to
// me", "light blue, bold white text", "Switched to <account email>"): in the shipped profile, in hide mode and out of
// it, one bubble on the AI's left edge where a notice's text starts, light blue (credits_bubble.h kSwitchFill) with
// one line in bold white, "Switched to <email>", the label after the email left out; "Switched to <label>" where no
// email is configured. One bubble per switch: an event in the transcript, never repeated by a redraw. Plant: the
// profile's "Switched to " fragment back, or hiddenEntry without its switch exception.
void switchNoticeBubble() {
    Harness h;
    hideModeTranscript(h.model, 0);
    h.model.append(0, Entry{EntryKind::Notice, "Usage limit reached."});   // where a notice's text starts
    const std::string prefix(kAccountSwitchPrefix);
    const std::string email = "subscriber@example.test";
    const auto end = static_cast<std::uint32_t>(prefix.size() + email.size());
    h.model.append(0, Entry{EntryKind::Notice, prefix + email + " (work)", end});
    // The person's prompt between them: each switch is then its own event (switchRunIsOneBubble has the run).
    h.model.append(0, Entry{EntryKind::Person, "carry on"});
    h.model.append(0, Entry{EntryKind::Notice, prefix + "spare", static_cast<std::uint32_t>(prefix.size())});
    const std::string line = prefix + email;
    const PrRect notice = [&] {
        h.view.hideMode = false;
        h.frame();
        h.frame();
        return h.bounds(h.findText(h.window(), "Usage limit reached."));
    }();
    for (const bool hide : {true, false}) {
        h.view.hideMode = hide;
        for (int i = 0; i < 3; ++i) h.frame();
        CHECK(h.findText(h.window(), line) != kPrLayoutNodeNone);
        CHECK(!h.findTextStarting(h.window(), line + " ("));
        CHECK(h.findText(h.window(), prefix + "spare") != kPrLayoutNodeNone);
        for (const std::string& text : {line, prefix + "spare"}) {
            const auto label = prLayoutNodeParent(h.tree, h.findText(h.window(), text));
            const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, label));
            const PrColor ink = prColorFromColor16(prLayoutColorStyleRecord(h.tree, record.groups[PrLayoutGroup_Color]).color);
            CHECK(ink.r == 1 && ink.g == 1 && ink.b == 1);
            CHECK(prTextFontStyle(prLayoutFontStyleRecord(h.tree, record.groups[PrLayoutGroup_Font]).font).weight >= 600);
            PrColor fill{};
            for (auto n = label; n != h.window() && fill.a == 0; n = prLayoutNodeParent(h.tree, n)) fill = fillOf(h, n);
            // oklch(0.55 0.12 240) in sRGB: 0.077, 0.475, 0.690 (#1479b0).
            CHECK(std::abs(fill.r - 0.077f) < 0.004f && std::abs(fill.g - 0.475f) < 0.004f &&
                  std::abs(fill.b - 0.690f) < 0.004f && fill.a == 1);
            CHECK(near(h.bounds(h.findText(h.window(), text)).left, notice.left));
        }
    }
}

// A run of account switches with nothing shown between them is one bubble, the latest (Glenn, 2026-12-01, of ten
// "Switched to ..." bubbles stacked from going back and forth: "can you make them just a status notification that
// replaces the previous one, not stacking like this?"). A switch the person then works after stays in the history
// ("if I actually type some stuff and engage with the AI and the AI works then yes, sure stick it in the history").
// Plant: drop the pop in itemsOf; every switch of the run shows.
void switchRunIsOneBubble() {
    const std::string prefix(kAccountSwitchPrefix);
    for (const bool hide : {true, false}) {
        Harness h;
        h.view.hideMode = hide;
        const auto switched = [&](const std::string& email) {
            const auto end = static_cast<std::uint32_t>(prefix.size() + email.size());
            h.model.append(0, Entry{EntryKind::Notice, prefix + email + " (work)", end});
        };
        const auto shows = [&](const std::string& email) {
            return h.findText(h.window(), prefix + email) != kPrLayoutNodeNone;
        };
        const auto frames = [&] { for (int i = 0; i < 3; ++i) h.frame(); };
        h.model.append(0, Entry{EntryKind::Person, "hello"});
        switched("a@example.test");
        frames();
        CHECK(shows("a@example.test"));
        // Back and forth, one at a time as the person does it: each replaces the one before.
        switched("b@example.test");
        frames();
        CHECK(!shows("a@example.test") && shows("b@example.test"));
        switched("a@example.test");
        switched("c@example.test");
        frames();
        CHECK(!shows("a@example.test") && !shows("b@example.test") && shows("c@example.test"));
        // The person types and the AI works: that switch is history now, and the next one is a bubble of its own.
        h.model.append(0, Entry{EntryKind::Person, "do it"});
        h.model.append(0, Entry{EntryKind::AI, "done"});
        switched("d@example.test");
        frames();
        CHECK(shows("c@example.test") && shows("d@example.test"));
        switched("e@example.test");
        frames();
        CHECK(shows("c@example.test") && !shows("d@example.test") && shows("e@example.test"));
        CHECK(h.findText(h.window(), "do it") != kPrLayoutNodeNone && h.findText(h.window(), "done") != kPrLayoutNodeNone);
    }
}

// Peer talk (docs/peer-talk.md): in stock hide mode (transcript_style.hide_mode.peer_talk = "show"), incoming bus
// messages and tool lines in a turn another AI's message opened stay hidden by hide_mode.kinds, while the AI's own
// white prose messages (completed and growing) stay visible so the person sees the AI acting on and discussing the
// message. With "peer_talk": "fold", peer talk shows nothing at all (no line, no count, no Show, no space) except the
// AI's question that ends its turn.
void peerTalkStockShowsProseAndHidesBusAndTools() {
    const auto peer = [](EntryKind kind, std::string text) {
        Entry e{kind, std::move(text)};
        e.peer = true;
        return e;
    };
    const auto contains = [](Harness& h, const std::string& part) {
        std::vector<std::string> texts;
        textsUnder(h, h.window(), texts);
        for (const auto& t : texts) if (t.find(part) != std::string::npos) return true;
        return false;
    };
    const auto frames = [](Harness& h) { for (int i = 0; i < 3; ++i) h.frame(); };

    Harness h;
    CHECK(!h.look.transcriptStyle.hideModeFoldsPeerTalk);
    h.view.hideMode = true;
    CursorState cursor = CursorState::Busy;
    std::string live = "Streaming peer summary.";
    bool growingPeer = true;
    h.view.cursor = [&](std::size_t) { return cursor; };
    h.view.growing = [&](std::size_t) { return &live; };
    h.view.growingPeer = [&](std::size_t) { return growingPeer; };

    h.model.append(0, Entry{EntryKind::Person, "hello"});
    h.model.append(0, Entry{EntryKind::AI, "Hi there."});
    h.model.append(0, peer(EntryKind::Bus, "stella\nCan you check the ring test?"));
    h.model.append(0, peer(EntryKind::AI, "Noted, checking the ring test."));
    h.model.append(0, peer(EntryKind::Tool, "Bash: ctest -R ring"));
    h.model.append(0, peer(EntryKind::AI, "Done with the ring test."));
    h.model.append(0, peer(EntryKind::Tool, "nexus_bus_send: to stella"));
    h.model.append(0, peer(EntryKind::Bus, "stella\nMerged, thank you."));
    frames(h);

    // Hide mode on (stock): both white AI prose replies and live growing peer text show; bus messages and tools hide.
    CHECK(contains(h, "hello") && contains(h, "Hi there."));
    CHECK(contains(h, "Noted, checking the ring test.") && contains(h, "Done with the ring test."));
    CHECK(contains(h, "Streaming peer summary."));
    CHECK(!contains(h, "Can you check the ring test?") && !contains(h, "Merged, thank you."));
    CHECK(!contains(h, "message from") && !contains(h, "Bash: ctest -R ring") && !contains(h, "nexus_bus_send"));

    // Command-H toggles hide mode off: incoming bus messages and tool lines appear; Command-H again restores hide mode.
    live.clear();
    growingPeer = false;
    cursor = CursorState::Idle;
    h.key(PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
    frames(h);
    CHECK(!h.view.hideMode);
    CHECK(contains(h, "Can you check the ring test?") && contains(h, "Merged, thank you."));
    CHECK(contains(h, "Noted, checking the ring test.") && contains(h, "Done with the ring test."));
    CHECK(contains(h, "ctest -R ring"));

    h.key(PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
    frames(h);
    CHECK(h.view.hideMode);
    CHECK(contains(h, "Noted, checking the ring test.") && contains(h, "Done with the ring test."));
    CHECK(!contains(h, "Can you check the ring test?") && !contains(h, "Merged, thank you."));
    CHECK(!contains(h, "ctest -R ring"));
}

void peerTalkHiddenShowsNothing() {
    std::string why;
    TranscriptStyle foldedStyle;
    CHECK(readTranscriptStyleJson(R"({"hide_mode": {"peer_talk": "fold"}})", foldedStyle, why) && why.empty() &&
          foldedStyle.hideModeFoldsPeerTalk);
    const auto fold = [](Harness& h) {
        h.view.windowApp.transcriptStyle.hideModeFoldsPeerTalk = true;
        h.look.transcriptStyle.hideModeFoldsPeerTalk = true;
    };
    const auto peer = [](EntryKind kind, std::string text) {
        Entry e{kind, std::move(text)};
        e.peer = true;
        return e;
    };
    const auto contains = [](Harness& h, const std::string& part) {
        std::vector<std::string> texts;
        textsUnder(h, h.window(), texts);
        for (const auto& t : texts) if (t.find(part) != std::string::npos) return true;
        return false;
    };
    const auto frames = [&](Harness& h) {
        for (int i = 0; i < 3; ++i) {
            fold(h);
            h.frame();
        }
    };
    const auto table = [&](Model& model, bool withPeer) {
        model.append(0, Entry{EntryKind::Person, "hello"});
        model.append(0, Entry{EntryKind::AI, "Hi there."});
        if (withPeer) {
            model.append(0, peer(EntryKind::Bus, "stella\nCan you check the ring test?"));
            model.append(0, peer(EntryKind::AI, "Noted, checking."));
            model.append(0, peer(EntryKind::Tool, "nexus_bus_send: to stella"));
            model.append(0, peer(EntryKind::Bus, "nexus/emma\nAlso the queue."));
            model.append(0, peer(EntryKind::AI, "Done with both."));
        }
        model.append(0, Entry{EntryKind::Person, "what are you two doing?"});
    };
    {
        // With peer_talk "fold": nothing of it, and the layout is the one without it.
        Harness with, without;
        fold(with);
        fold(without);
        with.view.hideMode = without.view.hideMode = true;
        table(with.model, true);
        table(without.model, false);
        frames(with);
        frames(without);
        CHECK(contains(with, "Hi there.") && contains(with, "hello") && contains(with, "what are you two doing?"));
        CHECK(!contains(with, "Noted, checking.") && !contains(with, "Done with both.") && !contains(with, "ring test"));
        CHECK(!contains(with, "messages with") && !contains(with, "message with") && !contains(with, "Stella"));
        CHECK(with.findText(with.window(), "Show") == kPrLayoutNodeNone);
        CHECK(with.view.hiddenItems.size() > 0 && without.view.hiddenItems.size() > 0);
        if (with.view.hiddenItems.empty() || without.view.hiddenItems.empty()) return;
        CHECK(with.view.hiddenItems[0].first.size() == without.view.hiddenItems[0].first.size());
        // No space: from the AI's reply to the person's next message is the same distance with the peer talk as
        // without it, wherever the transcript is scrolled.
        const auto gap = [](Harness& h) {
            const auto above = h.findText(h.window(), "Hi there.");
            const auto below = h.findText(h.window(), "what are you two doing?");
            CHECK(above != kPrLayoutNodeNone && below != kPrLayoutNodeNone);
            if (above == kPrLayoutNodeNone || below == kPrLayoutNodeNone) return -1.0f;
            return h.bounds(below).top - h.bounds(above).bottom;
        };
        const float withGap = gap(with), withoutGap = gap(without);
        CHECK(withoutGap > 0 && std::abs(withGap - withoutGap) < 0.5f);
    }
    {
        // Hide mode off (even with peer_talk "fold"): every entry as before.
        Harness h;
        fold(h);
        h.view.hideMode = false;
        table(h.model, true);
        frames(h);
        CHECK(contains(h, "Noted, checking.") && contains(h, "Done with both.") && contains(h, "ring test"));
        CHECK(!contains(h, "messages with"));
    }
    {
        // A turn the person started is never hidden: another AI's message steered into it is not peer talk.
        Harness h;
        fold(h);
        h.view.hideMode = true;
        h.model.append(0, Entry{EntryKind::Person, "fix it"});
        h.model.append(0, Entry{EntryKind::Bus, "stella\nI can help"});
        h.model.append(0, Entry{EntryKind::AI, "Working on it with Stella."});
        frames(h);
        CHECK(contains(h, "Working on it with Stella."));
    }
    {
        // Under peer_talk "fold", a question that ends a peer turn shows once the turn is over, not while it runs; a
        // question mid-turn (a tool line of the turn follows) never does.
        Harness h;
        fold(h);
        h.view.hideMode = true;
        CursorState cursor = CursorState::Busy;
        h.view.cursor = [&](std::size_t) { return cursor; };
        h.model.append(0, peer(EntryKind::Bus, "stella\nShall we merge?"));
        h.model.append(0, peer(EntryKind::AI, "Which branch, Stella?"));
        h.model.append(0, peer(EntryKind::Tool, "nexus_bus_send: to stella"));
        h.model.append(0, peer(EntryKind::AI, "Should I merge Stella's branch now?"));
        frames(h);
        CHECK(!contains(h, "Should I merge") && !contains(h, "Which branch") && !contains(h, "message with"));
        cursor = CursorState::Idle;
        frames(h);
        CHECK(contains(h, "Should I merge Stella's branch now?") && !contains(h, "Which branch"));
        CHECK(!contains(h, "message with") && !contains(h, "Shall we merge"));
    }
    {
        // Under peer_talk "fold", peer text still growing shows nothing; the person's reply growing shows as ever.
        Harness h;
        fold(h);
        h.view.hideMode = true;
        std::string live = "Streaming to Stella";
        bool growingPeer = true;
        h.view.growing = [&](std::size_t) { return &live; };
        h.view.growingPeer = [&](std::size_t) { return growingPeer; };
        h.model.append(0, peer(EntryKind::Bus, "stella\nping"));
        frames(h);
        CHECK(!contains(h, "Streaming to Stella") && !contains(h, "message with"));
        growingPeer = false;
        frames(h);
        CHECK(contains(h, "Streaming to Stella"));
    }
}

// Which peer entries hide mode shows (src/peer_talk.h): only the AI's question that ends its turn, and that one
// undecided while it is the last entry and the turn still runs.
void peerShownDecides() {
    std::vector<Entry> t;
    const auto add = [&](EntryKind kind, std::string text) {
        Entry e{kind, std::move(text)};
        e.peer = true;
        t.push_back(std::move(e));
    };
    add(EntryKind::Bus, "nexus/stella\nhi");
    add(EntryKind::AI, "Which one, Stella?");       // a question to Stella, mid-turn: a tool follows
    add(EntryKind::Tool, "nexus_bus_send: to stella");
    add(EntryKind::AI, "Glenn, may I deploy?");     // ends the turn: another message follows
    add(EntryKind::Bus, "stella\nagain");
    add(EntryKind::AI, "Fine?");                    // the last entry: ends the turn only when not busy
    CHECK(peerShown(t, 0, false, false) == PeerShown::Hidden);
    CHECK(peerShown(t, 1, false, false) == PeerShown::Hidden);
    CHECK(peerShown(t, 2, false, false) == PeerShown::Hidden);
    CHECK(peerShown(t, 3, false, false) == PeerShown::Ask);
    CHECK(peerShown(t, 4, false, false) == PeerShown::Hidden);
    CHECK(peerShown(t, 5, false, false) == PeerShown::Ask);
    CHECK(peerShown(t, 5, true, false) == PeerShown::Undecided);
    CHECK(peerShown(t, 5, false, true) == PeerShown::Undecided);
}

void copyMarkdownConversation() {
    Harness h;
    h.model.append(0, Entry{EntryKind::Person, "**Hello**"});
    h.model.append(0, Entry{EntryKind::AI, "`world`"});
    h.frame();
    h.frame();
    const auto hello = h.findText(h.window(), "Hello");
    const auto world = h.findText(h.window(), "world");
    checkTextPaint(h, "world", h.look.transcriptStyle.ink, h.look.transcriptStyle.codeFill);
    CHECK(hello && world);
    if (!hello || !world) return;
    const auto span = prLayoutNodeParent(h.tree, world);
    const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, span));
    const auto font = prLayoutFontStyleRecord(h.tree, record.groups[PrLayoutGroup_Font]);
    CHECK(near(prTextFontStyle(font.font).size, style::kToolSize + 2));
    auto start = h.bounds(hello), end = h.bounds(world);
    std::string copied;
    FrameHost host;
    host.view = &h.view;
    host.model = &h.model;
    h.view.copy = [&](const std::string& s) { copied = s; return true; };
    auto event = [&](PrAppEvent e) { return host.event(e); };
    CHECK(event(pointerEvent(PrAppEventKind_PointerDown, {start.left + 0.1f, (start.top + start.bottom) / 2})));
    CHECK(event(pointerEvent(PrAppEventKind_PointerMove, {end.right - 0.1f, (end.top + end.bottom) / 2})));
    CHECK(event(pointerEvent(PrAppEventKind_PointerUp, {end.right - 0.1f, (end.top + end.bottom) / 2})));
    h.frame();
    CHECK(event(keyEvent(PrAppEventKind_KeyDown, 'C', PrAppKeyCode_KeyC, style::kCommand)));
    CHECK(copied == "Hello\n\nworld");
    h.frame();
    CHECK(prLayoutNodeHighlights(h.tree, hello, nullptr, 0) == 0);
    CHECK(prLayoutNodeHighlights(h.tree, world, nullptr, 0) == 0);

    // Both endpoints are in vertical whitespace over the middle of the same word.
    const float mid = (end.left + end.right) / 2;
    const PrVec2 above{mid, end.top - 3}, below{mid, end.bottom + 3};
    CHECK(event(pointerEvent(PrAppEventKind_PointerDown, above)));
    CHECK(event(pointerEvent(PrAppEventKind_PointerMove, below)));
    CHECK(event(pointerEvent(PrAppEventKind_PointerUp, below)));
    CHECK(event(keyEvent(PrAppEventKind_KeyDown, 'C', PrAppKeyCode_KeyC, style::kCommand)));
    CHECK(copied == "world");
    CHECK(event(pointerEvent(PrAppEventKind_PointerDown, {mid, (end.top + end.bottom) / 2})));
    CHECK(event(pointerEvent(PrAppEventKind_PointerUp, below)));
    CHECK(event(keyEvent(PrAppEventKind_KeyDown, 'C', PrAppKeyCode_KeyC, style::kCommand)));
    CHECK(copied.size() < 5 && !copied.empty() && std::string("world").ends_with(copied));

    // Start in the right margin beside the final word, then drag up across both speakers.
    const auto port = h.bounds(h.view.transcript);
    const PrVec2 blank{port.right - 8, (end.top + end.bottom) / 2};
    CHECK(blank.x > end.right);
    CHECK(event(pointerEvent(PrAppEventKind_PointerDown, blank)));
    const PrVec2 first{start.left, (start.top + start.bottom) / 2};
    CHECK(event(pointerEvent(PrAppEventKind_PointerMove, first)));
    CHECK(event(pointerEvent(PrAppEventKind_PointerUp, first)));
    copied.clear();
    CHECK(event(keyEvent(PrAppEventKind_KeyDown, 'C', PrAppKeyCode_KeyC, style::kCommand)));
    CHECK(copied == "Hello\n\nworld");
}

// On every touch screen a finger's drag over the transcript scrolls and selects nothing; a double tap still quotes the
// paragraph into the prompt, as a double-click does; a mouse's drag (an iPad's trackpad, a desktop) still selects
// (owner, 2026-12-03: "the touch and drag in the output window is scroll", "not select.", "double tap can select
// paragraph etc. that's fine -- and then quote."). Plant: let a finger's press drag a selection as a mouse's does.
void aFingerDragSelectsNothing() {
    Harness h;
    h.model.append(0, Entry{EntryKind::Person, "Hello there"});
    h.model.append(0, Entry{EntryKind::AI, "The quick brown fox jumps over the lazy dog."});
    h.frame(); h.frame();
    // The reply's first text leaf: on macOS the whole sentence, on Linux's faces its first run of it; either is the
    // paragraph's text, and a drag across it is a drag over the transcript.
    const auto quick = h.findTextStarting(h.window(), "The");
    CHECK(quick);
    if (!quick) return;
    const auto r = h.bounds(quick);
    const PrVec2 from{r.left + 1, (r.top + r.bottom) / 2}, to{r.right - 1, (r.top + r.bottom) / 2};
    std::string copied;
    FrameHost host;
    host.view = &h.view;
    host.model = &h.model;
    h.view.copy = [&](const std::string& s) { copied = s; return true; };
    const auto press = [&](PrAppEventKind kind, PrVec2 at, PrAppPointerType type, uint32_t clicks = 1) {
        auto e = pointerEvent(kind, at);
        e.pointer.type = type;
        e.pointer.clicks = kind == PrAppEventKind_PointerDown ? clicks : 0;
        return host.event(e);
    };
    const auto copy = [&] {
        copied.clear();
        host.event(keyEvent(PrAppEventKind_KeyDown, 'C', PrAppKeyCode_KeyC, style::kCommand));
        return copied;
    };
    for (const bool cancelled : {false, true}) {
        // A finger pressed on the text and dragged across it, then lifted, or cancelled as the system's pan takes it.
        press(PrAppEventKind_PointerDown, from, PrAppPointerType_Touch);
        for (int step = 1; step <= 4; ++step)
            press(PrAppEventKind_PointerMove, {from.x + (to.x - from.x) * float(step) / 4, from.y}, PrAppPointerType_Touch);
        // The cast: a conditional of two of the kit's enumerators is the enum's underlying type (MSVC /W4: C4244).
        press(static_cast<PrAppEventKind>(cancelled ? PrAppEventKind_PointerCancel : PrAppEventKind_PointerUp), to,
            PrAppPointerType_Touch);
        h.frame();
        CHECK(copy().empty());
        CHECK(prLayoutNodeHighlights(h.tree, quick, nullptr, 0) == 0);
    }
    // The same drag with a mouse selects the text, as it always has.
    press(PrAppEventKind_PointerDown, from, PrAppPointerType_Mouse);
    press(PrAppEventKind_PointerMove, to, PrAppPointerType_Mouse);
    press(PrAppEventKind_PointerUp, to, PrAppPointerType_Mouse);
    h.frame();
    CHECK(!copy().empty());
    // A double tap quotes the paragraph into the prompt.
    CHECK(h.model.tab(0).draft.empty());
    press(PrAppEventKind_PointerDown, from, PrAppPointerType_Touch, 1);
    press(PrAppEventKind_PointerUp, from, PrAppPointerType_Touch);
    press(PrAppEventKind_PointerDown, from, PrAppPointerType_Touch, 2);
    press(PrAppEventKind_PointerUp, from, PrAppPointerType_Touch);
    h.frame();
    CHECK(h.model.tab(0).draft == "> The quick brown fox jumps over the lazy dog.\n\n");
}

void namedBusBubbles() {
    Harness h;
    h.model.append(0, {EntryKind::Bus, "sage\n**Build passed** and [logs](https://example.test/log)"});
    h.model.append(0, {EntryKind::Bus, "birch\nmessage.txt (4097 bytes)"});
    h.model.append(0, {EntryKind::Person, "nova-bus: this is ordinary human text"});
    for (int i = 0; i < 2; ++i) {
        h.view.windowApp.transcriptStyle.linkInk = 0x00ff00;
        h.frame();
    }
    const TranscriptStyle& shipped = h.look.transcriptStyle;
    CHECK(h.look.transcriptStyle.linkInk == 0x00ff00);
    const auto first = checkTextPaint(h, "message from sage", shipped.busInk, shipped.fill);
    CHECK(checkTextPaint(h, "Build passed", shipped.busInk, shipped.fill) == first);
    CHECK(checkTextPaint(h, "logs", shipped.busInk, shipped.fill) == first);
    const auto second = checkTextPaint(h, "message from birch", shipped.busInk, shipped.fill);
    CHECK(checkTextPaint(h, "message.txt (4097 bytes)", shipped.busInk, shipped.fill) == second);
    CHECK(first != second);
    const auto human = checkTextPaint(h, "nova-bus: this is ordinary human text", shipped.personInk, shipped.fill);
    CHECK(h.bounds(first).left < h.bounds(human).left);
    CHECK(h.bounds(h.findText(h.window(), "message from sage")).bottom <= h.bounds(h.findText(h.window(), "Build passed")).top + 1);
}

// The transcript has two edges (docs/policy.md, "One left edge, one right edge"; Glenn, 2026-11-29: "All stuff from AI
// aligns left." and "All stuff from the human aligns right!"). A transcript of every kind of entry: the person's
// messages, a group of command lines, an AI reply with a heading, paragraphs, a list with a nested list, a code block
// and a quote, a notice and another AI's bus message.
void edgesTranscript(Model& model) {
    model.append(0, {EntryKind::Person, "Please put the paper on the roadmap."});
    model.append(0, {EntryKind::Tool, "Bash: cd roadmap && nova-roadmap render"});
    model.append(0, {EntryKind::Tool, "Bash: git status -s"});
    model.append(0, {EntryKind::AI,
        "## The roadmap\n\n"
        "The paper is on the roadmap as a new row in the Width area.\n\n"
        "The entry's note records:\n\n"
        "- **The source:** your word, and the paper with its link.\n"
        "- **The open questions:**\n"
        "  - whether the loops can draft usefully;\n"
        "  - whether the gain survives batched decode.\n"
        "- **The gate:** it is measured first.\n\n"
        "```\nnova-roadmap check\n```\n\n"
        "> A quoted line.\n\n"
        "The roadmap page is regenerated and its check passes."});
    model.append(0, {EntryKind::Notice, "The turn was stopped."});
    model.append(0, {EntryKind::Person, "Thanks. Merge it once it is green."});
    model.append(0, {EntryKind::Bus, "sage\nBuild passed on main."});
}

struct Edges {
    float left = 0, right = 0;          // the AI's left edge (the command block's box) and the person's right edge
    std::vector<float> starts, ends;    // each AI entry's leftmost box; each person entry's rightmost box
    float lamp = 0;                     // the working strip's first cell
};

// The leftmost and rightmost of the boxes under `node` (not `node` itself) that have any width.
void extent(const Harness& h, PrLayoutNode node, float& left, float& right) {
    for (PrLayoutNode n = prLayoutNodeFirstChild(h.tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(h.tree, n)) {
        const auto b = h.bounds(n);
        if (b.right - b.left > 0.5f) {
            left = std::min(left, b.left);
            right = std::max(right, b.right);
        }
        extent(h, n, left, right);
    }
}

// Every edge of the transcript at the last layout, checked as it is read: every AI entry starts on the command block's
// left edge and every person entry ends on one right edge, and nothing in the column is left out.
Edges transcriptEdges(Harness& h, bool held) {
    Edges e;
    const auto entries = h.entries();
    const PrLayoutNode column = prLayoutNodeParent(h.tree, entries.front());
    const auto entryOf = [&](PrLayoutNode n) {
        while (n != kPrLayoutNodeNone && prLayoutNodeParent(h.tree, n) != column) n = prLayoutNodeParent(h.tree, n);
        return n;
    };
    const auto leaf = [&](const std::string& text) {
        const auto found = h.findText(h.window(), text);
        if (!found) std::fprintf(stderr, "transcriptEdges: no text \"%s\"\n", text.c_str());
        CHECK(found);
        return found;
    };
    const auto command = entryOf(leaf("$ git status -s"));
    e.left = h.bounds(command).left;
    std::set<PrLayoutNode> ai{command}, person;
    for (const auto* text : {"The roadmap", "Build passed on main.", "The turn was stopped."}) ai.insert(entryOf(leaf(text)));
    for (const auto* text : {"Please put the paper on the roadmap.", "Thanks. Merge it once it is green."})
        person.insert(entryOf(leaf(text)));
    if (held) person.insert(entryOf(leaf("Held for later.")));

    // The working strip: the entry after the transcript's last, before a held message.
    const auto scanner = entries[entries.size() - (held ? 2 : 1)];
    CHECK(!ai.contains(scanner) && !person.contains(scanner));
    const auto lamp = prLayoutNodeFirstChild(h.tree, scanner);
    CHECK(lamp);
    e.lamp = lamp ? h.bounds(lamp).left : -1;
    CHECK(near(e.lamp, e.left));

    // Every entry in the column is one of these (or a spacer with no height).
    for (const auto entry : entries)
        CHECK(entry == scanner || ai.contains(entry) || person.contains(entry) || h.height(entry) < 0.5f);
    e.right = -1;
    for (const auto entry : person) {
        float left = 1e9f, right = -1e9f;
        extent(h, entry, left, right);
        e.ends.push_back(right);
        if (e.right < 0) e.right = right;
        CHECK(near(right, e.right));
    }
    for (const auto entry : ai) {
        if (entry == command) continue;     // the edge itself: its box, not its text, is the edge
        float left = 1e9f, right = -1e9f;
        extent(h, entry, left, right);
        e.starts.push_back(left);
        if (!near(left, e.left)) {
            PrLayoutNode text = entry;
            while (text != kPrLayoutNodeNone && prLayoutNodeKind(h.tree, text) != PrLayoutNodeKind_Text) text = prLayoutNodeFirstChild(h.tree, text);
            const PrStringView t = text ? prLayoutNodeText(h.tree, text) : PrStringView{};
            std::fprintf(stderr, "transcriptEdges: the AI entry \"%.*s\" starts at %.1f, the command block at %.1f\n",
                int(t.size), t.data ? t.data : "", left, e.left);
        }
        CHECK(near(left, e.left));
    }

    // The reply's parts by name: a heading, paragraphs and the code block start on the edge.
    for (const auto* text : {"The roadmap", "The paper is on the roadmap as a new row in the Width area.",
             "The roadmap page is regenerated and its check passes.", "nova-roadmap check"}) {
        // By its first words: an orphan break draws a paragraph as two leaves, the first of them its opening.
        const auto found = h.findTextStarting(h.window(), std::string(text).substr(0, 24));
        CHECK(found);
        if (found) {
            const float at = h.bounds(found).left;
            if (!near(at, e.left)) std::fprintf(stderr, "transcriptEdges: \"%s\" starts at %.1f, the command block at %.1f\n", text, at, e.left);
            CHECK(near(at, e.left));
        }
    }
    // A bullet sits on the edge and its item text hangs after it; a nested bullet steps in to its parent item's text.
    // A list item is a row: its marker, then its text (leaf, in a run, in the item's text).
    const auto itemText = [&](const std::string& text) { return prLayoutNodeParent(h.tree, prLayoutNodeParent(h.tree, leaf(text))); };
    const auto marker = [&](PrLayoutNode text) { return prLayoutNodeFirstChild(h.tree, prLayoutNodeParent(h.tree, text)); };
    const auto first = itemText("The source:");
    const auto questions = itemText("The open questions:");
    // By its start: with a wider system font (DejaVu Sans, Linux's default) the item wraps, and its text is a leaf per
    // line ("whether the loops can ", then the rest).
    const auto nestedLeaf = h.findTextStarting(h.window(), "whether the loops");
    CHECK(nestedLeaf);
    const auto nested = prLayoutNodeParent(h.tree, prLayoutNodeParent(h.tree, nestedLeaf));
    CHECK(near(h.bounds(marker(first)).left, e.left));
    CHECK(h.bounds(first).left > h.bounds(marker(first)).right - 0.5f);
    CHECK(near(h.bounds(marker(questions)).left, e.left));
    CHECK(near(h.bounds(marker(nested)).left, h.bounds(questions).left));
    CHECK(h.bounds(nested).left > h.bounds(marker(nested)).right - 0.5f);
    return e;
}

bool sameEdges(const Edges& a, const Edges& b) {
    if (a.starts.size() != b.starts.size() || a.ends.size() != b.ends.size()) return false;
    for (std::size_t i = 0; i < a.starts.size(); ++i) if (!near(a.starts[i], b.starts[i])) return false;
    for (std::size_t i = 0; i < a.ends.size(); ++i) if (!near(a.ends[i], b.ends[i])) return false;
    return near(a.left, b.left) && near(a.right, b.right) && near(a.lamp, b.lamp);
}

// Everything from the AI starts on one left edge, the command block's (its box, not its text): reply text, headings,
// bullets, code, quotes, notices, bus messages and the working strip, with no inset of their own; everything from the
// person ends on one right edge. At two zooms, while the AI works with and without a held message, and still: the
// edges are the same from one frame to the next (no frame draws them anywhere else).
void transcriptEdgesAreShared() {
    Harness h;
    h.extent = h.view.extent = {1000, 2400};
    edgesTranscript(h.model);
    h.view.cursor = [](std::size_t) { return CursorState::Busy; };
    for (int zoom = 0; zoom < 2; ++zoom) {
        if (zoom) h.larger();
        h.frame();
        h.frame();
        const Edges working = transcriptEdges(h, false);
        for (int still = 0; still < 3; ++still) {
            h.frame();
            CHECK(sameEdges(transcriptEdges(h, false), working));
        }
        h.model.set_draft(0, "Held for later.");
        h.model.hold_draft(0);
        h.frame();
        h.frame();
        const Edges holding = transcriptEdges(h, true);
        // The strip leaves the flow under a held message, and stays on the edge.
        CHECK(near(holding.left, working.left) && near(holding.lamp, working.lamp));
        for (int still = 0; still < 3; ++still) {
            h.frame();
            CHECK(sameEdges(transcriptEdges(h, true), holding));
        }
        h.model.pop_held(0);
        h.frame();
        h.frame();
    }
}

// `nexus_input_tests --edges-shot FILE`: the transcript of transcriptEdgesAreShared, drawn at 2x as the window draws
// it (offscreen.h), to look at.
int edgesShot(const char* path) {
    Harness h;
    h.extent = h.view.extent = {1000, 1800};
    edgesTranscript(h.model);
    h.view.cursor = [](std::size_t) { return CursorState::Busy; };
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    for (int i = 0; i < 4; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

// `nexus_input_tests --prompt-shot FILE`: the prompt of an AI's tab at 2x as the window draws it (offscreen.h), to look
// at: no plus before the text.
int promptShot(const char* path) {
    Harness h;
    h.extent = h.view.extent = {900, 360};
    h.type("Hello");
    h.frame();
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    for (int i = 0; i < 4; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

// `nexus_input_tests --queue-shot FILE [before]`: a sent bubble, a bubble the server holds in its queue, and a held
// bubble, at 2x as the window draws them (offscreen.h), the AI at work. The queued bubble draws as a sent one: a bubble
// has two looks, held and sent (Glenn, 2026-12-02: "an extra state was invented for the bubble"), so `before`, kept for
// the callers that pass it, draws the same.
int queueShot(const char* path, bool before) {
    Harness h;
    h.extent = h.view.extent = {1000, 720};
    (void)before;
    h.view.cursor = [](std::size_t) { return CursorState::Working; };
    h.model.append(0, {EntryKind::Person, "Sent: the AI has this one."});
    h.model.append(0, {EntryKind::AI, "Working on it."});
    h.model.set_draft(0, "Queued: sent, waiting for the AI to take it.");
    h.model.queue(0);
    h.model.set_draft(0, "Held: not sent yet.");
    h.model.hold_draft(0);
    h.frame();
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    for (int i = 0; i < 4; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

// `nexus_input_tests --held-paragraphs-shot FILE`: two messages held one after the other, the first with a line break of
// its own, in the one dashed bubble at 2x as the window draws it (offscreen.h): a paragraph apiece, a blank line between
// them as in the text the release sends (Glenn, 2026-12-07, "I would prefer it if they had a paragraph spacing between
// them.").
int heldParagraphsShot(const char* path) {
    Harness h;
    h.extent = h.view.extent = {1000, 720};
    h.model.append(0, {EntryKind::Person, "Sent: the AI has this one."});
    h.model.append(0, {EntryKind::AI, "Working on it."});
    h.model.set_draft(0, "The first held message.\nIts own second line stays close.");
    h.model.hold_draft(0);
    h.model.set_draft(0, "The second held message, a paragraph of its own.");
    h.model.hold_draft(0);
    h.frame();
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    for (int i = 0; i < 4; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

// The owner's sentence (Glenn, 2026-12-01), then a line of every other inline style.
const std::string kItalicSentence = "This is testing markdown *cursive*. Notice how it doesn't work in prompt.";
const std::string kInlineStyles = "_under_, **strong**, ***both***, `code`, ~~strike~~ and https://example.com";

// `nexus_input_tests --prompt-markdown-shot FILE`: the person's sent bubble and, under it, the prompt holding the same
// Markdown as it is typed, at 2x as the window draws them (offscreen.h): what the bubble shows, the prompt shows.
// With CARET, the prompt's caret stands at that offset, as a person editing there puts it.
int promptMarkdownShot(const char* path, int caret = -1) {
    Harness h;
    h.extent = h.view.extent = {1200, 520};
    const std::string text = kItalicSentence + "\n" + kInlineStyles;
    h.model.append(0, {EntryKind::Person, text});
    h.model.set_draft(0, text);
    h.frame();
    h.frame();
    h.view.prompted = ~std::size_t(0);
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    for (int i = 0; i < 2; ++i) shot.frame();
    // The shot draws its own ui: the caret is set in it, between its frames, where its prompt reads it.
    if (caret >= 0)
        prUiTextEditSetSelection(shot.ui(), h.view.prompt, PrUiTextSelection{uint32_t(caret), uint32_t(caret)});
    for (int i = 0; i < 4; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

// `nexus_input_tests --draft-shot FILE TEXT`: the prompt holding TEXT with the caret at its end, at 2x as the window draws it.
int draftShot(const char* path, const char* text, float headroom = 0) {
    Harness h;
    if (headroom > 0) h.display.headroom = h.display.potentialHeadroom = headroom;
    h.extent = h.view.extent = {1200, 300};
    h.model.set_draft(0, text);
    h.frame();
    h.frame();
    h.view.prompted = ~std::size_t(0);
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    if (headroom > 0) shot.setHeadroom(headroom);
    for (int i = 0; i < 2; ++i) shot.frame();
    const auto end = uint32_t(std::strlen(text));
    prUiTextEditSetSelection(shot.ui(), h.view.prompt, PrUiTextSelection{end, end});
    for (int i = 0; i < 4; ++i) shot.frame();
    if (headroom > 0) {
        // With headroom, the brightest red of the text's first 40 characters (linear half floats), as a display of that
        // headroom draws them: the number the person's eye sees as the white of the text.
        std::vector<uint8_t> bytes;
        if (!shot.pixelsHdr(bytes, false)) return 1;
        const auto half = [](uint16_t v) {
            const int e = (v >> 10) & 31;
            const float m = float(v & 1023);
            return e == 0 ? m / 1024 * std::ldexp(1.f, -14) : (1 + m / 1024) * std::ldexp(1.f, e - 15);
        };
        float best = 0;
        for (uint32_t y = 420; y < 500; ++y)
            for (uint32_t x = 70; x < 600; ++x) {
                uint16_t v;
                std::memcpy(&v, &bytes[(size_t(y) * 2400 + x) * 8], 2);
                best = std::max(best, half(v));
            }
        std::printf("text peak red %g at headroom %g\n", double(best), double(headroom));
    }
    return shot.write(path, false) ? 0 : 1;
}

PrLayoutDecorationStyle decorationOf(const Harness& h, PrLayoutNode node) {
    if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) return prLayoutDecorationStyleDefault();
    const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
    return prLayoutDecorationStyleRecord(h.tree, record.groups[PrLayoutGroup_Decoration]);
}

// The scanner's lamps as the last frame drew them, left to right: each lamp's core lightness (the sum of its fill's
// channels), from the row the strip is (the transcript column's last child, as nudgeShot finds it).
std::vector<double> scannerLamps(const Harness& h) {
    PrLayoutNode row = kPrLayoutNodeNone;
    for (auto n = prLayoutNodeFirstChild(h.tree, h.view.conversation); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(h.tree, n))
        row = n;
    std::vector<double> out;
    for (auto n = prLayoutNodeFirstChild(h.tree, row); row != kPrLayoutNodeNone && n != kPrLayoutNodeNone;
            n = prLayoutNodeNextSibling(h.tree, n)) {
        const PrColor c = prColorFromColor16(decorationOf(h, n).background);
        out.push_back(double(c.r) + c.g + c.b);
    }
    return out;
}

// The nudge as the person makes it (Glenn, 2026-12-02: "It seems to be that the nudge flash on the knight rider bar is
// not reliable, or has gone away." and "extend the nudge so it flashes, then goes dark, before restarting the knight
// rider sweep left to right (after the sound finishes basically)."): an empty Enter pressed while the AI works with
// nothing queued, through the prompt as the window takes it, on made-up time, with one lamp and with four. On the frame
// after the press every lamp is lit alike, brighter than the sweep ever drew any lamp in the cycle before; the flash
// only falls, every lamp alike, to dark at scanner_nudge_seconds; the strip stays dark, every lamp unlit, until
// scanner_nudge_dark_seconds more have passed; then the sweep restarts with its first lamp, on the left, the lit one.
void emptyEnterNudgeFlashesTheScanner() {
    for (unsigned agents : {1u, 4u}) {
        Harness h;
        h.model.append(0, Entry{EntryKind::AI, "Working."});
        h.view.cursor = [](std::size_t) { return CursorState::Working; };
        h.view.activeAgents = [agents](std::size_t) { return agents; };
        const auto& style = h.view.windowApp.transcriptStyle;
        const auto tab = h.active().id;
        for (int i = 0; i < 120; ++i) h.frame();             // the sweep well under way
        double brightest = 0, dimmest = 1e9;                  // over a whole cycle of the sweep
        for (int i = 0; i < int(style.scannerSeconds * 60) + 2; ++i) {
            h.frame();
            const auto lamps = scannerLamps(h);
            CHECK(lamps.size() == agents);
            for (double v : lamps) brightest = std::max(brightest, v), dimmest = std::min(dimmest, v);
        }
        CHECK(h.view.scanners[h.view.scannerKey(tab)].nudged == -100);
        h.enter();                                            // the nudge: working, nothing queued, nothing held
        const double nudged = h.view.scanners[h.view.scannerKey(tab)].nudged;
        CHECK(nudged > 1000);
        const double fade = style.scannerNudgeSeconds, dark = style.scannerNudgeDarkSeconds;
        CHECK(fade > 0 && dark > 0);
        h.frame();
        const auto at = scannerLamps(h);
        CHECK(at.size() == agents);
        if (at.size() != agents) continue;
        for (double v : at) CHECK(v == at[0]);
        // The flash: every lamp near the head's full light, less the one frame of its fade since the press (with the
        // shipped 0.3 s fade, eased out, about a tenth of it; ScannerNudge::left).
        const double since = h.time - nudged, rest = 1 - since / fade;
        CHECK(since > 0 && since < fade);
        CHECK(at[0] > brightest * rest * rest * 0.95);
        double last = at[0], unlit = -1;
        bool sawDark = false;
        while (h.time + 1.0 / 60 < nudged + fade + dark) {
            h.frame();
            const double sinceNudge = h.time - nudged;
            const auto lamps = scannerLamps(h);
            if (lamps.size() != agents) { CHECK(lamps.size() == agents); break; }
            for (double v : lamps) CHECK(v == lamps[0]);      // no sweep: every lamp alike
            CHECK(lamps[0] <= last);                          // the flash only falls
            last = lamps[0];
            if (sinceNudge >= fade) {                         // the dark: every lamp as unlit as the sweep's darkest
                if (unlit < 0) unlit = lamps[0];
                CHECK(lamps[0] == unlit && unlit <= dimmest);
                sawDark = true;
            }
        }
        CHECK(sawDark);
        h.frame();                                            // the restart: the sweep from the left
        const auto restarted = scannerLamps(h);
        CHECK(restarted.size() == agents);
        if (restarted.size() != agents) continue;
        CHECK(h.time - nudged >= fade + dark);
        CHECK(restarted[0] > unlit);
        CHECK(restarted[0] == *std::max_element(restarted.begin(), restarted.end()));
        if (agents > 1) CHECK(restarted.back() < restarted[0]);
    }
}

// The cosmetic nudge on an idle AI shows the knight rider too (AGENTS.md "Prompts and sending", LOCKED: an empty Enter
// on an idle AI, and Command-Enter on nothing, are "nudge sound + knight rider"). On the stopped (grey) cell, the frame
// after the press lights the lamp brighter than the grey ever is, the flash only falls, and once the nudge's flash and
// dark have passed the cell is exactly the grey it was: nothing is sent. Plant: draw the lamp's colour from the cell's
// activity alone (0 when idle, as v1.0.19 did), and the frame after the press is still grey.
void idleNudgeFlashesTheStoppedCell() {
    for (PrAppModifierFlags modifiers : {PrAppModifierFlags(0), PrAppModifierFlags(style::kCommand)}) {
        Harness h;
        h.model.append(0, Entry{EntryKind::AI, "Done."});
        h.view.cursor = [](std::size_t) { return CursorState::Idle; };
        const auto& style = h.view.windowApp.transcriptStyle;
        const auto tab = h.active().id;
        for (int i = 0; i < 240; ++i) h.frame();             // settled: the grey cell
        const auto grey = scannerLamps(h);
        CHECK(grey.size() == 1);
        if (grey.size() != 1) continue;
        h.frame();
        CHECK(scannerLamps(h) == grey);                       // still while stopped
        h.enter(modifiers);                                   // the cosmetic nudge: idle, nothing typed, nothing held
        const double nudged = h.view.scanners[h.view.scannerKey(tab)].nudged;
        CHECK(nudged > 1000);
        CHECK(h.active().draft.empty() && h.active().held.empty());
        h.frame();
        const auto flash = scannerLamps(h);
        CHECK(flash.size() == 1);
        if (flash.size() != 1) continue;
        if (!(flash[0] > grey[0]))
            std::fprintf(stderr, "  idle nudge (%s): lamp %g after the press, grey %g\n",
                         modifiers ? "Command-Enter" : "Enter", flash[0], grey[0]);
        CHECK(flash[0] > grey[0]);
        double last = flash[0];
        while (h.time + 1.0 / 60 < nudged + style.scannerNudgeSeconds) {
            h.frame();
            const auto lamps = scannerLamps(h);
            if (lamps.size() != 1) { CHECK(lamps.size() == 1); break; }
            CHECK(lamps[0] <= last);                          // the flash only falls
            last = lamps[0];
        }
        for (int i = 0; i < 60; ++i) h.frame();               // past the flash and the dark
        CHECK(h.time - nudged > style.scannerNudgeSeconds + style.scannerNudgeDarkSeconds);
        CHECK(scannerLamps(h) == grey);                       // the stopped cell again, exactly
        CHECK(h.active().transcript.size() == 1);             // nothing sent
    }
}

PrColor16 inkOf(const Harness& h, PrLayoutNode node) {
    const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
    return prLayoutColorStyleRecord(h.tree, record.groups[PrLayoutGroup_Color]).color;
}

// A quote in the transcript as view.cpp's quoteBar draws it: the row holding the quoted text, and the bar in it to the
// text's left, a filled node with no text in it. Walks up from the quoted text to the transcript; none when no such
// bar stands beside it.
struct DrawnQuote { PrLayoutNode row = kPrLayoutNodeNone, bar = kPrLayoutNodeNone; };
DrawnQuote transcriptQuote(const Harness& h, PrLayoutNode leaf) {
    for (auto child = leaf, n = prLayoutNodeParent(h.tree, leaf); n != kPrLayoutNodeNone && n != h.view.transcript;
         child = n, n = prLayoutNodeParent(h.tree, n)) {
        for (auto c = prLayoutNodeFirstChild(h.tree, n); c != kPrLayoutNodeNone && c != child; c = prLayoutNodeNextSibling(h.tree, c))
            if (decorationOf(h, c).background != PrColor16{} && !h.findTextStarting(c, "")) return {n, c};
    }
    return {};
}

PrLayoutNode transcriptQuoteRow(const Harness& h, PrLayoutNode leaf) { return transcriptQuote(h, leaf).row; }

// The text leaves under `root` that together hold `text`, in order: one leaf, or more where the layout split the
// paragraph (an AI reply's orphan break, replyOrphanBreak, ends a leaf at the line it forces, and whether a paragraph
// takes one depends on the face's widths: DejaVu Sans on Linux, SF on macOS). Empty when no run of leaves is `text`.
std::vector<PrLayoutNode> paragraphLeaves(const Harness& h, PrLayoutNode root, std::string_view text) {
    std::vector<PrLayoutNode> leaves;
    std::vector<std::string_view> texts;
    textNodes(h.tree, root, [&](PrLayoutNode leaf) {
        const auto t = prLayoutNodeText(h.tree, leaf);
        leaves.push_back(leaf);
        texts.emplace_back(t.data ? t.data : "", t.size);
    });
    for (std::size_t i = 0; i < leaves.size(); ++i) {
        std::size_t at = 0;
        for (std::size_t j = i; j < leaves.size() && !texts[j].empty() && text.substr(at).starts_with(texts[j]); ++j) {
            at += texts[j].size();
            if (at == text.size()) return {leaves.begin() + std::ptrdiff_t(i), leaves.begin() + std::ptrdiff_t(j + 1)};
        }
    }
    return {};
}

// The text boxes of a paragraph's leaves (paragraphLeaves), in order, at most `capacity`.
uint32_t paragraphBoxes(const Harness& h, const std::vector<PrLayoutNode>& leaves, PrLayoutRect* boxes, uint32_t capacity) {
    uint32_t count = 0;
    for (const auto leaf : leaves) {
        const auto size = prLayoutNodeText(h.tree, leaf).size;
        count += prLayoutNodeTextRangeBoxes(h.tree, leaf, 0, uint32_t(size), PrLayoutCoordinates_Viewport, boxes + count,
                                            capacity - count);
        if (count >= capacity) return capacity;
    }
    return count;
}

void checkMarkdownQuote(Harness& h, bool marks) {
    const std::string words = "iW This quote wraps within the bubble when the available width is used up. "
                              "The following line stays inside the same bubble.";
    h.model.append(0, {EntryKind::AI, "> " + words + "\n>\n> Second paragraph\n\n│ Literal bar"});
    h.frame();
    h.frame();
    const auto paragraph = paragraphLeaves(h, h.window(), words);
    const auto first = paragraph.empty() ? kPrLayoutNodeNone : paragraph.front();
    const auto second = h.findText(h.window(), "Second paragraph");
    const auto literal = h.findText(h.window(), "│ Literal bar");
    CHECK(first && second && literal);
    if (!first || !second || !literal) return;
    auto container = [&](PrLayoutNode leaf) {
        const auto span = prLayoutNodeParent(h.tree, leaf);
        return prLayoutNodeParent(h.tree, prLayoutNodeParent(h.tree, span));
    };
    const auto content = container(first);
    const auto row = prLayoutNodeParent(h.tree, content);
    CHECK(h.hasText(row, "“") == marks && h.hasText(row, "”") == marks);
    // The quote is a bar beside its text (quoteBar), `quote_style`'s width, and no box: the row has no fill or outline.
    const auto decoration = decorationOf(h, row);
    CHECK(decoration.background == PrColor16{} && decoration.outlineStyle == PrDrawBorderStyle_None);
    const auto drawn = transcriptQuote(h, first);
    CHECK(drawn.row == row && drawn.bar);
    if (drawn.bar) CHECK(near(h.bounds(drawn.bar).right - h.bounds(drawn.bar).left, marks ? 1.f : 3.f));
    CHECK(content == container(second) && content != container(literal));
    CHECK(near(h.bounds(second).left, h.bounds(first).left));
    PrLayoutRect lines[16]{};
    for (const auto leaf : paragraph) CHECK(container(leaf) == content);
    const auto count = paragraphBoxes(h, paragraph, lines, 16);
    CHECK(count >= 2 && count <= 16);
    if (count < 2 || count > 16) return;
    const auto nextLine = std::find_if(lines + 1, lines + count, [&](const auto& box) {
        return prLayoutUnitToPx(box.top) > prLayoutUnitToPx(lines[0].top) + 1;
    });
    CHECK(nextLine != lines + count && near(prLayoutUnitToPx(lines[0].left), prLayoutUnitToPx(nextLine->left)));
}

std::vector<std::string> allTexts(const Harness& h);

// A double-click on text in the transcript quotes it (Glenn, 2026-11-29: "Double click on text in the output window is
// supposed to add it to the prompt window as a quote, and then move my input cursor below it \n\n, so I can quickly
// quote and type a response"): the whole paragraph double-clicked, not the word, goes to the end of the draft as
// Markdown "> " lines followed by two line feeds, the caret at the very end, the prompt focused, nothing sent, nothing
// left selected; a draft already typed stays, the quote a blank line after it; a second double-click appends another
// quote; a code block's lines are quoted as they are; a notice, a bus message and a tool line quote as they show. The
// transcript does not move, and the window is still from one frame to the next after it. The sent message shows the
// quote in its own box (quoteBubble), apart from the reply under it.
void quoteSelectionIntoPrompt() {
    Harness h;
    h.model.append(0, {EntryKind::AI, "First paragraph of words.\n\nSecond reply line.\n\n```\nint a = 1;\nint b = 2;\n```"});
    h.model.append(0, {EntryKind::Notice, "A notice line."});
    h.model.append(0, {EntryKind::Bus, "sage\nBuild passed on main."});
    h.frame(); h.frame();
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    const auto doubleClick = [&](const char* text) {
        const auto leaf = h.findText(h.window(), text);
        CHECK(leaf);
        if (!leaf) return;
        auto rect = h.bounds(leaf);
        // Inside the paragraph's last word: a word double-click would take "words." alone.
        auto e = pointerEvent(PrAppEventKind_PointerDown, {rect.right - 4, (rect.top + rect.bottom) / 2});
        e.pointer.clicks = 2;
        CHECK(host.event(e)); e.kind = PrAppEventKind_PointerUp; host.event(e); h.frame();
    };
    const auto offset = [&] {
        PrLayoutScrollInfo info{};
        CHECK(prLayoutNodeScrollInfo(h.tree, h.view.transcript, &info));
        return info.offset.y.raw;
    };
    const auto settled = [&] {
        CHECK(!h.view.selection.hasAI() && prUiFocus(h.ui) == h.view.prompt);
        // At the very end of what the prompt shows, under the quote (its `> ` marks rendered, not shown).
        CHECK(prUiTextEditSelection(h.ui, h.view.prompt).caret == showPrompt(h.model.tab(0).draft).text.size());
    };
    const auto sentBefore = h.model.tab(0).transcript.size();
    const auto top = offset();
    doubleClick("First paragraph of words.");
    CHECK(h.model.tab(0).draft == "> First paragraph of words.\n\n");
    settled();
    CHECK(h.model.tab(0).transcript.size() == sentBefore && h.model.tab(0).held.empty());
    CHECK(offset() == top);
    {
        // Still: the transcript and the prompt draw the same frame after frame.
        h.frame();
        const auto texts = allTexts(h);
        const auto at = offset();
        int moved = 0;
        for (int i = 0; i < 30; ++i) {
            h.frame();
            moved += allTexts(h) != texts || offset() != at;
        }
        CHECK(moved == 0);
    }

    // A second double-click appends another quote under the first.
    doubleClick("Second reply line.");
    CHECK(h.model.tab(0).draft == "> First paragraph of words.\n\n> Second reply line.\n\n");
    settled();

    // A draft already typed stays; the quote goes after it, a blank line apart. A code block's lines quote as they are.
    h.model.set_draft(0, "Thanks.");
    h.view.prompted = ~std::size_t(0);
    h.frame();
    doubleClick("int a = 1;\nint b = 2;\n");
    CHECK(h.model.tab(0).draft == "Thanks.\n\n> int a = 1;\n> int b = 2;\n\n");
    settled();

    // Text that is not the AI's quotes as it shows: a notice, a bus message's body.
    h.model.set_draft(0, "");
    h.view.prompted = ~std::size_t(0);
    h.frame();
    doubleClick("A notice line.");
    doubleClick("Build passed on main.");
    CHECK(h.model.tab(0).draft == "> A notice line.\n\n> Build passed on main.\n\n");
    settled();
    CHECK(h.model.tab(0).transcript.size() == sentBefore && h.model.tab(0).held.empty());

    // The person's sent message draws the quote beside its bar, and the reply under it outside the quote.
    h.model.append(0, {EntryKind::Person, "> Picked line.\n\nWhy that one?"});
    h.frame(); h.frame();
    const auto quoted = h.findText(h.window(), "Picked line.");
    const auto reply = h.findText(h.window(), "Why that one?");
    CHECK(quoted && reply);
    if (!quoted || !reply) return;
    const auto row = transcriptQuoteRow(h, quoted);
    CHECK(row != kPrLayoutNodeNone && h.findText(row, "Why that one?") == kPrLayoutNodeNone);
}

// The pointer over a node, which Prax's hover sees.
void hoverNode(Harness& h, FrameHost& host, PrLayoutNode node) {
    const auto r = h.bounds(node);
    auto move = pointerEvent(PrAppEventKind_PointerMove, {(r.left + r.right) / 2, (r.top + r.bottom) / 2});
    if (!host.event(move)) h.push(move);
    h.frame(); h.frame();
}

// A bus message shows whole, always (Glenn, 2026-11-29: "I would like AI messages sent between them just to show up in
// full. I don't want to see the expandable summary OK?"): the short label "message from <sender>" above its full body,
// however long, with no fold control and no key that folds it.
void busMessagesShowWhole() {
    Harness h;
    const std::string body = "Status report\n\n" + std::string(700, 'z') + "\n\nend of report";
    h.model.append(0, {EntryKind::Bus, "nexus/emma\n" + body});
    h.model.append(0, {EntryKind::Bus, "nexus/emma\nShort note\n\nAll green."});
    h.frame(); h.frame();
    CHECK(h.hasText(h.window(), "message from nexus/emma"));
    CHECK(h.hasText(h.window(), "Status report") && h.hasText(h.window(), "end of report"));
    CHECK(h.hasText(h.window(), "Short note") && h.hasText(h.window(), "All green."));
    CHECK(!h.hasText(h.window(), "nexus/emma ·"));
    CHECK(h.view.controls.empty());
    h.key(PrAppKey('E'), PrAppKeyCode_KeyE, style::kCommand | PrAppModifierFlag_Shift);
    h.frame();
    CHECK(h.hasText(h.window(), "Status report") && h.hasText(h.window(), "All green."));
}

// There are no copy buttons (Glenn, 2026-11-29): hovering a message or a code block, or selecting in it, draws no Copy
// button and registers no press region (View::controls holds nothing), a press where a button used to stand
// copies nothing; the copy key still copies the newest reply's source and the message holding an output selection, and
// a selected code block copies as its lines.
void copyButtons() {
    Harness h;
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    std::string copied;
    h.view.copy = [&](const std::string& s) { copied = s; return true; };
    const std::string source = "Here is **the** fix:\n\n```cpp\nint a = 1;\nint b = 2;\n```\n\nDone.";
    h.model.append(0, {EntryKind::Person, "Fix it"});
    h.model.append(0, {EntryKind::AI, source});
    h.frame(); h.frame();
    CHECK(!h.hasText(h.window(), "Copy"));
    const auto code = h.findText(h.window(), "int a = 1;\nint b = 2;\n");
    CHECK(code);
    if (!code) return;
    hoverNode(h, host, code);
    h.frame();
    CHECK(!h.hasText(h.window(), "Copy") && !h.hasText(h.window(), "Copied"));
    CHECK(h.view.controls.empty());
    // A press at the top right of the message, where the button stood, copies nothing.
    const auto codeBox = h.bounds(code);
    {
        auto e = pointerEvent(PrAppEventKind_PointerDown, {codeBox.right - 4, codeBox.top + 2});
        host.event(e); e.kind = PrAppEventKind_PointerUp; host.event(e); h.frame();
        CHECK(copied.empty() && !h.hasText(h.window(), "Copied"));
    }
    h.key(PrAppKey('C'), PrAppKeyCode_KeyC, style::kCommand | PrAppModifierFlag_Shift);
    CHECK(copied == source);
    // A double-clicked code block quotes as its lines, and copies nothing.
    copied.clear();
    auto e = pointerEvent(PrAppEventKind_PointerDown, {codeBox.left + 2, (codeBox.top + codeBox.bottom) / 2});
    e.pointer.clicks = 2;
    CHECK(host.event(e)); e.kind = PrAppEventKind_PointerUp; host.event(e); h.frame();
    CHECK(h.model.tab(0).draft == "> int a = 1;\n> int b = 2;\n\n" && copied.empty());
}

// Command-F opens the find bar over the tab's transcript with its field focused; typing counts the matches, lights
// them, and starts on the newest; Command-G and Enter step to the next, wrapping, Shift-Enter and Command-Shift-G to the
// previous; a match in a bus message (always shown whole) is current like any other; Escape closes the bar (the overlay stays)
// and gives the prompt back.
void findInTranscript() {
    Harness h;
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    h.model.append(0, {EntryKind::Person, "An apple a day"});
    h.model.append(0, {EntryKind::AI, "Apples and **apple** pie."});
    h.model.append(0, {EntryKind::Bus, "nexus/emma\nOrchard\n\n" + std::string(700, 'z') + " apple"});
    h.model.append(0, {EntryKind::AI, "No fruit here."});
    h.frame(); h.frame();
    h.key(PrAppKey('F'), PrAppKeyCode_KeyF, style::kCommand);
    h.frame();
    CHECK(h.view.find.open && h.view.find.field != kPrLayoutNodeNone && prUiFocus(h.ui) == h.view.find.field);
    h.type("apple");
    h.frame();
    CHECK(h.view.find.matches.query() == "apple" && h.view.find.matches.count() == 4);
    CHECK(h.hasText(h.window(), "4 of 4"));
    CHECK(h.model.tab(0).draft.empty());
    // The newest match is in the bus message, which always shows whole.
    CHECK(h.hasText(h.window(), "Orchard"));
    const auto pie = h.findText(h.view.transcript, "apple");
    CHECK(pie && prLayoutNodeHighlights(h.tree, pie, nullptr, 0) == 1);
    h.key(PrAppKey('G'), PrAppKeyCode_KeyG, style::kCommand);
    h.frame();
    CHECK(h.hasText(h.window(), "1 of 4") && h.hasText(h.window(), "Orchard"));
    h.enter();
    h.frame();
    CHECK(h.hasText(h.window(), "2 of 4"));
    h.enter(PrAppModifierFlag_Shift);
    h.key(PrAppKey('G'), PrAppKeyCode_KeyG, style::kCommand | PrAppModifierFlag_Shift);
    h.frame();
    CHECK(h.hasText(h.window(), "4 of 4") && h.model.tab(0).transcript.size() == 4 && h.model.tab(0).held.empty());
    h.model.append(0, {EntryKind::AI, "Another apple."});    // a reply arriving leaves the cursor where it was
    h.frame(); h.frame();
    CHECK(h.hasText(h.window(), "4 of 5"));
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    h.frame();
    CHECK(!h.view.find.open && h.hides == 0 && prUiFocus(h.ui) == h.view.prompt);
}

void outputParagraphSelection() {
    Harness h;
    h.model.append(0, {EntryKind::AI, "First **paragraph**.\n\nSecond reply."});
    h.model.append(0, {EntryKind::Person, "Human text"});
    h.model.append(0, {EntryKind::Tool, "Work in progress"});
    h.model.append(0, {EntryKind::AI, "Last reply."});
    h.frame(); h.frame();
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    auto select = [&](const char* text) {
        const auto leaf = h.findText(h.window(), text);
        CHECK(leaf);
        if (!leaf) return;
        auto rect = h.bounds(leaf);
        auto e = pointerEvent(PrAppEventKind_PointerDown, {rect.left + 2, (rect.top+rect.bottom)/2});
        e.pointer.clicks = 2;
        CHECK(host.event(e)); e.kind = PrAppEventKind_PointerUp; host.event(e); h.frame();
    };
    // A double-click quotes the paragraph (quoteSelectionIntoPrompt): an AI's as its Markdown source, the person's
    // text and a work group (every line of it) as they show; no output selection is left, and the prompt has the focus.
    select("Second reply.");
    CHECK(h.model.tab(0).draft == "> Second reply.\n\n");
    CHECK(!h.view.selection.hasAI() && prUiFocus(h.ui) == h.view.prompt);
    select("Human text");
    select("Work in progress");
    CHECK(h.model.tab(0).draft == "> Second reply.\n\n> Human text\n\n> Work in progress\n\n");
    h.model.set_draft(0, "");
    h.view.prompted = ~std::size_t(0);
    for (int i = 0; i < 90; ++i) h.frame();     // the prompt shrinks and the transcript's glide ends
    select("paragraph");
    CHECK(h.model.tab(0).draft == "> First paragraph.\n\n");
    CHECK(!h.view.selection.hasAI() && prUiFocus(h.ui) == h.view.prompt && h.hides == 0);
}

// A double-click in a list item quotes the item's own text: never its marker (•, "1." or "10.") nor the space after
// it. A nested item quotes only itself; a plain paragraph is the control. A drag across items leaves the markers out
// of the highlight and the copy the same way.
void listItemSelectionLeavesOutTheMarker() {
    struct Case { std::string source, item, marker; };
    const std::vector<Case> cases = {
        {"* star item words\n* another star item", "star item words", "• "},
        {"- dash item words\n- another dash item", "dash item words", "• "},
        {"1. first numbered words\n2. second numbered", "first numbered words", "1. "},
        {"10. tenth numbered words\n11. eleventh numbered", "tenth numbered words", "10. "},
        {"- outer item words\n    - nested item words\n- last item", "nested item words", "• "},
        {"- outer item words\n    - nested item words\n- last item", "outer item words", "• "},
        {"A plain paragraph of words.\n\nAnother paragraph.", "A plain paragraph of words.", ""},
    };
    for (const auto& c : cases) {
        Harness h;
        h.model.append(0, {EntryKind::AI, c.source});
        h.frame(); h.frame();
        FrameHost host;
        host.ui = h.ui; host.view = &h.view; host.model = &h.model;
        std::string copied;
        h.view.copy = [&](const std::string& s) { copied = s; return true; };
        const auto leaf = h.findText(h.window(), c.item);
        CHECK(leaf);
        if (!leaf) continue;
        const auto rect = h.bounds(leaf);
        auto e = pointerEvent(PrAppEventKind_PointerDown, {(rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2});
        e.pointer.clicks = 2;
        CHECK(host.event(e)); e.kind = PrAppEventKind_PointerUp; host.event(e); h.frame();
        if (!c.marker.empty()) CHECK(h.findText(h.window(), c.marker));   // the marker is drawn, and not quoted
        const auto& draft = h.model.tab(0).draft;
        if (draft != "> " + c.item + "\n\n")
            std::fprintf(stderr, "double-click in \"%s\" quoted \"%s\"\n", c.item.c_str(), draft.c_str());
        CHECK(draft == "> " + c.item + "\n\n");
        CHECK(copied.empty());
    }

    // Over several items: a drag runs from one item into the next.
    Harness h;
    h.model.append(0, {EntryKind::AI, "1. first numbered words\n2. second numbered words"});
    h.frame(); h.frame();
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    std::string copied;
    h.view.copy = [&](const std::string& s) { copied = s; return true; };
    const auto first = h.findText(h.window(), "first numbered words"), second = h.findText(h.window(), "second numbered words");
    CHECK(first && second);
    if (!first || !second) return;
    const auto a = h.bounds(first), b = h.bounds(second);
    CHECK(host.event(pointerEvent(PrAppEventKind_PointerDown, {a.left + 0.1f, (a.top + a.bottom) / 2})));
    CHECK(host.event(pointerEvent(PrAppEventKind_PointerMove, {b.right - 0.1f, (b.top + b.bottom) / 2})));
    CHECK(host.event(pointerEvent(PrAppEventKind_PointerUp, {b.right - 0.1f, (b.top + b.bottom) / 2})));
    h.frame();
    CHECK(prLayoutNodeHighlights(h.tree, h.findText(h.window(), "2. "), nullptr, 0) == 0);
    CHECK(host.event(keyEvent(PrAppEventKind_KeyDown, 'C', PrAppKeyCode_KeyC, style::kCommand)));
    if (copied != "first numbered words\n\nsecond numbered words") std::fprintf(stderr, "drag copied \"%s\"\n", copied.c_str());
    CHECK(copied == "first numbered words\n\nsecond numbered words");
}

// An AI's reply with the tables a reply carries: a short two-column table, one whose columns are aligned by their
// markers and whose cells and header carry bold, italic, code and links, and a wide one.
std::string tablesReply() {
    return "A short table:\n\n| Key | Value |\n| --- | --- |\n| a | 1 |\n| b | 22 |\n\n"
        "Aligned columns, formatting kept:\n\n"
        "| *Name* | `State` | **Count** |\n| :--- | :---: | ---: |\n"
        "| [nexus](https://example.org/nexus) | **ready** | 7 |\n"
        "| *prax* | `waiting` | 1,024 |\n| schema | done | 12 |\n\n"
        "A wide table:\n\n| Item | State | Next |\n| --- | --- | --- |\n"
        "| Sparse top-K | Fixed, quality gate **red** again | Keep investigating the quality threshold and confirm the "
        "result before merging, then run the long suite overnight and read it in the morning. |\n"
        "| Follow-up | | Verify |\n\nAfter the tables.";
}

// `nexus_input_tests --tables-shot DIR`: tablesReply drawn at 2x (offscreen.h) in a wide window, a narrower one where
// some tables' words still fit whole, and a narrow one where they do not.
int tablesShot(const char* dir) {
    int status = 0;
    for (const float width : {1200.f, 680.f, 460.f}) {
        Harness h;
        h.extent = h.view.extent = {width, 2200};
        h.model.append(0, {EntryKind::Person, "Show me the tables."});
        h.model.append(0, {EntryKind::AI, tablesReply()});
        h.frame();
        OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
        for (int i = 0; i < 6; ++i) shot.frame();
        const std::string path = std::string(dir) + "/tables-" + std::to_string(int(width)) + ".png";
        if (!shot.write(path.c_str(), false)) status = 1;
        else std::printf("%s\n", path.c_str());
    }
    return status;
}

void markdownTablesKeepColumns() {
    Harness h;
    const std::string table = "Before\n\n| Name | State |\n| :--- | ---: |\n| Alpha | **Ready** |\n| Beta | `Waiting` |\n\nAfter";
    ChatMarkdownCache cache;
    const auto& blocks = cache.get(table);
    CHECK(blocks.size() == 3 && blocks[1].tableRows.size() == 3);
    if (blocks.size() != 3 || blocks[1].tableRows.size() != 3) return;
    CHECK(blocks[1].tableRows[0][1].align == PrKitTextAlign_End);
    CHECK(blocks[1].tableRows[2][1].runs.front().inlineCode);
    h.model.append(0, {EntryKind::AI, table});
    h.frame(); h.frame(); h.frame();
    const auto alpha = h.findText(h.window(), "Alpha"), beta = h.findText(h.window(), "Beta");
    const auto ready = h.findText(h.window(), "Ready"), waiting = h.findText(h.window(), "Waiting");
    CHECK(alpha && beta && ready && waiting);
    CHECK(h.hasText(h.window(), "Name") && h.hasText(h.window(), "State"));
    CHECK(h.hasText(h.window(), "Before") && h.hasText(h.window(), "After"));
    if (!alpha || !beta || !ready || !waiting) return;
    CHECK(near(h.bounds(alpha).left, h.bounds(beta).left));
    CHECK(h.bounds(beta).top > h.bounds(alpha).top);
    CHECK(h.bounds(ready).left > h.bounds(alpha).right);
    CHECK(near(h.bounds(ready).right, h.bounds(waiting).right));
}

void usageReportBubble() {
    Harness h;
    h.extent = h.view.extent = {1400, 1500};
    h.model.append(0, {EntryKind::Person, "/usage"});
    const std::string cost = "Total cost:     $87.22\r\nTotal duration (API):  2h 25m\r\n"
        "Total duration (wall): 5h 3m\r\nUsage by model:\r\n  model-a: 77.1k input ($0.0471)\r\n"
        "  model-b: 538.9k output\r\nPrompt cache (main): 28 requests";
    h.model.append(0, {EntryKind::AI, cost});
    h.frame(); h.frame();
    const auto& theme = h.look.transcriptStyle;
    const auto bubble = checkTextPaint(h, "Session usage", theme.ink, theme.fill);
    for (const auto* line : {"$87.22", "2h 25m", "5h 3m", "model-a", "  ·  $0.0471", "77.1k input",
            "model-b", "538.9k output", "Prompt cache (main)", "28 requests"})
        CHECK(checkTextPaint(h, line, theme.ink, theme.fill) == bubble);
    auto top = [&](const char* text) { return h.bounds(h.findText(bubble, text)).top; };
    CHECK(top("$87.22") < top("2h 25m") && top("2h 25m") < top("5h 3m"));
    CHECK(top("model-a") < top("77.1k input") && top("77.1k input") < top("model-b"));
    const auto parts = selectedReplyParts(h.view, 1);
    CHECK(std::find(parts.begin(), parts.end(), "model-a  ·  $0.0471\n77.1k input") != parts.end());

    h.model.append(0, {EntryKind::Person, "/usage"});
    h.model.append(0, {EntryKind::AI, "Five-hour window\nWeekly window"});
    h.model.append(0, {EntryKind::Person, "Hello"});
    h.model.append(0, {EntryKind::AI, "Normal reply"});
    h.frame(); h.frame();
    checkTextPaint(h, "Five-hour window\nWeekly window", theme.ink, theme.fill);
    checkTextPaint(h, "Normal reply", theme.ink, *theme.panelFill);
}

PrLayoutNode tableCellOf(const Harness& h, PrLayoutNode leaf);

// A table's rows meet and its cells wrap, and a long column keeps its share of a squeezed table. The squeezed case is a
// table at a quarter of its natural width (every column at its max-content), measured in the faces this machine draws
// with: automatic table layout shares the room by the columns' content widths, so a window width in pixels squeezes a
// table harder where the face is wider (DejaVu Sans on Linux sets this table 21% wider than SF on macOS, where a
// quarter of it is the 680-pixel window this test used to take).
void markdownTableRowsMeetAndWrap() {
    const std::string next = "Keep investigating the quality threshold and confirm the result before merging.";
    const std::string md = "Before the table\n\n| Item | State | Next |\n| --- | --- | --- |\n"
        "| Sparse top-K | Fixed, quality gate **red** again | " + next + " |\n"
        "| Follow-up | | Verify |\n\nAfter the table";
    const auto layOut = [&](Harness& h, float width) {
        h.extent = h.view.extent = {width, 1100};
        h.model.append(0, {EntryKind::AI, md});
        for (int i = 0; i < 3; ++i) {
            h.view.windowApp.transcriptStyle.replyWidth = 60;
            h.frame();
        }
    };
    // The table's width in a window `width` wide, from its first column's start to its last column's end.
    const auto tableWidth = [&](float width) {
        Harness h;
        layOut(h, width);
        const auto first = tableCellOf(h, h.findText(h.window(), "Item")), last = tableCellOf(h, h.findText(h.window(), "Next"));
        return first && last ? h.bounds(last).right - h.bounds(first).left : 0.f;
    };
    // Its natural width, in a window wide enough to hold it; and two widths at which it fills the reply, which grows
    // in step with the window, to find the window that holds a quarter of the natural width.
    const float natural = tableWidth(4000), at680 = tableWidth(680), at1200 = tableWidth(1200);
    CHECK(natural > 0 && natural < 0.5f * 4000 && at680 > 0 && at1200 > at680 && at1200 < natural);
    if (!(natural > 0 && at1200 > at680)) return;
    const float quarter = 680 + (natural / 4 - at680) * (1200 - 680) / (at1200 - at680);
    for (float width : {quarter, 1200.f}) {
        Harness h;
        layOut(h, width);
        auto cell = [&](const std::string& content) {
            const auto leaf = h.findText(h.window(), content);
            auto node = leaf ? prLayoutNodeParent(h.tree, leaf) : kPrLayoutNodeNone;
            while (node) {
                const auto style = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
                if (prLayoutBoxStyleRecord(h.tree, style.groups[PrLayoutGroup_Box]).display == PrLayoutDisplay_TableCell)
                    break;
                node = prLayoutNodeParent(h.tree, node);
            }
            return node;
        };
        const auto item = cell("Item"), state = cell("State"), last = cell("Next");
        const auto detail = cell(next), verify = cell("Verify");
        CHECK(item && state && last && detail && verify);
        if (!item || !state || !last || !detail || !verify) continue;
        const auto a = h.bounds(item), b = h.bounds(state), c = h.bounds(last);
        const auto d = h.bounds(detail), e = h.bounds(verify);
        CHECK(near(a.right, b.left) && near(b.right, c.left));
        CHECK(near(c.bottom, d.top) && near(d.bottom, e.top));
        CHECK(near(c.left, d.left) && near(d.left, e.left) && near(c.right, e.right));
        CHECK(c.right <= h.extent.x && c.right - a.left <= 0.60f * width);
        CHECK(c.right - a.left > 0.50f * width);
        if (!(c.right - c.left >= (c.right - a.left) * 0.29f))
            std::fprintf(stderr, "table at %g: columns %g %g %g of %g\n", double(width), double(a.right - a.left),
                         double(b.right - b.left), double(c.right - c.left), double(c.right - a.left));
        CHECK(c.right - c.left >= (c.right - a.left) * 0.29f);
        PrLayoutRect lines[32]{};
        const auto leaf = h.findText(detail, next);
        const auto count = prLayoutNodeTextRangeBoxes(h.tree, leaf, 0, static_cast<uint32_t>(next.size()),
            PrLayoutCoordinates_Viewport, lines, 32);
        CHECK(count >= 2 && count <= 32);
        if (count && count <= 32) CHECK(prLayoutUnitToPx(lines[count - 1].bottom) <= d.bottom);
        CHECK(h.bounds(h.findText(h.window(), "After the table")).top >= e.bottom);
    }
}

// The table cell that holds `leaf`, or none.
PrLayoutNode tableCellOf(const Harness& h, PrLayoutNode leaf) {
    auto node = leaf ? prLayoutNodeParent(h.tree, leaf) : kPrLayoutNodeNone;
    while (node) {
        const auto style = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
        if (prLayoutBoxStyleRecord(h.tree, style.groups[PrLayoutGroup_Box]).display == PrLayoutDisplay_TableCell) break;
        node = prLayoutNodeParent(h.tree, node);
    }
    return node;
}

// A table's columns take the width their content needs (a short table stays short, never stretched across the reply),
// and each column's cells line up on the side its alignment marker names: `:---` the start, `:---:` the middle and
// `---:` the end.
void markdownTablesSizeColumnsToContent() {
    Harness h;
    h.extent = h.view.extent = {1200, 1100};
    h.model.append(0, {EntryKind::AI, tablesReply()});
    for (int i = 0; i < 3; ++i) h.frame();
    const auto key = tableCellOf(h, h.findText(h.window(), "Key")), value = tableCellOf(h, h.findText(h.window(), "Value"));
    CHECK(key && value);
    if (!key || !value) return;
    const float shortWidth = h.bounds(value).right - h.bounds(key).left;
    if (shortWidth >= 0.25f * h.extent.x) std::fprintf(stderr, "short table %.1f wide of %.1f\n", shortWidth, h.extent.x);
    CHECK(shortWidth < 0.25f * h.extent.x);
    auto leaf = [&](const char* text) { return h.bounds(h.findText(h.window(), text)); };
    auto box = [&](const char* text) { return h.bounds(tableCellOf(h, h.findText(h.window(), text))); };
    // The start column: every cell's text at its cell's start.
    CHECK(near(leaf("Name").left, leaf("nexus").left) && near(leaf("nexus").left, leaf("schema").left));
    // The middle column: each cell's text centred in its cell.
    for (const char* text : {"State", "ready", "waiting", "done"}) {
        const auto t = leaf(text), c = box(text);
        // Within a point: a cell box holds its own rule on one side.
        const bool centred = std::abs((t.left + t.right) / 2 - (c.left + c.right) / 2) <= 1.f;
        if (!centred)
            std::fprintf(stderr, "\"%s\" centre %.1f, its cell's %.1f\n", text, (t.left + t.right) / 2, (c.left + c.right) / 2);
        CHECK(centred);
    }
    // The end column: every cell's text at its cell's end, so the numbers' last digits line up.
    CHECK(near(leaf("Count").right, leaf("7").right) && near(leaf("7").right, leaf("1,024").right) &&
          near(leaf("1,024").right, leaf("12").right));
}

// A table's header keeps its cells' own formatting (an italic name, a code span), drawn heavier than the body, and its
// cells keep their bold, italic, code and links; Command-C over a table copies it as Markdown with all of that, and with
// each column's alignment marker as written.
void markdownTablesKeepFormattingAndCopy() {
    const std::string md = "| *Name* | `State` | **Count** | Plain |\n| :--- | :---: | ---: | --- |\n"
        "| [nexus](https://example.org/nexus) | **ready** | 7 | a \\| b |\n| *prax* | `waiting` | 1,024 | c |";
    ChatMarkdownCache cache;
    const auto& blocks = cache.get(md);
    CHECK(blocks.size() == 1 && blocks.front().tableRows.size() == 3);
    if (blocks.size() != 1 || blocks.front().tableRows.size() != 3) return;
    const auto& header = blocks.front().tableRows.front();
    CHECK(header.size() == 4);
    if (header.size() != 4) return;
    CHECK(header[0].runs.front().role == PrKitTextRole_BodyItalic);
    CHECK(header[1].runs.front().inlineCode);
    CHECK(header[2].runs.front().role == PrKitTextRole_Strong);
    CHECK(header[3].runs.front().role == PrKitTextRole_Body);

    Harness h;
    h.extent = h.view.extent = {1200, 900};
    h.model.append(0, {EntryKind::AI, md});
    for (int i = 0; i < 3; ++i) h.frame();
    const auto parts = selectedReplyParts(h.view, 0);
    const std::string expected = "| *Name* | `State` | **Count** | Plain |\n| :--- | :---: | ---: | --- |\n"
        "| [nexus](https://example.org/nexus) | **ready** | 7 | a \\| b |\n| *prax* | `waiting` | 1,024 | c |";
    CHECK(parts.size() == 1 && parts.front() == expected);
    if (parts.size() == 1 && parts.front() != expected) std::fprintf(stderr, "table copied as:\n%s\n", parts.front().c_str());
    // Every header cell is drawn in a heavier face than the body cells under it, whatever its formatting.
    const auto plain = h.findText(h.window(), "Plain"), c = h.findText(h.window(), "c");
    CHECK(plain && c);
    if (plain && c) {
        const auto fontOf = [&](PrLayoutNode leaf) {
            const auto style = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, prLayoutNodeParent(h.tree, leaf)));
            return prLayoutFontStyleRecord(h.tree, style.groups[PrLayoutGroup_Font]).font;
        };
        CHECK(fontOf(plain) != fontOf(c));
        const auto state = h.findText(h.window(), "State"), waiting = h.findText(h.window(), "waiting");
        CHECK(state && waiting && fontOf(state) != fontOf(waiting));
    }
}

// In a narrow window a table keeps inside its reply: its cells wrap their words, the table's right edge stays within
// the reply's and the window's, and the text after it starts below it.
void markdownTablesFitANarrowWindow() {
    for (float width : {520.f, 400.f}) {
        Harness h;
        h.extent = h.view.extent = {width, 1400};
        h.model.append(0, {EntryKind::AI, tablesReply()});
        for (int i = 0; i < 3; ++i) h.frame();
        const auto item = tableCellOf(h, h.findText(h.window(), "Item")), next = tableCellOf(h, h.findText(h.window(), "Next"));
        const auto verify = tableCellOf(h, h.findText(h.window(), "Verify"));
        const auto before = h.findText(h.window(), "A wide table:");
        CHECK(item && next && verify && before);
        if (!item || !next || !verify || !before) continue;
        const auto text = h.bounds(before);
        CHECK(near(h.bounds(item).left, text.left));
        if (h.bounds(next).right > h.extent.x) std::fprintf(stderr, "at %.0f the table ends at %.1f\n", width, h.bounds(next).right);
        CHECK(h.bounds(next).right <= h.extent.x);
        const auto count = h.bounds(tableCellOf(h, h.findText(h.window(), "Count")));
        CHECK(count.right <= h.extent.x);
        CHECK(h.bounds(h.findText(h.window(), "After the tables.")).top >= h.bounds(verify).bottom);
    }
    // Where a column's longest word fits, no word in it breaks inside itself: each of these stays on one line, the wide
    // table's short columns too, though its long column has to break words.
    Harness h;
    h.extent = h.view.extent = {680, 1400};
    h.model.append(0, {EntryKind::AI, tablesReply()});
    for (int i = 0; i < 3; ++i) h.frame();
    for (const char* word : {"Count", "schema", "waiting", "1,024", "Value", "Item", "Verify"}) {
        const auto leaf = h.findText(h.window(), word);
        CHECK(leaf);
        if (!leaf) continue;
        PrLayoutRect lines[8]{};
        const auto count = prLayoutNodeTextRangeBoxes(h.tree, leaf, 0, static_cast<uint32_t>(std::strlen(word)),
            PrLayoutCoordinates_Viewport, lines, 8);
        if (count != 1) std::fprintf(stderr, "\"%s\" on %u lines at 680\n", word, count);
        CHECK(count == 1);
    }
}

void markdownListsAndLinks() {
    Harness h;
    const std::string words = "First line wraps onto the next when several more words fill the available width and force it to wrap across the column.";
    h.model.append(0, {EntryKind::AI, "9. " + words + "\n10. Second  \n    continuation\n    - Nested [web link](https://example.org/path) "});
    h.frame();
    h.frame();
    const auto paragraph = paragraphLeaves(h, h.window(), words);
    auto second = h.findText(h.window(), "Second\ncontinuation");
    auto nested = h.findText(h.window(), "web link");
    CHECK(!paragraph.empty() && second && nested);
    if (paragraph.empty() || !second || !nested) return;
    PrLayoutRect lines[16]{};
    auto boxes = [&](PrLayoutNode node, size_t size) {
        return prLayoutNodeTextRangeBoxes(h.tree, node, 0, static_cast<uint32_t>(size), PrLayoutCoordinates_Viewport, lines, 16);
    };
    CHECK(paragraphBoxes(h, paragraph, lines, 16) >= 2);
    float x = prLayoutUnitToPx(lines[0].left);
    CHECK(near(x, prLayoutUnitToPx(lines[1].left)));
    CHECK(boxes(second, 19) >= 2);
    CHECK(near(x, prLayoutUnitToPx(lines[0].left)) && near(x, prLayoutUnitToPx(lines[1].left)));
    CHECK(h.bounds(nested).left > x);
    auto link = h.bounds(nested);
    const PrVec2 at{(link.left + link.right) / 2, (link.top + link.bottom) / 2};
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    std::vector<std::string> opened;
    h.view.openLink = [&](const std::string& url) { opened.push_back(url); };
    auto pointer = [&](PrAppEventKind kind, PrVec2 where) { return host.event(pointerEvent(kind, where)); };
    CHECK(pointer(PrAppEventKind_PointerDown, at));
    h.frame();
    CHECK(pointer(PrAppEventKind_PointerUp, at));
    CHECK(opened == std::vector<std::string>{"https://example.org/path"});
    CHECK(pointer(PrAppEventKind_PointerDown, at));
    CHECK(pointer(PrAppEventKind_PointerMove, {at.x - 12, at.y}));
    CHECK(pointer(PrAppEventKind_PointerUp, at));
    CHECK(opened.size() == 1);
    checkTextPaint(h, "web link", h.look.tabs.selectedFill, *h.look.transcriptStyle.panelFill);
}

// The prompt's text and its highlights at the last layout: all its leaves (a leaf for each style run of a styled
// prompt, promptStyledBuffer) as one text, a highlight cut at a leaf's edge joined again.
struct PromptPaint { std::string text; std::vector<PrLayoutHighlight> highlights; PrRect bounds; };
PromptPaint promptPaint(const Harness& h) {
    PromptPaint out{};
    bool any = false;
    textNodes(h.tree, h.view.prompt, [&](PrLayoutNode leaf) {
        const auto base = uint32_t(out.text.size());
        const auto raw = prLayoutNodeText(h.tree, leaf);
        out.text.append(raw.data, raw.size);
        std::vector<PrLayoutHighlight> mine(prLayoutNodeHighlights(h.tree, leaf, nullptr, 0));
        prLayoutNodeHighlights(h.tree, leaf, mine.data(), uint32_t(mine.size()));
        for (auto x : mine) {
            x.start += base;
            x.end += base;
            auto joins = std::find_if(out.highlights.begin(), out.highlights.end(), [&](const PrLayoutHighlight& y) {
                return y.end == x.start && std::memcmp(&y.color, &x.color, sizeof x.color) == 0 &&
                       std::memcmp(&y.background, &x.background, sizeof x.background) == 0 &&
                       std::memcmp(&y.underline, &x.underline, sizeof x.underline) == 0;
            });
            if (joins != out.highlights.end()) joins->end = x.end;
            else out.highlights.push_back(x);
        }
        const auto b = h.bounds(leaf);
        out.bounds = any ? PrRect{std::min(out.bounds.left, b.left), std::min(out.bounds.top, b.top),
                                  std::max(out.bounds.right, b.right), std::max(out.bounds.bottom, b.bottom)} : b;
        any = true;
    });
    CHECK(any);
    return out;
}

// The prompt's ranges shown in `ink` (glyph color only: no background, no underline), as "text" lines.
std::vector<std::string> inkedRanges(const PromptPaint& p, unsigned ink) {
    std::vector<std::string> out;
    for (const auto& h : p.highlights) {
        if (h.color.a == 0 || !colorMatches(prColorFromColor16(h.color), ink)) continue;
        CHECK(h.background.a == 0 && h.underline.a == 0);
        if (h.end <= p.text.size() && h.start <= h.end) out.push_back(p.text.substr(h.start, h.end - h.start));
    }
    return out;
}

// A URL in the prompt shows in the bubbles' link ink as it is typed or pasted, by the bubbles' rule, and only while it
// is one; the text, the caret, the selection and the layout are the edit's as before.
void promptShowsLinksAsTyped() {
    Harness h;
    h.frame();
    h.frame();
    // The shipped link ink (transcript_style.link_ink unset: the selected tab's fill), which the bubbles use.
    CHECK(!h.look.transcriptStyle.linkInk);
    const unsigned green = h.look.tabs.selectedFill;
    CHECK(green != h.look.prompt.ink);
    using List = std::vector<std::string>;
    const std::string url = "https://github.com/google-antigravity/antigravity-cli/issues/1890";
    // Typed, it is a link as soon as it is one, with no space after it yet.
    h.type("see https:");
    CHECK(inkedRanges(promptPaint(h), green).empty());
    h.type("//example.com/a");
    CHECK(h.active().draft == "see https://example.com/a");
    CHECK(inkedRanges(promptPaint(h), green) == List{"https://example.com/a"});
    // Trailing sentence punctuation is not the link's, as in the bubble.
    h.type("?");
    CHECK(inkedRanges(promptPaint(h), green) == List{"https://example.com/a"});
    // Pasted alone (the host's paste, one event).
    h.model.set_draft(0, "");
    h.frame();
    CHECK(promptPaint(h).highlights.empty());
    PrAppEvent paste{};
    paste.kind = PrAppEventKind_Paste;
    paste.input.text = PrStringView{url.data(), url.size()};
    h.push(paste);
    h.frame();
    h.frame();
    CHECK(h.active().draft == url);
    CHECK(inkedRanges(promptPaint(h), green) == List{url});
    // Mid-sentence and two of them.
    h.model.set_draft(0, "first " + url + " then www.example.org/b, done");
    h.frame();
    h.frame();
    CHECK(inkedRanges(promptPaint(h), green) == (List{url, "www.example.org/b"}));
    // Broken by an edit (the scheme's colon deleted): no longer a link.
    h.model.set_draft(0, "https//example.com/a");
    h.frame();
    CHECK(inkedRanges(promptPaint(h), green).empty());
    h.model.set_draft(0, "https://example.com/a");
    h.frame();
    CHECK(inkedRanges(promptPaint(h), green) == List{"https://example.com/a"});
    // A control: prose with no link.
    h.model.set_draft(0, "Note: nothing here is a link.");
    h.frame();
    CHECK(promptPaint(h).highlights.empty());
    // The same text lays out the same with and without the links' ink.
    h.model.set_draft(0, "first " + url + " then more words");
    h.frame();
    h.frame();
    const auto inked = promptPaint(h);
    CHECK(inkedRanges(inked, green) == List{url});
    for (int i = 0; i < 2; ++i) {
        h.view.windowApp.transcriptStyle.markdown = false;
        h.frame();
    }
    const auto plain = promptPaint(h);
    CHECK(plain.highlights.empty() && plain.text == inked.text);
    CHECK(near(plain.bounds.left, inked.bounds.left) && near(plain.bounds.right, inked.bounds.right) &&
          near(plain.bounds.top, inked.bounds.top) && near(plain.bounds.bottom, inked.bounds.bottom));
    h.view.windowApp.transcriptStyle.markdown = true;
    h.frame();
    h.frame();
    CHECK(inkedRanges(promptPaint(h), green) == List{url});
    // Selecting all keeps the links' ink under the selection, and the selection goes when it collapses.
    h.key(PrAppKey('A'), PrAppKeyCode_KeyA, style::kCommand);
    h.frame();
    auto selected = promptPaint(h);
    const auto backgrounds = [](const PromptPaint& p) {
        return std::count_if(p.highlights.begin(), p.highlights.end(), [](const auto& x) { return x.background.a != 0; });
    };
    CHECK(backgrounds(selected) == 1 && inkedRanges(selected, green) == List{url});
    h.key(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    h.frame();
    h.frame();
    selected = promptPaint(h);
    CHECK(backgrounds(selected) == 0 && inkedRanges(selected, green) == List{url});
    const auto caret = prUiTextEditSelection(h.ui, h.view.prompt);
    CHECK(caret.anchor == caret.caret && caret.caret == h.active().draft.size());
    // Typing goes on at the caret, and deleting takes it back, the links following the text.
    h.type(" https://b.example");
    CHECK(inkedRanges(promptPaint(h), green) == (List{url, "https://b.example"}));
    for (int i = 0; i < 8; ++i) h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace);
    CHECK(h.active().draft == "first " + url + " then more words https://b");
    CHECK(inkedRanges(promptPaint(h), green) == (List{url, "https://b"}));
    for (int i = 0; i < 10; ++i) h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace);
    CHECK(h.active().draft == "first " + url + " then more words");
    CHECK(inkedRanges(promptPaint(h), green) == List{url});
    // A press on the link places the caret, opening nothing.
    std::vector<std::string> opened;
    h.view.openLink = [&](const std::string& link) { opened.push_back(link); };
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    PrLayoutNode leaf = kPrLayoutNodeNone;
    textNodes(h.tree, h.view.prompt, [&](PrLayoutNode node) { if (!leaf) leaf = node; });
    PrLayoutRect box{};
    if (leaf && prLayoutNodeTextRangeBoxes(h.tree, leaf, 10, 11, PrLayoutCoordinates_Viewport, &box, 1) == 1) {
        const auto r = prLayoutRectToPx(box);
        const PrVec2 at{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        // As the window routes it: to the host first, and to Prax if the host leaves it.
        const PrAppEventKind kinds[] = {PrAppEventKind_PointerDown, PrAppEventKind_PointerUp};
        for (auto kind : kinds) {
            const auto e = pointerEvent(kind, at);
            if (!host.event(e)) h.push(e);
            h.frame();
        }
        CHECK(opened.empty());
        const auto placed = prUiTextEditSelection(h.ui, h.view.prompt);
        CHECK(placed.anchor == placed.caret && placed.caret >= 10 && placed.caret <= 11);
    } else {
        CHECK(false);
    }
}

// The prompt's ranges in the dimmed markup ink, and those on the code fill, as their text.
std::vector<std::string> markupRanges(const Harness& h, const PromptPaint& p) {
    std::vector<std::string> out;
    auto want = style::rgb(h.look.prompt.ink);
    want.a = float(h.look.ui.prompt_markup_opacity);
    for (const auto& x : p.highlights) {
        const auto c = prColorFromColor16(x.color);
        if (x.color.a == 0 || std::abs(c.a - want.a) > 0.001f || std::abs(c.r - want.r) > 0.001f) continue;
        CHECK(x.background.a == 0 && x.underline.a == 0);
        out.push_back(p.text.substr(x.start, x.end - x.start));
    }
    return out;
}
// The prompt's text on the code fill: inline code is a box of its own on the fill, as in the bubble (inlineCodeLook).
// None of it is a highlight's background.
PrLayoutDecorationStyle decorationOf(const Harness& h, PrLayoutNode node);
std::vector<std::string> codeRanges(const Harness& h, const PromptPaint& p) {
    for (const auto& x : p.highlights)
        CHECK(x.background.a == 0 || !colorMatches(prColorFromColor16(x.background), h.look.transcriptStyle.codeFill));
    std::vector<std::string> out;
    textNodes(h.tree, h.view.prompt, [&](PrLayoutNode leaf) {
        const auto fill = decorationOf(h, prLayoutNodeParent(h.tree, leaf)).background;
        if (fill.a == 0 || !colorMatches(prColorFromColor16(fill), h.look.transcriptStyle.codeFill)) return;
        const auto t = prLayoutNodeText(h.tree, leaf);
        out.emplace_back(t.data, t.size);
    });
    return out;
}

// The modifier that takes Home and End to the whole text's start and end, as each keyboard's text fields do: Command on
// a Mac, Control on a PC (Alt-End, Command by key position there, is no text key on Linux or Windows).
#if defined(__APPLE__)
constexpr PrAppModifierFlags kWholeText = style::kCommand;
#else
constexpr PrAppModifierFlags kWholeText = PrAppModifierFlag_Control;
#endif

// Markdown in the prompt reads as the bubble will read it: the markup the bubble does not show dimmed (never hidden,
// so the text is the text sent), inline code on the code fill, and a marker that does not pair yet left as text.
void promptShowsMarkdownAsTyped() {
    Harness h;
    h.frame();
    h.frame();
    using List = std::vector<std::string>;
    CHECK(h.look.transcriptStyle.markdown && h.look.ui.prompt_markup_opacity > 0 && h.look.ui.prompt_markup_opacity < 1);
    CHECK(h.look.transcriptStyle.codeBackground);
    const auto paint = [&](const std::string& text) {
        h.model.set_draft(0, text);
        h.frame();
        prUiTextEditSetSelection(h.ui, h.view.prompt, PrUiTextSelection{uint32_t(text.size()), uint32_t(text.size())});
        h.frame();
        CHECK(h.active().draft == text);
        const auto p = promptPaint(h);
        CHECK(p.text.starts_with(text));
        return p;
    };
    // Each construct: emphasis both ways, strong, code, a heading, list markers, a quote, a fence.
    CHECK(markupRanges(h, paint("an *italic* word")) == (List{"*", "*"}));
    CHECK(markupRanges(h, paint("an _italic_ word")) == (List{"_", "_"}));
    CHECK(markupRanges(h, paint("a **bold** word")) == (List{"**", "**"}));
    auto code = paint("run `ls -la` now");
    CHECK(markupRanges(h, code) == (List{"`", "`"}));
    CHECK(codeRanges(h, code) == List{"ls -la"});
    CHECK(markupRanges(h, paint("# Heading")) == List{"#"});
    CHECK(markupRanges(h, paint("- one\n- two")) == (List{"-", "-"}));
    CHECK(markupRanges(h, paint("1. one\n2. two")) == (List{"1.", "2."}));
    CHECK(markupRanges(h, paint("> quoted\n> more")) == (List{">", ">"}));
    auto fenced = paint("```\nlet a = *b*;\n```");
    CHECK(markupRanges(h, fenced) == (List{"```", "```"}));
    CHECK(codeRanges(h, fenced).empty());
    // Strikethrough is not one of the bubble's extensions: the tildes stay text there and here.
    CHECK(markupRanges(h, paint("~~strike~~")).empty());
    // Bold and italic nested.
    CHECK(markupRanges(h, paint("***both*** and **bold _in_ it**")) == (List{"***", "***", "**", "_", "_", "**"}));
    // Unclosed while being typed: text, until it pairs.
    CHECK(markupRanges(h, paint("a *half")).empty());
    CHECK(markupRanges(h, paint("a `half")).empty());
    CHECK(codeRanges(h, paint("a `half")).empty());
    h.type("`");
    CHECK(h.active().draft == "a `half`");
    CHECK(markupRanges(h, promptPaint(h)) == (List{"`", "`"}));
    CHECK(codeRanges(h, promptPaint(h)) == List{"half"});
    // A code span holding `*`: code, not emphasis.
    auto starred = paint("`a*b*c` and *d*");
    CHECK(markupRanges(h, starred) == (List{"`", "`", "*", "*"}));
    CHECK(codeRanges(h, starred) == List{"a*b*c"});
    // An escape's backslash is markup; the character it escapes is text.
    CHECK(markupRanges(h, paint("not \\*italic\\*")) == (List{"\\", "\\"}));
    // A link with markup around it: both.
    auto mixed = paint("**see** https://example.com/a");
    CHECK(markupRanges(h, mixed) == (List{"**", "**"}));
    CHECK(inkedRanges(mixed, h.look.tabs.selectedFill) == List{"https://example.com/a"});
    // Prose: nothing.
    CHECK(paint("Note: plain words, 2 * 3 = 6").highlights.empty());
}

// Each text leaf of the prompt with the face it is set in, where it lies, and where its text starts in the prompt's, at
// the last layout.
struct LeafFace { std::string text; PrTextFont* font = nullptr; PrFontStyle style{}; PrRect box{}; PrLayoutNode node{}; uint32_t base = 0; };
LeafFace leafFace(const Harness& h, PrLayoutNode leaf) {
    LeafFace f;
    const auto t = prLayoutNodeText(h.tree, leaf);
    f.text.assign(t.data, t.size);
    f.node = leaf;
    for (auto n = prLayoutNodeParent(h.tree, leaf); n != kPrLayoutNodeNone; n = prLayoutNodeParent(h.tree, n)) {
        const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
        if (PrTextFont* font = prLayoutFontStyleRecord(h.tree, record.groups[PrLayoutGroup_Font]).font) {
            f.font = font;
            f.style = prTextFontStyle(font);
            break;
        }
    }
    f.box = h.bounds(leaf);
    return f;
}
std::vector<LeafFace> promptFaces(const Harness& h) {
    std::vector<LeafFace> out;
    uint32_t base = 0;
    textNodes(h.tree, h.view.prompt, [&](PrLayoutNode leaf) {
        out.push_back(leafFace(h, leaf));
        out.back().base = base;
        base += uint32_t(out.back().text.size());
    });
    return out;
}
std::optional<LeafFace> faceFor(const std::vector<LeafFace>& faces, std::string_view text) {
    for (const auto& f : faces)
        if (f.text == text) return f;
    return std::nullopt;
}
bool italic(const std::optional<LeafFace>& f) { return f && f->style.slope == PrFontSlope_Italic; }
bool upright(const std::optional<LeafFace>& f) { return f && f->style.slope == PrFontSlope_Normal; }
// A span's markers out of sight (kPromptHidden): set in a face too small to take room.
bool outOfSight(const LeafFace& f) { return f.font && f.style.size < 0.1f; }
std::vector<std::string> hiddenTexts(const std::vector<LeafFace>& faces) {
    std::vector<std::string> out;
    for (const auto& f : faces)
        if (outOfSight(f)) out.push_back(f.text);
    return out;
}
std::string promptText(const std::vector<LeafFace>& faces) {
    std::string out;
    for (const auto& f : faces) out += f.text;
    return out;
}
// Where the prompt draws its caret, as the edit places it: on the leaf that holds its offset (the later one at a leaf's
// edge, as text typed there goes), in viewport px.
float caretX(const Harness& h) {
    const auto at = prUiTextEditSelection(h.ui, h.view.prompt).caret;
    const auto faces = promptFaces(h);
    for (size_t i = 0; i < faces.size(); ++i) {
        const auto& f = faces[i];
        const bool last = i + 1 == faces.size();
        if (at < f.base || (at >= f.base + f.text.size() && !last)) continue;
        PrLayoutRect r{};
        if (prLayoutNodeTextCaret(h.tree, f.node, at - f.base, PrLayoutTextAffinity_Downstream, PrLayoutCoordinates_Viewport, &r))
            return prLayoutRectToPx(r).left;
    }
    return -1;
}

// The owner's sentence typed into the prompt (Glenn, 2026-12-01: "This is testing markdown *cursive*. Notice how it
// doesn't work in prompt.", "Can you fix this please.", "the idea is that markdown renders as it's typed" and "I thought
// you would just remove or hide the extra characters and just render the markdown"): from the very frame the closing
// marker is typed, "cursive" is italic at the prompt's own weight (the regular weight) and both asterisks are out of sight;
// nothing on the line moves up or down, the text before the word does not move, and the prompt keeps its height. The
// draft, and so what is sent, is what was typed, the asterisks in it.
void promptDrawsEmphasisAsTyped() {
    Harness h;
    h.frame();
    h.frame();
    using List = std::vector<std::string>;
    CHECK(!h.look.prompt.bold && h.look.transcriptStyle.markdown);
    const float regular = h.look.ui.normal_weight;
    const std::string upTo = "This is testing markdown *cursive";
    h.type(upTo.c_str());
    auto faces = promptFaces(h);
    // Unclosed, the asterisk is text, in sight, and nothing is italic.
    CHECK(faces.size() == 1 && upright(faces.front()) && faces.front().style.weight == regular);
    CHECK(markupRanges(h, promptPaint(h)).empty());
    const auto line = faces.front().box;
    const auto prompt = h.bounds(h.view.prompt);
    h.type("*");
    faces = promptFaces(h);
    CHECK(promptText(faces) == upTo + "*");
    CHECK((hiddenTexts(faces) == List{"*", "*"}));
    const auto lead = faceFor(faces, "This is testing markdown "), word = faceFor(faces, "cursive");
    CHECK(upright(lead) && lead->style.weight == regular);
    CHECK(italic(word) && word->style.weight == regular);
    if (!lead || !word) return;
    for (const auto& f : faces) {
        if (outOfSight(f)) continue;
        if (!near(f.box.top, line.top) || !near(f.box.bottom, line.bottom))
            std::fprintf(stderr, "  line %g..%g, [%s] %g..%g\n", double(line.top), double(line.bottom), f.text.c_str(),
                         double(f.box.top), double(f.box.bottom));
        CHECK(near(f.box.top, line.top) && near(f.box.bottom, line.bottom));
    }
    CHECK(near(lead->box.left, line.left));
    // The hidden asterisk takes no room: the word starts where "markdown " ends.
    CHECK(std::abs(word->box.left - lead->box.right) < 0.5f);
    const auto now = h.bounds(h.view.prompt);
    CHECK(near(now.top, prompt.top) && near(now.bottom, prompt.bottom));
    auto at = prUiTextEditSelection(h.ui, h.view.prompt);
    CHECK(at.anchor == at.caret && at.caret == upTo.size() + 1);
    h.type(". Notice how it doesn't work in prompt.");
    CHECK(h.active().draft == kItalicSentence);
    faces = promptFaces(h);
    CHECK(italic(faceFor(faces, "cursive")) && (hiddenTexts(faces) == List{"*", "*"}));
    CHECK(upright(faceFor(faces, ". Notice how it doesn't work in prompt.")));
    at = prUiTextEditSelection(h.ui, h.view.prompt);
    CHECK(at.anchor == at.caret && at.caret == kItalicSentence.size());
    // Drawn as it is in frames that follow: nothing changes once typed.
    const auto still = promptFaces(h);
    h.frame();
    const auto again = promptFaces(h);
    CHECK(again.size() == still.size());
    for (size_t i = 0; i < std::min(again.size(), still.size()); ++i)
        CHECK(again[i].text == still[i].text && again[i].font == still[i].font && near(again[i].box.top, still[i].box.top) &&
              near(again[i].box.left, still[i].box.left) && near(again[i].box.right, still[i].box.right));
    // What is sent is what was typed.
    h.enter();
    h.enter();
    CHECK(!h.active().transcript.empty() && h.active().transcript.back().text == kItalicSentence);
}

// The caret stands at the same height after a span's hidden closing marker as after plain text (the marker's leaf has no
// height of its own: Glenn, 2026-12-03, the caret sat lower after an italic word).
void promptCaretStaysOnTheLineAfterASpan() {
    const auto drawn = [&](const char* text) {
        Harness h({AIInfo{"alex", "m1"}}, true);
        h.frame();
        h.frame();
        h.type(text);
        h.frame();
        h.frame();
        const auto cell = prLayoutNodeNextSibling(h.tree, h.view.prompt);
        CHECK(cell != kPrLayoutNodeNone);
        return h.bounds(cell);
    };
    const auto plain = drawn("Where as here it is before italic. italic");
    for (const char* text : {"Where as here it is before italic. *italic*", "Where as here it is before italic. _italic_",
                             "Where as here it is before italic. **italic**", "Where as here it is before italic. ***italic***"}) {
        const auto spanned = drawn(text);
        if (!near(spanned.top, plain.top) || !near(spanned.bottom, plain.bottom))
            std::fprintf(stderr, "  [%s] caret %g..%g, plain %g..%g\n", text, double(spanned.top), double(spanned.bottom),
                         double(plain.top), double(plain.bottom));
        CHECK(near(spanned.top, plain.top) && near(spanned.bottom, plain.bottom));
    }
}

// The ink a text leaf is drawn in: the nearest ancestor's color that sets one, then the leaf's own highlights over it.
PrColor16 leafInk(const Harness& h, PrLayoutNode leaf) {
    for (auto n = prLayoutNodeParent(h.tree, leaf); n != kPrLayoutNodeNone; n = prLayoutNodeParent(h.tree, n)) {
        const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
        const auto color = prLayoutColorStyleRecord(h.tree, record.groups[PrLayoutGroup_Color]).color;
        if (color.a != 0) return color;
    }
    return PrColor16{};
}

// Glenn, 2026-12-03, on 1.0.13: the prompt held "... We stand *here* now what is next." and the whole line drew in one
// light grey. Every character outside a span's own markers is drawn in the prompt's normal ink (no highlight over it,
// the same leaf ink as the same sentence with no Markdown), whichever way the span is written, wherever it lies, and
// whether the text was typed or set.
void promptEmphasisLeavesTheRestInTheNormalInk() {
    Harness h;
    // A display with headroom: the prompt's text is drawn past SDR white (prompt_style.text_peak) on it.
    h.display.headroom = h.display.potentialHeadroom = 4;
    CHECK(h.look.prompt.textPeak > 1);
    h.frame();
    h.frame();
    const std::string plain = "This is a very good step. I think having this solid foundation, and then we can go. OK. We stand here now what is next.";
    const auto normal = [&](const std::string& text, bool typed) {
        h.model.set_draft(0, "");
        h.frame();
        if (typed) h.type(text.c_str());
        else h.model.set_draft(0, text);
        h.frame();
        h.frame();
        CHECK(h.active().draft == text);
        return promptPaint(h);
    };
    const auto base = normal(plain, true);
    CHECK(base.highlights.empty());
    const auto inkOf = [&](const Harness& hh) {
        std::vector<PrColor16> inks;
        textNodes(hh.tree, hh.view.prompt, [&](PrLayoutNode leaf) {
            const auto face = leafFace(hh, leaf);
            if (!outOfSight(face)) inks.push_back(leafInk(hh, leaf));
        });
        return inks;
    };
    const auto normalInk = inkOf(h).front();
    const std::vector<std::string> forms = {
        "This is a very good step. I think having this solid foundation, and then we can go. OK. We stand *here* now what is next.",
        "This is a very good step. I think having this solid foundation, and then we can go. OK. We stand _here_ now what is next.",
        "*This* is a very good step. I think having this solid foundation, and then we can go. OK. We stand here now what is next.",
        "This is a very good step. I think having this solid foundation, and then we can go. OK. We stand here now what is *next.*",
        "This is a very good step. I think having this solid foundation, and then we can go. OK. We stand here now what is next. *here*",
        "This is a very good step. I think having this *solid* foundation,\nand then we can go. OK. We stand here now what is next.",
        "This is *a very good step. I think having this solid foundation, and then we can go. OK. We stand here now what is next.",
        "This is **strong** and `code` and ***both*** then plain words to the end of the line.",
    };
    for (const bool typed : {true, false}) {
        for (const auto& text : forms) {
            if (typed && text.find('\n') != std::string::npos) continue;     // Enter sends: a line break is set, not typed
            const auto p = normal(text, typed);
            // Highlights: only the span's own markers may be dimmed; nothing else on the line is in any other ink.
            for (const auto& x : p.highlights) {
                const auto shown = p.text.substr(x.start, x.end - x.start);
                const bool marker = shown.find_first_not_of("*_`\\") == std::string::npos;
                const bool code = shown == "code";      // an inline code span's own text is on the code fill
                if (!(marker || code)) std::fprintf(stderr, "  [%s] in a highlight of %s\n", shown.c_str(), text.c_str());
                CHECK(marker || code);
                if (marker) CHECK(x.color.a != 0 && x.background.a == 0);
            }
            for (const auto& ink : inkOf(h))
                CHECK(std::memcmp(&ink, &normalInk, sizeof ink) == 0);
        }
    }
}

// What the person's bubble draws once sent, the prompt draws while it is typed: emphasis both ways and strong emphasis
// italic at the text's weight, strong at the strong weight, inline code in the bubble's monospace face on its fill, each
// with its markers out of sight while the caret is elsewhere; a marker that does not pair yet styles and hides nothing.
// The face is the bubble's own, the same font.
void promptFacesMatchTheBubble() {
    Harness h;
    h.extent = h.view.extent = {1400, 1600};
    h.frame();
    h.frame();
    using List = std::vector<std::string>;
    const float bold = h.look.ui.bold_weight;
    const float regular = h.look.ui.normal_weight;
    const auto paint = [&](const std::string& text) {
        h.model.set_draft(0, text);
        h.frame();
        prUiTextEditSetSelection(h.ui, h.view.prompt, PrUiTextSelection{uint32_t(text.size()), uint32_t(text.size())});
        h.frame();
        CHECK(h.active().draft == text);
        return promptFaces(h);
    };
    const auto sent = [&](EntryKind kind, const std::string& text, std::string_view piece) {
        h.model.append(0, {kind, text});
        h.frame();
        h.frame();
        const auto leaf = h.findText(h.view.transcript, std::string(piece));
        CHECK(leaf != kPrLayoutNodeNone);
        return leaf ? std::optional<LeafFace>(leafFace(h, leaf)) : std::nullopt;
    };
    auto faces = paint("an _italic_ word");
    CHECK(italic(faceFor(faces, "italic")) && faceFor(faces, "italic")->style.weight == regular);
    CHECK((hiddenTexts(faces) == List{"_", "_"}));
    auto bubble = sent(EntryKind::Person, "an _italic_ word", "italic");
    CHECK(italic(bubble) && bubble->style.weight == regular);
    faces = paint("a *half");
    CHECK(!h.view.promptBuffer && faces.size() == 1 && upright(faces.front()));
    faces = paint("a _half and a **half");
    CHECK(!h.view.promptBuffer && faces.size() == 1 && upright(faces.front()));
    faces = paint("a **bold** word");
    CHECK(upright(faceFor(faces, "bold")) && faceFor(faces, "bold")->style.weight == bold);
    CHECK((hiddenTexts(faces) == List{"**", "**"}));
    faces = paint("***both*** and **bold _in_ it** ok");
    CHECK(italic(faceFor(faces, "both")) && faceFor(faces, "both")->style.weight == bold);
    CHECK(italic(faceFor(faces, "in")) && upright(faceFor(faces, "bold ")) && upright(faceFor(faces, " it")));
    CHECK((hiddenTexts(faces) == List{"***", "***", "**", "_", "_", "**"}));
    bubble = sent(EntryKind::Person, "***both*** said", "both");
    CHECK(italic(bubble) && bubble->style.weight == bold);
    // An AI's strong emphasis is bold italic too; its emphasis stays the regular weight of its text.
    bubble = sent(EntryKind::AI, "Say ***loud*** and *soft*.", "loud");
    CHECK(italic(bubble) && bubble->style.weight == bold);
    bubble = sent(EntryKind::AI, "Say ***loud*** and *soft*.", "soft");
    CHECK(italic(bubble) && bubble->style.weight == h.look.ui.normal_weight);
    faces = paint("run `ls -la` now");
    const auto code = faceFor(faces, "ls -la");
    CHECK(upright(code) && codeRanges(h, promptPaint(h)) == List{"ls -la"});
    CHECK((hiddenTexts(faces) == List{"`", "`"}));
    bubble = sent(EntryKind::Person, "run `ls -la` now", "ls -la");
    CHECK(code && bubble && code->font == bubble->font);
    // A link keeps the link ink with its source in sight; the emphasis around it renders.
    faces = paint("*see https://example.com/a* ok");
    CHECK(italic(faceFor(faces, "see https://example.com/a")) && (hiddenTexts(faces) == List{"*", "*"}));
    CHECK(inkedRanges(promptPaint(h), h.look.tabs.selectedFill) == List{"https://example.com/a"});
    faces = paint("read [the log](https://example.com/log) now");
    CHECK(hiddenTexts(faces).empty() && promptText(faces) == "read [the log](https://example.com/log) now");
    CHECK(inkedRanges(promptPaint(h), h.look.tabs.selectedFill) == List{"the log"});
    // Strikethrough is not one of the bubble's extensions: the tildes stay text there and here, nothing styled.
    faces = paint("~~strike~~");
    CHECK(!h.view.promptBuffer && faces.size() == 1 && upright(faces.front()));
}

// The prompt hides a marker only where the bubble's own parse makes a span of it, so it never shows what the bubble
// would not: asterisks, underscores and backticks typed for other reasons stay in sight, and draw in the bubble as typed.
void promptHidesOnlyWhatTheBubbleParses() {
    Harness h;
    h.extent = h.view.extent = {1400, 1600};
    h.frame();
    h.frame();
    using List = std::vector<std::string>;
    struct Case { std::string text; List hidden; std::string italicPiece; };
    const Case cases[] = {
        {"*.cpp and *.h", {}, ""},
        {"snake_case_name", {}, ""},
        {"keep a_b and _c", {}, ""},
        {"2 * 3 * 4", {}, ""},
        {"for (int i = 0; i < n; ++i) a[i] = b[i] * c[i];", {}, ""},
        {"```\nlet a = *b*;\n```", {}, ""},
        {"not \\*italic\\*", {}, ""},
        {"# Heading", {}, ""},
        {"- one\n- two", {}, ""},
        // The bubble's own parse makes a span here (intraword `*` may open and close emphasis): 3 is italic, there
        // and in the prompt alike.
        {"2*3*4", {"*", "*"}, "3"},
    };
    for (const auto& c : cases) {
        h.model.set_draft(0, c.text);
        h.frame();
        prUiTextEditSetSelection(h.ui, h.view.prompt, PrUiTextSelection{uint32_t(c.text.size()), uint32_t(c.text.size())});
        h.frame();
        const auto faces = promptFaces(h);
        if (hiddenTexts(faces) != c.hidden) std::fprintf(stderr, "  hidden wrong for [%s]\n", c.text.c_str());
        CHECK(hiddenTexts(faces) == c.hidden);
        CHECK(promptText(faces).starts_with(c.text));
        if (!c.italicPiece.empty()) {
            CHECK(italic(faceFor(faces, c.italicPiece)));
            h.model.append(0, {EntryKind::Person, c.text});
            h.frame();
            h.frame();
            const auto leaf = h.findText(h.view.transcript, c.italicPiece);
            CHECK(leaf && italic(leafFace(h, leaf)));
        } else {
            CHECK(std::none_of(faces.begin(), faces.end(), [](const LeafFace& f) { return f.style.slope == PrFontSlope_Italic; }));
        }
    }
    // The bubble draws the plain ones as typed, their stars in sight.
    h.model.append(0, {EntryKind::Person, "*.cpp and *.h"});
    h.frame();
    h.frame();
    CHECK(h.findText(h.view.transcript, "*.cpp and *.h") != kPrLayoutNodeNone);
}

// Inline code completed by its closing backtick moves nothing on its line up or down, and keeps the prompt's height.
void promptCodeDoesNotJump() {
    Harness h;
    h.frame();
    h.frame();
    h.type("run `ls -la");
    const auto line = promptFaces(h).front().box;
    const auto prompt = h.bounds(h.view.prompt);
    h.type("`");
    const auto faces = promptFaces(h);
    const auto lead = faceFor(faces, "run ");
    CHECK(lead && faceFor(faces, "ls -la"));
    if (lead) CHECK(near(lead->box.top, line.top) && near(lead->box.bottom, line.bottom) && near(lead->box.left, line.left));
    const auto now = h.bounds(h.view.prompt);
    CHECK(near(now.top, prompt.top) && near(now.bottom, prompt.bottom));
}

// A span's markers come back, dimmed, while the person edits there (Glenn, 2026-12-01: "yes, the markers coming back
// when I edited there is what I had in mind"): the caret in the span or on either edge of it, or a selection over it.
// They go again when the caret leaves, in the same frame. Every step of an arrow moves the caret on the screen (a
// hidden marker is never a stop where it seems not to move), Backspace and Delete at a span's edge take its marker,
// a selection holds exactly the bytes it spans, markers too, and a click lands on the character under it.
void promptMarkersShowWhileEditingThere() {
    Harness h;
    h.frame();
    h.frame();
    using List = std::vector<std::string>;
    h.type(kItalicSentence.c_str());
    const auto caret = [&] { return prUiTextEditSelection(h.ui, h.view.prompt); };
    const uint32_t opening = uint32_t(kItalicSentence.find('*')), closing = uint32_t(kItalicSentence.rfind('*'));
    const auto shows = [&] { return hiddenTexts(promptFaces(h)).empty(); };
    CHECK(caret().caret == kItalicSentence.size() && !shows());
    // Left from the end to the start: hidden until the caret touches the span's right edge, in sight through it, hidden
    // again past its left edge; and every step moves the caret on the screen, never a stop where it seems to stay (where
    // the markers come back, the line under the caret moves by their width).
    float x = caretX(h);
    for (uint32_t at = uint32_t(kItalicSentence.size()); at > 0; --at) {
        h.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
        const uint32_t now = at - 1;
        CHECK(caret().caret == now && caret().anchor == now);
        const bool inSpan = now >= opening && now <= closing + 1;
        if (shows() != inSpan) std::fprintf(stderr, "  caret %u: markers %s\n", now, shows() ? "shown" : "hidden");
        CHECK(shows() == inSpan);
        const float nx = caretX(h);
        if (!(std::abs(nx - x) > 0.5f)) std::fprintf(stderr, "  caret %u: x %g after %g\n", now, double(nx), double(x));
        CHECK(std::abs(nx - x) > 0.5f);
        x = nx;
    }
    // Right across the opening edge: in sight from the edge on.
    for (uint32_t at = 0; at < opening; ++at) h.key(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    CHECK(caret().caret == opening && shows());
    // Delete at the left edge takes the opening marker: the span is gone, the text plain, the bytes exact.
    h.key(PrAppKey_Delete, PrAppKeyCode_Delete);
    std::string want = kItalicSentence;
    want.erase(opening, 1);
    CHECK(h.active().draft == want && hiddenTexts(promptFaces(h)).empty() && !italic(faceFor(promptFaces(h), "cursive")));
    h.type("*");
    CHECK(h.active().draft == kItalicSentence && caret().caret == opening + 1);
    // Typed inside the span: in sight.
    CHECK(shows());
    // Backspace at the right edge takes the closing marker.
    for (uint32_t at = opening + 1; at < closing + 1; ++at) h.key(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    CHECK(caret().caret == closing + 1 && shows());
    h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace);
    want = kItalicSentence;
    want.erase(closing, 1);
    CHECK(h.active().draft == want && !italic(faceFor(promptFaces(h), "cursive")));
    // Typing the closing marker renders the span at once, the caret on its edge.
    h.type("*");
    CHECK(h.active().draft == kItalicSentence && caret().caret == closing + 1);
    CHECK((hiddenTexts(promptFaces(h)) == List{"*", "*"}) && italic(faceFor(promptFaces(h), "cursive")));
    // A move away and back to that edge shows them.
    h.key(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    CHECK(!shows());
    h.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    CHECK(shows());
    // Away to the end: hidden. A selection over part of the span shows them, and holds exactly the bytes it spans.
    h.key(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    h.key(PrAppKey_Right, PrAppKeyCode_ArrowRight);
    CHECK(!shows());
    for (uint32_t at = closing + 2; at > closing - 2; --at) h.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft, PrAppModifierFlag_Shift);
    CHECK(caret().anchor == closing + 3 && caret().caret == closing - 1 && shows());
    // Select all: what the edit copies is the draft's bytes, markers and all, and they show.
    h.key(PrAppKey('A'), PrAppKeyCode_KeyA, style::kCommand);
    const auto all = caret();
    CHECK(std::min(all.anchor, all.caret) == 0 && std::max(all.anchor, all.caret) == kItalicSentence.size() && shows());
    CHECK(h.active().draft.substr(0, kItalicSentence.size()) == kItalicSentence);
    h.key(PrAppKey_End, PrAppKeyCode_End, kWholeText);
    CHECK(caret().caret == kItalicSentence.size() && !shows());
    // A click on a character with the markers out of sight lands on it: the middle of "Notice"'s "o".
    const auto rest = faceFor(promptFaces(h), ". Notice how it doesn't work in prompt.");
    CHECK(rest.has_value());
    if (rest) {
        const uint32_t o = uint32_t(std::string_view(rest->text).find("Notice") + 1);
        PrLayoutRect box{};
        CHECK(prLayoutNodeTextRangeBoxes(h.tree, rest->node, o, o + 1, PrLayoutCoordinates_Viewport, &box, 1) == 1);
        const auto r = prLayoutRectToPx(box);
        FrameHost host;
        host.ui = h.ui; host.model = &h.model; host.view = &h.view;
        const PrVec2 at{r.left + (r.right - r.left) * 0.3f, (r.top + r.bottom) / 2};
        for (const PrAppEventKind kind : {PrAppEventKind(PrAppEventKind_PointerDown), PrAppEventKind(PrAppEventKind_PointerUp)}) {
            const auto e = pointerEvent(kind, at);
            if (!host.event(e)) h.push(e);
            h.frame();
        }
        CHECK(caret().caret == rest->base + o && !shows());
        // A click on the italic word puts the caret in the span, and the markers show; the caret stays on the
        // character it landed on, though the line moves under it.
        const auto word = faceFor(promptFaces(h), "cursive");
        CHECK(word.has_value());
        if (word) {
            CHECK(prLayoutNodeTextRangeBoxes(h.tree, word->node, 3, 4, PrLayoutCoordinates_Viewport, &box, 1) == 1);
            const auto w = prLayoutRectToPx(box);
            const PrVec2 on{w.left + (w.right - w.left) * 0.3f, (w.top + w.bottom) / 2};
            for (const PrAppEventKind kind : {PrAppEventKind(PrAppEventKind_PointerDown), PrAppEventKind(PrAppEventKind_PointerUp)}) {
                const auto e = pointerEvent(kind, on);
                if (!host.event(e)) h.push(e);
                h.frame();
            }
            CHECK(caret().caret == word->base + 3 && shows());
        }
    }
    // Paste into the span and what is sent: the bytes typed and pasted, in order.
    h.key(PrAppKey_End, PrAppKeyCode_End, kWholeText);
    const std::string more = " **bold** too";
    h.push(textEvent(PrAppEventKind_Paste, PrStringView{more.data(), more.size()}));
    h.frame();
    CHECK(h.active().draft == kItalicSentence + more);
    CHECK((hiddenTexts(promptFaces(h)) == List{"*", "*", "**", "**"}) && upright(faceFor(promptFaces(h), "bold")));
    h.enter();
    h.enter();
    CHECK(!h.active().transcript.empty() && h.active().transcript.back().text == kItalicSentence + more);
}

// The styling costs one parse for each text the prompt shows, never one for each round or caret move; a draft is at
// most kPromptBytes (32 KB: a paste of 4 KB or more is an attachment), so a parse is of at most that.
// The prompt draws the faces of its first 64 spans (kPromptStyledSpans in src/view.cpp): each face is a text leaf, and
// the edit's cost per frame grows with the square of their number. Spans after them show as typed, their markers
// dimmed and code on its fill, so a draft full of Markdown stays as quick to edit as plain text.
void promptStylesAtMostItsSpanBound() {
    Harness h;
    h.frame();
    h.frame();
    std::string draft = "x ";
    for (int i = 0; i < 70; ++i) draft += "*w* ";
    draft += "`late` *last* ok";
    h.model.set_draft(0, draft);
    h.frame();
    h.frame();
    h.key(PrAppKey_Home, PrAppKeyCode_Home, kWholeText);
    const auto faces = promptFaces(h);
    CHECK(hiddenTexts(faces).size() == 128);
    CHECK(faces.size() <= 64 * 4 + 4);
    // Everything after the 64th span is one leaf of the prompt's own face, its markers in sight.
    const auto tail = faces.empty() ? std::optional<LeafFace>{} : std::optional<LeafFace>{faces.back()};
    CHECK(tail && tail->text.size() > 20 && tail->text.ends_with("*w* `late` *last* ok") && upright(tail));
    const auto paint = promptPaint(h);
    bool lateOnFill = false;
    for (const auto& x : paint.highlights)
        if (x.background.a != 0 && colorMatches(prColorFromColor16(x.background), h.look.transcriptStyle.codeFill) &&
            paint.text.substr(x.start, x.end - x.start).find("late") != std::string::npos)
            lateOnFill = true;
    CHECK(lateOnFill);
    // The largest draft full of spans: the buffer holds the faces of the first 64 only.
    std::string full;
    while (full.size() + 12 < kPromptBytes) full += "*a* **b** c ";
    h.model.set_draft(0, full);
    h.frame();
    h.frame();
    CHECK(promptFaces(h).size() <= 64 * 4 + 4);
}

void promptParsesOncePerText() {
    Harness h;
    h.frame();
    h.frame();
    std::string draft;
    while (draft.size() + 12 < kPromptBytes) draft += "*a* **b** c ";
    h.model.set_draft(0, draft);
    h.frame();
    h.frame();
    const auto parsed = h.view.promptParses;
    for (int i = 0; i < 20; ++i) h.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
    CHECK(h.view.promptParses == parsed);
    h.key(PrAppKey_End, PrAppKeyCode_End, kWholeText);
    const auto before = h.view.promptParses;
    h.type("xy");
    // One parse for each text: "…x" and "…xy" (the frame's rounds and the caret's reveal read the kept parse).
    CHECK(h.view.promptParses - before <= 2);
}

// A tool line's URLs are links as a bubble's are: the bubbles' finder, the link ink, and a press opens the whole URL
// through the same path (View::openLink), even when the line is cut to fit.
void toolLinesShowLinks() {
    Harness h;
    h.extent = h.view.extent = {2525, 1400};
    const unsigned green = 0x00ff00;
    const std::string url = "https://github.com/google-antigravity/antigravity-cli/issues/1890";
    const std::string longUrl = "https://example.com/" + std::string(600, 'x');
    h.model.append(0, Entry{EntryKind::AI, "Let me look."});
    h.model.append(0, Entry{EntryKind::Tool, "WebFetch: " + url});
    h.model.append(0, Entry{EntryKind::Tool, "Bash: curl -s https://a.example/x | diff - https://b.example/y"});
    h.model.append(0, Entry{EntryKind::Tool, "WebFetch: " + longUrl});
    h.model.append(0, Entry{EntryKind::AI, "Searching."});
    h.model.append(0, Entry{EntryKind::Tool, "WebSearch: prax markdown autolinks"});
    h.model.append(0, Entry{EntryKind::AI, "Done."});
    for (int i = 0; i < 2; ++i) {
        h.view.windowApp.transcriptStyle.linkInk = green;
        h.frame();
    }
    const TranscriptStyle& shipped = h.look.transcriptStyle;
    const unsigned command = *shipped.commandInk;
    const auto line = checkTextPaint(h, url, green, shipped.fill);
    CHECK(line == checkTextPaint(h, "WebFetch: ", command, shipped.fill));
    checkTextPaint(h, "https://a.example/x", green, shipped.fill);
    checkTextPaint(h, "https://b.example/y", green, shipped.fill);
    checkTextPaint(h, "$ curl -s ", command, shipped.fill);
    checkTextPaint(h, " | diff - ", command, shipped.fill);
    checkTextPaint(h, "WebSearch: prax markdown autolinks", command, shipped.fill);
    CHECK(near(h.bounds(h.findText(h.window(), "WebFetch: ")).top, h.bounds(h.findText(h.window(), url)).top));
    // The cut line: its link runs to the cut.
    PrLayoutNode cut = kPrLayoutNodeNone;
    textNodes(h.tree, h.window(), [&](PrLayoutNode node) {
        const auto t = prLayoutNodeText(h.tree, node);
        if (!cut && std::string_view(t.data, t.size).starts_with("https://example.com/xx")) cut = node;
    });
    CHECK(cut && !h.hasText(h.window(), "WebFetch: " + longUrl));
    if (cut) CHECK(prLayoutNodeText(h.tree, cut).size < longUrl.size());
    FrameHost host;
    host.ui = h.ui;
    host.model = &h.model;
    host.view = &h.view;
    std::vector<std::string> opened;
    h.view.openLink = [&](const std::string& link) { opened.push_back(link); };
    const auto click = [&](PrLayoutNode leaf) {
        const auto b = h.bounds(leaf);
        const PrVec2 at{(b.left + b.right) / 2, (b.top + b.bottom) / 2};
        CHECK(host.event(pointerEvent(PrAppEventKind_PointerDown, at)));
        h.frame();
        CHECK(host.event(pointerEvent(PrAppEventKind_PointerUp, at)));
        h.frame();
    };
    click(h.findText(h.window(), url));
    click(h.findText(h.window(), "https://b.example/y"));
    if (cut) click(cut);
    CHECK((opened == std::vector<std::string>{url, "https://b.example/y", longUrl}));
    // Not a link: the line's other text opens nothing.
    click(h.findText(h.window(), "WebSearch: prax markdown autolinks"));
    CHECK(opened.size() == 3);
}

// A long AI reply's first line sits on the bubble's content top: no empty band above it.
void longReplyFirstLineSitsOnTheBubble() {
    Harness h;
    h.extent = h.view.extent = {1200, 900};
    const std::string shortReply = "Hi";
    const std::string longReply =
        "Alpha starts this long reply and keeps going with enough words that the paragraph wraps inside the bubble.\n\n"
        "Beta is the second paragraph, still in the same bubble.";
    h.model.append(0, {EntryKind::AI, shortReply});
    h.model.append(0, {EntryKind::AI, longReply});
    h.frame();
    const auto entries = h.entries();
    CHECK(entries.size() == 2);
    if (entries.size() != 2) return;
    const auto gapOf = [&](PrLayoutNode entry, const std::string& prefix) {
        const PrLayoutNode bubble = prLayoutNodeFirstChild(h.tree, entry);
        const PrLayoutNode leaf = h.findTextStarting(entry, prefix);
        CHECK(bubble != kPrLayoutNodeNone && leaf != kPrLayoutNodeNone);
        if (bubble == kPrLayoutNodeNone || leaf == kPrLayoutNodeNone) return 0.f;
        const PrStringView whole = prLayoutNodeText(h.tree, leaf);
        PrLayoutRect lines[8]{};
        const uint32_t count = prLayoutNodeTextRangeBoxes(h.tree, leaf, 0, static_cast<uint32_t>(whole.size),
            PrLayoutCoordinates_Viewport, lines, 8);
        CHECK(count >= 1);
        if (count < 1) return 0.f;
        const float bubbleTop = h.bounds(bubble).top;
        const float lineTop = prLayoutUnitToPx(lines[0].top);
        return lineTop - bubbleTop;
    };
    const float shortGap = gapOf(entries[0], shortReply);
    const float longGap = gapOf(entries[1], "Alpha");
    CHECK(near(shortGap, 0));
    CHECK(near(longGap, 0));
    // A long reply that is one plain paragraph (one label at the measure) sits on the top as well, broken before an
    // orphan or not (replyOrphansInTheWindow). Which count of words leaves "end." an orphan at 2400 wide depends on the
    // face's widths (16 words then "end." with SF on macOS, other counts with DejaVu Sans on Linux), so the counts are
    // walked until both have been drawn: the first that takes the orphan break and the first after it that does not.
    bool orphaned = false, plainAfter = false;
    for (int words = 8; words <= 48 && !plainAfter; ++words) {
        Harness p;
        p.extent = p.view.extent = {2400, 1600};
        std::string plain;
        for (int i = 0; i < words; ++i) plain += "word ";
        plain += "end.";
        p.model.append(0, {EntryKind::AI, plain});
        p.frame();
        const auto plainEntries = p.entries();
        CHECK(plainEntries.size() == 1);
        if (plainEntries.size() != 1) continue;
        const PrLayoutNode bubble = prLayoutNodeFirstChild(p.tree, plainEntries[0]);
        const PrLayoutNode leaf = p.findTextStarting(plainEntries[0], "word");
        PrLayoutRect lines[8]{};
        const uint32_t count = leaf ? prLayoutNodeTextRangeBoxes(p.tree, leaf, 0, 4, PrLayoutCoordinates_Viewport, lines, 8) : 0;
        CHECK(count >= 1);
        if (count < 1) continue;
        const float gap = prLayoutUnitToPx(lines[0].top) - p.bounds(bubble).top;
        if (!near(gap, 0)) std::fprintf(stderr, "reply band: plain reply of %d words starts %g below its bubble\n", words, gap);
        CHECK(near(gap, 0));
        const bool broken = p.findText(plainEntries[0], "word end.") != kPrLayoutNodeNone;
        if (broken) orphaned = true;
        else if (orphaned) plainAfter = true;
    }
    CHECK(orphaned && plainAfter);
}

void longInlineCommandWrapsInTheReply() {
    const std::string lead = "The hook works.";
    const std::string prose = " I started it under Monitor with the full stream, using the new build's wrapper:";
    const std::string command = "/home/ai/.nexus/server/builds/" + std::string(64, 'a') +
        "/drivers/claude/bin/bus/nova-bus hook --as AI --harness claude";
    const auto intro = "**" + lead + "**" + prose;
    struct Layout { float width; int zoom; float replyWidth; };
    for (auto layout : {Layout{2525, 0, TranscriptStyle{}.replyWidth}, Layout{1450, 0, 72}, Layout{1080, 1, 56}}) {
        Harness h;
        h.extent = h.view.extent = {layout.width, 1400};
        h.view.askedTextSteps = layout.zoom;
        // The reference runs on past "wrapper:" for lines more, so its last line (where the orphan rule may move a
        // word) is far from it in both; up to "wrapper:" the two wrap word for word alike.
        h.model.append(0, {EntryKind::AI, intro + " and then it ran on for a good while longer than anyone thought it would, "
            "line after line of the same words, until it stopped at last on its own."});
        // A single LF before the backtick is a Markdown soft break. The paragraph's last word still fits
        // exactly where it would have appeared without the following inline command.
        h.model.append(0, {EntryKind::AI, intro + "\n`" + command + "`"});
        for (int i = 0; i < 2; ++i) {
            h.view.windowApp.surface.prompt.width = 98;
            h.view.windowApp.transcriptStyle.replyWidth = layout.replyWidth;
            h.frame();
        }
        const auto entries = h.entries();
        CHECK(entries.size() == 2);
        if (entries.size() != 2) continue;
        const auto wrapperPosition = [&](PrLayoutNode entry, const std::string& text) {
            const auto body = h.findTextStarting(entry, text);
            const auto heading = h.findText(entry, lead);
            PrLayoutRect word{};
            CHECK(body && heading);
            if (!body || !heading) return PrVec2{};
            CHECK(prLayoutNodeTextRangeBoxes(h.tree, body, static_cast<uint32_t>(prose.find("wrapper:")), static_cast<uint32_t>(prose.size()),
                PrLayoutCoordinates_Viewport, &word, 1) == 1);
            return PrVec2{prLayoutUnitToPx(word.left) - h.bounds(heading).left,
                prLayoutUnitToPx(word.top) - h.bounds(heading).top};
        };
        const auto reference = wrapperPosition(entries[0], prose);
        const auto mixed = wrapperPosition(entries[1], prose + " ");
        CHECK(near(reference.x, mixed.x) && near(reference.y, mixed.y));
        const auto code = h.findText(entries[1], command);
        CHECK(code);
        if (!code) continue;
        PrLayoutRect lines[64]{};
        const auto count = prLayoutNodeTextRangeBoxes(h.tree, code, 0, static_cast<uint32_t>(command.size()),
            PrLayoutCoordinates_Viewport, lines, 64);
        CHECK(count > 1 && count < 64);
        const auto reply = h.bounds(prLayoutNodeFirstChild(h.tree, entries[1]));
        // Inline code sits in the paragraph, so it wraps at reply_measure, inside reply_width.
        const float scale = h.look.ui.scale(h.look.textSteps);
        const float edge = std::min(reply.right, reply.left + replyMeasurePx(h.look.transcriptStyle.replyMeasure, h.look.ui.body_size, scale));
        for (unsigned i = 0; i < count && i < 64; ++i) {
            const auto line = prLayoutRectToPx(lines[i]);
            CHECK(line.left >= reply.left - 1 && line.right <= edge + 1);
        }
    }
}

// A person's message, sent, queued or held, is right aligned and at most half the conversation's width on a desktop
// (ui_style.person_bubble_max_percent), whatever the window's width (Glenn, 2026-12-02: "The human text bubble is limited
// to 50%"; 2026-12-03: "max for human bubble is 50% on desktop/laptop."); the AI's reply keeps two thirds
// (desktopRepliesWrapAtTwoThirds). On an iPad and an iPhone (View::fullWidthMessages) it takes the conversation's whole
// width (Glenn, 2026-12-02: "Both limits collapse when we are on smaller platforms like ipad and phone."). Red with the
// two thirds of 2026-12-02 back.
void personBubblesWrapFromTheRight() {
    for (const bool mobile : {false, true})
    for (const float viewport : {1000.0f, 1600.0f, 2560.0f}) {
        Harness h;
        h.extent = h.view.extent = {viewport, 1400};
        h.conversationOn(mobile ? "pad" : "desktop");
        const float share = mobile ? 1.f : 0.5f;
        std::string text;
        for (int i = 0; i < 30; ++i) text += "A message long enough to wrap across several lines. ";
        h.model.append(0, {EntryKind::Person, text});
        h.frame(); h.frame();
        const auto entries = h.entries();
        CHECK(entries.size() == 1);
        if (entries.size() != 1) continue;
        const auto row = h.bounds(entries.front());
        const auto bubble = h.bounds(prLayoutNodeFirstChild(h.tree, entries.front()));
        CHECK(near(bubble.right, row.right));
        // At the cap, or a little inside it where the balance ends the long message's last line well (longRunsEndWell).
        const auto capped = [&](float width, float rowWidth) {
            return width <= rowWidth * share + 1 && width >= rowWidth * share * 0.85f;
        };
        CHECK(capped(bubble.right - bubble.left, row.right - row.left));
        CHECK(mobile ? bubble.right - bubble.left > viewport * 0.8f : bubble.right - bubble.left <= viewport * 0.5f);
        if (!capped(bubble.right - bubble.left, row.right - row.left))
            std::fprintf(stderr, "person bubble %g of row %g in a %g window (mobile %d)\n", bubble.right - bubble.left,
                row.right - row.left, viewport, int(mobile));
        CHECK(bubble.bottom - bubble.top > h.look.ui.line_pitch * 2);
        h.model.set_draft(0, text);
        h.model.hold_draft(0);
        h.frame(); h.frame();
        const auto heldRow = h.bounds(h.entries().back());
        const auto held = h.bounds(prLayoutNodeFirstChild(h.tree, h.entries().back()));
        CHECK(near(held.right, heldRow.right));
        CHECK(capped(held.right - held.left, heldRow.right - heldRow.left));
    }
}

// The line boxes of the text `text` in `entry` at the last layout, one for each line it wraps to, each its first box.
std::vector<PrRect> textLines(const Harness& h, PrLayoutNode entry, const std::string& text) {
    std::vector<PrRect> out;
    const auto leaves = paragraphLeaves(h, entry, text);
    if (leaves.empty()) return out;
    PrLayoutRect boxes[16]{};
    const auto count = paragraphBoxes(h, leaves, boxes, 16);
    for (uint32_t i = 0; i < count && i < 16; ++i) {
        const auto box = prLayoutRectToPx(boxes[i]);
        // A space a line breaks after hangs past it in a box of its own on the same line: not a line, nor its width.
        if (!out.empty() && near(box.top, out.back().top)) continue;
        out.push_back(box);
    }
    return out;
}

// The first start of a sentence, a word at a time, that a sent bubble in a window `extent` wide wraps: one word
// past the bubble's widest line.
std::string justPastTheWidest(float extent) {
    const std::string words[] = {"When", "I", "type", "a", "line", "just", "over", "the", "widest", "bubble,", "it",
        "should", "sit", "as", "a", "nice", "balanced", "two", "liner", "rather", "than", "one", "full", "line",
        "and", "a", "short", "tail", "under", "it,", "the", "way", "a", "headline", "is", "set", "in", "print",
        "when", "the", "page", "is", "laid", "out", "with", "care", "by", "hand."};
    Harness h;
    h.extent = h.view.extent = {extent, 1400};
    std::string text;
    for (const auto& word : words) {
        text += (text.empty() ? "" : " ") + word;
        h.model.append(0, {EntryKind::Person, text});
        h.frame(); h.frame();
        if (textLines(h, h.entries().back(), text).size() > 1) return text;
    }
    return {};
}

void sentParagraphsBalanceTogether();
void sentWrappedParagraphsBalanceTogether();

// A sent line just past the bubble's widest wraps to two lines of near-equal width, as CSS's text-wrap: balance does,
// and its bubble is as wide as they are; a one-liner is as it was (Glenn, 2026-12-02: "When I type a line just over the
// max bubble size, it would be much nice if it were split more evenly (or close to it) so it sits as a nice balanced 2
// liner."). Near-equal: the shorter line at least 80% of the longer; unbalanced, the tail is one word.
void sentBubblesBalanceTheirLines() {
    for (const float viewport : {1000.0f, 1600.0f}) {
        const std::string text = justPastTheWidest(viewport);
        CHECK(!text.empty());
        if (text.empty()) continue;
        Harness h;
        h.extent = h.view.extent = {viewport, 1400};
        const std::string shortLine = "Thanks, that works.";
        h.model.append(0, {EntryKind::Person, shortLine});
        h.model.append(0, {EntryKind::Person, text});
        h.frame(); h.frame();
        const auto entries = h.entries();
        CHECK(entries.size() == 2);
        if (entries.size() != 2) continue;
        const float pad = h.look.ui.bubble_padding_x * h.look.ui.scale(h.look.textSteps);

        // The one-liner: one line, its bubble its text and padding wide, at the row's right.
        const auto one = textLines(h, entries[0], shortLine);
        const auto oneBubble = h.bounds(prLayoutNodeFirstChild(h.tree, entries[0]));
        CHECK(one.size() == 1);
        if (one.size() == 1) CHECK(std::abs((oneBubble.right - oneBubble.left) - (one[0].right - one[0].left + 2 * pad)) <= 1);
        CHECK(near(oneBubble.right, h.bounds(entries[0]).right));

        // The line just past the widest: two lines of near-equal width, inside a bubble as wide as the longer.
        const auto two = textLines(h, entries[1], text);
        const auto bubble = h.bounds(prLayoutNodeFirstChild(h.tree, entries[1]));
        CHECK(two.size() == 2);
        if (two.size() != 2) continue;
        const float first = two[0].right - two[0].left, second = two[1].right - two[1].left;
        CHECK(std::min(first, second) >= 0.8f * std::max(first, second));
        CHECK((bubble.right - bubble.left) <= std::max(first, second) + 2 * pad + 2);
        CHECK(near(bubble.right, h.bounds(entries[1]).right));
        for (const auto& line : two) CHECK(line.left >= bubble.left + pad - 1 && line.right <= bubble.right - pad + 1);
    }
    sentParagraphsBalanceTogether();
    sentWrappedParagraphsBalanceTogether();
}

// The three prompts of Glenn's merged bubble (2026-12-02), queued one at a time, and the one prompt the take-queue makes
// of them, joined by the server's take_queue join (policy/rules/config.json, a blank line).
const std::string kMergedPrompts[] = {"you can comment", "I allow it.",
    "My friend Chad says \"Doing 8-bit attention is what got me back intelligence that erisinky seemed to nerf\""};
std::string mergedPrompt() { return kMergedPrompts[0] + "\n\n" + kMergedPrompts[1] + "\n\n" + kMergedPrompts[2]; }

// The bubble of `entry` holding the paragraphs of `kMergedPrompts`: the lines of each paragraph and the bubble's box.
struct ParagraphBubble { std::vector<PrRect> lines[3]; PrRect bubble{}; PrRect row{}; };
ParagraphBubble paragraphBubble(const Harness& h, PrLayoutNode entry) {
    ParagraphBubble out;
    for (int i = 0; i < 3; ++i) out.lines[i] = textLines(h, entry, kMergedPrompts[i]);
    out.bubble = h.bounds(prLayoutNodeFirstChild(h.tree, entry));
    out.row = h.bounds(entry);
    return out;
}

// The entry of the transcript column whose bubble holds `text` as one of its leaves.
PrLayoutNode entryWith(const Harness& h, const std::string& text) {
    for (const auto entry : h.entries())
        if (h.hasText(entry, text)) return entry;
    return kPrLayoutNodeNone;
}

// A wrapped paragraph's lines are near equal: its last line, the one a greedy wrap leaves short, at least 80% of its
// longest. Printed, so a failure shows the widths.
bool evenLines(const std::vector<PrRect>& lines) {
    if (lines.size() < 2) return false;
    float longest = 0;
    std::printf("  lines");
    for (const auto& line : lines) {
        longest = std::max(longest, line.right - line.left);
        std::printf(" %.1f", line.right - line.left);
    }
    std::printf("\n");
    return lines.back().right - lines.back().left >= 0.8f * longest;
}

// A sent bubble of several paragraphs is balanced over all its lines at once: one width for the bubble, the one that
// balances all its lines best, so a paragraph that wraps comes out as near-equal lines rather than a full line and a
// short tail (Glenn, 2026-12-02: "It's the long last line not being balanced into
// two closer sized lines.", "Basically, the idea is to present the most aesthetically pleasing wrap", "considering all
// lines"). His bubble was three queued prompts merged by the empty-Enter take-queue (the nudge): the merged text is
// balanced afresh at that merge, as a fresh bubble of the same text would be, never at a width of the three before it.
void sentParagraphsBalanceTogether() {
    const std::string merged = mergedPrompt();
    for (const float viewport : {1000.0f, 1600.0f}) {
        // A fresh bubble of the merged text, as typed.
        Harness fresh;
        fresh.extent = fresh.view.extent = {viewport, 1400};
        fresh.model.append(0, {EntryKind::Person, merged});
        fresh.frame(); fresh.frame();
        CHECK(fresh.entries().size() == 1);
        if (fresh.entries().size() != 1) continue;
        const auto typed = paragraphBubble(fresh, fresh.entries().front());
        const float pad = fresh.look.ui.bubble_padding_x * fresh.look.ui.scale(fresh.look.textSteps);
        std::printf("viewport %.0f: lines %zu %zu %zu, bubble %.1f\n", viewport, typed.lines[0].size(),
            typed.lines[1].size(), typed.lines[2].size(), typed.bubble.right - typed.bubble.left);
        // The short paragraphs stay one line; the long one wraps to near-equal lines; the bubble sits at the right.
        CHECK(typed.lines[0].size() == 1 && typed.lines[1].size() == 1);
        CHECK(typed.lines[2].size() >= 2);
        CHECK(evenLines(typed.lines[2]));
        float longest = 0;
        for (const auto& line : typed.lines[2]) longest = std::max(longest, line.right - line.left);
        CHECK((typed.bubble.right - typed.bubble.left) <= longest + 2 * pad + 2);
        CHECK(near(typed.bubble.right, typed.row.right));

        // The same three prompts queued while the AI works, each a bubble balanced on its own, then the nudge.
        Harness h;
        h.extent = h.view.extent = {viewport, 1400};
        CursorState cursor = CursorState::Working;
        h.view.cursor = [&](std::size_t) { return cursor; };
        // The take as the window sees it (src/sync/mirror.cpp): the queued prompts leave the queue and the server's one
        // prompt, joined, comes back as the transcript's sent entry.
        h.view.takeQueue = [&] {
            const auto taken = h.active().queue.size();
            for (std::size_t i = 0; i < taken; ++i) h.model.take_queued(0);
            h.model.append(0, {EntryKind::Person, merged});
        };
        for (const auto& prompt : kMergedPrompts) {
            h.model.set_draft(0, prompt);
            CHECK(h.model.queue(0));
        }
        h.frame(); h.frame();
        // Each queued prompt is a bubble of its own (the working AI's scanner follows them); the long one balanced alone.
        const auto queuedLong = entryWith(h, kMergedPrompts[2]);
        CHECK(entryWith(h, kMergedPrompts[0]) != kPrLayoutNodeNone && entryWith(h, kMergedPrompts[1]) != kPrLayoutNodeNone);
        CHECK(queuedLong != kPrLayoutNodeNone);
        if (queuedLong != kPrLayoutNodeNone) CHECK(evenLines(textLines(h, queuedLong, kMergedPrompts[2])));
        h.enter();                                  // the nudge: the empty Enter takes the queue
        h.frame(); h.frame();
        CHECK(h.active().queue.empty() && h.active().transcript.size() == 1);
        const auto after = entryWith(h, kMergedPrompts[2]);
        CHECK(after != kPrLayoutNodeNone && after == entryWith(h, kMergedPrompts[0]));
        if (after == kPrLayoutNodeNone) continue;
        const auto taken = paragraphBubble(h, after);
        const auto settled = h.view.typesetLayouts;          // a still frame reshapes nothing: the balance is cached
        for (int i = 0; i < 3; ++i) h.frame();
        CHECK(h.view.typesetLayouts == settled);
        CHECK(near(taken.bubble.left, typed.bubble.left) && near(taken.bubble.right, typed.bubble.right));
        for (int i = 0; i < 3; ++i) {
            CHECK(taken.lines[i].size() == typed.lines[i].size());
            for (std::size_t j = 0; j < std::min(taken.lines[i].size(), typed.lines[i].size()); ++j)
                CHECK(near(taken.lines[i][j].right - taken.lines[i][j].left, typed.lines[i][j].right - typed.lines[i][j].left));
        }
        cursor = CursorState::Idle;
    }
}

// The second paragraph of a bubble whose two paragraphs both wrap (sentWrappedParagraphsBalanceTogether, the render).
const std::string kSecondParagraph =
    "A second paragraph that wraps as well, so the one width of the bubble is chosen over the lines of both of them together.";

// Balanced over all the bubble's lines (Glenn, 2026-12-02: "what width balances all paras best", "considering all
// lines", "Just balance the text out nicely. the end!"): against the widest line of the bubble, each line of a
// paragraph that wraps is near it (0.8 of it) and no paragraph ends in a short tail (its last line at least 0.6 of it).
// Judged on the lines as drawn, in the platform's face, whatever count of lines that takes.
bool balancedOverAllLines(const Harness& h, PrLayoutNode entry, const std::vector<std::string>& paragraphs) {
    std::vector<std::vector<PrRect>> wrapped;
    float widest = 0;
    for (const auto& paragraph : paragraphs) {
        auto lines = textLines(h, entry, paragraph);
        if (lines.empty()) return false;
        for (const auto& line : lines) widest = std::max(widest, line.right - line.left);
        if (lines.size() > 1) wrapped.push_back(std::move(lines));
    }
    bool balanced = !wrapped.empty();
    for (const auto& lines : wrapped) {
        std::printf("  paragraph of %zu lines:", lines.size());
        for (std::size_t i = 0; i < lines.size(); ++i) {
            const float share = (lines[i].right - lines[i].left) / widest;
            std::printf(" %.2f", share);
            if (share < (i + 1 == lines.size() ? 0.6f : 0.8f)) balanced = false;
        }
        std::printf(" of %.1f\n", widest);
    }
    return balanced;
}

// Two paragraphs that both wrap share the bubble's one width, the width that balances all their lines best: a short
// first paragraph just past the widest bubble, split near its middle, and a longer second that takes as many lines as
// that width gives it. Before 2026-12-02 the measure kept each paragraph's line count at the cap, which left the
// first paragraph a tail of a quarter of its line (0.24 with SF, 0.21 with DejaVu).
void sentWrappedParagraphsBalanceTogether() {
    constexpr float viewport = 1200;
    const std::string first = justPastTheWidest(viewport);
    CHECK(!first.empty());
    if (first.empty()) return;
    Harness h;
    h.extent = h.view.extent = {viewport, 1400};
    h.model.append(0, {EntryKind::Person, first + "\n\n" + kSecondParagraph});
    h.frame(); h.frame();
    const auto entries = h.entries();
    CHECK(entries.size() == 1);
    if (entries.size() != 1) return;
    std::printf("two wrapped paragraphs at %.0f:\n", viewport);
    CHECK(balancedOverAllLines(h, entries[0], {first, kSecondParagraph}));
    const auto bubble = h.bounds(prLayoutNodeFirstChild(h.tree, entries[0]));
    CHECK(near(bubble.right, h.bounds(entries[0]).right));
}

// `nexus_input_tests --balanced-shot FILE`: sent bubbles at 2x as the window draws them (offscreen.h): a one-liner, a
// line just past the widest bubble (two balanced lines), Glenn's merged bubble of three paragraphs (kMergedPrompts), two
// paragraphs that both wrap, and a longer message that keeps the widest bubble.
int balancedShot(const char* path) {
    const float width = 1200;
    const std::string text = justPastTheWidest(width);
    Harness h;
    h.extent = h.view.extent = {width, 1500};
    h.model.append(0, {EntryKind::Person, "Thanks, that works."});
    h.model.append(0, {EntryKind::Person, text});
    h.model.append(0, {EntryKind::Person, mergedPrompt()});
    h.model.append(0, {EntryKind::Person, text + "\n\n" + kSecondParagraph});
    std::string longer;
    for (int i = 0; i < 4; ++i) longer += text + " ";
    h.model.append(0, {EntryKind::Person, longer});
    h.frame();
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    for (int i = 0; i < 4; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

// Glenn's bubble of 2026-12-03: a quote of one of Rowan's lines and his short reply under it, and the bubble above it.
const std::string kQuoted = "I'm checking what the two lost agents (sparse prefill and the softmax restructure) pushed to "
    "GitHub before they were stopped.";
const std::string kQuoteReply = "agents should always push wip";
const std::string kWideNow = "You have a new account, so you can go back to doing work yourself too. Please go wide now.";
// A quote that fits one line with a long reply of several lines, and a quote of several lines, captured with the line
// breaks of how its source wrapped on screen, with a one-word reply.
const std::string kShortQuote = "Going wide.";
const std::string kLongReply = "Good. Keep each agent on its own bench and have every one of them push its work in "
    "progress to a branch early and often, so that a session that ends never takes unpushed work with it again. "
    "Tell me when the first of them lands.";
const std::string kWrappedQuote = "The softmax restructure is on hold for now. Its brief went with the old\n"
    "session, and I'd rather rebuild it properly than guess. Sparse prompt reading has\n"
    "been restarted, and the new brief tells the agent to push early and often. It still\n"
    "includes the exactness test and the timing commands for Stella.";
const std::string kOneWord = "good";
// A paragraph of an AI's reply as a double-click captures it (selectedReplyParts): the paragraph as its bubble draws it,
// each line break where its source happened to wrap a space.
std::string asCaptured(std::string text) {
    std::replace(text.begin(), text.end(), '\n', ' ');
    return text;
}

// `nexus_input_tests --quote-shot FILE [WIDTH]`: Glenn's two bubbles of 2026-12-03 (the quote with its short reply
// under it, and the one-liner above it), then a one-line quote with a long reply and a quote of four captured lines
// with a one-word reply, at 2x as the window draws them (offscreen.h).
int quoteShot(const char* path, float width) {
    Harness h;
    h.extent = h.view.extent = {width, 1500};
    h.model.append(0, {EntryKind::AI, "I've noted all of this in my cairn."});
    h.model.append(0, {EntryKind::Person, kWideNow});
    h.model.append(0, {EntryKind::AI, "Going wide. I'm starting four more agents alongside sparse prefill, each on an "
        "independent thread."});
    h.model.append(0, {EntryKind::Person, quoteForPrompt(kQuoted, "") + kQuoteReply});
    h.model.append(0, {EntryKind::Person, quoteForPrompt(kShortQuote, "") + kLongReply});
    h.model.append(0, {EntryKind::Person, quoteForPrompt(asCaptured(kWrappedQuote), "") + kOneWord});
    h.frame();
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    for (int i = 0; i < 4; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

// The quote's lines take part in the bubble's one balanced width, as its other lines do (Glenn, 2026-12-03, of his
// bubble whose quote wrapped to a full line and "stopped." alone: "I have no problem if you reformat a quote so it fits,
// balances whatever."). His bubble, at the window width where the cap left that tail (2230) and at 1600: the quote
// wraps to near-equal lines whose last is more than one word, the bubble no wider than its widest line and its padding,
// and inside half the row (ui_style.person_bubble_max_percent). Red when a quote is left out of the balance (the bubble
// kept the cap and the tail).
void sentQuoteBalancesWithItsReply() {
    for (const float viewport : {1600.f, 2230.f}) {
        Harness h;
        h.extent = h.view.extent = {viewport, 1400};
        h.model.append(0, {EntryKind::Person, quoteForPrompt(kQuoted, "") + kQuoteReply});
        h.frame(); h.frame();
        const auto entries = h.entries();
        CHECK(entries.size() == 1);
        if (entries.size() != 1) continue;
        const auto quote = textLines(h, entries[0], kQuoted);
        const auto reply = textLines(h, entries[0], kQuoteReply);
        const auto bubble = h.bounds(prLayoutNodeFirstChild(h.tree, entries[0]));
        const auto row = h.bounds(entries[0]);
        const float pad = h.look.ui.bubble_padding_x * h.look.ui.scale(h.look.textSteps);
        std::printf("quote at %.0f: %zu lines, bubble %.1f of row %.1f\n", viewport, quote.size(),
            bubble.right - bubble.left, row.right - row.left);
        CHECK(reply.size() == 1);
        CHECK(quote.size() >= 2 && quote.size() <= 3);
        CHECK(evenLines(quote));
        CHECK(bubble.right - bubble.left <= (row.right - row.left) / 2 + 1);
        float widest = 0;
        for (const auto& line : quote) widest = std::max(widest, line.right - line.left);
        for (const auto& line : reply) widest = std::max(widest, line.right - line.left);
        const auto bar = transcriptQuote(h, paragraphLeaves(h, entries[0], kQuoted).front()).bar;
        const float barToText = bar ? quote[0].left - h.bounds(bar).left : 0;
        CHECK(bubble.right - bubble.left <= widest + barToText + 2 * pad + 3);
        // The last line is more than the one word the cap left alone.
        CHECK(quote.back().right - quote.back().left > 0.5f * widest);
    }
}

// The line box of a quote's line around the text box `line` of `leaf`: a text node's boxes are its content area, the
// face's ascent and descent, centred in a line box as tall as the quote's line height (quoteLinePitch: its font's size
// times ui_style quote_line_pitch). A face whose content area is taller than that pitch (Segoe UI) overhangs its line
// box, and one shorter (SF Pro, DejaVu Sans) sits inside it; the bar spans the line boxes, as macOS draws it, whatever
// the face.
PrRect quoteLineBox(const Harness& h, PrLayoutNode leaf, PrRect line) {
    float size = 0;
    for (auto n = prLayoutNodeParent(h.tree, leaf); n != kPrLayoutNodeNone && size == 0; n = prLayoutNodeParent(h.tree, n)) {
        const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
        const auto font = prLayoutFontStyleRecord(h.tree, record.groups[PrLayoutGroup_Font]);
        if (font.font) size = prTextFontStyle(font.font).size;
    }
    const float half = size * h.look.ui.quote_line_pitch / 2, centre = (line.top + line.bottom) / 2;
    return {line.left, centre - half, line.right, centre + half};
}

// A bubble of any length is balanced, a quote's lines with the rest (Glenn, 2026-12-02: "you should wholistically balance
// the whole thing.", "what width balances all paras best."): no paragraph or quote ends in a short last line where a
// width inside the cap ends it well. Until 2026-12-03 a paragraph of five lines or more kept the cap, and the six-line
// quote at 1600 ended in "Stella." alone (red with that limit back). A long run's last line is at least three fifths of
// the bubble's widest line, at every length from about eight to sixteen lines, and the bubble stays inside the cap.
// Each line's width is measured as the balancer measures it (measureBalancedWidth), from the bubble's text edge: a quote's
// lines with its bar and gap. Measured from the text alone, Segoe UI's six-line quote on Windows came to 0.594 of its
// widest line, a wrap the balancer had rightly taken as ending well.
// Every line of `text` in `entry`, one box per line as textLines gives them, for texts of up to 64 lines.
std::vector<PrRect> manyLines(const Harness& h, PrLayoutNode entry, const std::string& text) {
    std::vector<PrRect> out;
    const auto leaves = paragraphLeaves(h, entry, text);
    if (leaves.empty()) return out;
    std::vector<PrLayoutRect> boxes(512);
    const auto count = paragraphBoxes(h, leaves, boxes.data(), uint32_t(boxes.size()));
    for (uint32_t i = 0; i < count; ++i) {
        const auto box = prLayoutRectToPx(boxes[i]);
        if (!out.empty() && near(box.top, out.back().top)) continue;     // a space hanging past the line
        out.push_back(box);
    }
    return out;
}

void longRunsEndWell() {
    {
        Harness h;
        h.extent = h.view.extent = {1600, 1600};
        const std::string quote = asCaptured(kWrappedQuote);
        h.model.append(0, {EntryKind::Person, quoteForPrompt(quote, "") + kOneWord});
        h.frame(); h.frame();
        const auto entries = h.entries();
        CHECK(entries.size() == 1);
        if (entries.size() == 1) {
            const auto lines = manyLines(h, entries[0], quote);
            const auto bubble = h.bounds(prLayoutNodeFirstChild(h.tree, entries[0]));
            const float edge = bubble.left + h.look.ui.bubble_padding_x * h.look.ui.scale(h.look.textSteps);
            float widest = 0;
            for (const auto& line : lines) widest = std::max(widest, line.right - edge);
            const float last = lines.empty() ? 0.f : lines.back().right - edge;
            std::printf("six-line quote: %zu lines, last %.1f of %.1f from the text edge\n", lines.size(), last, widest);
            CHECK(lines.size() >= 5);
            CHECK(!lines.empty() && last >= 0.6f * widest);
        }
    }
    const std::string words[] = {"the", "layout", "of", "a", "long", "message", "wraps", "across", "the", "bubble,", "and",
        "every", "line", "of", "it", "should", "read", "as", "part", "of", "one", "even", "block", "with", "no", "word", "left",
        "alone", "at", "its", "end."};
    int most = 0;
    for (int length = 90; length <= 200; length += 5) {
        std::string text;
        for (int i = 0; i < length; ++i) text += (i ? " " : "") + std::string(words[i % std::size(words)]);
        Harness h;
        h.extent = h.view.extent = {1600, 2400};
        h.model.append(0, {EntryKind::Person, text});
        h.frame(); h.frame();
        const auto entries = h.entries();
        CHECK(entries.size() == 1);
        if (entries.size() != 1) continue;
        const auto lines = manyLines(h, entries[0], text);
        const auto bubble = h.bounds(prLayoutNodeFirstChild(h.tree, entries[0]));
        const auto row = h.bounds(entries[0]);
        float widest = 0;
        for (const auto& line : lines) widest = std::max(widest, line.right - line.left);
        most = std::max(most, int(lines.size()));
        const float last = lines.empty() ? 0.f : lines.back().right - lines.back().left;
        if (last < 0.6f * widest) std::printf("  %d words: %zu lines, last %.1f of %.1f\n", length, lines.size(), last, widest);
        CHECK(lines.size() >= 2 && last >= 0.6f * widest);
        CHECK(bubble.right - bubble.left <= (row.right - row.left) / 2 + 1);
    }
    std::printf("long runs: up to %d lines\n", most);
    CHECK(most >= 12);
}

// A quote in a sent bubble stands on the bubble's one left edge and in the bubble's own padding (Glenn, 2026-11-30:
// "align left with left edge of cursor", everything on one edge; 2026-12-01, of the space under a quote: "This is too
// much vertical space"): its bar on the edge the reply's text starts on, a bubble padding (bubble_padding_x) in from the
// bubble's left, the quoted text after the bar and its gap only (quoteLook indent); the reply one quote gap
// (bubble_padding_y) under the quote; the same space above the quote as under the reply and between them (quoteMargins:
// a quote at the bubble's edge takes the half leading its closer lines lack), and the balanced width leaving the
// bubble's right padding past its widest line (within the measure's spare pixel). Red before 2026-12-03: the quote
// stood 3.8 px tighter to the bubble's top than the reply to its bottom.
void sentQuoteGeometry() {
    struct Case { std::string text, quoted, reply; };
    for (const auto& c : {Case{quoteForPrompt(kQuoted, "") + kQuoteReply, kQuoted, kQuoteReply},
                          Case{quoteForPrompt(kShortQuote, "") + kLongReply, kShortQuote, kLongReply},
                          Case{quoteForPrompt(asCaptured(kWrappedQuote), "") + kOneWord, asCaptured(kWrappedQuote), kOneWord}})
    for (const float viewport : {1600.f, 2230.f}) {
        Harness h;
        h.extent = h.view.extent = {viewport, 1600};
        h.model.append(0, {EntryKind::Person, c.text});
        h.frame(); h.frame();
        const auto entries = h.entries();
        CHECK(entries.size() == 1);
        if (entries.size() != 1) continue;
        const float k = h.look.ui.scale(h.look.textSteps);
        const float padX = h.look.ui.bubble_padding_x * k, padY = h.look.ui.bubble_padding_y * k;
        const auto bubble = h.bounds(prLayoutNodeFirstChild(h.tree, entries[0]));
        const auto quoteLeaves = paragraphLeaves(h, entries[0], c.quoted);
        const auto quote = textLines(h, entries[0], c.quoted);
        const auto reply = textLines(h, entries[0], c.reply);
        CHECK(!quoteLeaves.empty() && !quote.empty() && !reply.empty());
        if (quoteLeaves.empty() || quote.empty() || reply.empty()) continue;
        const auto drawn = transcriptQuote(h, quoteLeaves.front());
        CHECK(drawn.bar);
        if (!drawn.bar) continue;
        const auto bar = h.bounds(drawn.bar);
        const auto row = h.bounds(drawn.row);
        float right = 0;
        for (const auto& line : quote) right = std::max(right, line.right);
        for (const auto& line : reply) right = std::max(right, line.right);
        std::printf("quote geometry at %.0f: left %.1f bar %.1f text %.1f reply %.1f | top %.1f bottom %.1f gap %.1f "
            "right %.1f (pad %.1f, %.1f)\n", viewport, bar.left - bubble.left, quote[0].left - bar.left,
            quote[0].left - bubble.left, reply[0].left - bubble.left, quote[0].top - bubble.top,
            bubble.bottom - reply.back().bottom, reply[0].top - row.bottom, bubble.right - right, padX, padY);
        // One left edge: the bar where the reply's text starts, a bubble padding in from the bubble's left.
        CHECK(std::abs(bar.left - reply[0].left) <= 1);
        CHECK(std::abs(bar.left - bubble.left - padX) <= 1);
        for (const auto& line : quote) CHECK(std::abs(line.left - quote[0].left) <= 1);
        CHECK(quote[0].left - bar.left > 0 && quote[0].left - bar.left <= padX);
        // The bar is as tall as the quote's lines: their line boxes, on any face.
        const auto firstBox = quoteLineBox(h, quoteLeaves.front(), quote.front());
        const auto lastBox = quoteLineBox(h, quoteLeaves.back(), quote.back());
        if (!(std::abs(bar.top - firstBox.top) <= 1 && std::abs(bar.bottom - lastBox.bottom) <= 1))
            std::fprintf(stderr, "  quote at %.0f: bar %.1f..%.1f, line boxes %.1f..%.1f\n", viewport, bar.top, bar.bottom,
                         firstBox.top, lastBox.bottom);
        CHECK(std::abs(bar.top - firstBox.top) <= 1 && std::abs(bar.bottom - lastBox.bottom) <= 1);
        // The same space above the quote, between the quote and the reply, and under the reply: the bubble's padding
        // (bubble_padding_y) and one quote gap (the same length), each to a line's box and its half leading. Not a
        // paragraph's blank line under the quote, and the quote not tighter to the bubble's top than the reply is to its
        // bottom.
        const float top = quote[0].top - bubble.top, gap = reply[0].top - row.bottom, bottom = bubble.bottom - reply.back().bottom;
        CHECK(top >= padY - 1 && gap >= padY - 1 && bottom >= padY - 1);
        CHECK(std::abs(top - bottom) <= 1.5f && std::abs(gap - bottom) <= 1.5f);
        // A balanced bubble (narrower than its cap) is as wide as its widest line and its padding.
        if (bubble.right - bubble.left < (h.bounds(entries[0]).right - h.bounds(entries[0]).left) / 2 - 1)
            CHECK(bubble.right - right >= padX - 1 && bubble.right - right <= padX + 3);
    }
}

// A quote that a double-click takes from an AI's paragraph is prose: the line breaks its Markdown source happened to wrap
// at are not in it, as the AI's bubble never drew them (selectedReplyParts: the paragraph as drawn), so the quote reflows
// at the width it is shown in and is balanced there (Glenn, 2026-12-03: "it's not actually fixed width pre-formatted.
// it's just being shown that way."). The prompt holds it as one "> " line; sent, its lines are near equal.
void capturedQuoteReflowsAndBalances() {
    Harness h;
    h.extent = h.view.extent = {2230, 1400};
    h.model.append(0, {EntryKind::AI, kWrappedQuote});
    h.frame(); h.frame();
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    const auto leaf = h.findTextStarting(h.window(), "The softmax restructure");
    CHECK(leaf);
    if (!leaf) return;
    const auto rect = h.bounds(leaf);
    auto e = pointerEvent(PrAppEventKind_PointerDown, {rect.left + 40, rect.top + 4});
    e.pointer.clicks = 2;
    CHECK(host.event(e)); e.kind = PrAppEventKind_PointerUp; host.event(e); h.frame();
    const std::string expected = quoteForPrompt(asCaptured(kWrappedQuote), "");
    if (h.model.tab(0).draft != expected) std::fprintf(stderr, "captured %s\n", h.model.tab(0).draft.c_str());
    CHECK(h.model.tab(0).draft == expected);
    CHECK(std::count(expected.begin(), expected.end(), '>') == 1);
    h.model.append(0, {EntryKind::Person, h.model.tab(0).draft + kOneWord});
    h.model.set_draft(0, "");
    h.frame(); h.frame();
    const auto sent = entryWith(h, kOneWord);
    CHECK(sent != kPrLayoutNodeNone);
    if (sent == kPrLayoutNodeNone) return;
    std::printf("captured quote:\n");
    CHECK(balancedOverAllLines(h, sent, {asCaptured(kWrappedQuote), kOneWord}));
    CHECK(textLines(h, sent, asCaptured(kWrappedQuote)).size() >= 2);
}

// The bubble draws the person's text and nothing else: Glenn's bubble of 2026-12-03 ended "Please go wide now. ||", and
// the "||" is not nexus's. The same words typed key by key and sent by each way a prompt goes (a held message released
// by the empty Enter; Command-Enter, the held message and the draft together) are the transcript's text byte for byte,
// and the bubble's drawn text is that text exactly, with no bar, caret, marker or join of its own.
void sentTextDrawsNothingOfItsOwn() {
    for (const bool command : {false, true}) {
        Harness h;
        h.extent = h.view.extent = {1600, 1400};
        h.type(kWideNow.c_str());
        h.enter();                                  // held
        h.frame();
        if (command) h.enter(style::kCommand);      // the held message and the empty draft, at once
        else h.enter();                             // the empty Enter releases what is held
        h.frame(); h.frame();
        CHECK(h.active().transcript.size() == 1);
        if (h.active().transcript.size() != 1) continue;
        CHECK(h.active().transcript.front().text == kWideNow);
        const auto entry = entryWith(h, kWideNow);
        CHECK(entry != kPrLayoutNodeNone);
        if (entry == kPrLayoutNodeNone) continue;
        std::vector<std::string> texts;
        textsUnder(h, entry, texts);
        std::string drawn;
        for (const auto& t : texts) drawn += t;
        if (drawn != kWideNow) std::fprintf(stderr, "drew \"%s\"\n", drawn.c_str());
        CHECK(drawn == kWideNow);
        CHECK(drawn.find('|') == std::string::npos);
    }
}

// Line boxes of the first text under `entry`: one line per distinct top, its width the span of its boxes.
struct BubbleWrap {
    int lines = 0;
    float bubble = 0;
    float row = 0;
    float bubbleRight = 0;
    float rowRight = 0;
    float widest = 0;
    float last = 0;
};

BubbleWrap bubbleWrap(const Harness& h, PrLayoutNode entry) {
    BubbleWrap w;
    const auto row = h.bounds(entry);
    const auto bubble = h.bounds(prLayoutNodeFirstChild(h.tree, entry));
    w.bubble = bubble.right - bubble.left;
    w.row = row.right - row.left;
    w.bubbleRight = bubble.right;
    w.rowRight = row.right;
    const auto leaf = h.findTextStarting(entry, "");
    if (!leaf) return w;
    const auto raw = prLayoutNodeText(h.tree, leaf);
    PrLayoutRect boxes[64]{};
    const auto count = std::min<uint32_t>(64, prLayoutNodeTextRangeBoxes(h.tree, leaf, 0, uint32_t(raw.size),
        PrLayoutCoordinates_Viewport, boxes, 64));
    float top[64]{};
    float left[64]{};
    float right[64]{};
    for (uint32_t i = 0; i < count; ++i) {
        const float t = prLayoutUnitToPx(boxes[i].top);
        const float l = prLayoutUnitToPx(boxes[i].left);
        const float r = prLayoutUnitToPx(boxes[i].right);
        int line = -1;
        for (int j = 0; j < w.lines; ++j)
            if (std::abs(top[j] - t) < 0.5f) { line = j; break; }
        if (line < 0) {
            line = w.lines;
            top[w.lines] = t;
            left[w.lines] = l;
            right[w.lines] = r;
            ++w.lines;
        } else {
            left[line] = std::min(left[line], l);
            right[line] = std::max(right[line], r);
        }
    }
    for (int j = 0; j < w.lines; ++j) {
        const float span = right[j] - left[j];
        w.widest = std::max(w.widest, span);
        w.last = span;
    }
    return w;
}

// A sent bubble that wraps is balanced at any length: the width whose lines are the most even, as many lines as that
// takes, with no stub (its last line most of the widest) and inside the cap. One that wraps to five lines or more and
// ends well at the cap keeps the cap (longRunsEndWell). An AI reply of the same words stays at the reply width. Both
// kinds occur for n from 1 to 16 at 1200.
void sentBubblesBalanceShortWraps() {
    constexpr float viewport = 1200.f;
    bool seen[6]{};
    const std::string unit = "alpha bravo charlie delta ";
    for (int n = 1; n <= 16; ++n) {
        Harness h;
        h.extent = h.view.extent = {viewport, 2000};
        std::string text;
        for (int i = 0; i < n; ++i) text += unit;
        text += "zz";
        h.model.append(0, {EntryKind::Person, text});
        h.model.append(0, {EntryKind::AI, text});
        h.frame();
        h.frame();
        const auto entries = h.entries();
        CHECK(entries.size() == 2);
        if (entries.size() != 2) continue;
        const auto person = bubbleWrap(h, entries[0]);
        const auto ai = bubbleWrap(h, entries[1]);
        const float cap = person.row / 2;     // ui_style.person_bubble_max_percent (50)
        std::printf("n=%d person lines=%d bubble=%.1f cap=%.1f widest=%.1f last=%.1f ai lines=%d bubble=%.1f row=%.1f\n",
            n, person.lines, person.bubble, cap, person.widest, person.last, ai.lines, ai.bubble, ai.row);
        CHECK(near(person.bubbleRight, person.rowRight));
        CHECK(std::abs(ai.bubble - ai.row * 2.f / 3.f) < 1.f);
        // Which n gives which count depends on the face, so the checks go by what is drawn: every bubble that wraps
        // ends with no stub (the last line most of the widest) inside the cap; one on the cap holds five lines or more
        // (a shorter one at the cap would have been balanced); one line is its own width.
        if (person.lines >= 2) {
            seen[near(person.bubble, cap) ? 0 : 1] = true;
            CHECK(person.bubble <= cap + 1.f);
            CHECK(person.last >= person.widest * 0.6f);
            if (near(person.bubble, cap)) CHECK(person.lines >= 5);
        }
        if (n == 1) CHECK(person.lines == 1 && person.bubble < cap - 24);
    }
    CHECK(seen[1]);
    // The same text as a sent bubble (n = 3 above), for the held one below.
    Harness sentThree;
    sentThree.extent = sentThree.view.extent = {viewport, 800};
    std::string threeText;
    for (int i = 0; i < 3; ++i) threeText += unit;
    threeText += "zz";
    sentThree.model.append(0, {EntryKind::Person, threeText});
    sentThree.frame();
    sentThree.frame();
    const auto sent = bubbleWrap(sentThree, sentThree.entries().front());
    Harness one;
    one.extent = one.view.extent = {viewport, 800};
    one.model.append(0, {EntryKind::Person, "Hi"});
    one.frame();
    one.frame();
    const auto hi = bubbleWrap(one, one.entries().front());
    const float hiCap = hi.row / 2;
    std::printf("hi lines=%d bubble=%.1f cap=%.1f\n", hi.lines, hi.bubble, hiCap);
    CHECK(hi.lines == 1);
    CHECK(hi.bubble < hiCap - 24);
    CHECK(near(hi.bubbleRight, hi.rowRight));
    Harness held;
    held.extent = held.view.extent = {viewport, 800};
    std::string shortText;
    for (int i = 0; i < 3; ++i) shortText += unit;
    shortText += "zz";
    held.model.set_draft(0, shortText);
    held.model.hold_draft(0);
    held.frame();
    held.frame();
    const auto waiting = bubbleWrap(held, held.entries().back());
    const float heldCap = waiting.row / 2;
    std::printf("held lines=%d bubble=%.1f cap=%.1f\n", waiting.lines, waiting.bubble, heldCap);
    // A held bubble wraps as the same text sent does: as many lines, the same width (two lines with SF Pro, three with
    // DejaVu Sans, whose three units cannot share two lines under the cap), and it wraps, inside the cap.
    std::printf("sent lines=%d bubble=%.1f\n", sent.lines, sent.bubble);
    CHECK(waiting.lines >= 2);
    CHECK(waiting.lines == sent.lines && near(waiting.bubble, sent.bubble));
    // Inside the cap, and as wide as its widest line and padding, not the cap: how close that comes to the cap is the
    // face's (24 short of it with SF Pro, 8 with Segoe UI).
    const float heldPad = held.look.ui.bubble_padding_x * held.look.ui.scale(held.look.textSteps);
    CHECK(waiting.bubble <= heldCap + 1);
    CHECK(waiting.bubble <= waiting.widest + 2 * heldPad + 2);
    CHECK(near(waiting.bubbleRight, waiting.rowRight));
}

// A balanced bubble is measured once: the rounds after the first that draw the same bubbles at the same width make no
// text layout for the balance (View::balancedWidths). A new width measures again, once. Red when the balance measures per
// round (its binary search lays the text out about ten times a bubble).
void sentBalanceMeasuresOnce() {
    Harness h;
    h.extent = h.view.extent = {1200, 2000};
    std::string text;
    for (int i = 0; i < 3; ++i) text += "alpha bravo charlie delta ";
    text += "zz";
    for (int i = 0; i < 6; ++i) h.model.append(0, {EntryKind::Person, text + " " + std::to_string(i)});
    h.frame();
    h.frame();
    const auto first = h.view.typesetLayouts;
    for (int i = 0; i < 4; ++i) h.frame();
    const auto again = h.view.typesetLayouts;
    std::fprintf(stderr, "balance layouts: first frames %zu, four more frames %zu\n", first, again - first);
    CHECK(first > 0);
    CHECK(again == first);
    // A width the harness's first frame (at its default 1000) has not already measured.
    h.extent = h.view.extent = {900, 2000};
    h.frame();
    h.frame();
    const auto resized = h.view.typesetLayouts;
    for (int i = 0; i < 4; ++i) h.frame();
    CHECK(resized > again);
    CHECK(h.view.typesetLayouts == resized);
}

void workLinesClipAtReplyWidth() {
    struct Case { const char* idiom; float viewport; };
    for (const auto [idiom, viewport] : {Case{"desktop", 650.f}, Case{"desktop", 1000.f}, Case{"desktop", 1600.f},
                                        Case{"phone", 402.f}, Case{"pad", 1024.f}}) {
        Harness h;
        h.conversationOn(idiom);
        h.extent = h.view.extent = {viewport, 1400};
        std::string command;
        for (int i = 0; i < 100; ++i) command += "café 世界 ";
        h.model.append(0, {EntryKind::Tool, "Bash: " + command});
        h.frame(); h.frame(); h.frame();
        const auto group = h.entries().front();
        const auto column = h.bounds(h.view.items[h.active().id].column);
        const auto bubble = h.bounds(group);
        const float k = h.look.ui.scale(h.look.textSteps);
        // The panel's left inset is the prompt text's (leftEdgeInset in view.cpp), its right the bubble padding.
        const float inset = h.look.ui.prompt_border_width + h.look.prompt.paddingX * k;
        CHECK(near(bubble.left, column.left + inset));
        const float room = column.right - column.left - inset - h.look.ui.bubble_padding_x * k;
        const float limit = h.view.idiom == "desktop" ? room * 2.f / 3.f : room;
        CHECK(bubble.right - bubble.left <= limit + 1);
        CHECK(bubble.right - bubble.left > limit * .8f);
        auto leaf = prLayoutNodeFirstChild(h.tree, group);
        while (leaf && prLayoutNodeKind(h.tree, leaf) != PrLayoutNodeKind_Text)
            leaf = prLayoutNodeFirstChild(h.tree, leaf);
        CHECK(leaf);
        if (!leaf) continue;
        const auto raw = prLayoutNodeText(h.tree, leaf);
        const std::string preview(raw.data, raw.size);
        CHECK(!preview.empty() && !preview.ends_with("…"));
        CHECK(("$ " + command).starts_with(preview));
        const auto text = h.bounds(leaf);
        const float padding = h.look.transcriptStyle.captionPaddingX * h.look.ui.scale(h.look.textSteps);
        CHECK(text.right <= bubble.right - padding + 1);
        // One line, inside its bubble: a text node has one box per line. Its height is its faces' own (a fallback
        // face for 世界 is taller than tool_pitch on Windows), so it is held to its bubble, not to tool_pitch.
        PrLayoutRect lineBoxes[4]{};
        const uint32_t lineCount = prLayoutNodeBoxes(h.tree, leaf, PrLayoutCoordinates_Viewport, lineBoxes, 4);
        if (lineCount != 1) std::fprintf(stderr, "  tool preview \"%s\": %u lines\n", preview.c_str(), lineCount);
        CHECK(lineCount == 1);
        CHECK(text.top >= bubble.top - 1 && text.bottom <= bubble.bottom + 1);
        CHECK(h.active().transcript.front().text == "Bash: " + command);
    }
}

void mobileWidthFollowsLivePolicy() {
    for (const char* idiom : {"phone", "pad"}) {
        Harness h;
        // Isolate scheduling from animations already started by the harness's first frames.
        Look look;
        View view;
        view.look = &look;
        view.extent = h.extent;
        view.idiom = idiom;
        view.phoneMenu = false;
        view.windowApp.transcriptStyle.replyWidth = 60;
        view.windowApp.surface.ui.person_bubble_max_percent = 45;
        const auto begin = [&] { return beginWindowFrame(view, h.kit, h.fonts); };
        CHECK(begin());
        CHECK(!begin());
        for (bool full : {false, true}) {
            view.windowApp.surface.flags.mobile_full_width_replies = full;
            CHECK(windowWantsFrame(view));
            CHECK(begin());
            CHECK(!begin());
            CHECK(look.transcriptStyle.replyWidth == (full ? 100 : 60));
            CHECK(look.ui.person_bubble_max_percent == (full ? 100 : 45));
            CHECK(!windowWantsFrame(view));
            view.breathing = true;
            CHECK(windowWantsFrame(view));
            view.breathing = false;
        }
    }
}

void warningsUseReplyWidthFromTheLeft() {
    Harness h;
    const std::string warning = "WARNING: " + std::string(30, 'x') + " ";
    std::string text;
    for (int i = 0; i < 20; ++i) text += warning;
    h.model.append(0, {EntryKind::Notice, text});
    for (const char* idiom : {"desktop", "phone", "pad"}) {
        h.conversationOn(idiom);
        const bool mobile = h.view.idiom != "desktop";
        h.frame(); h.frame();
        const auto entry = h.entries().front();
        const auto row = h.bounds(entry);
        const auto bubble = h.bounds(prLayoutNodeFirstChild(h.tree, entry));
        CHECK(near(row.left, bubble.left));
        const float fraction = (bubble.right - bubble.left) / (row.right - row.left);
        CHECK(std::abs(fraction - (mobile ? 1.f : 2.f / 3.f)) < .01f);
    }
}

// No dot or other mark stands beside an AI's tab name (Glenn, 2026-11-29: "I don't like the dot near an AIs name when
// they have something to say or need attention." / "I don't need it."): a tab holds only what it held before the AI
// said anything, and none of its children is a small round shape (the window has no hook that could draw one).
void noAttentionDotOnTabs() {
    Harness h;
    h.frame();
    const auto childCount = [&](PrLayoutNode n) {
        int count = 0;
        for (PrLayoutNode c = prLayoutNodeFirstChild(h.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
            ++count;
        return count;
    };
    const int children = childCount(h.tabs()[1]);
    const PrRect before = h.bounds(h.tabs()[1]);
    h.model.append(1, Entry{EntryKind::AI, "Shall I merge it?"});
    h.frame();
    h.frame();
    CHECK(childCount(h.tabs()[1]) == children);
    const PrRect after = h.bounds(h.tabs()[1]);
    CHECK(near(after.right - after.left, before.right - before.left));
    for (PrLayoutNode c = prLayoutNodeFirstChild(h.tree, h.tabs()[1]); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c)) {
        const PrRect r = h.bounds(c);
        const bool dot = prLayoutNodeKind(h.tree, c) != PrLayoutNodeKind_Text && r.right - r.left > 1 &&
            near(r.right - r.left, r.bottom - r.top) && r.right - r.left < 12;
        CHECK(!dot);
    }
}

// A driver's error in plain words (Entry::detailStart): the sentence shows, the technical text does not, until the
// person clicks ui_text.show_details; then it shows, and hide_details hides it again.
void driverErrorShowsItsDetailOneClickAway() {
    Harness h;
    const std::string plain = "Ada's Codex stopped responding. Your next message starts it again.";
    const std::string detail = "ada's driver reports: The harness failed to start or returned an invalid or late RPC "
        "response.";
    h.model.append(0, Entry{EntryKind::Notice, plain + "\n\n" + detail, 0, 0,
                            static_cast<std::uint32_t>(plain.size() + 2)});
    h.frame();
    h.frame();
    const auto contains = [&](const std::string& part) {
        std::vector<std::string> texts;
        textsUnder(h, h.window(), texts);
        for (const auto& t : texts) if (t.find(part) != std::string::npos) return true;
        return false;
    };
    CHECK(contains("Ada's Codex stopped responding."));
    CHECK(!contains("late RPC"));
    const auto show = h.findText(h.window(), h.look.words.show_details);
    CHECK(show != kPrLayoutNodeNone);
    if (show == kPrLayoutNodeNone) return;
    h.pointer(PrAppEventKind_PointerDown, h.centre(show));
    h.pointer(PrAppEventKind_PointerUp, h.centre(show));
    h.frame();
    CHECK(contains("late RPC") && contains("Ada's Codex stopped responding."));
    const auto hide = h.findText(h.window(), h.look.words.hide_details);
    CHECK(hide != kPrLayoutNodeNone);
    if (hide == kPrLayoutNodeNone) return;
    h.pointer(PrAppEventKind_PointerDown, h.centre(hide));
    h.pointer(PrAppEventKind_PointerUp, h.centre(hide));
    h.frame();
    CHECK(!contains("late RPC"));
}

void conversationBubblesAndSignInCard() {
    Harness h;
    h.frame();
    h.frame();
    const auto viewport = h.bounds(h.view.transcript);
    const auto panels = h.bounds(prLayoutNodeParent(h.tree, h.view.transcript));
    CHECK(near(viewport.top - panels.top, h.bounds(h.view.promptBox).top - viewport.bottom));
    const auto emptyPanel = h.bounds(h.view.conversation);
    CHECK(emptyPanel.top < viewport.top + (viewport.bottom - viewport.top) * 0.1f);
    CHECK(near(emptyPanel.bottom, viewport.bottom));
    const auto style = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, h.view.transcript));
    const auto frame = prLayoutDecorationStyleRecord(h.tree, style.groups[PrLayoutGroup_Decoration]);
    CHECK(frame.outlineStyle == PrDrawBorderStyle_Solid);
    CHECK(colorMatches(prColorFromColor16(frame.outlineColor), h.look.colors.output_border));
    CHECK(frame.outlineWidth.raw == prLayoutUnitFromPx(h.look.ui.output_border_width).raw);
    CHECK(frame.outlineOffset.raw == -frame.outlineWidth.raw);
    h.model.append(0, Entry{EntryKind::Person, "Hello"});
    h.frame();
    h.frame();
    CHECK(h.entries().size() == 1);
    if (h.entries().size() == 1) {
        const auto first = h.bounds(h.entries().front());
        CHECK(first.bottom > viewport.bottom - (viewport.bottom - viewport.top) / 5);
    }
    const std::string live = "Streaming reply";
    h.view.growing = [&](std::size_t) { return &live; };
    h.model.append(0, Entry{EntryKind::AI, "A reply."});
    h.model.append(0, Entry{EntryKind::Notice, "Usage limit reached."});
    h.frame();
    h.frame();
    const auto entries = h.entries();
    CHECK(entries.size() == 4);
    if (entries.size() != 4) return;
    CHECK(near(emptyPanel.top, h.bounds(h.view.conversation).top));
    const auto bubble = [&](std::size_t i) { return prLayoutNodeFirstChild(h.tree, entries[i]); };
    CHECK(colorMatches(fillOf(h, bubble(0)), h.look.transcriptStyle.fill));
    CHECK(colorMatches(fillOf(h, h.view.transcript), *h.look.transcriptStyle.panelFill));
    CHECK(fillOf(h, bubble(1)).a == 0 && fillOf(h, bubble(3)).a == 0);
    CHECK(h.bounds(bubble(0)).left > h.bounds(bubble(1)).left);
    CHECK(near(h.bounds(bubble(1)).left, h.bounds(bubble(3)).left));
    // A stored, closed Notice uses the same model entry after hydration. Live status and chat keep distinct colors.
    const TranscriptStyle& shipped = h.look.transcriptStyle;
    checkTextPaint(h, "Hello", shipped.ink, shipped.fill);
    checkTextPaint(h, "A reply.", shipped.ink, *shipped.panelFill);
    checkTextPaint(h, "Usage limit reached.", shipped.noticeInk, shipped.fill);
    checkTextPaint(h, live, shipped.ink, *shipped.panelFill);
    // The shipped transcript_style (policy/rules/config.json) is what the window draws with.
    CHECK(shipped.ink == 0xffffff && shipped.personInk == 0xffffff && shipped.fill == 0x252525);
    CHECK(shipped.noticeInk == 0xffffff && shipped.statusInk == 0xd8d8d8 && shipped.busInk == 0x86c5ff);

}

// The shipped sign-in surface (centered_account_menu, sign_in_on_select): an AI whose account needs signing in shows,
// in place of the conversation, the centred account card asking for it, painted in the shipped message_card, with the
// account's long address wrapped inside the card on a narrow overlay; Enter starts that account's sign-in, and once
// signed in the conversation comes back.
void signInCardInTheShippedMenu() {
    Harness h(aisNamed(2), true, true);
    test::FakeLink link;
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    host.connect(&link, "test");
    h.view.selected = [&] { host.personSelected(); };
    const std::string email = "a.long.selected.account.for.the.narrow.overlay@example.test";
    const auto publish = [&](bool signedOut) {
        auto session = std::make_shared<sync::SessionView>();
        session->id = 23;
        session->info = {"f1", "codex", "work", "", ""};
        link.state.phase = sync::LinkPhase::Connected;
        link.state.loopback = true;
        link.state.sessions = sync::Sessions({session});
        link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});   // the harness's, from the server
        link.state.sessions.setAIs({{"f1", {{"work", "Work", signedOut, email}, {"home", "Home", false, "home@example.test"}}},
                                      {"f2"}});
        link.changed = true;
        host.pollLink();
        h.frame();
        h.frame();
    };
    h.model.append(1, Entry{EntryKind::AI, "A reply."});
    publish(true);
    h.commandDigit(2);
    h.frame();
    CHECK(h.view.transcript != kPrLayoutNodeNone);
    CHECK(h.view.accountMenu != kPrLayoutNodeNone && h.view.accountAnchor == kPrLayoutNodeNone);
    if (h.view.accountMenu == kPrLayoutNodeNone) return;
    // The card is the /account picker itself (Glenn, 2026-12-03: "it's the same as \"/select\" innit"): its "Account"
    // title and the accounts by their emails, never a "Please sign in to <harness>" card of its own.
    CHECK(h.hasText(h.view.accountMenu, "Account") && h.hasText(h.view.accountMenu, email));
    CHECK(!h.hasText(h.window(), "Please sign in"));
    CHECK(h.view.accountRows.size() == 2 && h.view.signInAccount().name == "work" && link.sent.empty());
    CHECK(colorMatches(fillOf(h, h.view.accountMenu), h.look.messageCard.fill));
    CHECK(h.look.messageCard.fill == 0x303030 && h.look.messageCard.ink == 0xffffff);
    checkTextPaint(h, "home@example.test", h.look.messageCard.ink, h.look.messageCard.fill);
    const auto card = h.bounds(h.view.accountMenu);
    CHECK(std::abs((card.left + card.right) / 2 - h.extent.x / 2) < 2);
    // On a narrow overlay the long address wraps inside the card.
    h.extent = h.view.extent = {440, 780};
    h.frame();
    h.frame();
    const auto address = h.findText(h.view.accountMenu, email);
    CHECK(address != kPrLayoutNodeNone);
    if (address == kPrLayoutNodeNone) return;
    const auto narrow = h.bounds(h.view.accountMenu);
    CHECK(h.bounds(address).left >= narrow.left - 0.5f && h.bounds(address).right <= narrow.right + 0.5f);
    PrLayoutRect lines[8]{};
    CHECK(prLayoutNodeTextRangeBoxes(h.tree, address, 0, uint32_t(email.size()), PrLayoutCoordinates_Viewport, lines, 8) > 1);
    h.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    h.frame();
    CHECK(h.view.accountPicker && h.view.accountPicker->options[h.view.accountPicker->highlighted].name == "home");
    h.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    h.frame();
    CHECK(h.view.accountPicker && h.view.accountPicker->options[h.view.accountPicker->highlighted].name == "work");
    CHECK(link.sent.empty());
    // Enter, on the account in use, starts its sign-in: the window claims it from the server.
    h.enter();
    h.frame();
    CHECK(link.sent.size() == 1 && link.sent[0].kind == sync::ActionKind::SignInClaim && link.sent[0].account == "work" &&
          link.sent[0].session == 23);
    CHECK(h.active().held.empty() && h.active().transcript.size() == 1);
    // Signed in, the conversation is back and the card is gone.
    publish(false);
    CHECK(h.view.accountMenu == kPrLayoutNodeNone && h.view.transcript != kPrLayoutNodeNone);
    CHECK(h.hasText(h.window(), "A reply.") && !h.hasText(h.window(), "Please sign in"));
}

// A machine with one account (as Terra's, with Cairn's one Claude login): the signed-out card is the /account picker with
// exactly one row, that account's email, and it is the selected one; Enter signs in to it.
void signInCardWithOneAccount() {
    Harness h(aisNamed(1), true, true);
    test::FakeLink link;
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    host.connect(&link, "test");
    h.view.selected = [&] { host.personSelected(); };
    auto session = std::make_shared<sync::SessionView>();
    session->id = 31;
    session->info = {"f1", "claude", "main", "", ""};
    link.state.phase = sync::LinkPhase::Connected;
    link.state.loopback = true;
    link.state.sessions = sync::Sessions({session});
    link.state.sessions.setAIs({{"f1", {{"main", "", true, "user@example.com"}}}});
    link.changed = true;
    host.pollLink();
    h.frame();
    h.frame();
    CHECK(h.view.accountMenu != kPrLayoutNodeNone);
    if (h.view.accountMenu == kPrLayoutNodeNone) return;
    CHECK(h.hasText(h.view.accountMenu, "Account") && !h.hasText(h.window(), "Please sign in"));
    CHECK(h.view.accountRows.size() == 1);
    if (h.view.accountRows.size() != 1) return;
    CHECK(h.hasText(h.view.accountRows[0], "user@example.com") && !h.hasText(h.view.accountMenu, "main"));
    CHECK(h.view.signInAccount().name == "main");
    const float opacity = fillOf(h, h.view.accountRows[0]).a;
    CHECK(opacity > 0.4f);   // the selected row's accent fill
    h.enter();
    h.frame();
    CHECK(link.sent.size() == 1 && link.sent[0].kind == sync::ActionKind::SignInClaim && link.sent[0].account == "main" &&
          link.sent[0].session == 31);
}
void overlayKeepsAllButTheBackgroundOpaque() {
    Harness h(std::vector<AIInfo>{AIInfo{"alex", "m1"}, AIInfo{"emma", "m2"}}, true);
    h.type("sent");
    h.enter();          // held (hold_on_enter)
    h.enter();          // and sent
    h.type("held");
    h.enter();
    CHECK(h.active().transcript.size() == 1 && h.active().held == "held");
    h.time = 1008; // crest of the 2.8-second unsent-text pulse
    h.frame();
    // The shipped overlay_opacity (policy/rules/config.json): fully opaque.
    // The window, the surface's one child: in the shipped profile the transcript stands in its conversation panel
    // (transcript_style panel_fill), which draws no background of its own over the window's.
    PrLayoutNode window = h.window();
    CHECK(prLayoutNodeParent(h.tree, prLayoutNodeParent(h.tree, h.view.transcript)) == window);
    CHECK(fillOf(h, prLayoutNodeParent(h.tree, h.view.transcript)).a == 0);
    CHECK(near(fillOf(h, window).a * 100, 100.0f));
    CHECK(prColorFromColor16(prLayoutTreeCanvasColor(h.tree)).a == 0);
    CHECK(fillOf(h, prLayoutNodeParent(h.tree, window)).a == 0);
    CHECK(near(h.kit->theme.palette.bg0.a * 100, 100.0f));
    CHECK(near(h.kit->theme.palette.bg1.a * 100, style::kOverlayStripFill * 100));
    CHECK(fillOf(h, h.view.promptBox).a == 1);
    for (int side = 0; side < PrRectSide_Count; ++side)
        CHECK(borderOf(h, h.view.promptBox, PrRectSide(side)).a == 1);
    std::vector<PrLayoutNode> e = h.entries();
    CHECK(e.size() == 2);
    for (PrLayoutNode entry : e) {
        PrLayoutNode bubble = prLayoutNodeFirstChild(h.tree, entry);
        CHECK(fillOf(h, bubble).a == 1);
    }
    const TranscriptStyle& shipped = h.look.transcriptStyle;
    const auto queued = checkTextPaint(h, "held", shipped.ink, shipped.fill);
    CHECK(!h.hasText(queued, "queued"));
    const auto border = queued != kPrLayoutNodeNone ? prLayoutNodeLastChild(h.tree, queued) : kPrLayoutNodeNone;
    // The held text's pulsing border: a painter, so a replaced node.
    const bool painted = border != kPrLayoutNodeNone && prLayoutNodeKind(h.tree, border) == PrLayoutNodeKind_Replaced;
    CHECK(painted);
    if (!painted)
        return;
    const auto before = prLayoutNodeContent(h.tree, border);
    CHECK(before.kind == PrLayoutContentKind_Painter);
    h.time += 0.25;
    h.frame();
    CHECK(prLayoutNodeContent(h.tree, border).revision != before.revision);
    for (auto tab : h.tabs())
        CHECK(fillOf(h, prLayoutNodeParent(h.tree, tab)).a == 1);
    h.time = 1201;
    h.frame();
    const float selectedAlpha = fillOf(h, h.view.tabNodes[h.model.active()]).a;
    CHECK(selectedAlpha > 0 && selectedAlpha < 1);
    h.time += 2;
    h.frame();
    CHECK(std::abs(fillOf(h, h.view.tabNodes[h.model.active()]).a - selectedAlpha) > 0.01f);
    const PrKitPalette& p = h.kit->theme.palette;
    for (PrColor c : {p.text1, p.text2, p.text3, p.text4, p.textSelection})
        CHECK(c.a == 1);
    for (PrKitLookId id : std::initializer_list<PrKitLookId>{PrKitLookId_Tab, PrKitLookId_TabChosen})
        CHECK(h.kit->looks[id].text.a == 1);
}

// The widest right edge, and the leftmost left edge, of `node` and everything under it, at the last layout.
void extent(const Harness& h, PrLayoutNode node, float* left, float* right) {
    PrRect b = h.bounds(node);
    *left = std::min(*left, b.left);
    *right = std::max(*right, b.right);
    for (PrLayoutNode c = prLayoutNodeFirstChild(h.tree, node); c != kPrLayoutNodeNone;
            c = prLayoutNodeNextSibling(h.tree, c))
        extent(h, c, left, right);
}

bool within(const Harness& h, PrLayoutNode node, PrRect outer) {
    float left = 1e9f;
    float right = -1e9f;
    extent(h, node, &left, &right);
    if (left < outer.left - 0.5f || right > outer.right + 0.5f) {
        std::fprintf(stderr, "  laid out %.1f..%.1f, room %.1f..%.1f\n", double(left), double(right),
            double(outer.left), double(outer.right));
        return false;
    }
    return true;
}

// No AIs: no tabs and no prompt; the notice (why there are none) is a lone line in the whole window's middle, through
// popupLayer like every popup (#212; owner, 2026-11-29: "IT IS NOT VERTICALLY CENTERED"), and the transcript shows
// nothing else. Plant: put the notice back in the transcript's column, under the strip.
void noAIsShowsTheNotice() {
    Harness h(std::vector<AIInfo>{});
    h.view.notice = "No AIs to show.\nnova-config listed no enabled AIs";
    h.frame();
    h.frame();
    CHECK(h.tabs().empty());
    CHECK(h.view.prompt == kPrLayoutNodeNone);
    PrLayoutNode line = kPrLayoutNodeNone;
    for (const auto& popup : h.view.popups)
        if (popup.kind == "no_tabs") line = popup.card;
    CHECK(line != kPrLayoutNodeNone);
    if (line != kPrLayoutNodeNone) {
        std::vector<std::string> texts;
        textsUnder(h, line, texts);
        CHECK(texts.size() == 1 && texts[0] == h.view.notice);
        const PrRect b = h.bounds(line);
        const float middle = (b.top + b.bottom) / 2;
        if (std::fabs(middle - h.extent.y / 2) > 1)
            std::fprintf(stderr, "  no_tabs line %g..%g, middle %g, window middle %g\n", double(b.top), double(b.bottom),
                double(middle), double(h.extent.y / 2));
        CHECK(std::fabs(middle - h.extent.y / 2) <= 1);
        CHECK(b.left >= 0 && b.right <= h.extent.x);
        CHECK(h.height(line) > style::kLinePitch);    // two lines
    }
    std::vector<std::string> under;
    textsUnder(h, h.view.transcript, under);
    CHECK(under.empty() && h.entries().empty());
    // Keys change nothing and nothing fails: a digit, Enter, a text key.
    h.commandDigit(1);
    h.enter();
    h.type("x");
    CHECK(h.model.tab_count() == 0);
}

// A binding creates the primary chat on a window whose server has no configured AIs. Exercise
// the same keyboard composer and streaming transcript as a named conversation.
void primaryChatUsesTheOrdinaryComposer() {
    Harness h(std::vector<AIInfo>{});
    test::FakeLink link;
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    host.connect(&link, "test");
    link.ais({});
    host.pollLink();
    h.frame();
    CHECK(h.tabs().empty());
    CHECK(h.view.prompt == kPrLayoutNodeNone);
    CHECK(link.sent.empty());

    std::string primaryName;   // the name the AI goes by (setup --name), as the server projects it
    const auto publish = [&](std::vector<sync::EntryRef> entries) {
        auto session = std::make_shared<sync::SessionView>();
        session->id = 41;
        session->info.aiName = kPrimaryChat;
        session->info.harness = "codex";
        session->info.primaryName = primaryName;
        session->entries = std::move(entries);
        sync::Sessions state({session});
        state.setAIs({});
        host.showState(state, false);
        h.frame();
        h.frame();
    };
    publish({});
    // A fresh install's one tab, on Codex: "ChatGPT" (Glenn, 2026-12-01: "the default tab name when somebody installs
    // nexus"), never "Chat".
    CHECK(h.labels() == std::vector<std::string>({"ChatGPT"}));
    if (h.model.tab_count() != 1) return;
    CHECK(h.view.prompt != kPrLayoutNodeNone && prUiFocus(h.ui) == h.view.prompt);
    h.frame();
    CHECK(prLayoutNodeFirstChild(h.tree, h.view.promptBox) == h.view.prompt);
    CHECK(link.sent.empty());
    h.type("Where shall we start?");
    h.enter();          // held in the window (hold_on_enter): nothing reaches the server yet
    CHECK(link.sent.empty() && h.active().held == "Where shall we start?");
    h.enter();          // released: the held message goes to the server in order (view.cpp Release: a Queue action)
    CHECK(link.sent.size() == 1);
    if (link.sent.size() != 1) return;
    CHECK(link.sent.front().kind == sync::ActionKind::Queue && link.sent.front().session == 41 &&
        link.sent.front().text == "Where shall we start?");

    auto question = std::make_shared<const sync::SessionEntry>(
        sync::SessionEntry{EntryKind::Person, "Where shall we start?", true});
    publish({question, std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::AI, "Right", false})});
    CHECK(h.hasText(h.window(), "Where shall we start?") && h.hasText(h.window(), "Right"));
    CHECK(h.active().transcript.size() == 1);
    publish({question, std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::AI, "Right here.", true})});
    CHECK(h.active().transcript.size() == 2 && h.hasText(h.window(), "Right here."));
    CHECK(!h.hasText(h.window(), "Right") && link.sent.size() == 1);

    // Its AI named at setup (or renamed later): the same tab, its transcript kept, labelled with the name.
    primaryName = "Rowan";
    publish({question, std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::AI, "Right here.", true})});
    CHECK(h.labels() == std::vector<std::string>({"Rowan"}));
    CHECK(h.active().transcript.size() == 2 && h.hasText(h.window(), "Right here."));
}

// The server as `nexus-server reply-image` answers (server/reply_image.h): an image for some paths, a refusal with its
// reason for others, bytes that are no image for one; each ask recorded, and answered when the test says.
struct ImageLink final : test::FakeLink {
    std::map<std::string, ImageFetch> answers;
    std::vector<ImageRef> asked;
    std::vector<ImageFetch> ready;
    void requestImage(sync::SessionId session, const std::string& path) override {
        asked.push_back({session, path});
        auto found = answers.find(path);
        ImageFetch fetch = found == answers.end() ? ImageFetch{{}, ImageAnswer::Refused, "no such answer"} : found->second;
        fetch.ref = {session, path};
        ready.push_back(std::move(fetch));
    }
    std::vector<ImageFetch> takeImages() override { return std::exchange(ready, {}); }
};

// The image nodes under `node`, at the last layout.
void imageNodes(const Harness& h, PrLayoutNode node, std::vector<PrLayoutNode>& out) {
    if (node == kPrLayoutNodeNone) return;
    if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Replaced &&
            prLayoutNodeContent(h.tree, node).kind == PrLayoutContentKind_Image)
        out.push_back(node);
    for (PrLayoutNode n = prLayoutNodeFirstChild(h.tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(h.tree, n))
        imageNodes(h, n, out);
}

// Glenn's rule (2026-12-02), step by step through the frame host and the link, with the shipped keys: "When I press
// enter, and messages are queued up in the bubble with the orange dashed outline. send them." ... "if the ai is busy,
// and hasn't read the stuff i have sent to it." ... "enter again, NUDGES IT". Enter holds the typed line (the orange
// dashed bubble); the empty Enter sends it, a queue action, and the server holds it, sent but unread: no interrupt,
// no nudge, and its bubble shows as sent (two looks only: "an extra state was invented for the bubble"). The
// next empty Enter is the interrupt: the take, with the nudge's sound and the scanner's flash, one sound (the merged
// prompt makes no send blip). Once the AI has it, the bubble shows sent, in every frame between. With nothing left
// unread, the empty Enter is feedback only ("If there is NOTHING to interrupt the AI for. play the fucking sound and
// thing and make it cosmetic. but doen't interrupt the AI"): the nudge's sound and flash, nothing sent. Plant: drop
// the nudge on the take (window.star), and this fails.
void sentWhileWorkingShowsQueuedThenTheSecondEnterNudges() {
    Harness h(std::vector<AIInfo>{});
    test::FakeLink link;
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    host.connect(&link, "test");
    std::vector<std::string> played;
    h.view.playChirp = [&](const Chirp& cue) {
        const auto& s = h.view.windowApp.surface;
        played.push_back(&cue == &s.nudgeChirp ? "nudge" : &cue == &s.sendChirp ? "send" :
            &cue == &s.holdChirp ? "hold" : "other");
    };
    std::vector<sync::EntryRef> entries;
    std::vector<std::string> queue;
    const auto publish = [&] {
        auto session = std::make_shared<sync::SessionView>();
        session->id = 7;
        session->info.aiName = "ada";
        session->activity = sync::Activity::Working;
        session->entries = entries;
        session->queue = queue;
        link.state.phase = sync::LinkPhase::Connected;
        link.state.sessions = sync::Sessions({session});
        link.state.sessions.setAIs({sync::ServerAI{"ada"}});
        link.changed = true;
        host.pollLink();
    };
    publish();
    h.frame();
    h.frame();
    CHECK(h.model.tab_count() == 1);
    if (h.model.tab_count() != 1) return;
    for (int i = 0; i < 60; ++i) h.frame();              // ada at work, the scanner sweeping
    const auto tab = h.active().id;
    CHECK(h.view.scannerOf(tab) != nullptr && h.view.scanners[h.view.scannerKey(tab)].nudged == -100);
    link.sent.clear();
    h.type("look at this");
    h.enter();                                            // held
    CHECK(h.active().held == "look at this");
    played.clear();
    h.enter();                                            // dashed + Enter: sent, waiting unread, no interrupt
    CHECK(h.active().held.empty() && h.active().draft.empty());
    CHECK(link.sent.size() == 1 && link.sent.back().kind == sync::ActionKind::Queue && link.sent.back().text == "look at this");
    // The send blip plays on the press itself, first, before any frame or server state (Glenn, 2026-12-02: "it should
    // immediately correspond (as with all sound effects) to the input event" / "play it *first*").
    CHECK((played == std::vector<std::string>{"send"}));
    CHECK(h.view.scanners[h.view.scannerKey(tab)].nudged == -100);           // no flash
    queue.push_back("look at this");                      // the server holds it, unread
    publish();
    h.frame();
    CHECK(h.hasText(h.window(), "look at this"));
    for (int i = 0; i < 30; ++i) h.frame();
    played.clear();
    h.enter();                                            // Enter again: the interrupt, with the nudge
    CHECK(link.sent.size() == 2 && link.sent.back().kind == sync::ActionKind::TakeQueue);
    CHECK((played == std::vector<std::string>{"nudge"}));
    CHECK(h.view.scanners[h.view.scannerKey(tab)].nudged > 1000);            // the flash
    // The AI takes it: the queue empties and the prompt is in the turn, in one state. The bubble shows sent, and its
    // arrival makes no send blip: the take's one sound was the nudge.
    queue.clear();
    entries.push_back(std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::Person, "look at this", true}));
    publish();
    for (int i = 0; i < 4; ++i) {
        h.frame();
        CHECK(h.hasText(h.window(), "look at this"));
    }
    CHECK((played == std::vector<std::string>{"nudge"}));
    for (int i = 0; i < 30; ++i) h.frame();
    played.clear();
    const double flashed = h.view.scanners[h.view.scannerKey(tab)].nudged;
    h.enter();                                            // nothing unread: feedback only
    CHECK((played == std::vector<std::string>{"nudge"}));
    CHECK(h.view.scanners[h.view.scannerKey(tab)].nudged > flashed);
    CHECK(link.sent.size() == 2);                         // nothing sent, nothing stopped
}

// Everything the person's input drives changes on the press, never after the server's round trip (Glenn, 2026-12-02:
// "everything driven by the user from input, must have immediate change (visuals, sounds...)"). One AI, ada, through
// the frame host and the link with the shipped keys, and a server whose state the test hands over when it chooses: no
// real time, no socket. `next` is the server's next action not yet applied (Sessions::nextAction): left alone, nothing
// the window sends has reached it.
struct PressWindow {
    Harness h{std::vector<AIInfo>{}};
    test::FakeLink link;
    FrameHost host;
    std::vector<std::string> played;
    std::vector<sync::EntryRef> entries;
    sync::Activity activity = sync::Activity::Idle;
    std::string goal;
    sync::SessionId session = 7;      // 0: the server holds no session of ada's yet
    std::uint64_t next = 1;
    std::size_t tab = 0;

    explicit PressWindow(sync::SessionId first = 7) : session(first) {
        host.model = &h.model;
        host.view = &h.view;
        host.connect(&link, "test");
        h.view.playChirp = [this](const Chirp& cue) {
            const auto& s = h.view.windowApp.surface;
            played.push_back(&cue == &s.nudgeChirp ? "nudge" : &cue == &s.sendChirp ? "send" :
                &cue == &s.holdChirp ? "hold" : &cue == &s.copyChirp ? "copy" : "other");
        };
        publish();
        h.frame();
        h.frame();
        CHECK(h.model.tab_count() == 1);
        if (h.model.tab_count() == 1) tab = h.active().id;
        applied();          // the window's own actions at the start (the ensure of ada's session), applied
        base = link.sent.size();
        played.clear();
    }
    std::size_t base = 0;   // the actions the window sent before the test's presses
    std::size_t sent() const { return link.sent.size() - base; }
    std::string sounds() const {
        std::string out;
        for (const auto& p : played) out += (out.empty() ? "" : " ") + p;
        return "[" + out + "]";
    }
    void publish() {
        std::vector<sync::SessionRef> sessions;
        if (session != 0) {
            auto s = std::make_shared<sync::SessionView>();
            s->id = session;
            s->info.aiName = "ada";
            s->info.goal = goal;
            s->activity = activity;
            s->entries = entries;
            sessions.push_back(s);
        }
        link.state.phase = sync::LinkPhase::Connected;
        link.state.sessions = sync::Sessions(sessions);
        link.state.sessions.setAIs({sync::ServerAI{"ada"}});
        link.state.sessions.setNextAction(next);
        link.changed = true;
        host.pollLink();
    }
    void applied() { next = link.sent.size() + 1; publish(); }      // every action sent so far reached the server
    void add(EntryKind kind, const std::string& text, bool answer = false) {
        entries.push_back(std::make_shared<const sync::SessionEntry>(sync::SessionEntry{kind, text, true, 0, 0, answer}));
    }
    CursorState cursor() const { return h.view.cursor(tab); }
    bool scannerBusy() { return h.view.scannerOf(tab) != nullptr && h.view.scannerOf(tab)->busy; }
};

// One full send must reach the busy turn before the server has echoed the bubble.
void commandEnterNudgesBeforeQueueEcho() {
    PressWindow w;
    auto& h = w.h;
    w.activity = sync::Activity::Working;
    w.publish();
    h.type("first");
    h.enter();
    h.enter();
    CHECK(w.sent() == 1 && w.link.sent.back().kind == sync::ActionKind::Queue);
    CHECK(h.active().held.empty() && h.active().queue.empty());
    w.played.clear();
    h.enter(style::kCommand);
    CHECK(w.sent() == 2 && w.link.sent.back().kind == sync::ActionKind::TakeQueue);
    CHECK(w.link.sent.back().session == w.session);
    CHECK((w.played == std::vector<std::string>{"nudge"}));
    h.type("also this");
    h.enter(style::kCommand);
    CHECK(w.sent() == 4);
    if (w.sent() == 4) {
        CHECK(w.link.sent[w.base + 2].kind == sync::ActionKind::Queue && w.link.sent[w.base + 2].text == "also this");
        CHECK(w.link.sent.back().kind == sync::ActionKind::TakeQueue);
    }
}

// "/goal <text>" is a send: the sent bubble and the send blip on the press, and the gold goal overlay with them, before
// any server state. The server taking it is silent and the overlay stays; a goal the server refuses goes. "/goal" alone
// and "/goal clear" are commands: no bubble, no blip. Plant: drop the goal from the blip's test in view.cpp promptKey, or
// pressedGoals_ from View::goal, and this fails.
void goalShowsOnThePress() {
    PressWindow w;
    auto& h = w.h;
    h.type("/goal ship the release");
    h.enter();
    CHECK((w.played == std::vector<std::string>{"send"}));
    CHECK(!w.link.sent.empty() && w.link.sent.back().kind == sync::ActionKind::Send &&
          w.link.sent.back().text == "/goal ship the release");
    CHECK(h.active().draft.empty());
    CHECK(h.view.goal(w.tab) == "ship the release");
    h.frame();
    CHECK(h.view.goalBox != kPrLayoutNodeNone);                     // the overlay, from the press
    CHECK(h.hasText(h.window(), "/goal ship the release"));         // the sent bubble, from the press
    CHECK(w.cursor() == CursorState::Busy);                         // and the AI at work
    // The server takes it: its goal, the prompt in the transcript, the AI at work. Silent, and the overlay stays.
    w.goal = "ship the release";
    w.activity = sync::Activity::Busy;
    w.add(EntryKind::Person, "ship the release");
    w.applied();
    h.frame();
    CHECK((w.played == std::vector<std::string>{"send"}));
    CHECK(h.view.goal(w.tab) == "ship the release" && h.view.goalBox != kPrLayoutNodeNone);
    // Another goal the server refuses (the refusal saying why, the AI left idle): it shows from the press, then goes,
    // and the server's goal shows again.
    w.activity = sync::Activity::Idle;
    w.applied();
    w.played.clear();
    h.type("/goal another");
    h.enter();
    CHECK((w.played == std::vector<std::string>{"send"}));
    CHECK(h.view.goal(w.tab) == "another");
    w.add(EntryKind::Notice, "No driver runs the AI ada.", true);
    w.applied();
    CHECK(h.view.goal(w.tab) == "ship the release");
    // A native goal: taken, the AI at work, and shown by the server only once its harness says so. The overlay holds
    // from the press through the wait, with no gap.
    w.goal.clear();
    w.applied();
    h.type("/goal native one");
    h.enter();
    w.activity = sync::Activity::Busy;
    w.add(EntryKind::Person, "/goal native one");
    w.applied();
    CHECK(h.view.goal(w.tab) == "native one");
    w.goal = "native one";
    w.applied();
    CHECK(h.view.goal(w.tab) == "native one");
    w.goal.clear();
    w.activity = sync::Activity::Idle;
    w.applied();
    CHECK(h.view.goal(w.tab).empty());
    // The commands: no bubble, no blip.
    for (const char* command : {"/goal", "/goal clear"}) {
        w.played.clear();
        const auto bubbles = h.view.outgoing.size();
        h.type(command);
        h.enter();
        CHECK(w.played.empty());
        CHECK(h.view.outgoing.size() == bubbles);
        w.applied();
    }
}

// A stop never shows grey ahead of the server (Glenn, 2026-11-30: "It's vitally important that I can trust the grey
// prompt literally means 'This AI is stopped and waiting for input'"; models/PressedLook.tla GreyFromServerIdle): the
// AI shows at work after Command-Escape and /stop until the server's state says it stopped. Plant: show the stop as
// idle from the press (PressedLook's "stop-grey" fault), and this fails.
void stopShowsNoGreyAheadOfTheServer() {
    PressWindow w;
    auto& h = w.h;
    w.activity = sync::Activity::Working;
    w.applied();
    for (int i = 0; i < 10; ++i) h.frame();
    CHECK(w.cursor() == CursorState::Working && w.scannerBusy());
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape, style::kCommand);
    CHECK(!w.link.sent.empty() && w.link.sent.back().kind == sync::ActionKind::Stop);
    h.frame();
    CHECK(w.cursor() == CursorState::Working && w.scannerBusy());
    w.activity = sync::Activity::Busy;                      // applied: the turn stopping
    w.applied();
    CHECK(w.cursor() == CursorState::Busy);
    w.activity = sync::Activity::Idle;                      // the server says it stopped: grey, from the server
    w.applied();
    CHECK(w.cursor() == CursorState::Idle);
    w.activity = sync::Activity::Working;
    w.applied();
    h.type("/stop");
    h.enter();
    CHECK(w.link.sent.back().kind == sync::ActionKind::Stop && w.cursor() == CursorState::Working);
}

// A copy sounds once, on the press, whichever path copied: a selection in the transcript (Command-C) and the last
// reply (Command-Shift-C). View::copy writes the clipboard only (main.cpp played the sound there too: twice a copy).
// Plant: drop the copy's sound from FrameHost::event, or add it back to View::copy, and this fails.
void copySoundsOncePerPress() {
    Harness h;
    h.model.append(0, Entry{EntryKind::AI, "Copy this reply."});
    h.frame();
    h.frame();
    std::string copied;
    std::vector<std::string> played;
    FrameHost host;
    host.view = &h.view;
    host.model = &h.model;
    h.view.copy = [&](const std::string& s) { copied = s; return true; };
    h.view.playChirp = [&](const Chirp& cue) {
        played.push_back(&cue == &h.view.windowApp.surface.copyChirp ? "copy" : "other");
    };
    const auto leaf = h.findText(h.window(), "Copy this reply.");
    CHECK(leaf);
    if (!leaf) return;
    const auto r = h.bounds(leaf);
    CHECK(host.event(pointerEvent(PrAppEventKind_PointerDown, {r.left + 0.1f, (r.top + r.bottom) / 2})));
    CHECK(host.event(pointerEvent(PrAppEventKind_PointerMove, {r.right - 0.1f, (r.top + r.bottom) / 2})));
    CHECK(host.event(pointerEvent(PrAppEventKind_PointerUp, {r.right - 0.1f, (r.top + r.bottom) / 2})));
    h.frame();
    CHECK(host.event(keyEvent(PrAppEventKind_KeyDown, 'C', PrAppKeyCode_KeyC, style::kCommand)));
    CHECK(copied == "Copy this reply.");
    if (played.size() != 1) for (const auto& p : played) std::fprintf(stderr, "  Command-C played %s\n", p.c_str());
    CHECK((played == std::vector<std::string>{"copy"}));
    h.frame();
    played.clear();
    copied.clear();
    h.key(PrAppKey('C'), PrAppKeyCode_KeyC, PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift));
    CHECK(copied == "Copy this reply.");
    if (played.size() != 1) for (const auto& p : played) std::fprintf(stderr, "  Command-Shift-C played %s\n", p.c_str());
    CHECK((played == std::vector<std::string>{"copy"}));
}

// A send this window refuses (no session of the AI's yet: the prompt is kept) makes no send blip: the refusal is local
// and instant, so it is decided before the sound. A send that goes blips once. Plant: chirp before sendRefused in
// view.cpp promptKey, and this fails.
void refusedSendMakesNoBlip() {
    PressWindow w(0);
    auto& h = w.h;
    h.type("hello");
    h.enter();                                              // held
    CHECK((w.played == std::vector<std::string>{"hold"}));
    w.played.clear();
    h.enter();                                              // the held bubble's send: refused here
    if (!w.played.empty()) std::fprintf(stderr, "  refused send played %s\n", w.sounds().c_str());
    CHECK(w.played.empty());
    CHECK(w.sent() == 0);
    h.type("/goal refused too");
    h.enter();
    CHECK(w.played.empty());
    CHECK(w.sent() == 0);
    h.model.set_draft(h.model.active(), "");
    // The session arrives: the same held bubble now goes, with its blip.
    w.session = 7;
    w.publish();
    w.played.clear();
    CHECK(!h.active().held.empty());
    h.enter();
    CHECK((w.played == std::vector<std::string>{"send"}));
    CHECK(w.sent() == 1 && w.link.sent.back().kind == sync::ActionKind::Queue);
}

// The AI's working look starts on the press of a send, not on the server's echo: the working cursor and the scanner
// from the press, through the server's state that has not yet applied it, into the server's own. A send this window
// refuses starts nothing; one the server applied with the AI still idle (refused there) shows idle. Plant: drop the
// outgoing bubble's test from FrameHost::cursorShown, and this fails.
void busyStartsOnThePress() {
    PressWindow w;
    auto& h = w.h;
    for (int i = 0; i < 5; ++i) h.frame();
    CHECK(w.cursor() == CursorState::Idle && !w.scannerBusy());
    h.type("start working");
    h.enter();                                              // held: nothing sent, nothing starts
    CHECK(w.cursor() == CursorState::Idle);
    h.enter();                                              // sent
    CHECK(w.sent() == 1);
    CHECK(w.cursor() == CursorState::Busy);
    h.frame();
    CHECK(w.scannerBusy());
    // Another full send before the first server echo must let the server decide
    // whether its turn is already open.
    w.played.clear();
    h.type("more");
    h.enter();
    h.enter(style::kCommand);
    CHECK(w.sent() == 3 && w.link.sent.back().kind == sync::ActionKind::TakeQueue);
    CHECK(w.link.sent[w.base + 1].kind == sync::ActionKind::Queue);
    CHECK((w.played == std::vector<std::string>{"hold", "nudge"}));
    w.publish();                                            // a state from before the server applied it
    CHECK(w.cursor() == CursorState::Busy);
    h.frame();
    CHECK(w.scannerBusy());
    w.activity = sync::Activity::Busy;                      // applied: the server's own
    w.add(EntryKind::Person, "start working");
    w.applied();
    CHECK(w.cursor() == CursorState::Busy);
    w.activity = sync::Activity::Idle;                      // the turn ends
    w.applied();
    CHECK(w.cursor() == CursorState::Idle);
    // Applied and left idle (the server refused it): idle.
    h.type("refused there");
    h.enter();
    h.enter();
    CHECK(w.cursor() == CursorState::Busy);
    w.add(EntryKind::Notice, "Not sent.", true);
    w.applied();
    CHECK(w.cursor() == CursorState::Idle);
    // Refused here (no session of ada's yet): nothing starts, nothing is sent.
    PressWindow none(0);
    none.h.type("no session");
    none.h.enter();
    none.h.enter();
    CHECK(none.sent() == 0 && none.h.view.outgoing.empty());
    CHECK(none.cursor() != CursorState::Busy);
}

// An image an AI's reply names by its path shows in the transcript as the server sent it (docs/policy.md "Images in
// replies"), through the frame host and the link, never read from this machine's disk; an image the server refuses,
// or bytes that are no image, show the reason in its place; a person's own path stays words, and nothing is asked.
void replyImagesShowThroughTheServer() {
    Harness h(std::vector<AIInfo>{});
    ImageLink link;
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    host.connect(&link, "test");
    link.ais({});
    host.pollLink();
    // A real 64 x 32 PNG, encoded as the window encodes a pasted image (main.cpp).
    std::vector<uint8_t> pixels(64 * 32 * 4, 0x80);
    std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> codecs(prCompressCodecSetCreateDefault(),
        prCompressCodecSetDestroy);
    const PrPixelView view{pixels.data(), 64 * 4, {64, 32}};
    std::string png(prPngEncode(view, 0, codecs.get(), nullptr, 0), '\0');
    prPngEncode(view, 0, codecs.get(), reinterpret_cast<uint8_t*>(png.data()), png.size());
    link.answers["/ai/alex/v3.png"] = {{}, ImageAnswer::Bytes, png};
    link.answers["/ai/alex/fake.png"] = {{}, ImageAnswer::Bytes, "#!/bin/sh\necho not a picture\n"};
    link.answers["/Users/alex/.ssh/id.png"] = {{}, ImageAnswer::Refused,
        "/Users/alex/.ssh/id.png is outside the AI's working directory (/ai/alex), where reply images come from"};
    auto session = std::make_shared<sync::SessionView>();
    session->id = 41;
    session->info.aiName = kPrimaryChat;
    session->info.harness = "claude";
    session->entries = {
        std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::Person, "See ![mine](/ai/alex/v3.png)", true}),
        std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::AI,
            "The estimate:\n\n![v3 estimate](/ai/alex/v3.png)\n\n![broken](/ai/alex/fake.png)\n\n"
            "![key](/Users/alex/.ssh/id.png)\n\nDone.", true})};
    sync::Sessions state({session});
    state.setAIs({});
    host.showState(state, false);
    h.frame();
    h.frame();
    CHECK(h.hasText(h.window(), "[Image v3 estimate (/ai/alex/v3.png): asking the server for it.]"));
    CHECK(h.hasText(h.window(), "mine (/ai/alex/v3.png)"));
    // Two asks at once, then the third once one has ended.
    host.stepImages();
    CHECK(link.asked.size() == 2);
    host.stepImages();
    host.stepImages();
    h.frame();
    h.frame();
    CHECK(link.asked.size() == 3);
    for (const auto& ref : link.asked) CHECK(ref.session == 41);
    CHECK(h.hasText(h.window(), "[Image not shown: broken (/ai/alex/fake.png): what came is no image: its bytes are not "
        "a PNG, JPEG, GIF or WebP image (whatever its name says).]"));
    CHECK(h.hasText(h.window(), "[Image not shown: key (/Users/alex/.ssh/id.png): /Users/alex/.ssh/id.png is outside "
        "the AI's working directory (/ai/alex), where reply images come from.]"));
    CHECK(!h.hasText(h.window(), "[Image v3 estimate (/ai/alex/v3.png): asking the server for it.]"));
    CHECK(h.hasText(h.window(), "Done."));
    std::vector<PrLayoutNode> images;
    imageNodes(h, h.window(), images);
    CHECK(images.size() == 1);
    if (images.size() == 1) {
        const PrRect b = h.bounds(images.front());
        CHECK(near(b.right - b.left, 64) && near(b.bottom - b.top, 32));
    }
    // Drawn again, nothing is asked again.
    host.stepImages();
    h.frame();
    CHECK(link.asked.size() == 3);

    // Chat reopened from store with staged generated poster ahead of follow-up text: inline image renders again.
    {
        Harness h2(std::vector<AIInfo>{});
        ImageLink link2;
        FrameHost host2;
        host2.model = &h2.model;
        host2.view = &h2.view;
        host2.connect(&link2, "test");
        link2.ais({});
        host2.pollLink();
        const std::string poster = "/ai/alex/incoming/generated/exec-9fccb86c-e28c-40ff-beee-cb56d32e5f83.png";
        link2.answers[poster] = {{}, ImageAnswer::Bytes, png};
        auto reopened = std::make_shared<sync::SessionView>();
        reopened->id = 42;
        reopened->info.aiName = kPrimaryChat;
        reopened->info.harness = "codex";
        reopened->entries = {
            std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::Person, "draw a poster", true}),
            std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::AI, "![a poster](" + poster + ")", true}),
            std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::AI, "Here is your poster.", true})};
        sync::Sessions reopenedState({reopened});
        reopenedState.setAIs({});
        host2.showState(reopenedState, false);
        h2.frame();
        h2.frame();
        host2.stepImages();
        host2.stepImages();
        h2.frame();
        h2.frame();
        CHECK(h2.hasText(h2.window(), "Here is your poster."));
        CHECK(!h2.hasText(h2.window(), "[Image not shown:"));
        std::vector<PrLayoutNode> reopenedImages;
        imageNodes(h2, h2.window(), reopenedImages);
        CHECK(reopenedImages.size() == 1);
    }
}

// A long URL or token with no break opportunity wraps inside the column, the bubble and the prompt.
void longUnbrokenTextWraps() {
    Harness h;
    const std::string token = "https://example.com/" + std::string(580, 'x');
    h.model.append(0, Entry{EntryKind::AI, token});
    h.model.append(0, Entry{EntryKind::Person, token});
    h.model.set_draft(0, token);
    h.frame();
    h.frame();
    PrRect column = h.bounds(prLayoutNodeFirstChild(h.tree, h.view.transcript));
    std::vector<PrLayoutNode> e = h.entries();
    CHECK(e.size() == 2);
    for (PrLayoutNode entry : e)
        CHECK(within(h, entry, column));
    CHECK(within(h, h.view.prompt, h.bounds(h.view.promptBox)));
    // It wrapped rather than shrank: each is several lines tall.
    CHECK(e.size() == 2 && h.height(e[0]) > 3 * style::kLinePitch);
    CHECK(e.size() == 2 && h.height(e[1]) > 3 * style::kLinePitch);
}

// Hide mode (docs/policy.md, "Hide mode"; Glenn, 2026-11-30: "implement a mode where I can toggle hide for all non-AI
// responses", "Hide all the AI notes from other AIs", then "OK so hide mode does not apply to informational
// responses", "It's meant to hide AI to AI talk and chatter" and "and AI command line stuffs"): with the shipped
// classification (policy/rules/config.json transcript_style.hide_mode), one case per category. Off, every entry stays.
// Plant: "notice" back in the shipped hide_mode kinds, or hideModeHides ignoring its kinds, and this goes red.
void hideModeKeepsOnlyProseKinds() {
    Harness h;
    const TranscriptStyle& shipped = h.look.transcriptStyle;
    const auto keeps = [&](EntryKind kind, const char* text, bool hide, bool answer = false) {
        Entry e{kind, text};
        e.answer = answer;
        return hideModeKeeps(shipped, e, hide);
    };
    for (const bool hide : {false, true}) {
        // The conversation itself.
        CHECK(keeps(EntryKind::AI, "The bench is up.", hide));
        CHECK(keeps(EntryKind::Person, "Can you check the bench?", hide));
        // AI-to-AI talk, hidden: a message between AIs, and sub-agent traffic.
        CHECK(keeps(EntryKind::Bus, "sage\nCard 12 is yours: fix the flaky ring test.", hide) == !hide);
        CHECK(keeps(EntryKind::Tool, "Agent: check the bench", hide) == !hide);
        CHECK(keeps(EntryKind::Tool, "SendMessage: sage", hide) == !hide);
        // The AI's command-line activity, hidden: a command it runs, its output, another tool call.
        CHECK(keeps(EntryKind::Tool, "Bash: ssh -o ConnectTimeout=10 hetzner1 uptime", hide) == !hide);
        CHECK(keeps(EntryKind::Tool, "Bash: uptime\n 10:01  up 3 days, load averages: 0.40", hide) == !hide);
        CHECK(keeps(EntryKind::Tool, "Read: /srv/bench/status.txt", hide) == !hide);
        // Informational, aimed at the person, shown: an answer, a refusal, an error, sign-in, an account switch, a
        // model fallback.
        CHECK(keeps(EntryKind::Notice, "**Session info**\n\n- **AI:** ada", hide, true));
        CHECK(keeps(EntryKind::Notice, "Unknown model ` gpt `. The choices: ` opus `.", hide, true));
        CHECK(keeps(EntryKind::Notice, "Ada's driver reports: the harness exited.", hide));
        CHECK(keeps(EntryKind::Notice, "Sign in to ada@example.test in nexus before sending a prompt.", hide));
        CHECK(keeps(EntryKind::Notice, "Switched to ada@example.test (work)", hide));
        CHECK(keeps(EntryKind::Notice, "Switched to model claude-sonnet-5", hide));
    }
    // Chatter is the policy's to name: a notice the profile's hide_mode.notice_fragments names is hidden in hide mode,
    // shown with it off; an answer is never hidden; a profile may hide every notice with the kind "notice".
    TranscriptStyle style = shipped;
    style.hideModeNoticeFragments = {"background command finished"};
    Entry chatter{EntryKind::Notice, "1 background command finished."};
    CHECK(!hideModeKeeps(style, chatter, true) && hideModeKeeps(style, chatter, false));
    CHECK(hideModeKeeps(style, Entry{EntryKind::Notice, "Ada's driver reports: the harness exited."}, true));
    chatter.answer = true;
    CHECK(hideModeKeeps(style, chatter, true));
    style.hideModeKinds.push_back(EntryKind::Notice);
    CHECK(!hideModeKeeps(style, Entry{EntryKind::Notice, "Ada's driver reports: the harness exited."}, true));
}

// transcript_style.hide_mode is read from the profile: its kinds and notice fragments, and a malformed one is refused
// with the reason ("ai" and "person" are no kinds it takes: the conversation is never hidden).
void hideModeClassificationIsPolicy() {
    const auto read = [](const char* json, TranscriptStyle& style, std::string& why) {
        return readTranscriptStyleJson(json, style, why);
    };
    TranscriptStyle style;
    std::string why;
    CHECK(read(R"({"hide_mode": {"kinds": ["bus"], "notice_fragments": ["finished."]}})", style, why));
    CHECK(style.hideModeKinds == std::vector<EntryKind>{EntryKind::Bus});
    CHECK(style.hideModeNoticeFragments == std::vector<std::string>{"finished."});
    CHECK(!style.hideModeFoldsPeerTalk);
    CHECK(read(R"({"hide_mode": {"peer_talk": "fold"}})", style, why) && style.hideModeFoldsPeerTalk);
    CHECK(read(R"({"hide_mode": {"peer_talk": "show"}})", style, why) && !style.hideModeFoldsPeerTalk);
    style = TranscriptStyle{};
    CHECK(read(R"({})", style, why) && style.hideModeKinds == (std::vector<EntryKind>{EntryKind::Tool, EntryKind::Bus}) &&
          !style.hideModeFoldsPeerTalk);
    for (const char* bad : {R"({"hide_mode": {"kinds": ["ai"]}})", R"({"hide_mode": {"kinds": ["person"]}})",
                            R"({"hide_mode": {"notice_fragments": [""]}})", R"({"hide_mode": {"chatter": []}})",
                            R"({"hide_mode": {"peer_talk": "hide"}})",
                            R"({"hide_mode": []})"}) {
        why.clear();
        CHECK(!read(bad, style, why) && why.find("hide_mode") != std::string::npos);
    }
}

// The compaction bubble (Glenn, 2026-12-01: "Can we have compacting as a green bubble?", "bold white text", "a new
// color -- not used yet."; docs/compaction.md): while the AI's harness compacts its context, one bubble at the foot of
// its transcript, light blue with bold white words, "Compacting…"; when it ends, the same bubble, where it stood, reads
// "Compacted" (the compaction's entry). In hide mode as with it off; one bubble however many frames. Plant: the foot
// bubble left out of the view, hideModeKeeps without its compaction exception, or the words not swapped, and this fails.
void compactionBubble() {
    const auto count = [](Harness& h, const std::string& text) {
        int n = 0;
        std::vector<PrLayoutNode> stack{h.window()};
        while (!stack.empty()) {
            const PrLayoutNode node = stack.back();
            stack.pop_back();
            if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) {
                const PrStringView t = prLayoutNodeText(h.tree, node);
                n += t.data && std::string_view(t.data, t.size) == text;
            }
            for (PrLayoutNode c = prLayoutNodeFirstChild(h.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
                stack.push_back(c);
        }
        return n;
    };
    for (const bool hide : {true, false}) {
        Harness h;
        hideModeTranscript(h.model, 0);
        h.view.hideMode = hide;
        bool compacting = false;
        const std::size_t id = h.model.tab(0).id;
        h.view.compacting = [&](std::size_t tab) { return compacting && tab == id; };
        const auto frames = [&] { for (int i = 0; i < 3; ++i) h.frame(); };
        frames();
        CHECK(count(h, "Compacting…") == 0 && count(h, "Compacted") == 0);
        compacting = true;
        frames();
        CHECK(count(h, "Compacting…") == 1 && count(h, "Compacted") == 0);
        const auto running = h.findText(h.window(), "Compacting…");
        const PrRect at = h.bounds(running);
        // Bold white on the switch bubble's light blue, #1479b0 (Glenn, 2026-12-04).
        checkTextPaint(h, "Compacting…", 0xffffff, 0x1479b0);
        CHECK(prTextFontStyle(prLayoutFontStyleRecord(h.tree, prLayoutStyleRecord(h.tree,
            prLayoutNodeStyle(h.tree, prLayoutNodeParent(h.tree, running))).groups[PrLayoutGroup_Font]).font).weight >= 600);
        CHECK(h.look.transcriptStyle.compaction.fill == 0x1479b0 && h.look.transcriptStyle.compaction.outline == 0x5cb4ef);
        // It ends: the server's entry, and the bubble reads "Compacted" in the same place.
        Entry done{EntryKind::Notice, "Context compacted."};
        done.compaction = true;
        h.model.append(0, done);
        compacting = false;
        frames();
        CHECK(count(h, "Compacting…") == 0 && count(h, "Compacted") == 1);
        CHECK(!h.hasText(h.window(), "Context compacted."));
        const PrRect after = h.bounds(h.findText(h.window(), "Compacted"));
        CHECK(near(after.left, at.left) && near(after.top, at.top));
        checkTextPaint(h, "Compacted", 0xffffff, 0x1479b0);
        // The person and the AI go on: the compaction stays in the history, as one bubble.
        h.model.append(0, Entry{EntryKind::Person, "go on"});
        h.model.append(0, Entry{EntryKind::AI, "Going on."});
        frames();
        CHECK(count(h, "Compacted") == 1 && count(h, "Compacting…") == 0);
        // Nexus's own /compact answer: the same light blue bubble.
        Entry own{EntryKind::Notice, "Context compacted for the next turn."};
        own.answer = true;
        own.compaction = true;
        h.model.append(0, Entry{EntryKind::Person, "/compact"});
        h.model.append(0, own);
        frames();
        CHECK(count(h, "Compacted") == 2 && !h.hasText(h.window(), "Context compacted for the next turn."));
        // A profile that hides every notice in hide mode (hide_mode kinds "notice") still shows a compaction: it is
        // aimed at the person. The view hides an entry by hideModeKeeps alone (hiddenEntry).
        TranscriptStyle notices;
        notices.hideModeKinds = {EntryKind::Notice};
        CHECK(hideModeKeeps(notices, own, true) && hideModeKeeps(notices, done, true));
        CHECK(!hideModeKeeps(notices, Entry{EntryKind::Notice, "Context compacted."}, true));
    }
}

// Compactions in a row with nothing shown between them are one bubble (as account switches are, switchRunIsOneBubble):
// a second compaction that starts right after the first shows that one bubble as "Compacting…" again, and its end
// "Compacted"; never two bubbles stacked. Plant: drop the compaction run in itemsOf, or draw the foot bubble beside a
// compaction that is the last item, and two show.
void compactionRunIsOneBubble() {
    for (const bool hide : {true, false}) {
        Harness h;
        h.view.hideMode = hide;
        bool compacting = false;
        h.view.compacting = [&](std::size_t) { return compacting; };
        const auto frames = [&] { for (int i = 0; i < 3; ++i) h.frame(); };
        Entry done{EntryKind::Notice, "Context compacted."};
        done.compaction = true;
        h.model.append(0, Entry{EntryKind::Person, "hello"});
        h.model.append(0, Entry{EntryKind::AI, "Working on it."});
        compacting = true;
        frames();
        CHECK(h.hasText(h.window(), "Compacting…") && !h.hasText(h.window(), "Compacted"));
        h.model.append(0, done);
        compacting = false;
        frames();
        const PrRect first = h.bounds(h.findText(h.window(), "Compacted"));
        compacting = true;      // the second, at once
        frames();
        CHECK(h.hasText(h.window(), "Compacting…") && !h.hasText(h.window(), "Compacted"));
        CHECK(near(h.bounds(h.findText(h.window(), "Compacting…")).top, first.top));
        h.model.append(0, done);
        compacting = false;
        frames();
        CHECK(h.hasText(h.window(), "Compacted") && !h.hasText(h.window(), "Compacting…"));
        CHECK(near(h.bounds(h.findText(h.window(), "Compacted")).top, first.top));
        CHECK(h.hasText(h.window(), "Working on it."));
    }
}

// The knight rider bar's row is reserved (Glenn, 2026-12-05, with a screenshot of "Compacting…" under the lamps:
// "Please don't put compacting underneath your knight rider bar. It should be above it. Nothing should go under or over
// it, for AI text, bubbles or notifications..."): with the person's message last and the AI working, the strip shares
// its line with the person's bubbles on the right; a notice drawn after the transcript ("Compacting…", out of credits,
// sign-in feedback, a problem) stands above the strip, and no text or bubble in the column meets the lamps' row. With
// no notice the person's message still shares the strip's line. Plant: lastIsPerson that ignores what was drawn after
// the transcript (as it did for "Compacting…"), and the notice lies under the lamps.
void nothingDrawsUnderTheScanner() {
    enum class Notice { None, Compacting, Credits, SignIn, Problem };
    const Notice notices[] = {Notice::None, Notice::Compacting, Notice::Credits, Notice::SignIn, Notice::Problem};
    for (int scenario = 0; scenario < 10; ++scenario) {
        const Notice notice = notices[scenario / 2];
        const bool held = scenario % 2 != 0;
        Harness h;
        h.model.append(0, Entry{EntryKind::AI, "Working on it."});
        h.model.append(0, Entry{EntryKind::Person, "Please compact."});
        h.view.cursor = [](std::size_t) { return CursorState::Busy; };
        h.view.compacting = [&](std::size_t) { return notice == Notice::Compacting; };
        h.view.outOfCredits = [&](std::size_t) {
            return notice == Notice::Credits ? std::optional<CreditsShown>{CreditsShown{0, "ada@example.com"}} : std::nullopt;
        };
        h.view.signInFeedback = [&](std::size_t) { return notice == Notice::SignIn ? std::string_view("Signing in…") : std::string_view(); };
        if (notice == Notice::Problem) h.view.problem = "The prompt could not be sent.";
        if (held) {
            h.model.set_draft(0, "Waiting in the queue.");
            h.model.hold_draft(0);
        }
        for (int i = 0; i < 3; ++i) h.frame();
        // A shared strip is declared before the held bubble; an in-flow strip is the last child.
        const PrLayoutNode last = prLayoutNodeLastChild(h.tree, h.view.conversation);
        PrLayoutNode strip = last;
        if (held && notice == Notice::None) {
            for (auto n = prLayoutNodeFirstChild(h.tree, h.view.conversation); n != kPrLayoutNodeNone;
                 n = prLayoutNodeNextSibling(h.tree, n)) {
                if (prLayoutNodeNextSibling(h.tree, n) == last) { strip = n; break; }
            }
        }
        CHECK(strip != kPrLayoutNodeNone && prLayoutNodeFirstChild(h.tree, strip) != kPrLayoutNodeNone);
        if (strip == kPrLayoutNodeNone) continue;
        PrRect bar{1e9f, 1e9f, -1e9f, -1e9f};
        for (auto n = prLayoutNodeFirstChild(h.tree, strip); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(h.tree, n)) {
            const PrRect b = h.bounds(n);
            bar = {std::min(bar.left, b.left), std::min(bar.top, b.top), std::max(bar.right, b.right), std::max(bar.bottom, b.bottom)};
        }
        CHECK(bar.right > bar.left && bar.bottom > bar.top);
        // Every text in the column outside the strip, and the box it is set in, clear of the lamps.
        const auto meets = [&](const PrRect& r) {
            return r.right - r.left > 0.5f && r.bottom - r.top > 0.5f &&
                r.left < bar.right && r.right > bar.left && r.top < bar.bottom && r.bottom > bar.top;
        };
        int texts = 0;
        std::vector<PrLayoutNode> stack;
        for (auto n = prLayoutNodeFirstChild(h.tree, h.view.conversation); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(h.tree, n))
            if (n != strip) stack.push_back(n);
        while (!stack.empty()) {
            const PrLayoutNode node = stack.back();
            stack.pop_back();
            if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) {
                ++texts;
                const PrStringView t = prLayoutNodeText(h.tree, node);
                for (PrLayoutNode box : {node, prLayoutNodeParent(h.tree, node)}) {
                    if (!meets(h.bounds(box))) continue;
                    std::fprintf(stderr, "nothingDrawsUnderTheScanner (notice %d): \"%.*s\" meets the bar\n",
                        int(notice), int(t.size), t.data ? t.data : "");
                    CHECK(false);
                    break;
                }
            }
            for (auto c = prLayoutNodeFirstChild(h.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
                stack.push_back(c);
        }
        CHECK(texts >= 2);
        const PrRect person = h.bounds(h.findText(h.window(), "Please compact."));
        if (notice == Notice::None && !held) {
            // Beside it, on the person's message's line.
            CHECK(person.top < bar.bottom && person.bottom > bar.top);
        } else if (notice != Notice::None) {
            // Under the notice, which stands above it.
            CHECK(person.bottom <= bar.top + 0.5f);
            const char* words = notice == Notice::Compacting ? "Compacting…" : notice == Notice::Credits ? "Out of credits" :
                notice == Notice::SignIn ? "Signing in…" : "The prompt could not be sent.";
            const PrLayoutNode shown = h.findText(h.window(), words);
            CHECK(shown);
            // Its whole row in the column, the bubble and all, above the lamps.
            PrLayoutNode row = shown;
            while (row != kPrLayoutNodeNone && prLayoutNodeParent(h.tree, row) != h.view.conversation)
                row = prLayoutNodeParent(h.tree, row);
            CHECK(row != kPrLayoutNodeNone);
            if (row != kPrLayoutNodeNone) CHECK(h.bounds(row).bottom <= bar.top + 0.5f);
            if (held) {
                const PrLayoutNode queued = h.findText(h.window(), "Waiting in the queue.");
                CHECK(queued != kPrLayoutNodeNone);
                if (queued != kPrLayoutNodeNone) CHECK(h.bounds(queued).bottom <= bar.top + 0.5f);
            }
        }
    }
}

// transcript_style.compaction is read from the profile: its colours (oklch or #rrggbb) and its two lines of words; a
// field left out keeps the default, and a malformed one is refused with the reason.
void compactionStyleIsPolicy() {
    TranscriptStyle style;
    std::string why;
    CHECK(readTranscriptStyleJson(R"({"compaction": {"fill": "#102030", "running": "Squeezing…"}})", style, why));
    CHECK(style.compaction.fill == 0x102030 && style.compaction.outline == 0x5cb4ef);
    CHECK(style.compaction.running == "Squeezing…" && style.compaction.done == "Compacted");
    CHECK(readTranscriptStyleJson(R"j({"compaction": {"outline": "oklch(0.72 0.15 150)"}})j", style, why));
    CHECK(style.compaction.outline == 0x53be70);
    CHECK(readTranscriptStyleJson(R"j({"compaction": {"ink": "oklch(1 0 0)"}})j", style, why) && style.compaction.ink == 0xffffff);
    CHECK(readTranscriptStyleJson(R"({"compaction": {"ink": "#eeeeee"}})", style, why) && style.compaction.ink == 0xeeeeee);
    for (const char* bad : {R"({"compaction": []})", R"({"compaction": {"fill": "green"}})",
                            R"({"compaction": {"done": ""}})", R"({"compaction": {"running": "a\nb"}})",
                            R"({"compaction": {"done": 1}})", R"({"compaction": {"colour": "#000000"}})"}) {
        why.clear();
        CHECK(!readTranscriptStyleJson(bad, style, why) && why.find("compaction") != std::string::npos);
    }
}
// The cause of "/info didn't work" (Glenn, 2026-11-30: "while i was stuck in out of credits, /info didn't work"): the
// server answers /info, /usage, /model, /effort, /goal and a setting's change as a notice, and hide mode, on by default,
// hid every notice, so the answer never showed and the command looked dead. An answer to the person's own command is no
// note from another AI: the server marks it (Entry::answer, Hub::applyMessage), and hide mode shows it, even under a
// profile that hides every other notice (hide_mode kinds "notice"). Plant: hideModeHides ignoring `answer`
// (window_app.h), and the answer goes missing in hide mode.
void commandAnswersShowInHideMode() {
    TranscriptStyle notices;
    notices.hideModeKinds = {EntryKind::Notice};
    Entry answer{EntryKind::Notice, "**Session info**"};
    answer.answer = true;
    CHECK(hideModeKeeps(notices, answer, true));
    CHECK(!hideModeKeeps(notices, Entry{EntryKind::Notice, "**Session info**"}, true));
    // Busy too (Glenn, 2026-11-30: "Rowan was busy. Typing "/info" did nothing."): the answer shows mid-turn.
    for (const bool hide : {true, false})
    for (const CursorState state : {CursorState::Idle, CursorState::Busy}) {
        Harness h;
        h.view.hideMode = hide;
        h.view.cursor = [state](std::size_t) { return state; };
        h.model.append(0, Entry{EntryKind::AI, "The bench is up."});
        h.model.append(0, Entry{EntryKind::Bus, "scout\nThe agent you started finished."});
        Entry info{EntryKind::Notice, "**Session info**\n\n- **AI:** ada"};
        info.answer = true;
        h.model.append(0, info);
        for (int i = 0; i < 3; ++i) h.frame();
        CHECK(h.hasText(h.window(), "Session info"));
        CHECK(h.hasText(h.window(), "The agent you started finished.") == !hide);
    }
}

// A transcript of the kinds hide mode hides between the AI's prose and the person's messages: a command, a tool line,
// a sub-agent's report and a card from another AI (AI-to-AI talk and the AI's command-line activity).
void hideModeTranscript(Model& model, std::size_t tab) {
    model.append(tab, Entry{EntryKind::Person, "Can you check the bench is up?"});
    model.append(tab, Entry{EntryKind::AI, "Let me look at the bench."});
    model.append(tab, Entry{EntryKind::Tool, "Bash: ssh -o ConnectTimeout=10 hetzner1 uptime"});
    model.append(tab, Entry{EntryKind::Tool, "Read: /srv/bench/status.txt"});
    model.append(tab, Entry{EntryKind::Bus, "scout\nThe agent you started finished."});
    model.append(tab, Entry{EntryKind::Bus, "sage\nCard 12 is yours: fix the flaky ring test."});
    model.append(tab, Entry{EntryKind::AI, "The bench is up, with a load of 0.4."});
    model.append(tab, Entry{EntryKind::Person, "Thanks."});
}

// Out of credits (Glenn, 2026-11-30: "It is important to show a dark red bubble "Out of credits" with bold white text
// when an AI is out of credits.", "This is a regular output bubble, align left.", "but you can outline it thin with a
// nice red outline if you want.", and of the reset line "This part should not be bold."; credits_bubble.h): one bubble
// under the transcript, in hide mode as with it off, white on dark red, its text on the AI's left edge where a notice's
// text stands; the reset line regular under it only when the harness gave one; never two however many frames or
// states; gone when the credits are back. No cursor while out: the bubble is the one status.
void outOfCreditsBubbleShowsInHideMode() {
    Harness h;
    hideModeTranscript(h.model, 0);
    h.model.append(0, Entry{EntryKind::Notice, "Usage limit reached."});   // where a notice's text starts
    std::optional<CreditsShown> credits;
    h.view.outOfCredits = [&](std::size_t id) { return id == h.model.tab(0).id ? credits : std::nullopt; };
    CursorState state = CursorState::Idle;
    h.view.cursor = [&](std::size_t) { return state; };
    const auto count = [&](const std::string& text) {
        std::function<int(PrLayoutNode)> walk = [&](PrLayoutNode node) {
            if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) {
                const PrStringView t = prLayoutNodeText(h.tree, node);
                return t.data && std::string_view(t.data, t.size) == text ? 1 : 0;
            }
            int n = 0;
            for (PrLayoutNode c = prLayoutNodeFirstChild(h.tree, node); c != kPrLayoutNodeNone;
                 c = prLayoutNodeNextSibling(h.tree, c)) n += walk(c);
            return n;
        };
        return walk(h.window());
    };
    h.frame();
    const PrRect notice = h.bounds(h.findText(h.window(), "Usage limit reached."));
    CHECK(count("Out of credits") == 0);
    const std::uint64_t at = 1796090400;
    const std::string resets = resetsAtLine(at, UiText{}.credits_resets_at, UiClockNames{});
    // Three lines (Glenn, 2026-11-30: "Please make the email address the second line in the middle, not bold."):
    // "Out of credits" bold, the account that ran out regular, the reset regular.
    const std::string account = "ada@example.com";
    const std::string first(UiText{}.credits_out);
    // The rows the window draws under the transcript with no cursor: a cursor drawn adds one (cursorLook).
    const auto rowsWith = [&](CursorState s) {
        const CursorState was = state;
        state = s;
        h.frame();
        const auto n = h.entries().size();
        state = was;
        h.frame();
        return n;
    };
    for (const bool hide : {true, false}) {
        h.view.hideMode = hide;
        credits = CreditsShown{at, account};
        state = CursorState::Idle;      // the server's idle, out of credits: the grey pip under the bubble
        for (int i = 0; i < 3; ++i) h.frame();
        CHECK(count(first) == 1 && count(account) == 1 && count("Out of credits on " + account) == 0);
        CHECK(!resets.empty() && count(resets) == 1);
        CHECK(h.hasText(h.window(), "The agent you started finished.") == !hide);     // hide mode hides the rest
        // White on the dark red, its text where a notice's text starts: the AI's left edge.
        for (const std::string& text : {first, account, resets}) {
            const auto label = prLayoutNodeParent(h.tree, h.findText(h.window(), text));
            const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, label));
            const PrColor ink = prColorFromColor16(prLayoutColorStyleRecord(h.tree, record.groups[PrLayoutGroup_Color]).color);
            CHECK(ink.r == 1 && ink.g == 1 && ink.b == 1);
            PrColor fill{};
            for (auto n = label; n != h.window() && fill.a == 0; n = prLayoutNodeParent(h.tree, n)) fill = fillOf(h, n);
            // oklch(0.40 0.14 27) in sRGB: 0.513, 0.103, 0.096 (#831a18).
            CHECK(std::abs(fill.r - 0.513f) < 0.004f && std::abs(fill.g - 0.103f) < 0.004f &&
                  std::abs(fill.b - 0.096f) < 0.004f && fill.a == 1);
            CHECK(near(h.bounds(h.findText(h.window(), text)).left, notice.left));
        }
        // In that order, top to bottom: the account the middle line.
        CHECK(h.bounds(h.findText(h.window(), first)).bottom <= h.bounds(h.findText(h.window(), account)).top + 0.5f);
        CHECK(h.bounds(h.findText(h.window(), account)).bottom <= h.bounds(h.findText(h.window(), resets)).top + 0.5f);
        // Bold, and the account and reset lines regular.
        const auto weight = [&](const std::string& text) {
            for (auto n = prLayoutNodeParent(h.tree, h.findText(h.window(), text)); n != h.window();
                 n = prLayoutNodeParent(h.tree, n)) {
                const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
                if (PrTextFont* font = prLayoutFontStyleRecord(h.tree, record.groups[PrLayoutGroup_Font]).font)
                    return float(prTextFontStyle(font).weight);
            }
            return 0.f;
        };
        CHECK(weight(first) > weight(resets) && weight(first) > weight(account) && weight(account) == weight(resets));
        // The bubble stands under the AI's last words.
        CHECK(h.bounds(h.findText(h.window(), first)).top >
              h.bounds(h.findText(h.window(), "Thanks.")).bottom);
        // The grey pip at rest while out (Glenn, 2026-12-10, re-5627d95c: "I always want to see the grey pip, even if
        // out of credits.", superseding 2026-11-30's "No cursor is fine."): idle draws its grey cell, as a broken AI
        // (Down) draws its red one, each one row more than no cursor.
        const auto none = rowsWith(CursorState::None);
        CHECK(rowsWith(CursorState::Idle) == none + 1);
        CHECK(rowsWith(CursorState::Down) == none + 1);
        // At rest on the grey pip: once the strip has settled from the looks drawn above (its own pause and fade,
        // never the bubble's), nothing breathes, and the bubble stands once.
        state = CursorState::Idle;
        h.frame();
        for (int i = 0; i < 600 && h.view.breathing; ++i) h.frame();
        CHECK(!h.view.breathing && count(first) == 1);
        // No reset time: the first two lines, none made up.
        credits = CreditsShown{0, account};
        h.frame();
        CHECK(count(first) == 1 && count(account) == 1 && !h.findTextStarting(h.window(), "Resets at"));
        // No account named (an older server): "Out of credits", the reset line as before.
        credits = CreditsShown{at, ""};
        h.frame();
        CHECK(count(first) == 1 && count(account) == 0 && count(resets) == 1);
        // The credits back: the bubble goes, and the cursor is back.
        credits.reset();
        state = CursorState::Busy;
        h.frame();
        CHECK(count(first) == 0 && count(account) == 0);
    }
}

// The check at a switch, frame by frame (Glenn, 2026-12-01: "when you switch, could you please check to see if the
// account has credits -- and if it does, go to a blue prompt (knight rider), otherwise, update the 'Out of credits' red
// dialog for the latest selected account."; and his standing rule, no flicker ever). The server's states of a session
// scrubbed through its accounts, as the hub sends them (sync/credit_checks.h: the bubble only ever the current
// account's, nothing while a lookup runs): every frame draws exactly the state it was given. The bubble of the account
// just left is gone in the very frame the state changes (nothing fades, nothing lingers over the new account), the new
// account's bubble is whole in the frame its state arrives, with its own email and its own reset time, and a state
// with no bubble draws the cursor again at once.
void switchChecksCreditsFrameByFrame() {
    Harness h;
    hideModeTranscript(h.model, 0);
    std::optional<CreditsShown> credits;
    h.view.outOfCredits = [&](std::size_t id) { return id == h.model.tab(0).id ? credits : std::nullopt; };
    CursorState state = CursorState::Idle;
    h.view.cursor = [&](std::size_t) { return state; };
    const auto count = [&](const std::string& text) {
        std::function<int(PrLayoutNode)> walk = [&](PrLayoutNode node) {
            if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) {
                const PrStringView t = prLayoutNodeText(h.tree, node);
                return t.data && std::string_view(t.data, t.size) == text ? 1 : 0;
            }
            int n = 0;
            for (PrLayoutNode c = prLayoutNodeFirstChild(h.tree, node); c != kPrLayoutNodeNone;
                 c = prLayoutNodeNextSibling(h.tree, c)) n += walk(c);
            return n;
        };
        return walk(h.window());
    };
    const std::string first(UiText{}.credits_out);
    const std::string a = "work@example.com", b = "home@example.com", c = "spare@example.com";
    const std::uint64_t atA = 1796090400, atB = 1796176800;
    const std::string resetsA = resetsAtLine(atA, UiText{}.credits_resets_at, UiClockNames{}),
        resetsB = resetsAtLine(atB, UiText{}.credits_resets_at, UiClockNames{});
    CHECK(!resetsA.empty() && !resetsB.empty() && resetsA != resetsB);
    // One state of the server's, drawn for a few frames: each frame shows that state and nothing of any other.
    const auto shows = [&](const std::optional<CreditsShown>& now) {
        credits = now;
        // The server shows a session at rest idle, out of credits or not: the grey pip (sync::withCredits).
        state = CursorState::Idle;
        for (int frame = 0; frame < 3; ++frame) {
            h.frame();
            CHECK(count(first) == (now ? 1 : 0));
            for (const std::string& account : {a, b, c}) {
                CHECK(count(account) == (now && now->account == account ? 1 : 0));
            }
            CHECK(count(resetsA) == (now && now->resetAt == atA ? 1 : 0));
            CHECK(count(resetsB) == (now && now->resetAt == atB ? 1 : 0));
            CHECK(!h.view.breathing);       // nothing animates in or out
        }
        return h.entries().size();
    };
    for (const bool hide : {true, false}) {
        h.view.hideMode = hide;
        // On a, out: its bubble. The rows under the transcript with a bubble and with the idle cursor, to compare.
        const std::size_t withBubble = shows(CreditsShown{atA, a});
        // The person presses Down: on b, its lookup running. No bubble at all: a's is gone this frame, the cursor back.
        const std::size_t ready = shows(std::nullopt);
        // b's answer: out, with b's own email and reset time.
        CHECK(shows(CreditsShown{atB, b}) == withBubble);
        // Down again: c has credits (or nothing is known of it): ready, the blue cursor, no bubble.
        CHECK(shows(std::nullopt) == ready);
        // Scrubbing back and forth with everything known: each state at once, never the other account's.
        for (int i = 0; i < 4; ++i) {
            CHECK(shows(CreditsShown{atA, a}) == withBubble);
            CHECK(shows(CreditsShown{atB, b}) == withBubble);
            CHECK(shows(std::nullopt) == ready);
        }
        // Out with no reset time said: no "Resets at" line is made up.
        shows(CreditsShown{0, c});
        CHECK(!h.findTextStarting(h.window(), "Resets at"));
        shows(std::nullopt);
    }
}

// Command-H (the policy's hide_mode command) toggles hide mode for every AI's tab at once, and says so for the window
// to save. On, only the AI's prose and the person's messages show, and the AI's two texts either side of what is hidden
// read as one reply: a paragraph's gap apart, no empty box between them. The AI's text keeps the one left edge and the
// person's bubbles their right edge in both modes, and a double-click still quotes. Off again, everything shows as
// before.
void commandHTogglesHideMode() {
    Harness h;
    int saved = 0;
    h.view.hideModeChanged = [&] { ++saved; };
    hideModeTranscript(h.model, 0);
    h.model.append(1, Entry{EntryKind::AI, "Emma's own words."});
    Entry peerBus{EntryKind::Bus, "alex\nA note for Emma."};
    peerBus.peer = true;
    Entry peerReply{EntryKind::AI, "Acting on the note now."};
    peerReply.peer = true;
    h.model.append(1, peerBus);
    h.model.append(1, peerReply);
    h.frame();
    h.frame();
    const auto shows = [&](const char* text) { return h.hasText(h.window(), text); };
    CHECK(!h.view.hideMode);
    CHECK(h.entries().size() == 7);     // the two tool lines are one item
    CHECK(shows("$ ssh -o ConnectTimeout=10 hetzner1 uptime"));
    CHECK(shows("The agent you started finished."));
    CHECK(shows("Card 12 is yours: fix the flaky ring test."));
    const auto edge = [&](const char* text) { return h.bounds(h.findText(h.window(), text)); };
    const PrRect firstAI = edge("Let me look at the bench."), person = edge("Thanks.");

    h.key(PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
    h.frame();
    CHECK(h.view.hideMode && saved == 1);
    CHECK(h.entries().size() == 4);
    CHECK(shows("Can you check the bench is up?") && shows("Let me look at the bench.") &&
          shows("The bench is up, with a load of 0.4.") && shows("Thanks."));
    CHECK(!shows("$ ssh -o ConnectTimeout=10 hetzner1 uptime"));
    CHECK(!h.hasText(h.window(), "/srv/bench/status.txt") && !h.findTextStarting(h.window(), "/srv/bench"));
    CHECK(!shows("The agent you started finished."));
    CHECK(!shows("Card 12 is yours: fix the flaky ring test.") && !h.findTextStarting(h.window(), "message from"));
    // One reply: the second text stands a paragraph's gap under the first, as the paragraphs of one message do.
    const PrRect one = edge("Let me look at the bench."), two = edge("The bench is up, with a load of 0.4.");
    const float paragraph = h.look.ui.line_pitch * h.look.ui.scale(h.look.textSteps);
    const std::vector<PrLayoutNode> items = h.entries();
    CHECK(items.size() == 4);
    if (items.size() == 4) CHECK(near(h.bounds(items[2]).top - h.bounds(items[1]).bottom, paragraph));
    CHECK(two.top > one.bottom && two.top - one.bottom < paragraph + h.look.ui.line_pitch);
    // The same edges as with everything shown.
    CHECK(near(one.left, firstAI.left) && near(two.left, firstAI.left));
    CHECK(near(edge("Thanks.").right, person.right));
    // The other AI's tab too: its bus note is hidden while its peer-turn AI prose stays visible.
    h.commandDigit(2);
    h.frame();
    CHECK(h.model.tab(h.model.active()).name == "emma");
    CHECK(shows("Emma's own words.") && shows("Acting on the note now.") && !shows("A note for Emma."));
    h.commandDigit(1);
    h.frame();
    // A double-click quotes the AI's text in hide mode as in the other.
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    const auto leaf = h.findText(h.window(), "The bench is up, with a load of 0.4.");
    CHECK(leaf);
    if (leaf) {
        const auto rect = h.bounds(leaf);
        auto e = pointerEvent(PrAppEventKind_PointerDown, {rect.right - 4, (rect.top + rect.bottom) / 2});
        e.pointer.clicks = 2;
        CHECK(host.event(e)); e.kind = PrAppEventKind_PointerUp; host.event(e); h.frame();
        CHECK(h.model.tab(0).draft == "> The bench is up, with a load of 0.4.\n\n");
    }

    h.key(PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
    h.frame();
    CHECK(!h.view.hideMode && saved == 2);
    CHECK(h.entries().size() == 7);
    CHECK(shows("$ ssh -o ConnectTimeout=10 hetzner1 uptime") && shows("The agent you started finished.") &&
          shows("Card 12 is yours: fix the flaky ring test."));
    CHECK(near(edge("Let me look at the bench.").left, firstAI.left));
}

// Toggling Command-H when no visible entry comes or goes on the page (adjacent AI blocks, or AI blocks separated only
// by tools hidden in both modes by hidden_tool_prefixes, plus a live growing AI reply) moves zero pixels vertically or
// horizontally, both overflowing at the foot and scrolled up.
void hideModeDoesNotShuffleWhenNothingVisibleChanges() {
    for (const bool withGrowing : {false, true}) {
        Harness h;
        h.view.hideMode = true;
        std::string live = withGrowing ? "Live streaming follow-up paragraph at the foot." : "";
        h.view.growing = [&](std::size_t id) -> const std::string* {
            return id == h.model.tab(0).id && !live.empty() ? &live : nullptr;
        };
        for (int turn = 0; turn < 14; ++turn) {
            const std::string tag = std::to_string(turn);
            h.model.append(0, Entry{EntryKind::Person, "Prompt " + tag + ": check the sweep pace and cutoff."});
            h.model.append(0, Entry{EntryKind::AI, "StepA " + tag + ": checking latest counts across languages."});
            h.model.append(0, Entry{EntryKind::AI, "StepB " + tag + ": pace is steady at 105 verified solves per hour."});
            h.model.append(0, Entry{EntryKind::Tool, "Agent: spawn verifier " + tag});
            h.model.append(0, Entry{EntryKind::Tool, "SendMessage: verifier " + tag});
            h.model.append(0, Entry{EntryKind::AI, "StepC " + tag + ": recorded the cutoff in the sweep handoff."});
            h.model.append(0, Entry{EntryKind::Tool, "nexus_bus_send: status " + tag});
            h.model.append(0, Entry{EntryKind::AI, "StepD " + tag + ": 1,000 verified cards is the finish line."});
        }
        for (int i = 0; i < 4; ++i) h.frame();

        std::vector<std::string> needles = {
            "Prompt 12:",
            "StepA 12:",
            "StepB 12:",
            "StepC 12:",
            "StepD 12:",
            "Prompt 13:",
            "StepA 13:",
            "StepB 13:",
            "StepC 13:",
            "StepD 13:",
        };
        if (withGrowing) needles.push_back("Live streaming follow-up");

        const auto capture = [&](const std::vector<std::string>& prefixes) {
            std::vector<PrRect> rects;
            for (const auto& prefix : prefixes) {
                const auto node = h.findTextStarting(h.window(), prefix);
                CHECK(node != kPrLayoutNodeNone);
                rects.push_back(node ? h.bounds(node) : PrRect{});
            }
            return rects;
        };

        const float paragraph = h.look.ui.line_pitch * h.look.ui.scale(h.look.textSteps);
        const auto atFootOn = capture(needles);
        for (int toggle = 0; toggle < 3; ++toggle) {
            h.key(PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
            h.frame();
            CHECK(h.view.hideMode == (toggle % 2 == 1));
            CHECK(!h.findTextStarting(h.window(), "Agent:") && !h.findTextStarting(h.window(), "SendMessage:") &&
                  !h.findTextStarting(h.window(), "nexus_bus_send:"));
            const auto now = capture(needles);
            CHECK(now.size() == atFootOn.size());
            for (std::size_t k = 0; k < now.size() && k < atFootOn.size(); ++k) {
                if (now[k].top != atFootOn[k].top || now[k].bottom != atFootOn[k].bottom ||
                    now[k].left != atFootOn[k].left || now[k].right != atFootOn[k].right) {
                    std::fprintf(stderr, "  growing=%d toggle=%d [%s]: top %.2f vs %.2f, bottom %.2f vs %.2f\n",
                                 int(withGrowing), toggle, needles[k].c_str(),
                                 double(now[k].top), double(atFootOn[k].top),
                                 double(now[k].bottom), double(atFootOn[k].bottom));
                }
                CHECK(now[k].top == atFootOn[k].top && now[k].bottom == atFootOn[k].bottom &&
                      now[k].left == atFootOn[k].left && now[k].right == atFootOn[k].right);
            }
            // Adjacent AI items keep a paragraph's gap (Part::ContinuedReply) in both modes.
            const auto& laid = h.view.hideMode ? h.view.hiddenItems[0] : h.view.items[0];
            CHECK(laid.first.size() == 14 * 5);
            if (!withGrowing) {
                const auto rows = h.entries();
                CHECK(rows.size() >= 5);
                if (rows.size() >= 5) {
                    const std::size_t n = rows.size();
                    CHECK(near(h.bounds(rows[n - 3]).top - h.bounds(rows[n - 4]).bottom, paragraph));
                    CHECK(near(h.bounds(rows[n - 2]).top - h.bounds(rows[n - 3]).bottom, paragraph));
                    CHECK(near(h.bounds(rows[n - 1]).top - h.bounds(rows[n - 2]).bottom, paragraph));
                }
            }
        }

        // Scrolled up into the middle of the transcript: once scroll glide settles, toggling Command-H moves zero pixels.
        const PrRect port = h.bounds(h.view.transcript);
        const PrVec2 middle{(port.left + port.right) / 2, (port.top + port.bottom) / 2};
        h.push(pointerEvent(PrAppEventKind_PointerMove, middle));
        for (int step = 0; step < 4; ++step) {
            h.push(scrollEvent(middle, PrVec2{0, -450}));
            h.frame();
        }
        for (int settle = 0; settle < 90; ++settle) h.frame();
        std::vector<std::string> midNeedles;
        for (int turn = 0; turn < 14; ++turn) {
            const std::string tag = std::to_string(turn);
            for (const std::string& s : {
                "Prompt " + tag + ":",
                "StepA " + tag + ":",
                "StepB " + tag + ":",
                "StepC " + tag + ":",
                "StepD " + tag + ":",
            }) {
                if (const auto n = h.findTextStarting(h.window(), s)) {
                    const PrRect r = h.bounds(n);
                    if (r.bottom > port.top && r.top < port.bottom) midNeedles.push_back(s);
                }
            }
        }
        CHECK(midNeedles.size() >= 4);
        const auto midBase = capture(midNeedles);
        for (int toggle = 0; toggle < 3; ++toggle) {
            h.key(PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
            h.frame();
            const auto now = capture(midNeedles);
            for (std::size_t k = 0; k < now.size() && k < midBase.size(); ++k) {
                if (now[k].top != midBase[k].top || now[k].bottom != midBase[k].bottom) {
                    std::fprintf(stderr, "  scrolled growing=%d toggle=%d [%s]: top %.4f vs %.4f\n",
                                 int(withGrowing), toggle, midNeedles[k].c_str(),
                                 double(now[k].top), double(midBase[k].top));
                }
                CHECK(now[k].top == midBase[k].top && now[k].bottom == midBase[k].bottom &&
                      now[k].left == midBase[k].left && now[k].right == midBase[k].right);
            }
        }
    }
}

// A view scrolled up keeps the entry at its top where it was when hide mode changes, either way, and nothing in view
// moves in the frames after (the heights of what was not laid out in that mode are measured as it shows).
void hideModeKeepsTheTopEntryInPlace() {
    Harness h;
    h.view.hideMode = true;
    for (int i = 0; i < 60; ++i) {
        h.model.append(0, Entry{EntryKind::AI, "Reply " + std::to_string(i) + ": a few words from the AI about it."});
        h.model.append(0, Entry{EntryKind::Tool, "Bash: echo " + std::to_string(i)});
        h.model.append(0, Entry{EntryKind::Tool, "Read: file" + std::to_string(i) + ".txt"});
        h.model.append(0, Entry{EntryKind::Notice, "Notice " + std::to_string(i) + "."});
        if (i % 4 == 0) h.model.append(0, Entry{EntryKind::Person, "Question " + std::to_string(i) + "?"});
    }
    h.frame();
    h.frame();
    const PrRect port = h.bounds(h.view.transcript);
    const PrVec2 middle{(port.left + port.right) / 2, (port.top + port.bottom) / 2};
    h.push(pointerEvent(PrAppEventKind_PointerMove, middle));
    for (int step = 0; step < 6; ++step) {
        h.push(scrollEvent(middle, PrVec2{0, -600}));
        h.frame();
    }
    h.frame();
    h.frame();
    // The text of the item at the top of the view: the first that reaches below the view's top. Hide mode shows
    // notices, so the entry there may be one.
    const auto topText = [&] {
        for (PrLayoutNode n : h.entries()) {
            const PrRect b = h.bounds(n);
            if (b.bottom <= port.top || prLayoutNodeFirstChild(h.tree, n) == kPrLayoutNodeNone) continue;
            for (int i = 0; i < 60; ++i) {
                const std::string reply = "Reply " + std::to_string(i) + ": a few words from the AI about it.";
                const std::string question = "Question " + std::to_string(i) + "?";
                const std::string notice = "Notice " + std::to_string(i) + ".";
                for (const auto& text : {reply, question, notice})
                    if (const auto leaf = h.findText(n, text)) return std::pair{text, h.bounds(leaf).top};
            }
            return std::pair{std::string(), 0.0f};
        }
        return std::pair{std::string(), 0.0f};
    };
    for (int change = 0; change < 4; ++change) {
        const auto [text, top] = topText();
        CHECK(!text.empty());
        if (text.empty()) return;
        h.key(PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
        CHECK(h.view.hideMode == (change % 2 == 1));
        for (int still = 0; still < 6; ++still) {
            const auto leaf = h.findText(h.window(), text);
            CHECK(leaf);
            if (!leaf) break;
            const float now = h.bounds(leaf).top;
            if (!near(now, top))
                std::fprintf(stderr, "  change %d, frame %d: \"%s\" at %.1f, was %.1f\n", change, still, text.c_str(),
                    double(now), double(top));
            CHECK(near(now, top));
            h.frame();
        }
    }
}

// The window's pixels in the transcript's rows, at 2x: what a still-frames check compares.
std::vector<uint8_t> transcriptRows(OffscreenFrame& shot, View& view, PrVec2 extent) {
    std::vector<uint8_t> bytes;
    if (!shot.pixels(bytes, false)) return {};
    PrLayoutTree* tree = prUiTree(shot.ui());
    const PrRect port = prLayoutRectToPx(prLayoutNodeBounds(tree, view.transcript, PrLayoutCoordinates_Viewport));
    const auto rowBytes = std::size_t(extent.x * 2) * 4;
    const auto from = std::size_t(std::max(port.top, 0.0f) * 2) * rowBytes;
    const auto to = std::min(bytes.size(), std::size_t(port.bottom * 2) * rowBytes);
    return from < to ? std::vector<uint8_t>(bytes.begin() + std::ptrdiff_t(from), bytes.begin() + std::ptrdiff_t(to))
                     : std::vector<uint8_t>{};
}

// Hide mode changes without a flicker (Glenn is sensitive to it): drawn offscreen, the first frame after Command-H is
// already the settled frame of the other mode, and the frames after it draw the transcript the same, at its end and
// scrolled up, both ways. Off again, the transcript draws as it did before.
void hideModeChangesWithoutFlicker() {
    for (const bool scrolled : {false, true}) {
        Harness h;
        for (int i = 0; i < (scrolled ? 30 : 1); ++i)
            hideModeTranscript(h.model, 0);
        h.frame();
        OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
        const auto press = [&](PrAppKey key, PrAppKeyCode code, PrAppModifierFlags modifiers) {
            for (const PrAppEventKind kind : {PrAppEventKind(PrAppEventKind_KeyDown), PrAppEventKind(PrAppEventKind_KeyUp)}) {
                PrAppEvent e = keyEvent(kind, key, code, modifiers);
                prUiPushEvent(shot.ui(), kPrUiViewportMain, &e);
            }
            shot.frame();
        };
        for (int i = 0; i < 8; ++i) shot.frame();
        if (scrolled) {
            press(PrAppKey_PageUp, PrAppKeyCode_PageUp, 0);
            press(PrAppKey_PageUp, PrAppKeyCode_PageUp, 0);
            for (int i = 0; i < 90; ++i) shot.frame();     // the page's glide ends
        }
        const auto before = transcriptRows(shot, h.view, h.extent);
        CHECK(!before.empty());
        for (int change = 0; change < 2; ++change) {
            press(PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
            CHECK(h.view.hideMode == (change == 0));
            const auto first = transcriptRows(shot, h.view, h.extent);
            CHECK(!first.empty());
            // On, it changed. Off again at the end, it is as it was; scrolled up, the top may now be the entry hide mode
            // put there in place of a hidden one, so only its stillness is checked.
            CHECK(change == 0 ? first != before : scrolled || first == before);
            int moved = 0;
            for (int still = 0; still < 6; ++still) {
                shot.frame();
                moved += transcriptRows(shot, h.view, h.extent) != first;
            }
            if (moved) std::fprintf(stderr, "  %s, change %d: %d of 6 frames after the first differ\n",
                scrolled ? "scrolled up" : "at the end", change, moved);
            CHECK(moved == 0);
        }
        CHECK(scrolled || transcriptRows(shot, h.view, h.extent) == before);
    }
}

// A reply the server cut where a message was taken into the turn (its block closed there, the message below it, and
// the text after it marked as going on that block, Entry::continues): in hide mode, where the message is hidden, the
// pieces draw as one text, so a link the cut fell inside draws whole, in its paragraph, with no `[` or `](` of its
// Markdown on screen (2026-11-30: an Antigravity reply drew `... in [board-trial-set.sh` and `](file:///...), all 100%
// proven` two paragraphs apart). A link to a local file shows its text alone and opens nothing; a web address is a
// link. With hide mode off the message stands between the pieces, where it was taken in, as before. A double-click
// quotes the paragraph whole.
void aReplyCutByATakenMessageDrawsWhole() {
    const std::string head = "Cards staged off-board in [board-trial-set.sh";
    for (const bool web : {false, true}) {
        const std::string url = web ? "https://example.test/scratch/board-trial-set.sh" :
            "file:///Users/someone/scratch/trial-set-v1/board-trial-set.sh";
        Harness h;
        h.view.hideMode = true;
        h.model.append(0, Entry{EntryKind::Person, "Stage the trial set."});
        h.model.append(0, Entry{EntryKind::AI, head});
        h.model.append(0, Entry{EntryKind::Bus, "sage\nCard 12 is yours."});
        Entry rest{EntryKind::AI, "](" + url + "), all 100% proven."};
        rest.continues = true;
        h.model.append(0, rest);
        h.frame();
        h.frame();
        CHECK(h.entries().size() == 2);     // the person's message, and one reply
        CHECK(!h.findTextStarting(h.window(), "Cards staged off-board in [") && !h.findTextStarting(h.window(), "]("));
        if (web) {
            const auto before = h.findText(h.window(), "Cards staged off-board in ");
            const auto link = h.findText(h.window(), "board-trial-set.sh");
            const auto after = h.findText(h.window(), ", all 100% proven.");
            CHECK(before && link && after);
            if (before && link && after) {
                CHECK(near(h.bounds(before).top, h.bounds(link).top) && near(h.bounds(link).top, h.bounds(after).top));
            }
        } else {
            CHECK(h.hasText(h.window(), "Cards staged off-board in board-trial-set.sh, all 100% proven."));
        }
        // A double-click quotes the paragraph, whole.
        FrameHost host;
        host.ui = h.ui; host.view = &h.view; host.model = &h.model;
        const auto leaf = h.findTextStarting(h.window(), "Cards staged off-board in ");
        CHECK(leaf);
        if (leaf) {
            const auto rect = h.bounds(leaf);
            auto e = pointerEvent(PrAppEventKind_PointerDown, {rect.left + 4, (rect.top + rect.bottom) / 2});
            e.pointer.clicks = 2;
            CHECK(host.event(e)); e.kind = PrAppEventKind_PointerUp; host.event(e); h.frame();
            CHECK(h.model.tab(0).draft == "> Cards staged off-board in board-trial-set.sh, all 100% proven.\n\n");
        }
        // Hide mode off: the message stands where it was taken in, between the pieces.
        h.model.set_draft(0, "");
        h.key(PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
        h.frame();
        CHECK(!h.view.hideMode && h.entries().size() == 4);
        CHECK(h.hasText(h.window(), "Card 12 is yours.") && h.hasText(h.window(), head));
    }
    // Pieces cut at the entry limit stand side by side: one text in both modes.
    for (const bool hide : {false, true}) {
        Harness h;
        h.view.hideMode = hide;
        h.model.append(0, Entry{EntryKind::AI, "Cards staged in [board-trial-"});
        Entry rest{EntryKind::AI, "set.sh](https://example.test/b.sh), all proven."};
        rest.continues = true;
        h.model.append(0, rest);
        h.frame();
        h.frame();
        CHECK(h.entries().size() == 1 && h.hasText(h.window(), "board-trial-set.sh") &&
              !h.findTextStarting(h.window(), "Cards staged in [") && !h.findTextStarting(h.window(), "set.sh]("));
    }
    // A long reply already laid out by its pieces (EntryPiece), then a text that goes on its block: the item is made
    // whole again and draws the joined text, the link whole, the reply's first paragraph still in its place.
    for (const bool hide : {false, true}) {
        Harness h;
        h.view.hideMode = hide;
        std::string longHead;
        for (int p = 0; p < 60; ++p)
            longHead += "Paragraph " + std::to_string(p) + " of the long reply, long enough to fill a line or two of the "
                "transcript at the harness's width, and then a little more.\n\n";
        longHead += head;
        h.model.append(0, Entry{EntryKind::AI, longHead});
        h.frame();
        h.frame();
        CHECK((hide ? h.view.hiddenItems : h.view.items).size() > 0);
        const auto& cut = hide ? h.view.hiddenItems[0] : h.view.items[0];
        CHECK(cut.first.size() > 1);      // laid out by its pieces
        h.model.append(0, Entry{EntryKind::Bus, "sage\nCard 12 is yours."});
        Entry rest{EntryKind::AI, "](https://example.test/b.sh), all 100% proven."};
        rest.continues = true;
        h.model.append(0, rest);
        h.frame();
        h.frame();
        if (hide) {
            CHECK(!h.findTextStarting(h.window(), "Cards staged off-board in [") && !h.findTextStarting(h.window(), "]("));
            CHECK(h.hasText(h.window(), "board-trial-set.sh") && h.hasText(h.window(), ", all 100% proven."));
            const auto& items = h.view.hiddenItems[0];
            CHECK(items.first.size() == 1 && items.pieces.size() == 1 && items.pieces[0].count == 1);
        } else {
            CHECK(h.hasText(h.window(), "Card 12 is yours."));
        }
    }
    // An AI text that does not go on the block before it (a block of its own) stands a paragraph below it, as before.
    {
        Harness h;
        h.view.hideMode = true;
        h.model.append(0, Entry{EntryKind::AI, "Let me look."});
        h.model.append(0, Entry{EntryKind::Tool, "Bash: uptime"});
        h.model.append(0, Entry{EntryKind::AI, "It is up."});
        h.frame();
        h.frame();
        CHECK(h.entries().size() == 2 && h.hasText(h.window(), "Let me look.") && h.hasText(h.window(), "It is up."));
    }
}

// Bold, a code span and a code block cut the same way draw whole too: none leaves its markers on screen.
void markupCutByATakenMessageDrawsWhole() {
    struct Cut { std::string first, rest, shown; std::vector<std::string> notShown; };
    const std::vector<Cut> cuts = {
        {"A **bo", "ld** word.", "bold", {"A **bo", "ld** word.", "**"}},
        {"Run `ls -", "la` now.", "ls -la", {"Run `ls -", "la` now.", "`"}},
        {"Then:\n\n```\nlet a = 1;\n", "let b = 2;\n```\n\nDone.", "let a = 1;\nlet b = 2;", {"```", "let b = 2;\n```"}},
    };
    for (const auto& cut : cuts) {
        Harness h;
        h.view.hideMode = true;
        h.model.append(0, Entry{EntryKind::AI, cut.first});
        h.model.append(0, Entry{EntryKind::Bus, "sage\nA note."});
        Entry rest{EntryKind::AI, cut.rest};
        rest.continues = true;
        h.model.append(0, rest);
        h.frame();
        h.frame();
        CHECK(h.entries().size() == 1);
        CHECK(h.findTextStarting(h.window(), cut.shown));
        for (const auto& text : cut.notShown) CHECK(!h.findTextStarting(h.window(), text));
    }
}

// The rest of a cut link arriving late, as the AI's text still growing: the link draws whole as soon as its `)` is in,
// in the reply it goes on (not a reply of its own under it), and nothing jumps: the paragraph keeps its top and left
// edge while the rest streams in, and the frames as the growing text closes into its entry, and after, are the same
// frame (drawn offscreen at 2x). Text streamed in pieces within one block draws the same way: no raw brackets once
// the link is whole.
void aLinkCompletingLateDoesNotJump() {
    for (const bool cut : {true, false}) {
        Harness h;
        // One line on every desktop's face, so a line added would move the text up a line. At 1200 DejaVu Sans (Linux),
        // wider than SF Pro, wrapped the reply to two lines: growth moved it up, and the close took the paragraph's orphan
        // break the growing text leaves alone (the reply-orphan rule), so neither said anything about the link.
        h.extent = h.view.extent = {1600, 900};
        h.view.hideMode = true;
        std::string growing;
        bool continues = cut;
        h.view.growing = [&](std::size_t id) -> const std::string* {
            return id == h.model.tab(0).id && !growing.empty() ? &growing : nullptr;
        };
        h.view.growingContinues = [&](std::size_t id) { return id == h.model.tab(0).id && continues; };
        h.model.append(0, Entry{EntryKind::Person, "Stage the trial set."});
        const std::string head = "Cards staged off-board in [board-trial-set.sh";
        const std::string tail = "](https://example.test/b.sh), all 100% proven.";
        if (cut) {
            h.model.append(0, Entry{EntryKind::AI, head});
            h.model.append(0, Entry{EntryKind::Bus, "sage\nCard 12 is yours."});
        }
        h.frame();
        OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
        for (int i = 0; i < 4; ++i) shot.frame();
        // The text's top and left edge as it first shows.
        std::optional<PrRect> first;
        const auto textEdge = [&]() -> std::optional<PrRect> {
            PrLayoutTree* tree = prUiTree(shot.ui());
            std::function<PrLayoutNode(PrLayoutNode)> find = [&](PrLayoutNode n) -> PrLayoutNode {
                if (prLayoutNodeKind(tree, n) == PrLayoutNodeKind_Text) {
                    const PrStringView t = prLayoutNodeText(tree, n);
                    return t.data && std::string_view(t.data, t.size).starts_with("Cards staged") ? n : kPrLayoutNodeNone;
                }
                for (auto c = prLayoutNodeFirstChild(tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(tree, c))
                    if (const auto f = find(c)) return f;
                return kPrLayoutNodeNone;
            };
            const auto leaf = find(prLayoutTreeRoot(tree));
            if (!leaf) return std::nullopt;
            return prLayoutRectToPx(prLayoutNodeBounds(tree, leaf, PrLayoutCoordinates_Viewport));
        };
        const auto shows = [&](const std::string& prefix) {
            PrLayoutTree* tree = prUiTree(shot.ui());
            std::function<bool(PrLayoutNode)> walk = [&](PrLayoutNode n) {
                if (prLayoutNodeKind(tree, n) == PrLayoutNodeKind_Text) {
                    const PrStringView t = prLayoutNodeText(tree, n);
                    return t.data && std::string_view(t.data, t.size).find(prefix) != std::string_view::npos;
                }
                for (auto c = prLayoutNodeFirstChild(tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(tree, c))
                    if (walk(c)) return true;
                return false;
            };
            return walk(prLayoutTreeRoot(tree));
        };
        const std::string all = cut ? tail : head + tail;
        const std::size_t whole = all.find(')') + 1;    // the link is whole from here on
        for (std::size_t n = cut ? 1 : 13; n <= all.size(); n += 3) {
            growing = all.substr(0, n);
            shot.frame();
            if (!first) first = textEdge();
            const auto now = textEdge();
            CHECK(first && now);
            if (first && now && !(near(now->top, first->top) && near(now->left, first->left)))
                std::fprintf(stderr, "  %s, %zu bytes: text at %.1f,%.1f, was %.1f,%.1f\n", cut ? "cut" : "one block", n,
                    double(now->left), double(now->top), double(first->left), double(first->top));
            if (first && now) CHECK(near(now->top, first->top) && near(now->left, first->left));
            if (n >= whole) CHECK(!shows("[board") && !shows("](") && shows("board-trial-set.sh"));
        }
        growing = all;
        for (int i = 0; i < 4; ++i) shot.frame();
        CHECK(!shows("[board") && !shows("]("));
        const auto settled = transcriptRows(shot, h.view, h.extent);
        CHECK(!settled.empty());
        // It closes: the growing text is now the entry, marked as going on the block when it was cut.
        growing.clear();
        Entry closed{EntryKind::AI, all};
        closed.continues = cut;
        h.model.append(0, closed);
        int moved = 0;
        for (int still = 0; still < 6; ++still) {
            shot.frame();
            moved += transcriptRows(shot, h.view, h.extent) != settled;
        }
        if (moved) std::fprintf(stderr, "  %s: %d of 6 frames after the close differ\n", cut ? "cut" : "one block", moved);
        CHECK(moved == 0);
    }
}

// `nexus_input_tests --hide-shot DIR`: one transcript (Glenn's messages, the AI's prose, commands and tool lines, a
// wake's notice, a card from another AI) drawn at 2x with hide mode off and on, written to DIR/hide-off.png and
// DIR/hide-on.png. Exits 1 if either could not be written.
int hideShot(const char* dir) {
    Harness h;
    h.extent = h.view.extent = {1200, 900};
    hideModeTranscript(h.model, 0);
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    int status = 0;
    for (const bool hide : {false, true}) {
        if (hide != h.view.hideMode) {
            PrAppEvent e = keyEvent(PrAppEventKind_KeyDown, PrAppKey('H'), PrAppKeyCode_KeyH, style::kCommand);
            prUiPushEvent(shot.ui(), kPrUiViewportMain, &e);
        }
        for (int i = 0; i < 8; ++i) shot.frame();
        const std::string path = std::string(dir) + (hide ? "/hide-on.png" : "/hide-off.png");
        if (!shot.write(path.c_str(), false)) status = 1;
        else std::printf("%s: hide mode %s\n", path.c_str(), hide ? "on" : "off");
    }
    return status;
}

// A turn with a long run of work: seven tool lines after the AI's words (and, `done`, its last words after them), the last
// two longer than any column, for the compact work group's tests and its shot.
void workGroupTranscript(Model& model, std::size_t tab, bool done = true) {
    model.append(tab, Entry{EntryKind::Person, "Is the ring test still flaky?"});
    model.append(tab, Entry{EntryKind::AI, "Let me run it a few times on the bench."});
    model.append(tab, Entry{EntryKind::Tool, "Bash: ssh hetzner1 uptime"});
    model.append(tab, Entry{EntryKind::Tool, "Read: /srv/bench/ring/README.md"});
    model.append(tab, Entry{EntryKind::Tool, "Grep: kRingCapacity in src/"});
    model.append(tab, Entry{EntryKind::Tool, "Bash: cmake --build build -j 8 --target ring_unit"});
    model.append(tab, Entry{EntryKind::Tool, "Read: /srv/bench/ring/logs/run-0001.txt"});
    model.append(tab, Entry{EntryKind::Tool, "Bash: for i in $(seq 1 200); do ./build/tests/ring_unit --gtest_filter=Ring.WrapsAtCapacity "
        "--gtest_repeat=50 --gtest_break_on_failure || { echo failed on run $i; break; }; done 2>&1 | tail -n 40 | tee /srv/bench/ring/logs/repeat.txt"});
    model.append(tab, Entry{EntryKind::Tool, "Read: /srv/bench/ring/logs/a-very-long-directory-name/that-keeps-going/and-going/"
        "past-the-edge-of-any-column/so-that-it-has-to-be-cut-at-a-whole-character/éèêë-final-report.txt"});
    if (done) model.append(tab, Entry{EntryKind::AI, "Ten thousand runs and no failure: the fix holds."});
}

// The first text leaf in `tree` under `node` that starts with `prefix`.
// A text under `node` that starts with `prefix`, outside `skip` (the prompt, where a quote shows its lines).
PrLayoutNode textStarting(PrLayoutTree* tree, PrLayoutNode node, std::string_view prefix,
                          PrLayoutNode skip = kPrLayoutNodeNone) {
    if (node == kPrLayoutNodeNone || node == skip) return kPrLayoutNodeNone;
    if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
        const PrStringView t = prLayoutNodeText(tree, node);
        return t.data && std::string_view(t.data, t.size).starts_with(prefix) ? node : kPrLayoutNodeNone;
    }
    for (PrLayoutNode n = prLayoutNodeFirstChild(tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
        if (const auto found = textStarting(tree, n, prefix, skip)) return found;
    return kPrLayoutNodeNone;
}

// A double-click, through the host, at `at`: two presses and releases, the second with clicks = 2, a frame after each
// (`frame`); the events the host leaves go to `ui`.
void doubleClick(FrameHost& host, PrUi* ui, PrVec2 at, const std::function<void()>& frame) {
    for (const uint8_t clicks : {uint8_t(1), uint8_t(2)})
        for (const PrAppEventKind kind : {PrAppEventKind(PrAppEventKind_PointerDown), PrAppEventKind(PrAppEventKind_PointerUp)}) {
            PrAppEvent e = pointerEvent(kind, at);
            e.pointer.clicks = clicks;
            if (!host.event(e)) prUiPushEvent(ui, kPrUiViewportMain, &e);
            frame();
        }
}

// `nexus_input_tests --work-shot DIR`: the work transcript drawn at 2x with every entry shown (hide mode off, as
// Command-H shows it), to DIR/work-group.png; then a double-click on the work group's middle line and a few frames, to
// DIR/work-group-double-clicked.png: the whole group quoted in the prompt, and nothing over the window. Exits 1 if
// either could not be written.
int workShot(const char* dir) {
    Harness h;
    h.extent = h.view.extent = {1200, 900};
    workGroupTranscript(h.model, 0);
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    for (int i = 0; i < 8; ++i) shot.frame();
    int status = 0;
    std::string path = std::string(dir) + "/work-group.png";
    if (!shot.write(path.c_str(), false)) status = 1;
    else std::printf("%s: the work group\n", path.c_str());
    PrLayoutTree* tree = prUiTree(shot.ui());
    const auto line = textStarting(tree, prLayoutTreeRoot(tree), "$ for i");
    if (line) {
        FrameHost host;
        host.ui = shot.ui(); host.view = &h.view; host.model = &h.model;
        const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, line, PrLayoutCoordinates_Viewport));
        doubleClick(host, shot.ui(), {r.left + 20, (r.top + r.bottom) / 2}, [&] { shot.frame(); });
    } else {
        std::fprintf(stderr, "no work line to double-click\n");
        status = 1;
    }
    for (int i = 0; i < 90; ++i) shot.frame();
    path = std::string(dir) + "/work-group-double-clicked.png";
    if (!shot.write(path.c_str(), false)) status = 1;
    else std::printf("%s: after a double-click on the work group\n", path.c_str());
    return status;
}

// The lines of a work group (its children in flow, the chevron left out), as the last layout placed them.
std::vector<PrLayoutNode> workLinesIn(PrLayoutTree* tree, PrLayoutNode group) {
    std::vector<PrLayoutNode> lines;
    for (PrLayoutNode n = prLayoutNodeFirstChild(tree, group); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n)) {
        const auto record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, n));
        if (prLayoutBoxStyleRecord(tree, record.groups[PrLayoutGroup_Box]).position != PrLayoutPosition_Absolute)
            lines.push_back(n);
    }
    return lines;
}
std::vector<PrLayoutNode> workLinesOf(const Harness& h, PrLayoutNode group) { return workLinesIn(h.tree, group); }

// The text a line shows, its leaves joined.
std::string lineText(const Harness& h, PrLayoutNode line) {
    std::string text;
    textNodes(h.tree, line, [&](PrLayoutNode leaf) {
        const auto raw = prLayoutNodeText(h.tree, leaf);
        text.append(raw.data, raw.size);
    });
    return text;
}

// A compact work group (Glenn, 2026-11-30, roadmap work-preview-details): a run of seven tool lines shows only its
// latest three (transcript_style.work_lines), each one line cut at the last whole character that fits, with no mark,
// and the group stands only as tall as those three.
void workGroupsShowTheLatestThreeLines() {
    Harness h;
    workGroupTranscript(h.model, 0);
    h.frame();
    h.frame();
    CHECK(h.look.transcriptStyle.workLines == 3);
    CHECK(h.view.workNodes.size() == 1);
    if (h.view.workNodes.size() != 1) return;
    const PrLayoutNode group = h.view.workNodes.front();
    const auto lines = workLinesOf(h, group);
    CHECK(lines.size() == 3);
    if (lines.size() != 3) return;
    CHECK(!h.hasText(h.window(), "$ ssh hetzner1 uptime"));
    CHECK(!h.hasText(h.window(), "$ cmake --build build -j 8 --target ring_unit"));
    const std::string loop = lineText(h, lines[1]);
    CHECK(loop.starts_with("$ for i in $(seq 1 200);"));
    // Cut, at a character's start, with no ellipsis.
    CHECK(loop.size() < std::string_view("$ for i in $(seq 1 200); do ./build/tests/ring_unit --gtest_filter=").size() + 200);
    CHECK(!loop.ends_with("…") && !loop.ends_with("..."));
    for (const PrLayoutNode line : lines) {
        const std::string text = lineText(h, line);
        CHECK(!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) != 0xC0);   // never half a character
        CHECK(near(h.height(line), style::kToolPitch));
        CHECK(h.bounds(line).right <= h.bounds(group).right + 0.5f);
    }
    // The group's height: three lines, the gaps between them and its padding.
    const auto& settings = h.look.transcriptStyle;
    CHECK(near(h.height(group), 3 * style::kToolPitch + 2 * settings.toolGap + 2 * settings.captionPaddingY));
    // The AI's one left edge: the group starts where the AI's words do.
    const auto words = h.findText(h.window(), "Let me run it a few times on the bench.");
    CHECK(words);
    if (words) CHECK(near(h.bounds(group).left, h.bounds(words).left));
}

// The quote a work group's double-click puts in the prompt: every line of workGroupTranscript's group, the four it no
// longer shows too, whole and in order, each as the transcript shows it.
std::string workGroupQuote() {
    return quoteForPrompt("$ ssh hetzner1 uptime\n"
        "Read README.md\n"
        "Grep: kRingCapacity in src/\n"
        "$ cmake --build build -j 8 --target ring_unit\n"
        "Read run-0001.txt\n"
        "$ for i in $(seq 1 200); do ./build/tests/ring_unit --gtest_filter=Ring.WrapsAtCapacity "
        "--gtest_repeat=50 --gtest_break_on_failure || { echo failed on run $i; break; }; done 2>&1 | tail -n 40 | tee /srv/bench/ring/logs/repeat.txt\n"
        "Read éèêë-final-report.txt", "");
}

// A double-click on any line of a work group quotes the whole group into the prompt, every line of it (Glenn,
// 2026-11-30: "double click -> quoting the block clicked." and "You double click on text in output window, it quotes
// it."), as #213 quotes a paragraph: at the draft's end, the prompt focused, nothing selected, nothing sent.
void aDoubleClickOnAWorkGroupQuotesEveryLine() {
    for (const char* on : {"$ for i", "Read run-0001.txt"}) {
        Harness h;
        workGroupTranscript(h.model, 0);
        h.frame();
        h.frame();
        FrameHost host;
        host.ui = h.ui; host.view = &h.view; host.model = &h.model;
        const auto line = h.findTextStarting(h.window(), on);
        CHECK(line);
        if (!line) continue;
        const PrRect r = h.bounds(line);
        doubleClick(host, h.ui, {r.left + 20, (r.top + r.bottom) / 2}, [&] { h.frame(); });
        const auto& draft = h.model.tab(0).draft;
        if (draft != workGroupQuote()) std::fprintf(stderr, "double-click on \"%s\" quoted \"%s\"\n", on, draft.c_str());
        CHECK(draft == workGroupQuote());
        CHECK(!h.view.selection.hasAI() && prUiFocus(h.ui) == h.view.prompt);
    }
}

// A click or a double-click on a work group draws no popup, not for a frame: drawn offscreen, the transcript's rows
// after the first click, and after the second press, are the rows before it, and no frame shows a line the group no
// longer shows.
void aDoubleClickOnAWorkGroupDrawsNoPopup() {
    Harness h;
    workGroupTranscript(h.model, 0);
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    PrLayoutTree* tree = prUiTree(shot.ui());
    for (int i = 0; i < 8; ++i) shot.frame();
    // The window's pixels at 2x in the transcript's rows: the prompt's cursor below breathes on its own.
    const auto rows = [&] {
        std::vector<uint8_t> bytes;
        if (!shot.pixels(bytes, false)) return std::vector<uint8_t>{};
        const PrRect port = prLayoutRectToPx(prLayoutNodeBounds(tree, h.view.transcript, PrLayoutCoordinates_Viewport));
        const auto rowBytes = std::size_t(h.extent.x * 2) * 4;
        const auto from = std::size_t(std::max(port.top, 0.0f) * 2) * rowBytes;
        const auto to = std::min(bytes.size(), std::size_t(port.bottom * 2) * rowBytes);
        return from < to ? std::vector<uint8_t>(bytes.begin() + std::ptrdiff_t(from), bytes.begin() + std::ptrdiff_t(to))
                         : std::vector<uint8_t>{};
    };
    const auto before = rows();
    CHECK(!before.empty());
    const auto line = textStarting(tree, prLayoutTreeRoot(tree), "$ for i");
    CHECK(line);
    if (!line) return;
    const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, line, PrLayoutCoordinates_Viewport));
    FrameHost host;
    host.ui = shot.ui(); host.view = &h.view; host.model = &h.model;
    int frame = 0, moved = 0, hidden = 0;
    doubleClick(host, shot.ui(), {r.left + 20, (r.top + r.bottom) / 2}, [&] {
        shot.frame();
        ++frame;
        // A frame that shows a line the group no longer shows (the first) is a popup's.
        hidden += textStarting(tree, prLayoutTreeRoot(tree), "$ ssh hetzner1 uptime", h.view.prompt) != kPrLayoutNodeNone;
        if (frame <= 3) moved += rows() != before;     // up to the second press: the quote comes with it
    });
    for (int i = 0; i < 30; ++i) {
        shot.frame();
        hidden += textStarting(tree, prLayoutTreeRoot(tree), "$ ssh hetzner1 uptime", h.view.prompt) != kPrLayoutNodeNone;
    }
    if (moved) std::fprintf(stderr, "  %d of the double-click's first 3 frames redrew the transcript\n", moved);
    CHECK(moved == 0);
    CHECK(hidden == 0);
    CHECK(h.model.tab(0).draft == workGroupQuote());
}

// The prompt's quotes, rendered (Glenn, 2026-11-30: "When I double click on text in output, instead of showing the
// prompt as markdown raw, show it as an actual rendered quote in my prompt window.", "a rendered quote that is one unit
// (can be deleted with del)", "can go left/right across it with cursor etc."). The draft keeps the Markdown sent
// before; the prompt shows each quote as its lines with a bar beside them, and edits, arrows and selections treat it as
// one unit (prompt_quotes.h). A harness with two of an AI's paragraphs to double-click.
struct QuoteHarness {
    Harness h;
    FrameHost host;
    std::string copied;
    QuoteHarness() {
        h.model.append(0, {EntryKind::AI, "First paragraph of words.\n\nSecond reply line."});
        h.frame(); h.frame();
        host.ui = h.ui; host.view = &h.view; host.model = &h.model;
        h.view.copy = [this](const std::string& s) { copied = s; return true; };
    }
    void doubleClick(const char* text) {
        const auto leaf = h.findText(h.view.transcript, text);
        CHECK(leaf);
        if (!leaf) return;
        const auto rect = h.bounds(leaf);
        auto e = pointerEvent(PrAppEventKind_PointerDown, {rect.right - 4, (rect.top + rect.bottom) / 2});
        e.pointer.clicks = 2;
        CHECK(host.event(e)); e.kind = PrAppEventKind_PointerUp; host.event(e);
        h.frame(); h.frame();
    }
    PrLayoutNode leaf() const { return textStarting(h.tree, h.view.prompt, ""); }
    // The text of every leaf of the prompt in order: a prompt with a quote has one for each style run.
    static void gather(PrLayoutTree* tree, PrLayoutNode node, std::string& text) {
        if (prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text) {
            const auto t = prLayoutNodeText(tree, node);
            if (t.data) text.append(t.data, t.size);
            return;
        }
        for (auto n = prLayoutNodeFirstChild(tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            gather(tree, n, text);
    }
    std::string shown() const {
        if (!leaf()) return {};
        std::string text;
        gather(h.tree, h.view.prompt, text);
        // The area shows a space after a last line feed, and in an empty prompt, for the line's height.
        if (text.ends_with("\n ") || text == " ") text.pop_back();
        return text;
    }
    PrUiTextSelection selection() const { return prUiTextEditSelection(h.ui, h.view.prompt); }
    uint32_t caret() const { return selection().caret; }
    void key(PrAppKey k, PrAppKeyCode code, PrAppModifierFlags modifiers = 0) { h.key(k, code, modifiers); h.frame(); }
    void left(PrAppModifierFlags m = 0) { key(PrAppKey_Left, PrAppKeyCode_ArrowLeft, m); }
    void right(PrAppModifierFlags m = 0) { key(PrAppKey_Right, PrAppKeyCode_ArrowRight, m); }
    void backspace() { key(PrAppKey_Backspace, PrAppKeyCode_Backspace); }
    void del() { key(PrAppKey_Delete, PrAppKeyCode_Delete); }
};

// A double-clicked paragraph shows in the prompt as a quote: its text without the `> ` marks, muted, a bar down its
// left in the prompt's left padding, the text the person types under it in the prompt's own ink; the draft is the
// Markdown quote it always was.
void promptQuoteRendersAsAQuote() {
    QuoteHarness q;
    auto& h = q.h;
    q.doubleClick("First paragraph of words.");
    CHECK(h.model.tab(0).draft == "> First paragraph of words.\n\n");
    if (q.shown() != "First paragraph of words.\n") std::fprintf(stderr, "  prompt shows %s\n", shown(q.shown()).c_str());
    CHECK(q.shown() == "First paragraph of words.\n");
    CHECK(q.shown().find('>') == std::string::npos);
    CHECK(h.view.promptQuoteBars.size() == 1);
    const auto leaf = q.leaf();
    CHECK(leaf);
    if (h.view.promptQuoteBars.size() != 1 || !leaf) return;
    const auto bar = h.bounds(h.view.promptQuoteBars[0]);
    PrLayoutRect line{};
    CHECK(prLayoutNodeTextRangeBoxes(h.tree, leaf, 0, 25, PrLayoutCoordinates_Viewport, &line, 1) == 1);
    const auto text = prLayoutRectToPx(line);
    CHECK(bar.right <= text.left && bar.right - bar.left >= 1);
    CHECK(bar.top <= text.top + 1 && bar.bottom >= text.bottom - 1);
    CHECK(bar.left >= h.bounds(h.view.promptBox).left);
    // The quoted text is muted: a highlight with an ink over all of it.
    PrLayoutHighlight marks[16]{};
    const auto count = std::min<uint32_t>(prLayoutNodeHighlights(h.tree, leaf, marks, 16), 16);
    CHECK(std::any_of(marks, marks + count, [](const PrLayoutHighlight& m) {
        return m.start == 0 && m.end == 25 && m.color != PrColor16{};
    }));
    // Typed text goes under it, in the prompt's ink; the quote stays one quote.
    h.type("Why?");
    h.frame();
    CHECK(h.model.tab(0).draft == "> First paragraph of words.\n\nWhy?");
    CHECK(q.shown() == "First paragraph of words.\nWhy?");
    CHECK(h.view.promptQuoteBars.size() == 1);
    const auto after = std::min<uint32_t>(prLayoutNodeHighlights(h.tree, q.leaf(), marks, 16), 16);
    CHECK(std::none_of(marks, marks + after, [](const PrLayoutHighlight& m) { return m.end > 26; }));
}

// Backspace after a quote, or Delete before it, removes all of it at once, with the blank line it brought; nothing
// else goes with it.
void promptQuoteDeletesWhole() {
    QuoteHarness q;
    auto& h = q.h;
    q.doubleClick("First paragraph of words.");
    q.backspace();
    CHECK(h.model.tab(0).draft.empty() && q.shown().empty() && h.view.promptQuoteBars.empty());
    // Backspace at the start of the text under a quote takes the quote, and the text stays.
    q.doubleClick("First paragraph of words.");
    h.type("ok");
    q.left(); q.left();
    CHECK(q.caret() == 26);
    q.backspace();
    CHECK(h.model.tab(0).draft == "ok");
    CHECK(q.shown() == "ok" && q.caret() == 0);
    // Delete before a quote that follows text takes the quote and the blank line before it.
    h.key(PrAppKey_End, PrAppKeyCode_End, style::kCommand);
    q.doubleClick("Second reply line.");
    CHECK(h.model.tab(0).draft == "ok\n\n> Second reply line.\n\n");
    CHECK(q.shown() == "ok\nSecond reply line.\n");
    q.left();
    CHECK(q.caret() == 2);
    q.del();
    CHECK(h.model.tab(0).draft == "ok");
    CHECK(q.shown() == "ok" && q.caret() == 2);
}

// The arrows step over a quote as over one character, and a selection holds a quote whole or not at all; its copy is
// the Markdown.
void promptArrowsStepOverAQuote() {
    QuoteHarness q;
    auto& h = q.h;
    q.doubleClick("First paragraph of words.");
    h.type("ab");
    CHECK(q.shown() == "First paragraph of words.\nab" && q.caret() == 28);
    q.left(); q.left();
    CHECK(q.caret() == 26);
    q.left();
    CHECK(q.caret() == 0);
    q.right();
    CHECK(q.caret() == 26);
    q.right();
    CHECK(q.caret() == 27);
    // Shift-Left from inside the text: one character, then the whole quote, never part of it.
    q.left(PrAppModifierFlag_Shift);
    CHECK(q.selection().anchor == 27 && q.caret() == 26);
    q.left(PrAppModifierFlag_Shift);
    CHECK(q.selection().anchor == 27 && q.caret() == 0);
    q.key(PrAppKey('C'), PrAppKeyCode_KeyC, style::kCommand);
    CHECK(q.copied == "> First paragraph of words.\n\na");
    CHECK(h.model.tab(0).draft == "> First paragraph of words.\n\nab");
    // Shift-Right back from the quote's start: the whole quote leaves the selection at once.
    q.right(PrAppModifierFlag_Shift);
    CHECK(q.selection().anchor == 27 && q.caret() == 26);
    // A cut of a selection with the quote in it takes the quote whole, and its Markdown is what is on the clipboard.
    q.left(PrAppModifierFlag_Shift);
    q.key(PrAppKey('X'), PrAppKeyCode_KeyX, style::kCommand);
    CHECK(q.copied == "> First paragraph of words.\n\na");
    CHECK(h.model.tab(0).draft == "b" && q.shown() == "b" && q.caret() == 0);
    // A paste of the Markdown puts the quote back, as a quote.
    h.push(textEvent(PrAppEventKind_Paste, PrStringView{q.copied.data(), q.copied.size()}));
    h.frame(); h.frame();
    CHECK(h.model.tab(0).draft == "> First paragraph of words.\n\nab");
    CHECK(q.shown() == "First paragraph of words.\nab");
}

// What is sent is what was sent before the quote was rendered: the same quote, taken the old way (the Markdown the
// prompt held) and the new (a double-click, then the reply typed under it), goes as the same bytes.
void promptQuoteSendsTheSameBytes() {
    const std::string expected = "> First paragraph of words.\n\nWhy that one?";
    std::string before, now;
    {
        QuoteHarness q;
        q.h.model.set_draft(0, "> First paragraph of words.\n\nWhy that one?");
        q.h.view.prompted = ~std::size_t(0);
        q.h.frame();
        q.h.enter(); q.h.enter();
        CHECK(q.h.active().transcript.size() == 2);
        if (q.h.active().transcript.size() == 2) before = q.h.active().transcript.back().text;
    }
    {
        QuoteHarness q;
        q.doubleClick("First paragraph of words.");
        q.h.type("Why that one?");
        q.h.enter(); q.h.enter();
        CHECK(q.h.active().transcript.size() == 2);
        if (q.h.active().transcript.size() == 2) now = q.h.active().transcript.back().text;
    }
    if (now != before) std::fprintf(stderr, "  old %s\n  new %s\n", shown(before).c_str(), shown(now).c_str());
    CHECK(before == expected);
    CHECK(now == before);
}

// Text pasted into the prompt goes in as a double-click quote does (Glenn, 2026-12-05: "Can you make it when I cut and
// paste (even manually, via select drag and drag, and from other sources...) it comes in as a quote? This way double
// click quote, and cut and paste have the same exact feel."): the same draft and the same caret, the one code path
// (quoteIntoPrompt). A text drop arrives as this same paste (main.cpp View::dropText). ui_flags.paste_as_quote off
// pastes as typed; a large paste is still an attachment; a quote's own Markdown pasted back stays itself.
void pasteQuotesAsADoubleClickDoes() {
    const auto pasteInto = [](QuoteHarness& q, const std::string& text) {
        const PrAppEvent e = textEvent(PrAppEventKind_Paste, PrStringView{text.data(), text.size()});
        if (!q.host.event(e)) q.h.push(e);
        q.h.frame(); q.h.frame();
    };
    for (const char* typed : {"", "Earlier words."}) {
        std::string clicked, pasted;
        uint32_t clickedCaret = 0, pastedCaret = 0;
        {
            QuoteHarness q;
            if (*typed) q.h.type(typed);
            q.doubleClick("First paragraph of words.");
            clicked = q.h.model.tab(0).draft;
            clickedCaret = q.caret();
        }
        {
            QuoteHarness q;
            if (*typed) q.h.type(typed);
            pasteInto(q, "First paragraph of words.");
            pasted = q.h.model.tab(0).draft;
            pastedCaret = q.caret();
            CHECK(q.h.view.promptQuoteBars.size() == 1);
        }
        CHECK(clicked == std::string(*typed ? "Earlier words.\n\n" : "") + "> First paragraph of words.\n\n");
        if (pasted != clicked) std::fprintf(stderr, "  clicked %s\n  pasted  %s\n", shown(clicked).c_str(), shown(pasted).c_str());
        CHECK(pasted == clicked);
        CHECK(pastedCaret == clickedCaret);
    }
    {
        // Every line quoted, as a double-click on a code block quotes its lines.
        QuoteHarness q;
        pasteInto(q, "one\ntwo\n\nthree\n");
        CHECK(q.h.model.tab(0).draft == "> one\n> two\n>\n> three\n\n");
    }
    {
        // A quote's own Markdown (a cut of the prompt's quote) goes back as it was, not quoted twice.
        QuoteHarness q;
        pasteInto(q, "> First paragraph of words.\n\n");
        CHECK(q.h.model.tab(0).draft == "> First paragraph of words.\n\n");
    }
    {
        // Off: pasted as typed.
        QuoteHarness q;
        q.h.view.windowApp.surface.flags.paste_as_quote = false;
        pasteInto(q, "First paragraph of words.");
        CHECK(q.h.model.tab(0).draft == "First paragraph of words.");
    }
    // A link alone goes in plain (Glenn, 2026-12-05: "OK an exception. When I paste a link, it'd by nice if it weren't
    // quoted...."): one link, as the transcript finds links (chatLinks), with nothing beside it on its one line, the
    // whitespace around it left out. A link among words, or two on two lines, is quoted as any paste. Plants: no
    // exception (the bare link is quoted); a regex of its own that takes "see https://x" (quoted no more).
    for (const char* link : {"https://example.com/a?b=1", "https://example.com/a?b=1\n", "  http://example.com/x  \r\n"}) {
        QuoteHarness q;
        q.h.type("Look: ");
        pasteInto(q, link);
        std::string want = link;
        want = want.substr(want.find_first_not_of(" "));
        want = want.substr(0, want.find_first_of(" \r\n"));
        if (q.h.model.tab(0).draft != "Look: " + want)
            std::fprintf(stderr, "  link %s -> %s\n", shown(link).c_str(), shown(q.h.model.tab(0).draft).c_str());
        CHECK(q.h.model.tab(0).draft == "Look: " + want);
        CHECK(q.h.view.promptQuoteBars.empty());
    }
    {
        QuoteHarness q;
        pasteInto(q, "see https://example.com/a");
        CHECK(q.h.model.tab(0).draft == "> see https://example.com/a\n\n");
    }
    {
        QuoteHarness q;
        pasteInto(q, "https://example.com/a\nhttps://example.com/b\n");
        CHECK(q.h.model.tab(0).draft == "> https://example.com/a\n> https://example.com/b\n\n");
    }
    {
        // ui_flags.paste_link_plain off: a link is quoted as any paste.
        QuoteHarness q;
        q.h.view.windowApp.surface.flags.paste_link_plain = false;
        pasteInto(q, "https://example.com/a");
        CHECK(q.h.model.tab(0).draft == "> https://example.com/a\n\n");
    }
    {
        // A paste past the preview size is an attachment, as before, and nothing goes into the draft.
        QuoteHarness q;
        const std::string big(q.host.pastePreviewBytes + 10, 'x');
        pasteInto(q, big);
        CHECK(q.h.model.tab(0).draft.empty());
    }
}

// Several quotes each stay their own unit, in the order they were added, each with its own bar.
void promptQuotesKeepTheirOrder() {
    QuoteHarness q;
    auto& h = q.h;
    q.doubleClick("First paragraph of words.");
    q.doubleClick("Second reply line.");
    CHECK(h.model.tab(0).draft == "> First paragraph of words.\n\n> Second reply line.\n\n");
    CHECK(q.shown() == "First paragraph of words.\nSecond reply line.\n");
    CHECK(h.view.promptQuoteBars.size() == 2);
    if (h.view.promptQuoteBars.size() == 2)
        CHECK(h.bounds(h.view.promptQuoteBars[0]).bottom <= h.bounds(h.view.promptQuoteBars[1]).top + 1);
    // Each is its own unit: from the end, Left stops between them, and Delete there takes the second alone.
    q.left();
    CHECK(q.caret() == 26);
    q.left();
    CHECK(q.caret() == 0);
    q.right();
    CHECK(q.caret() == 26);
    q.del();
    CHECK(h.model.tab(0).draft == "> First paragraph of words.\n\n");
    // Added again, it goes after the first: the order they were added in.
    q.doubleClick("Second reply line.");
    q.doubleClick("First paragraph of words.");
    CHECK(h.model.tab(0).draft ==
          "> First paragraph of words.\n\n> Second reply line.\n\n> First paragraph of words.\n\n");
    CHECK(q.shown() == "First paragraph of words.\nSecond reply line.\nFirst paragraph of words.\n");
    CHECK(h.view.promptQuoteBars.size() == 3);
}

// A quote in any message of the transcript draws as the prompt draws one (Glenn, 2026-11-30: "Please show them in the
// same minimal solid | to the left of all the text style (not as a bubble) when pasted into output window as well."):
// a thin bar to the left of the quoted text, as tall as it, and no box, fill or outline around the quote, in the
// person's message and in the AI's reply alike; the text after the quote stays outside it.
void transcriptQuoteIsABarNotABox() {
    Harness h;
    h.model.append(0, {EntryKind::Person, "> Picked line.\n\nWhy that one?"});
    h.model.append(0, {EntryKind::AI, "You asked:\n\n> Quoted by the AI.\n\nHere is why."});
    h.frame(); h.frame();
    const std::vector<std::pair<const char*, const char*>> cases = {
        {"Picked line.", "Why that one?"}, {"Quoted by the AI.", "Here is why."}};
    for (const auto& [quotedText, after] : cases) {
        const auto leaf = h.findText(h.view.transcript, quotedText);
        CHECK(leaf);
        if (!leaf) continue;
        const auto drawn = transcriptQuote(h, leaf);
        if (!drawn.bar) std::fprintf(stderr, "  no bar beside \"%s\"\n", quotedText);
        CHECK(drawn.bar);
        if (!drawn.bar) continue;
        const auto bar = h.bounds(drawn.bar), line = h.bounds(leaf);
        CHECK(bar.right <= line.left && bar.right - bar.left >= 1 && bar.right - bar.left <= 12);
        // As tall as the quoted line's line box, on any face.
        const auto box = quoteLineBox(h, leaf, line);
        if (!(std::abs(bar.top - box.top) <= 1 && std::abs(bar.bottom - box.bottom) <= 1))
            std::fprintf(stderr, "  \"%s\": bar %.1f..%.1f, line box %.1f..%.1f\n", quotedText, bar.top, bar.bottom, box.top,
                         box.bottom);
        CHECK(std::abs(bar.top - box.top) <= 1 && std::abs(bar.bottom - box.bottom) <= 1);
        // No box: nothing from the quoted text up to the quote's row has a fill or an outline.
        for (auto n = leaf; n != kPrLayoutNodeNone; n = prLayoutNodeParent(h.tree, n)) {
            const auto d = decorationOf(h, n);
            const bool boxed = d.background != PrColor16{} ||
                (d.outlineStyle != PrDrawBorderStyle_None && prLayoutUnitToPx(d.outlineWidth) > 0);
            if (boxed) std::fprintf(stderr, "  a box around \"%s\"\n", quotedText);
            CHECK(!boxed);
            if (n == drawn.row) break;
        }
        CHECK(h.findText(drawn.row, after) == kPrLayoutNodeNone);
        CHECK(h.findText(h.view.transcript, after));
    }
}

// The transcript's quote and the prompt's take one look (view.cpp quoteLook): the same bar ink and width, and the
// same muted ink for the quoted text.
void transcriptQuoteLooksLikeThePrompts() {
    QuoteHarness q;
    auto& h = q.h;
    q.doubleClick("First paragraph of words.");
    h.model.append(0, {EntryKind::Person, "> Picked line.\n\nWhy that one?"});
    h.model.append(0, {EntryKind::AI, "> Quoted by the AI.\n\nHere is why."});
    h.frame(); h.frame();
    CHECK(h.view.promptQuoteBars.size() == 1);
    const auto leaf = q.leaf();
    CHECK(leaf);
    if (h.view.promptQuoteBars.size() != 1 || !leaf) return;
    const auto promptBar = decorationOf(h, h.view.promptQuoteBars[0]);
    const auto promptWidth = h.bounds(h.view.promptQuoteBars[0]).right - h.bounds(h.view.promptQuoteBars[0]).left;
    PrLayoutHighlight marks[16]{};
    const auto count = std::min<uint32_t>(prLayoutNodeHighlights(h.tree, leaf, marks, 16), 16);
    const auto muted = std::find_if(marks, marks + count, [](const PrLayoutHighlight& m) { return m.start == 0 && m.end == 25; });
    CHECK(muted != marks + count);
    if (muted == marks + count) return;
    for (const char* quotedText : {"Picked line.", "Quoted by the AI."}) {
        const auto text = h.findText(h.view.transcript, quotedText);
        CHECK(text);
        if (!text) continue;
        const auto drawn = transcriptQuote(h, text);
        CHECK(drawn.bar);
        if (!drawn.bar) continue;
        const auto bar = decorationOf(h, drawn.bar);
        const auto width = h.bounds(drawn.bar).right - h.bounds(drawn.bar).left;
        const bool same = bar.background == promptBar.background && near(width, promptWidth) &&
            inkOf(h, prLayoutNodeParent(h.tree, text)) == muted->color;
        if (!same) std::fprintf(stderr, "  \"%s\" is not drawn as the prompt's quote\n", quotedText);
        CHECK(same);
    }
}

// The weight of the font a text node draws in: the first font in the styles from its parent up.
float weightOf(const Harness& h, PrLayoutNode text) {
    for (auto n = prLayoutNodeParent(h.tree, text); n != kPrLayoutNodeNone; n = prLayoutNodeParent(h.tree, n)) {
        const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
        if (PrTextFont* font = prLayoutFontStyleRecord(h.tree, record.groups[PrLayoutGroup_Font]).font)
            return float(prTextFontStyle(font).weight);
    }
    return 0.f;
}

// The text leaves under `node`, in order.
void leavesUnder(const Harness& h, PrLayoutNode node, std::vector<PrLayoutNode>& out) {
    if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) { out.push_back(node); return; }
    for (auto n = prLayoutNodeFirstChild(h.tree, node); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(h.tree, n))
        leavesUnder(h, n, out);
}

// Quoted text is the regular weight, in the prompt and in the person's sent bubble, as in the AI's (Glenn, 2026-11-30:
// "Please do not do quoted text in bold when i double click in my prompt window, nor in my bubble after i go enter");
// what the person types outside the quote is the regular weight too. One style (view.cpp quoteLook) gives the quote to all three.
void quoteTextIsTheRegularWeight() {
    QuoteHarness q;
    auto& h = q.h;
    q.doubleClick("First paragraph of words.");
    h.type("Why?");
    h.frame(); h.frame();
    h.model.append(0, {EntryKind::Person, "> Picked line.\n\nWhy that one?"});
    h.model.append(0, {EntryKind::AI, "> Quoted by the AI.\n\nHere is why."});
    h.frame(); h.frame();
    std::vector<PrLayoutNode> leaves;
    leavesUnder(h, h.view.prompt, leaves);
    CHECK(leaves.size() == 2);
    if (leaves.size() != 2) return;
    const auto inPrompt = weightOf(h, leaves[0]), typed = weightOf(h, leaves[1]);
    const auto sent = h.findText(h.view.transcript, "Picked line."), sentReply = h.findText(h.view.transcript, "Why that one?");
    const auto ai = h.findText(h.view.transcript, "Quoted by the AI.");
    CHECK(sent && sentReply && ai);
    if (!sent || !sentReply || !ai) return;
    const auto inBubble = weightOf(h, sent), reply = weightOf(h, sentReply), inAI = weightOf(h, ai);
    if (!(inPrompt == typed && inBubble == reply && inBubble == inAI && inPrompt == inAI))
        std::fprintf(stderr, "  weights: prompt quote %g, typed %g, sent quote %g, sent reply %g, AI quote %g\n",
                     double(inPrompt), double(typed), double(inBubble), double(reply), double(inAI));
    CHECK(inPrompt == typed);       // the typed text is the regular weight, as the quote is
    CHECK(inBubble == reply);       // so in the sent bubble
    CHECK(inBubble == inAI);        // and the AI's quote and the person's are one weight
    CHECK(inPrompt == inAI);        // as is the prompt's
}

// The person's own text is the regular weight in the prompt and in the sent bubble. A markdown strong span in each
// stays bold. A quote stays the regular weight (quoteRole).
void personTextIsTheRegularWeight() {
    QuoteHarness q;
    auto& h = q.h;
    q.doubleClick("First paragraph of words.");
    h.type("plain **strong** tail");
    h.frame();
    h.frame();
    const float regular = h.look.ui.normal_weight;
    const float bold = h.look.ui.bold_weight;
    const auto faces = promptFaces(h);
    const auto quoted = faceFor(faces, "First paragraph of words.");
    const auto plain = faceFor(faces, "\nplain ");
    const auto strong = faceFor(faces, "strong");
    const auto tail = faceFor(faces, " tail");
    auto say = [&](const char* where, const std::optional<LeafFace>& face) {
        if (!face) std::fprintf(stderr, "  %s missing\n", where);
        else std::fprintf(stderr, "  %s weight %g slope %d\n", where, double(face->style.weight), int(face->style.slope));
    };
    if (!(quoted && plain && strong && tail &&
          quoted->style.weight == regular && upright(quoted) &&
          plain->style.weight == regular && upright(plain) &&
          strong->style.weight == bold && upright(strong) &&
          tail->style.weight == regular && upright(tail))) {
        say("prompt quote", quoted);
        say("prompt plain", plain);
        say("prompt strong", strong);
        say("prompt tail", tail);
        std::fprintf(stderr, "  prompt leaves:");
        for (const auto& f : faces) std::fprintf(stderr, " [%s]", f.text.c_str());
        std::fprintf(stderr, "\n");
    }
    CHECK(quoted && quoted->style.weight == regular && upright(quoted));
    CHECK(plain && plain->style.weight == regular && upright(plain));
    CHECK(strong && strong->style.weight == bold && upright(strong));
    CHECK(tail && tail->style.weight == regular && upright(tail));
    h.model.append(0, {EntryKind::Person, "> Quoted line.\n\nplain **strong** tail"});
    h.frame();
    h.frame();
    const auto sentQuote = h.findText(h.view.transcript, "Quoted line.");
    const auto sentPlain = h.findText(h.view.transcript, "plain ");
    const auto sentStrong = h.findText(h.view.transcript, "strong");
    const auto sentTail = h.findText(h.view.transcript, " tail");
    auto sayNode = [&](const char* where, PrLayoutNode node) {
        if (!node) std::fprintf(stderr, "  %s missing\n", where);
        else {
            const auto face = leafFace(h, node);
            std::fprintf(stderr, "  %s weight %g slope %d\n", where, double(face.style.weight), int(face.style.slope));
        }
    };
    const bool sentOk = sentQuote && sentPlain && sentStrong && sentTail &&
        weightOf(h, sentQuote) == regular && upright(leafFace(h, sentQuote)) &&
        weightOf(h, sentPlain) == regular && upright(leafFace(h, sentPlain)) &&
        weightOf(h, sentStrong) == bold && upright(leafFace(h, sentStrong)) &&
        weightOf(h, sentTail) == regular && upright(leafFace(h, sentTail));
    if (!sentOk) {
        sayNode("sent quote", sentQuote);
        sayNode("sent plain", sentPlain);
        sayNode("sent strong", sentStrong);
        sayNode("sent tail", sentTail);
    }
    CHECK(sentQuote && weightOf(h, sentQuote) == regular && upright(leafFace(h, sentQuote)));
    CHECK(sentPlain && weightOf(h, sentPlain) == regular && upright(leafFace(h, sentPlain)));
    CHECK(sentStrong && weightOf(h, sentStrong) == bold && upright(leafFace(h, sentStrong)));
    CHECK(sentTail && weightOf(h, sentTail) == regular && upright(leafFace(h, sentTail)));
}

// The quote's bar stands on the prompt's one left edge, the caret's, and nothing sits in the padding left of it; the
// quoted text starts after the bar and its gap, on every line it wraps to (Glenn, 2026-11-30: "The quote in the prompt
// should align left with the cursor, not be set back further left." and "align the line left with left edge of
// cursor"). The sent bubble's bar stands on the left edge of the bubble's text.
void quoteBarStandsOnTheTextEdge() {
    const std::string longQuote = "Quoted words that run on and on until they have to wrap onto a second line and then a third "
        "line of the prompt, which must start after the bar every time, wrapped or not, and never under it.";
    QuoteHarness q;
    auto& h = q.h;
    h.model.append(0, {EntryKind::AI, longQuote});
    h.frame(); h.frame();
    q.doubleClick(longQuote.c_str());
    h.type("Why?");
    h.frame(); h.frame();
    CHECK(h.view.promptQuoteBars.size() == 1);
    std::vector<PrLayoutNode> leaves;
    leavesUnder(h, h.view.prompt, leaves);
    CHECK(leaves.size() == 2);
    if (h.view.promptQuoteBars.size() != 1 || leaves.size() != 2) return;
    const auto bar = h.bounds(h.view.promptQuoteBars[0]);
    // The caret's left edge: where the typed text starts, after the line feed that ends the quote.
    PrLayoutRect caret{};
    CHECK(prLayoutNodeTextCaret(h.tree, leaves[1], 1, PrLayoutTextAffinity_Downstream, PrLayoutCoordinates_Viewport, &caret));
    const auto cursorLeft = prLayoutRectToPx(caret).left;
    if (!near(bar.left, cursorLeft)) std::fprintf(stderr, "  the bar is at %g, the cursor at %g\n", double(bar.left), double(cursorLeft));
    CHECK(near(bar.left, cursorLeft));
    // Every line of the quote starts past the bar, at the one indent. A line can be more than one box (the space a line
    // wraps at is a box of its own past the last word, as DejaVu Sans's widths showed): a line starts at its leftmost.
    PrLayoutRect boxes[16]{};
    const auto count = std::min<uint32_t>(prLayoutNodeTextRangeBoxes(h.tree, leaves[0], 0,
        uint32_t(prLayoutNodeText(h.tree, leaves[0]).size), PrLayoutCoordinates_Viewport, boxes, 16), 16);
    std::vector<PrRect> lines;
    for (uint32_t i = 0; i < count; ++i) {
        const auto r = prLayoutRectToPx(boxes[i]);
        if (!lines.empty() && std::fabs(lines.back().top - r.top) < 1) lines.back().left = std::min(lines.back().left, r.left);
        else lines.push_back(r);
    }
    CHECK(lines.size() >= 2);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto left = lines[i].left;
        if (!(left >= bar.right && near(left, lines[0].left)))
            std::fprintf(stderr, "  line %zu starts at %g, the bar ends at %g\n", i, double(left), double(bar.right));
        CHECK(left >= bar.right && near(left, lines[0].left));
    }
    // Sent, the bar is on the left edge of the bubble's text: the reply under it starts where the bar does.
    h.model.append(0, {EntryKind::Person, "> Picked line.\n\nWhy that one?"});
    h.frame(); h.frame();
    const auto picked = h.findText(h.view.transcript, "Picked line."), reply = h.findText(h.view.transcript, "Why that one?");
    CHECK(picked && reply);
    if (!picked || !reply) return;
    const auto drawn = transcriptQuote(h, picked);
    CHECK(drawn.bar);
    if (!drawn.bar) return;
    if (!near(h.bounds(drawn.bar).left, h.bounds(reply).left))
        std::fprintf(stderr, "  the sent bar is at %g, the bubble's text at %g\n", double(h.bounds(drawn.bar).left), double(h.bounds(reply).left));
    CHECK(near(h.bounds(drawn.bar).left, h.bounds(reply).left));
    CHECK(h.bounds(picked).left >= h.bounds(drawn.bar).right);
}

// The distance between the first two lines of a text node, in px, or zero if it has one line.
float linePitch(const Harness& h, PrLayoutNode text, PrLayoutCoordinates coords = PrLayoutCoordinates_Viewport) {
    PrLayoutRect lines[16]{};
    const auto count = std::min<uint32_t>(prLayoutNodeTextRangeBoxes(h.tree, text, 0,
        uint32_t(prLayoutNodeText(h.tree, text).size), coords, lines, 16), 16);
    float first = 0, second = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const auto top = prLayoutRectToPx(lines[i]).top;
        if (i == 0) first = top;
        else if (top > first + 1) { second = top; break; }
    }
    return second > 0 ? second - first : 0.f;
}

// The size of the font a text node draws in.
float fontSizeOf(const Harness& h, PrLayoutNode text) {
    for (auto n = prLayoutNodeParent(h.tree, text); n != kPrLayoutNodeNone; n = prLayoutNodeParent(h.tree, n)) {
        const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
        if (PrTextFont* font = prLayoutFontStyleRecord(h.tree, record.groups[PrLayoutGroup_Font]).font)
            return prTextFontStyle(font).size;
    }
    return 0.f;
}

// A quote's wrapped lines are closer than the body text's: ui_style quote_line_pitch times the quote's font size, in the
// prompt, in the person's bubble and in the AI's reply, while the body keeps its own pitch (Glenn, 2026-11-30: "Less
// vertical spacing between quote text").
void quoteLinesAreSpacedAsBodyText() {
    std::string words = "Words that run on and on until they have to wrap onto a second line of the bubble and then "
        "a third one, so that the pitch between lines can be measured.";
    words += " " + words + " " + words;
    QuoteHarness q;
    auto& h = q.h;
    h.extent = h.view.extent = {900, 3000};     // tall enough that every message is in view
    h.model.append(0, {EntryKind::AI, "Plain AI words " + words + " end of the AI's plain paragraph."});
    h.model.append(0, {EntryKind::Person, "> " + words + "\n\nPlain person words " + words + " end of the person's paragraph."});
    h.model.append(0, {EntryKind::AI, "> " + words + "\n\nAnd the AI's reply."});
    h.frame(); h.frame();
    const auto plainAI = textStarting(h.tree, h.view.transcript, "Plain AI words");
    const auto plainPerson = textStarting(h.tree, h.view.transcript, "Plain person words");
    CHECK(plainAI && plainPerson);
    if (!plainAI || !plainPerson) return;
    const auto body = linePitch(h, plainAI), person = linePitch(h, plainPerson);
    CHECK(body > 0 && person > 0);
    // Every quote in the transcript: the texts that are exactly the quoted words.
    std::vector<PrLayoutNode> all;
    leavesUnder(h, h.view.transcript, all);
    int seen = 0;
    for (const auto leaf : all) {
        const auto t = prLayoutNodeText(h.tree, leaf);
        // The quoted words, or their opening when an orphan break draws the AI's quote as two leaves (its first holds
        // every line but the last, more than enough to measure the pitch).
        const std::string_view text(t.data, t.size);
        if (text.size() < words.size() / 2 || !std::string_view(words).starts_with(text)) continue;
        ++seen;
        const auto pitch = linePitch(h, leaf), want = fontSizeOf(h, leaf) * h.look.ui.quote_line_pitch;
        if (!near(pitch, want)) std::fprintf(stderr, "  a quote's line pitch is %g, quote_line_pitch makes it %g\n", double(pitch), double(want));
        CHECK(near(pitch, want) && pitch < body);
    }
    CHECK(seen == 2);
    // In the prompt.
    h.model.set_draft(0, "> " + words + "\n\n");
    h.frame(); h.frame();
    std::vector<PrLayoutNode> leaves;
    leavesUnder(h, h.view.prompt, leaves);
    CHECK(!leaves.empty());
    if (leaves.empty()) return;
    const auto inPrompt = linePitch(h, leaves[0]), want = fontSizeOf(h, leaves[0]) * h.look.ui.quote_line_pitch;
    if (!near(inPrompt, want)) std::fprintf(stderr, "  the prompt's quote line pitch is %g, quote_line_pitch makes it %g\n", double(inPrompt), double(want));
    CHECK(near(inPrompt, want) && inPrompt < body);
}

// The line boxes of a text leaf, in px, one per line (the boxes of one line merged).
std::vector<PrRect> lineRects(const Harness& h, PrLayoutNode text) {
    PrLayoutRect boxes[64]{};
    const auto count = std::min<uint32_t>(prLayoutNodeTextRangeBoxes(h.tree, text, 0,
        uint32_t(prLayoutNodeText(h.tree, text).size), PrLayoutCoordinates_Viewport, boxes, 64), 64);
    std::vector<PrRect> lines;
    for (uint32_t i = 0; i < count; ++i) {
        const auto r = prLayoutRectToPx(boxes[i]);
        if (!lines.empty() && std::fabs(lines.back().top - r.top) < 1) {
            lines.back().left = std::min(lines.back().left, r.left);
            lines.back().right = std::max(lines.back().right, r.right);
            lines.back().bottom = std::max(lines.back().bottom, r.bottom);
        } else {
            lines.push_back(r);
        }
    }
    return lines;
}

// The ancestor of `leaf` that stands beside `row` (a child of the same parent): the block a paragraph after or before a
// quote makes in its message's paragraphs.
PrLayoutNode besideRow(const Harness& h, PrLayoutNode row, PrLayoutNode leaf) {
    const auto parent = prLayoutNodeParent(h.tree, row);
    for (auto n = leaf; n != kPrLayoutNodeNone; n = prLayoutNodeParent(h.tree, n))
        if (prLayoutNodeParent(h.tree, n) == parent) return n;
    return kPrLayoutNodeNone;
}

// A quote stands one quote gap (ui_style bubble_padding_y, the space a person's bubble leaves above a quote that starts
// it) from the text above and below it, never a paragraph's whole blank line (line_pitch), in a person's sent and
// queued bubbles and an AI's reply alike; a bubble holding only a quote has it as far from its bottom as from its top;
// two quotes in a row stay one quote, its inner spacing its own. The prompt holding a quote a double-click put there
// leaves the same gap under it, the caret's line right after it with no empty line, the area tall enough to show the
// line typed there, and the bubble it is sent as shows the gap the prompt showed (Glenn, 2026-12-01: "This is too much
// vertical space", and "Can you also have the same spacing, in the prompt window, under the quote. When I double click
// to paste."). Plant: Part::Paragraphs' line_pitch around a quote (a blank line under it), or the prompt's quote with no
// gap under it.
void quoteStandsOneGapFromItsText() {
    const auto close = [](float a, float b) { return std::fabs(a - b) <= 1.f; };
    {
        Harness h;
        h.extent = h.view.extent = {900, 2400};
        const float k = h.look.ui.scale(h.look.textSteps);
        const float gap = h.look.ui.bubble_padding_y * k;
        h.model.append(0, {EntryKind::Person, "> Lanes: 24 beats 32.\n\nWhy?"});
        h.model.append(0, {EntryKind::Person, "> Only the quote."});
        h.model.append(0, {EntryKind::Person, "Before the quote.\n\n> Quoted after text."});
        h.model.append(0, {EntryKind::Person, "> First quote.\n\n> Second quote."});
        h.model.append(0, {EntryKind::AI, "> The AI's quoted line.\n\nThe AI's paragraph after it."});
        h.model.set_draft(0, "> Queued quote.\n\nQueued reply.");
        CHECK(h.model.queue(0));
        for (int i = 0; i < 4; ++i) h.frame();
        // The space from a quote's row to the paragraph below it, or from the paragraph above it.
        const auto below = [&](const char* quoted, const char* text) {
            const auto row = transcriptQuoteRow(h, h.findTextStarting(h.view.transcript, quoted));
            const auto block = row ? besideRow(h, row, h.findTextStarting(h.view.transcript, text)) : kPrLayoutNodeNone;
            CHECK(row && block);
            return row && block ? h.bounds(block).top - h.bounds(row).bottom : -1.f;
        };
        for (const auto& [quoted, text] : {std::pair{"Lanes: 24", "Why?"}, std::pair{"The AI's quoted", "The AI's paragraph"},
                std::pair{"Queued quote", "Queued reply"}}) {
            const float measured = below(quoted, text);
            if (!close(measured, gap)) std::fprintf(stderr, "  %s: %g under the quote, one quote gap is %g\n", text, double(measured), double(gap));
            CHECK(close(measured, gap));
        }
        {
            const auto row = transcriptQuoteRow(h, h.findTextStarting(h.view.transcript, "Quoted after text"));
            const auto block = row ? besideRow(h, row, h.findTextStarting(h.view.transcript, "Before the quote")) : kPrLayoutNodeNone;
            CHECK(row && block);
            if (row && block) {
                const float measured = h.bounds(row).top - h.bounds(block).bottom;
                if (!close(measured, gap)) std::fprintf(stderr, "  %g over the quote, one quote gap is %g\n", double(measured), double(gap));
                CHECK(close(measured, gap));
            }
        }
        {
            const auto leaf = h.findTextStarting(h.view.transcript, "Only the quote");
            const auto row = transcriptQuoteRow(h, leaf);
            PrLayoutNode bubble = kPrLayoutNodeNone;
            for (const auto entry : h.entries())
                if (h.findTextStarting(entry, "Only the quote")) bubble = prLayoutNodeFirstChild(h.tree, entry);
            CHECK(row && bubble);
            if (row && bubble) {
                const auto r = h.bounds(row), b = h.bounds(bubble);
                if (!close(r.top - b.top, b.bottom - r.bottom))
                    std::fprintf(stderr, "  a quote alone: %g above it, %g below\n", double(r.top - b.top), double(b.bottom - r.bottom));
                CHECK(close(r.top - b.top, b.bottom - r.bottom));
            }
        }
        // Two quotes in a row are one quote: one row, one bar.
        const auto first = transcriptQuoteRow(h, h.findTextStarting(h.view.transcript, "First quote"));
        CHECK(first && first == transcriptQuoteRow(h, h.findTextStarting(h.view.transcript, "Second quote")));
    }
    {
        QuoteHarness q;
        auto& h = q.h;
        h.extent = h.view.extent = {900, 1400};
        h.frame(); h.frame();
        q.doubleClick("First paragraph of words.");
        CHECK(h.model.tab(0).draft == "> First paragraph of words.\n\n");
        CHECK(q.shown() == "First paragraph of words.\n");     // the caret's line right under it: no empty line
        h.type("Because");
        h.frame(); h.frame();
        CHECK(q.shown() == "First paragraph of words.\nBecause");
        // The line bottom of the quote and top of the typed line, in the prompt and then in the bubble it is sent as.
        const auto lineGap = [&](PrLayoutNode root) {
            const auto quoted = textStarting(h.tree, root, "First paragraph of words.");
            const auto typed = h.findText(root, "\nBecause") ? h.findText(root, "\nBecause") : h.findText(root, "Because");
            CHECK(quoted && typed);
            if (!quoted || !typed) return -1.f;
            const auto a = lineRects(h, quoted), b = lineRects(h, typed);
            CHECK(!a.empty() && !b.empty());
            return a.empty() || b.empty() ? -1.f : b.back().top - a.back().bottom;
        };
        const float prompt = lineGap(h.view.prompt);
        // The area shows the typed line whole: the text ends inside it.
        const auto text = prLayoutNodeFirstChild(h.tree, h.view.prompt);
        CHECK(text && h.bounds(text).bottom <= h.bounds(h.view.prompt).bottom + 0.5f);
        h.enter(); h.enter();
        CHECK(h.active().transcript.size() == 2);
        CHECK(h.active().transcript.back().text == "> First paragraph of words.\n\nBecause");
        h.frame(); h.frame();
        PrLayoutNode sent = kPrLayoutNodeNone;
        for (const auto entry : h.entries()) if (h.findText(entry, "Because")) sent = entry;
        CHECK(sent);
        const float bubble = sent ? lineGap(sent) : -1.f;
        if (!close(prompt, bubble)) std::fprintf(stderr, "  under the quote: %g in the prompt, %g in the bubble sent\n", double(prompt), double(bubble));
        CHECK(prompt > 0 && close(prompt, bubble));
    }
}

// A reply as Rowan writes one: a heading, a paragraph, a list with a nested item, a paragraph after it, a bold lead-in
// over a table, and a code block; and the /info card (policy/rules/server/conversation.star, its shape today).
constexpr const char* kSpacingReply =
    "Intro line before the heading.\n\n"
    "## Findings\n\n"
    "The ring keeps four slots.\n\n"
    "- First item in the list\n"
    "- Second item in the list\n"
    "  - Nested item under it\n"
    "- Third item in the list\n\n"
    "Paragraph after the list.\n\n"
    "**Bold lead-in**\n\n"
    "| Cell head | Other head |\n|---|---|\n| Cell one | Cell two |\n\n"
    "```\ncode line one\n```";
constexpr const char* kSpacingInfo =
    "**Session info**\n\n- **AI:** ada\n- **Pronouns:** she/her\n- **Harness:** claude\n"
    "- **Account:** ada@example.com (signed in)\n- **Model:** `opus` → `claude-opus-5-5`\n- **Effort:** medium\n"
    "- **Repository:** [https://github.com/example/ring](https://github.com/example/ring)\n\n"
    "**Working directories**\n\n- `/work/ring`\n- `/work/ring-tools`";

struct MarkdownGaps {
    float aboveHeading = -1, belowHeading = -1, leadIntoList = -1, item = -1, nested = -1, nestedIndent = -1,
        afterList = -1, belowBoldLeadIn = -1, tableCellTop = -1, aboveCode = -1;
    float infoBelowTitle = -1, infoRow = -1, infoAboveSection = -1, infoBelowSection = -1;
};

// Each gap of kSpacingReply and kSpacingInfo as drawn: from the bottom of one text's line box to the top of the next.
// `before` sets the spacing of the window before 2026-12-03 (every block a line apart, list items 0.4 lines).
MarkdownGaps markdownGaps(Harness& h, bool before) {
    // The policy's style, as config.json gives it (the window takes its look from it each frame).
    auto& style = h.view.windowApp.transcriptStyle;
    if (before) {
        style.headingGapLines = style.leadGapLines = 1;
        style.listItemGapLines = 0.4f;
    }
    h.extent = h.view.extent = {1400, 2600};
    h.model.append(0, {EntryKind::Person, "/info"});
    h.model.append(0, {EntryKind::Notice, kSpacingInfo});
    h.model.append(0, {EntryKind::AI, kSpacingReply});
    for (int i = 0; i < 4; ++i) h.frame();
    const auto t = h.view.transcript;
    const auto box = [&](const char* text) {
        const auto leaf = h.findTextStarting(t, text);
        CHECK(leaf);
        return leaf ? h.bounds(leaf) : PrRect{};
    };
    const auto gap = [&](const char* a, const char* b) { return box(b).top - box(a).bottom; };
    // The same between line boxes, for a row whose text is in the code face: an inline code span stands on its
    // paragraph's line, as tall as the body face's (its strut, here an /info label's text box), so its own text box is
    // shorter than its line by as much as the faces differ (DejaVu Sans Mono under DejaVu Sans by 4 px; Consolas under
    // Segoe UI on Windows by 13, which put the gap under "Working directories" past half the gap above it). Each box is
    // taken as its line, centred where its text is and at least the strut tall.
    const auto lineGap = [&](const char* a, const char* b) {
        const auto first = box(a), second = box(b), strut = box("AI");
        const float tall = strut.bottom - strut.top;
        const float lineA = std::max(first.bottom - first.top, tall), lineB = std::max(second.bottom - second.top, tall);
        return (second.top + second.bottom) / 2 - (first.top + first.bottom) / 2 - (lineA + lineB) / 2;
    };
    MarkdownGaps g;
    g.aboveHeading = gap("Intro line", "Findings");
    g.belowHeading = gap("Findings", "The ring keeps");
    g.leadIntoList = gap("The ring keeps", "First item");
    g.item = gap("First item", "Second item");
    g.nested = gap("Second item", "Nested item");
    g.nestedIndent = box("Nested item").left - box("Second item").left;
    g.afterList = gap("Third item", "Paragraph after");
    g.belowBoldLeadIn = gap("Bold lead-in", "Cell head");
    g.tableCellTop = box("Cell one").top - box("Cell head").bottom;
    g.aboveCode = gap("Cell one", "code line one");
    g.infoBelowTitle = gap("Session info", "AI") ;
    g.infoRow = gap("AI", "Pronouns");
    g.infoAboveSection = gap("https://github", "Working directories");
    g.infoBelowSection = lineGap("Working directories", "/work/ring");
    return g;
}

void printGaps(const char* name, const MarkdownGaps& g) {
    std::printf("%s: above heading %.1f, below heading %.1f, paragraph to list %.1f, item to item %.1f, item to nested %.1f, "
        "nested indent %.1f, list to paragraph %.1f, bold lead-in to table %.1f, table header to row %.1f, table to code %.1f; "
        "/info: title to first row %.1f, row to row %.1f, above a section %.1f, section title to its first row %.1f\n", name,
        double(g.aboveHeading), double(g.belowHeading), double(g.leadIntoList), double(g.item), double(g.nested),
        double(g.nestedIndent), double(g.afterList), double(g.belowBoldLeadIn), double(g.tableCellTop), double(g.aboveCode),
        double(g.infoBelowTitle), double(g.infoRow), double(g.infoAboveSection), double(g.infoBelowSection));
}

// A heading belongs to what is under it (Glenn, 2026-12-03: "I dislike the big spaces between the headings and the
// bulleted lists", "they don't feel \"connected\""): in an AI's reply and in the /info card alike, the space under a
// heading (a `#` line or a line bold throughout) is well under the space above it, a paragraph leads into its list
// closer than a paragraph's blank line, list items are evenly and tightly spaced, a list stands a blank line from the
// paragraph after it, and every other block keeps the blank line. The /info card is a grid: its labels share one left
// edge, its values another, right of every label. Plant: Part::Paragraphs' line_pitch under a heading (spaceAbove
// gone), or /info drawn as Markdown again.
void markdownHeadingsHoldTheirContent() {
    Harness old;
    const auto was = markdownGaps(old, true);
    printGaps("before", was);
    Harness h;
    const auto g = markdownGaps(h, false);
    printGaps("after", g);
    const float k = h.look.ui.scale(h.look.textSteps), pitch = h.look.ui.line_pitch * k;
    const auto near = [](float a, float b) { return std::fabs(a - b) <= 1.5f; };
    CHECK(g.belowHeading < g.aboveHeading / 2);
    CHECK(g.belowBoldLeadIn < g.aboveHeading * 0.75f);     // the table's cell padding is under it too
    CHECK(g.leadIntoList < pitch && g.leadIntoList > g.belowHeading);
    CHECK(near(g.item, g.nested) && g.item < pitch / 2);
    CHECK(g.nestedIndent > 0);
    // Every other gap as it was: above a heading, after a list, a table's rows, the code block, the nested indent.
    CHECK(near(g.afterList, was.afterList) && near(g.aboveHeading, was.aboveHeading) && near(g.aboveCode, was.aboveCode));
    CHECK(near(g.tableCellTop, was.tableCellTop) && near(g.nestedIndent, was.nestedIndent));
    CHECK(g.belowHeading < was.belowHeading && g.leadIntoList < was.leadIntoList && g.item < was.item);
    CHECK(g.infoBelowTitle < g.infoAboveSection / 2 && g.infoBelowSection < g.infoAboveSection / 2);
    CHECK(g.infoRow >= 0 && g.infoRow < pitch / 2);
    // The /info grid: no bullets, every label at one left edge, every value at one left edge right of all labels.
    for (const auto entry : h.entries())
        if (h.findTextStarting(entry, "Session info")) CHECK(!h.findTextStarting(entry, "•"));
    // Glenn's live reply (nexus 1.0.6): a bold label ending in a colon sits close over its list, as a heading does,
    // and the paragraph after the list keeps a paragraph's blank line, before and after.
    for (const bool before : {true, false}) {
        Harness l;
        if (before) l.view.windowApp.transcriptStyle.headingGapLines = 1;
        l.extent = l.view.extent = {1400, 1200};
        l.model.append(0, {EntryKind::AI, "**Likely outcomes:**\n\n* item one\n* item two\n\nNothing changes."});
        for (int i = 0; i < 4; ++i) l.frame();
        const auto at = [&](const char* text) {
            const auto leaf = l.findTextStarting(l.view.transcript, text);
            CHECK(leaf);
            return leaf ? l.bounds(leaf) : PrRect{};
        };
        const float into = at("item one").top - at("Likely outcomes").bottom;
        const float after = at("Nothing changes").top - at("item two").bottom;
        std::printf("%s: bold label to its list %.1f, list to the next paragraph %.1f\n", before ? "before" : "after",
            double(into), double(after));
        if (!before) CHECK(into < after / 2 && near(after, g.afterList));
    }
    const auto& labels = h.view.sessionInfoLabels;
    const auto& values = h.view.sessionInfoValues;
    CHECK(labels.size() == 7 && values.size() == 9);
    float labelsRight = 0;
    for (const auto node : labels) {
        CHECK(near(h.bounds(node).left, h.bounds(labels.front()).left));
        labelsRight = std::max(labelsRight, h.bounds(node).right);
    }
    for (size_t i = 0; i < labels.size() && i < values.size(); ++i) {
        CHECK(near(h.bounds(values[i]).left, h.bounds(values.front()).left));
        CHECK(h.bounds(values[i]).left > labelsRight);
        CHECK(near(h.bounds(values[i]).top, h.bounds(labels[i]).top));      // a label on its value's line
    }
    for (const char* label : {"AI", "Pronouns", "Harness", "Account", "Model", "Effort", "Repository"})
        CHECK(h.findText(h.view.transcript, label));
    for (const char* value : {"ada", "she/her", "claude", "ada@example.com", "opus", "claude-opus-5-5", "medium", "/work/ring"})
        CHECK(h.findTextStarting(h.view.transcript, value));
    // The facts the Markdown showed are all there: "(signed in)" and the arrow too.
    CHECK(h.findTextStarting(h.view.transcript, " (signed in)") || h.findTextStarting(h.view.transcript, "ada@example.com (signed in)"));
}

// kSpacingReply and the /info card drawn offscreen at 2x, at the spacing before and after 2026-12-03
// (`--markdown-spacing-shot <before.png> <after.png>`).
int markdownSpacingShot(const char* beforePng, const char* afterPng) {
    int failed = 0;
    for (const bool before : {true, false}) {
        Harness h;
        markdownGaps(h, before);
        h.extent = h.view.extent = {1100, 1500};
        for (int i = 0; i < 4; ++i) h.frame();
        OffscreenFrame frame(h.view, h.fonts, h.extent, 2, false);
        for (int i = 0; i < 4; ++i) frame.frame();
        failed += frame.write(before ? beforePng : afterPng, false) ? 0 : 1;
    }
    return failed ? 1 : 0;
}

// Glenn's case (2026-12-01: "This is too much vertical space"): an AI's line, the person's message quoting it with the
// reply under it, a quote alone, and the prompt holding the same line quoted by a double-click with one word typed under
// it, drawn offscreen at 2x (`--quote-gap-shot <out.png>`).
int quoteGapShot(const char* out) {
    Harness h;
    h.extent = h.view.extent = {900, 760};
    h.model.append(0, {EntryKind::AI, "Lanes: 24 beats 32."});
    h.model.append(0, {EntryKind::Person, "> Lanes: 24 beats 32.\n\nWhy?"});
    h.model.append(0, {EntryKind::Person, "> Only the quote."});
    h.frame(); h.frame();
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    const auto leaf = h.findText(h.view.transcript, "Lanes: 24 beats 32.");
    if (!leaf) return 1;
    const auto rect = h.bounds(leaf);
    auto e = pointerEvent(PrAppEventKind_PointerDown, {rect.right - 4, (rect.top + rect.bottom) / 2});
    e.pointer.clicks = 2;
    host.event(e); e.kind = PrAppEventKind_PointerUp; host.event(e);
    h.frame(); h.frame();
    h.type("Why?");
    h.frame(); h.frame();
    h.view.prompted = ~std::size_t(0);
    OffscreenFrame frame(h.view, h.fonts, h.extent, 2, false);
    for (int i = 0; i < 4; ++i) frame.frame();
    return frame.write(out, false) ? 0 : 1;
}

// A sent message with a quote and the reply typed under it, and an AI's reply holding a quote, drawn offscreen at 2x
// (`--transcript-quote-shot <sent.png> <ai.png>`).
int transcriptQuoteShot(const char* sent, const char* ai) {
    int failed = 0;
    for (int shot = 0; shot < 2; ++shot) {
        Harness h;
        h.extent = h.view.extent = {900, 560};
        if (shot == 0) {
            h.model.append(0, {EntryKind::AI, "The ring keeps four slots and reuses the oldest one when a fifth arrives, and the second reader agreed with every part of the reasoning behind it, which is body text on more than one line."});
            h.model.append(0, {EntryKind::Person, "> The ring keeps four slots and reuses the oldest one when a fifth arrives, and the second reader agreed with every part of the reasoning behind it, which is body text on more than one line.\n\nWhy four, and not eight, when the fifth arrives and the oldest is reused anyway?"});
        } else {
            h.model.append(0, {EntryKind::Person, "Can we ship the ring today?"});
            h.model.append(0, {EntryKind::AI, "You asked:\n\n> Can we ship the ring today?\n\nYes: the model and the tests are green."});
        }
        h.frame(); h.frame();
        OffscreenFrame frame(h.view, h.fonts, h.extent, 2, false);
        for (int i = 0; i < 4; ++i) frame.frame();
        failed += frame.write(shot == 0 ? sent : ai, false) ? 0 : 1;
    }
    return failed ? 1 : 0;
}

// The prompt with one quote and the reply typed under it, and with two quotes, drawn offscreen at 2x
// (`--prompt-quote-shot <one.png> <two.png>`).
int promptQuoteShot(const char* one, const char* two) {
    int failed = 0;
    for (int shot = 0; shot < 2; ++shot) {
        QuoteHarness q;
        q.h.extent = q.h.view.extent = {900, 420};
        q.h.frame(); q.h.frame();
        q.doubleClick("First paragraph of words.");
        if (shot == 0) q.h.type("Why that one, and not the second?");
        else q.doubleClick("Second reply line.");
        q.h.frame(); q.h.frame();
        q.h.view.prompted = ~std::size_t(0);     // the shot's own prompt takes the caret at the end, as the window's did
        OffscreenFrame frame(q.h.view, q.h.fonts, q.h.extent, 2, false);
        for (int i = 0; i < 4; ++i) frame.frame();
        failed += frame.write(shot == 0 ? one : two, false) ? 0 : 1;
    }
    return failed ? 1 : 0;
}

// A double-click quotes the block it lands on, whatever its kind (Glenn, 2026-11-30: "You double click on text in
// output window, it quotes it."): an AI's paragraph, a code block, a table, the person's message, a notice, a bus
// message and a work group, each as #213 quotes it, appended in turn.
void aDoubleClickQuotesEveryKindOfBlock() {
    Harness h;
    h.extent = h.view.extent = {1200, 1600};   // every block in sight
    h.model.append(0, {EntryKind::Person, "Can you show me the ring?"});
    h.model.append(0, {EntryKind::AI, "Here it is.\n\n```\nring.push(4);\nring.pop();\n```\n\n| Name | Size |\n|---|---|\n| ring buffer | 4 |"});
    h.model.append(0, {EntryKind::Notice, "The agent you started finished."});
    h.model.append(0, {EntryKind::Bus, "alex\nA note for the ring."});
    h.model.append(0, {EntryKind::Tool, "Bash: ssh hetzner1 uptime"});
    h.model.append(0, {EntryKind::Tool, "Grep: kRingCapacity in src/"});
    h.model.append(0, {EntryKind::AI, "Done."});
    h.frame();
    h.frame();
    FrameHost host;
    host.ui = h.ui; host.view = &h.view; host.model = &h.model;
    struct Case { const char* on; std::string quote; };
    const std::vector<Case> cases = {
        {"Here it is.", "Here it is."},
        {"ring.push(4);", "ring.push(4);\nring.pop();"},
        {"ring buffer", "ring buffer"},
        {"Can you show me the ring?", "Can you show me the ring?"},
        {"The agent you started finished.", "The agent you started finished."},
        {"A note for the ring.", "A note for the ring."},
        {"$ ssh hetzner1 uptime", "$ ssh hetzner1 uptime\nGrep: kRingCapacity in src/"},
    };
    for (const auto& c : cases) {
        h.model.set_draft(0, "");
        h.view.prompted = ~std::size_t(0);
        for (int i = 0; i < 90; ++i) h.frame();     // the prompt shrinks and the transcript's glide ends
        const auto leaf = h.findTextStarting(h.window(), c.on);
        CHECK(leaf);
        if (!leaf) continue;
        const PrRect r = h.bounds(leaf);
        doubleClick(host, h.ui, {r.left + 2, (r.top + r.bottom) / 2}, [&] { h.frame(); });
        const auto& draft = h.model.tab(0).draft;
        if (draft != quoteForPrompt(c.quote, "")) std::fprintf(stderr, "double-click on \"%s\" quoted \"%s\"\n", c.on, draft.c_str());
        CHECK(draft == quoteForPrompt(c.quote, ""));
    }
}

// Each tool call is one compact line: tool lines in a row stand together in one item of the column, each one line
// high however long its summary (cut at the column's edge, never wrapped), and close together.
void toolLinesAreOneCompactLine() {
    Harness h;
    h.model.append(0, Entry{EntryKind::AI, "Let me look."});
    h.model.append(0, Entry{EntryKind::Tool, "Bash: ls src"});
    h.model.append(0, Entry{EntryKind::Tool, "Read: " + std::string(400, 'x')});
    h.model.append(0, Entry{EntryKind::AI, "Done."});
    h.frame();
    h.frame();
    std::vector<PrLayoutNode> e = h.entries();
    CHECK(e.size() == 3);
    if (e.size() != 3) {
        return;
    }
    const TranscriptStyle& shipped = h.look.transcriptStyle;
    // The shipped tool_prompts and command_ink: a Bash line reads as a shell command, in the command ink.
    CHECK(shipped.toolPrompts.count("Bash") == 1 && shipped.toolPrompts.at("Bash") == "$ ");
    CHECK(shipped.commandInk && *shipped.commandInk == 0x86c5ff);
    CHECK(!h.hasText(h.window(), "Bash: ls src"));
    checkTextPaint(h, "$ ls src", 0x86c5ff, shipped.fill);
    auto readLeaf = prLayoutNodeNextSibling(h.tree, prLayoutNodeFirstChild(h.tree, e[1]));
    while (readLeaf && prLayoutNodeKind(h.tree, readLeaf) != PrLayoutNodeKind_Text)
        readLeaf = prLayoutNodeFirstChild(h.tree, readLeaf);
    CHECK(readLeaf);
    if (readLeaf) {
        const auto raw = prLayoutNodeText(h.tree, readLeaf);
        const std::string preview(raw.data, raw.size);
        CHECK(!preview.empty() && !preview.ends_with("…"));
        checkTextPaint(h, preview, shipped.toolInks.at("Read"), shipped.fill);
    }
    checkTextPaint(h, "Let me look.", shipped.ink, *shipped.panelFill);
    std::vector<PrLayoutNode> lines;
    for (PrLayoutNode n = prLayoutNodeFirstChild(h.tree, e[1]); n != kPrLayoutNodeNone;
            n = prLayoutNodeNextSibling(h.tree, n)) {
        const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
        if (prLayoutBoxStyleRecord(h.tree, record.groups[PrLayoutGroup_Box]).position != PrLayoutPosition_Absolute)
            lines.push_back(n);
    }
    CHECK(lines.size() == 2);
    PrRect column = h.bounds(prLayoutNodeFirstChild(h.tree, h.view.transcript));
    for (PrLayoutNode line : lines) {
        CHECK(near(h.height(line), style::kToolPitch));
        CHECK(h.bounds(line).right <= column.right + 0.5f);
    }
    if (lines.size() == 2) {
        CHECK(near(h.bounds(lines[1]).top - h.bounds(lines[0]).bottom, style::kToolGap));
    }
}

// The AI's text still growing shows after the transcript, as it grows, and goes when it closes (the transcript
// then holds it); the queue stays after it.
void growingTextShowsAfterTheTranscript() {
    Harness h;
    std::string growing;
    h.view.growing = [&](std::size_t id) -> const std::string* {
        return id == h.model.tab(0).id && !growing.empty() ? &growing : nullptr;
    };
    h.model.append(0, Entry{EntryKind::Person, "hi"});
    h.frame();
    CHECK(h.entries().size() == 1);
    growing = "Hel";
    h.frame();
    std::vector<PrLayoutNode> e = h.entries();
    CHECK(e.size() == 2 && h.hasText(e.back(), "Hel"));
    growing = "Hello, there";
    h.frame();
    e = h.entries();
    CHECK(e.size() == 2 && h.hasText(e.back(), "Hello, there"));
    h.model.set_draft(0, "later");
    h.model.queue(0);
    h.frame();
    e = h.entries();
    CHECK(e.size() == 3 && h.hasText(e[1], "Hello, there") && h.hasText(e[2], "later"));
    growing.clear();
    h.model.append(0, Entry{EntryKind::AI, "Hello, there."});
    h.frame();
    e = h.entries();
    CHECK(e.size() == 3 && h.hasText(e[1], "Hello, there.") && !h.hasText(e[1], "Hello, there"));
    h.commandDigit(2);
    CHECK(h.entries().empty());     // emma's tab: alex's growing text is alex's
}

// The state cursor: on its own line just under the last text, before the queue; the busy one breathes (its fill
// changes with the frame's time, and the window asks for frames while it shows); the others are steady; none without
// the hook or for None.
void stateCursorUnderTheLastText() {
    Harness h;
    h.model.append(0, Entry{EntryKind::AI, "Hello."});
    CursorState state = CursorState::None;
    h.view.cursor = [&](std::size_t) { return state; };
    h.frame();
    CHECK(h.entries().size() == 1 && !h.view.breathing && h.view.energyAnimating && windowWantsFrame(h.view));
    h.model.set_draft(0, "later");
    h.model.queue(0);
    unsigned agents = 1;
    h.view.activeAgents = [&](std::size_t) { return agents; };
    auto lamps = [&] {
        std::vector<PrLayoutNode> cells;
        for (auto n = prLayoutNodeFirstChild(h.tree, h.entries().at(1)); n != kPrLayoutNodeNone;
             n = prLayoutNodeNextSibling(h.tree, n)) cells.push_back(n);
        return cells;
    };
    state = CursorState::Busy;
    h.frame();
    CHECK(lamps().size() == 1 && h.view.breathing);
    const auto trough = fillOf(h, lamps().front());
    h.time += h.look.transcriptStyle.scannerSeconds / 2;
    h.frame();
    CHECK(fillOf(h, lamps().front()).b > trough.b + 0.2f);
    agents = 4;
    state = CursorState::Working;
    h.frame();
    // A change of the agents shows once it has held for scanner_count_hold (ScannerCount): until then the one lamp.
    CHECK(lamps().size() == 1);
    const double heard = h.time;
    while (h.time < heard + h.look.transcriptStyle.scannerCountHold + 1.0 / 60) h.frame();
    CHECK(lamps().size() == agents);
    // The agents came mid-cycle: the cycle under way finishes over the one lamp, and the next crosses all four
    // (scanner_glow.h), so phases count from the next cycle.
    auto blueAt = [&](double phase, unsigned cell) {
        h.time = h.view.scanners.at(h.view.scannerKey(h.model.tab(h.model.active()).id)).started +
            h.look.transcriptStyle.scannerSeconds * (1 + phase) - 1.0 / 60;
        h.frame();
        return fillOf(h, lamps()[cell]).b;
    };
    const auto rightPeak = blueAt(0.5, 3);
    // The first lamp, which the head left 0.73 s before, glows below the head (the afterglow, scanner_glow.h); on the
    // way back the head's lamp is brighter than the one it left.
    CHECK(blueAt(0.5, 0) < rightPeak * 0.9f);
    const auto returning = blueAt(0.83, 1);
    CHECK(returning > blueAt(0.83, 3) + 0.05f);
    CHECK(near(blueAt(1.0, 0), rightPeak));
    for (int zoom = 0; zoom < 2; ++zoom) {
        if (zoom) { h.larger(); h.frame(); }
        const auto caret = h.bounds(prLayoutNodeNextSibling(h.tree, h.view.prompt));
        // The strip starts where the reply text does, on the AI's left edge (transcriptEdgesAreShared).
        CHECK(near(h.bounds(lamps().front()).left, h.bounds(h.findText(h.window(), "Hello.")).left));
        for (auto cell : lamps()) {
            const auto segment = h.bounds(cell);
            CHECK(near(segment.right - segment.left, caret.right - caret.left));
            CHECK(near(segment.bottom - segment.top, caret.bottom - caret.top));
            const auto color = fillOf(h, cell);
            CHECK(color.b > color.r);
        }
    }
    h.smaller();
    h.frame();
    state = CursorState::Idle;
    h.frame();
    CHECK(lamps().size() == agents);
    for (int i = 0; i < 32; ++i) h.frame();
    CHECK(lamps().size() == 1 && !h.view.breathing);
    CHECK(colorMatches(fillOf(h, lamps()[0]), h.look.prompt.fill));
    state = CursorState::Down;
    h.frame();
    CHECK(lamps().empty());
    CHECK(near(h.height(h.entries()[1]), style::kCursorHeight));
    CHECK(h.hasText(h.entries()[2], "later"));
    // Lost is the idle cell hollow (lostDrawsTheOutlineNotTheIdleSquare).
    state = CursorState::Lost;
    h.frame();
    CHECK(lamps().size() == 1 && fillOf(h, lamps()[0]).a == 0);
    CHECK(h.hasText(h.entries()[2], "later"));
    // The text scale scales it.
    state = CursorState::Idle;
    h.larger();
    h.frame();
    h.frame();
    CHECK(h.entries().size() == 3 && near(h.height(h.entries()[1]), style::kCursorHeight * style::textScale(1)));
    // Without the hook there is none, and nothing breathes.
    state = CursorState::Busy;
    h.frame();
    CHECK(h.view.breathing);
    h.view.cursor = nullptr;
    h.frame();
    CHECK(h.entries().size() == 2 && !h.view.breathing);
}

// The kind of content a replaced node draws (a painter, the Lost outline), or -1 for any other node or none.
int painted(const Harness& h, PrLayoutNode n) {
    if (n == kPrLayoutNodeNone || prLayoutNodeKind(h.tree, n) != PrLayoutNodeKind_Replaced) return -1;
    return int(prLayoutNodeContent(h.tree, n).kind);
}

// The state cursor as numbers a still-frames check can compare: the cursor's node (the last of the column) and each
// cell in it, by place, fill and whether a painter draws it (the Lost outline).
std::vector<float> cursorShot(const Harness& h) {
    std::vector<float> out;
    const auto entries = h.entries();
    if (entries.empty()) return out;
    const auto add = [&](PrLayoutNode n) {
        const auto b = h.bounds(n);
        const auto f = fillOf(h, n);
        out.insert(out.end(), {b.left, b.top, b.right, b.bottom, f.r, f.g, f.b, f.a});
        const auto ring = prLayoutNodeFirstChild(h.tree, n);
        out.push_back(float(painted(h, ring)));
    };
    add(entries.back());
    for (auto n = prLayoutNodeFirstChild(h.tree, entries.back()); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(h.tree, n))
        add(n);
    return out;
}

// Lost (the link quiet for kQuietMs, or no state holding the session) is drawn as a hollow outline, never as the idle
// square (Glenn, 2026-11-30: "I can trust the grey prompt literally means 'This AI is stopped and waiting for
// input'"): the same cell in the same place as Idle's, with no fill, a painter stroking its edge, steady (no pulse,
// no frames asked for). Plant: draw Lost as a filled cell (main before this change).
void lostDrawsTheOutlineNotTheIdleSquare() {
    Harness h;
    h.model.append(0, Entry{EntryKind::AI, "Hello."});
    CursorState state = CursorState::Idle;
    h.view.cursor = [&](std::size_t) { return state; };
    const auto cell = [&] { return prLayoutNodeFirstChild(h.tree, h.entries().back()); };
    for (int zoom = 0; zoom < 2; ++zoom) {
        if (zoom) h.larger();
        state = CursorState::Idle;
        for (int i = 0; i < 40; ++i) h.frame();
        CHECK(cell() != kPrLayoutNodeNone && colorMatches(fillOf(h, cell()), h.look.prompt.fill));
        const auto idle = h.bounds(cell());
        state = CursorState::Lost;
        h.frame();
        CHECK(cell() != kPrLayoutNodeNone);
        if (cell() == kPrLayoutNodeNone) return;
        CHECK(prLayoutNodeNextSibling(h.tree, cell()) == kPrLayoutNodeNone);    // one cell
        const auto lost = h.bounds(cell());
        CHECK(near(lost.left, idle.left) && near(lost.top, idle.top) && near(lost.right, idle.right) &&
              near(lost.bottom, idle.bottom));
        CHECK(fillOf(h, cell()).a == 0 && !colorMatches(fillOf(h, cell()), h.look.prompt.fill));
        const auto ring = prLayoutNodeFirstChild(h.tree, cell());
        CHECK(painted(h, ring) == PrLayoutContentKind_Painter);
        if (ring != kPrLayoutNodeNone) {
            const auto r = h.bounds(ring);
            CHECK(near(r.left, lost.left) && near(r.right, lost.right) && near(r.top, lost.top) && near(r.bottom, lost.bottom));
        }
        CHECK(!h.view.breathing);
    }
}

// Still frames across every change of state: the cursor is drawn on every frame (never a frame without it), and once
// the new state shows, a steady one (Idle settled, Down, Lost) is identical from frame to frame; Lost shows on the
// first frame after the change, whole. Plants: a Lost that pulses, a frame with no cursor between two states.
void stateCursorChangesNeverFlicker() {
    const CursorState all[] = {CursorState::Idle, CursorState::Busy, CursorState::Working, CursorState::Down,
                               CursorState::Lost};
    for (const auto from : all) {
        for (const auto to : all) {
            if (from == to) continue;
            Harness h;
            h.model.append(0, Entry{EntryKind::AI, "Hello."});
            CursorState state = from;
            h.view.cursor = [&](std::size_t) { return state; };
            for (int i = 0; i < 60; ++i) h.frame();
            state = to;
            int missing = 0, changed = 0;
            std::vector<float> last;
            const bool steady = to == CursorState::Down || to == CursorState::Lost;
            for (int i = 0; i < 120; ++i) {
                h.frame();
                const auto shot = cursorShot(h);
                missing += h.entries().size() < 2 || shot.empty();
                // Idle fades out a pulse it follows (transcriptStyle.scannerFade): it is steady from then on.
                const bool settled = steady || (to == CursorState::Idle && i >= 90);
                if (settled && !last.empty() && shot != last) ++changed;
                if (to == CursorState::Lost && i == 0) {
                    const auto cell = prLayoutNodeFirstChild(h.tree, h.entries().back());
                    CHECK(cell != kPrLayoutNodeNone && fillOf(h, cell).a == 0);
                }
                last = settled ? shot : std::vector<float>{};
            }
            if (missing || changed)
                std::fprintf(stderr, "cursor %d -> %d, 120 frames: %d without it, %d changed\n", int(from), int(to),
                    missing, changed);
            CHECK(missing == 0 && changed == 0);
        }
    }
}

void compactToolLabelsKeepTheirSourceEntries() {
    for (const auto& [entry, label] : std::vector<std::pair<std::string, std::string>>{
             {"Write: /Users/glenn/project/My Notes.md", "Write My Notes.md"},
             {"ToolSearch: select:TaskStop", "Find tool TaskStop"},
             {"TaskStop: {\"task_id\":\"b3462ejpk\"}", "Stop task"},
             {"Monitor: tail -n 0 -F /Volumes/nova/rowan/bus-inbox/inbox.log | grep --line-buf", "Monitor inbox.log"},
             {"Monitor: tail -F '/project/logs/build one.log' | grep done", "Monitor build one.log"},
             {"Monitor: some-command --verbose", "Monitor"}}) {
        Harness h;
        h.model.append(0, {EntryKind::Tool, entry});
        h.frame(); h.frame();
        CHECK(h.hasText(h.window(), label));
        CHECK(h.active().transcript.back().text == entry);
    }
}

void nativeBusSendIsPrivateInHistory() {
    Harness h;
    h.model.append(0, Entry{EntryKind::Tool, "Read: before"});
    h.model.append(0, Entry{EntryKind::Tool, "mcp__nexus__nexus_bus_send: private body"});
    h.model.append(0, Entry{EntryKind::Tool, "SendMessage: private child message"});
    h.model.append(0, Entry{EntryKind::Tool, "Agent: child launch description"});
    h.model.append(0, Entry{EntryKind::Tool, "Read: after"});
    h.frame();
    CHECK(h.entries().size() == 2);
    CHECK(!h.hasText(h.window(), "Agent: child launch description"));
    CHECK(!h.hasText(h.window(), "SendMessage: private child message"));
    CHECK(!h.hasText(h.window(), "mcp__nexus__nexus_bus_send: private body"));
}

void scannerHasPromptPadding() {
    Harness h;
    h.model.append(0, Entry{EntryKind::AI, "Finished."});
    h.view.cursor = [](std::size_t) { return CursorState::Busy; };
    h.look.prompt.caretOffsetY = 2;
    for (int zoom = 0; zoom < 2; ++zoom) {
        if (zoom) h.larger();
        h.frame();
        h.frame();
        const auto lamp = h.bounds(prLayoutNodeFirstChild(h.tree, h.entries().back()));
        const auto text = h.bounds(h.entries().front());
        const auto panel = h.bounds(h.view.conversation);
        const auto caret = h.bounds(prLayoutNodeNextSibling(h.tree, h.view.prompt));
        const auto prompt = h.bounds(h.view.promptBox);
        CHECK(std::abs((lamp.top - text.bottom) - (caret.top - prompt.top)) < 1);
        CHECK(std::abs((panel.bottom - lamp.bottom) - (prompt.bottom - caret.bottom)) < 1);
    }
}

// The prompt's text and the AI's left edge are one edge (leftEdgeInset in view.cpp; Glenn, 2026-11-30: the orange cursor
// "lines up vertically with the first pip in the knight rider bar always", and "the blue pip and text needs to move
// left"): the caret in an empty prompt, the first character of a draft, the strip's first cell and the reply's text
// stand at one x, at two window widths and two zooms, with the strip showing or not.
void promptTextStartsOnTheAIEdge() {
    for (const float width : {1000.f, 1700.f}) {
        Harness h;
        h.extent = h.view.extent = {width, 780};
        h.model.append(0, Entry{EntryKind::AI, "Finished."});
        CursorState state = CursorState::Busy;
        h.view.cursor = [&state](std::size_t) { return state; };
        for (int zoom = 0; zoom < 2; ++zoom) {
            if (zoom) h.larger();
            state = CursorState::Busy;
            h.model.set_draft(0, "");
            h.frame();
            h.frame();
            const float lamp = h.bounds(prLayoutNodeFirstChild(h.tree, h.entries().back())).left;
            const float reply = h.bounds(h.findText(h.window(), "Finished.")).left;
            CHECK(near(lamp, reply));
            const float caret = h.bounds(prLayoutNodeNextSibling(h.tree, h.view.prompt)).left;
            if (!near(caret, lamp))
                std::fprintf(stderr, "promptTextStartsOnTheAIEdge: width %.0f zoom %d: caret at %.2f, first cell at %.2f\n",
                    width, zoom, caret, lamp);
            CHECK(near(caret, lamp));
            h.type("Hello");
            h.frame();
            const auto text = h.findText(h.window(), "Hello");
            CHECK(text);
            if (text) CHECK(near(h.bounds(text).left, lamp));
            // The strip gone, the prompt's text stays on the same edge.
            state = CursorState::None;
            h.model.set_draft(0, "");
            h.frame();
            h.frame();
            CHECK(near(h.bounds(prLayoutNodeNextSibling(h.tree, h.view.prompt)).left, lamp));
        }
    }
}

// `nexus_input_tests --align-shot DIR`: the working strip over an empty prompt drawn at 2x (offscreen.h) at two window
// widths, written to DIR/align-<width>.png; for each, the pixel column where the strip's first cell starts and where the
// caret starts, read from the drawing, printed. Exits 1 unless they are the same column at both widths.
int alignShot(const char* dir) {
    int status = 0;
    for (const float width : {1000.f, 1700.f}) {
        Harness h;
        h.extent = h.view.extent = {width, 900};
        h.model.append(0, Entry{EntryKind::AI, "Finished."});
        h.view.cursor = [](std::size_t) { return CursorState::Working; };
        h.view.activeAgents = [](std::size_t) { return 4u; };
        h.frame();
        const float ratio = 2;
        OffscreenFrame shot(h.view, h.fonts, h.extent, ratio, false);
        for (int i = 0; i < 6; ++i) shot.frame();
        PrLayoutTree* tree = prUiTree(shot.ui());
        const auto bounds = [&](PrLayoutNode node) {
            return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
        };
        PrLayoutNode last = kPrLayoutNodeNone;
        for (auto n = prLayoutNodeFirstChild(tree, h.view.conversation); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            last = n;
        const auto lamp = bounds(prLayoutNodeFirstChild(tree, last));
        const auto caret = bounds(prLayoutNodeNextSibling(tree, h.view.prompt));
        const auto panel = bounds(h.view.transcript);
        const auto box = bounds(h.view.promptBox);
        std::vector<uint8_t> bytes;
        const std::string path = std::string(dir) + "/align-" + std::to_string(int(width)) + ".png";
        if (!shot.pixels(bytes, false) || !shot.write(path.c_str(), false)) return 1;
        const uint32_t stride = uint32_t(width * ratio);
        const auto pixel = [&](uint32_t x, uint32_t y) {
            const uint8_t* p = &bytes[(size_t(y) * stride + x) * 4];
            return uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2];
        };
        // The first column, from just inside `from`, that differs from the background there, along the row through
        // the middle of `mark`.
        const auto firstInk = [&](const PrRect& mark, float from) {
            const auto y = uint32_t((mark.top + mark.bottom) / 2 * ratio);
            const auto start = uint32_t((from + 3) * ratio);
            for (uint32_t x = start + 1; x < stride; ++x)
                if (pixel(x, y) != pixel(start, y)) return x;
            return stride;
        };
        const uint32_t lampX = firstInk(lamp, panel.left), caretX = firstInk(caret, box.left);
        std::printf("%s: width %.0f pt at 2x: first pip starts at pixel x %u (layout %.2f pt), caret at pixel x %u (layout %.2f pt)%s\n",
            path.c_str(), width, lampX, lamp.left, caretX, caret.left, lampX == caretX ? "" : "  MISMATCH");
        if (lampX != caretX) status = 1;
    }
    return status;
}

// The scanner's lamps, left to right, under the last text, `phase` of a cycle into a working sweep of `agents` lamps.
std::vector<PrColor> scannerAt(float decay, unsigned agents, double phase, bool reduced = false) {
    Harness h;
    h.view.windowApp.surface.ui.scanner_decay_seconds = decay;   // as the client policy gives it (ui_style)
    h.preferences.reducedMotion = reduced;
    h.model.append(0, Entry{EntryKind::AI, "Hello."});
    h.view.cursor = [](std::size_t) { return CursorState::Working; };
    h.view.activeAgents = [agents](std::size_t) { return agents; };
    h.frame();
    h.frame();
    h.time = h.view.scanners.at(h.view.scannerKey(h.model.tab(h.model.active()).id)).started + h.look.transcriptStyle.scannerSeconds * phase - 1.0 / 60;
    h.frame();
    std::vector<PrColor> lamps;
    for (auto n = prLayoutNodeFirstChild(h.tree, h.entries().back()); n != kPrLayoutNodeNone;
         n = prLayoutNodeNextSibling(h.tree, n)) lamps.push_back(fillOf(h, n));
    return lamps;
}

// ui_style scanner_decay_seconds is what the window draws (scanner_glow.h): with the head at the last lamp, the first,
// which the head left 0.73 s before, glows with the shipped decay, brighter with a slower one, and is dark with none;
// the head's lamp is the same whatever the decay. Plant: the render path not reading the setting.
// Knight Rider strip grows up to 2/3rds row width matching AI reply text, draws the grey +N pill inside that same
// two-thirds cap when clipped, and steps right-aligned person bubbles onto the lines above once the strip passes half
// width so nothing ever overlaps the lamps.
// Sealed growing text before a slash-command answer stays above the notice, and later growing text renders below it.
void midTurnNoticeOrdersBelowDisplayedGrowingText() {
    Harness h;
    h.extent = h.view.extent = {900, 900};
    h.view.hideMode = true;
    h.model.append(0, Entry{EntryKind::AI, "First already-displayed paragraph.", 0, 1, 0, false, false});
    Entry notice{EntryKind::Notice, "**Usage**\nWeekly 80% left", 0, 2, 0, true};
    h.model.append(0, std::move(notice));
    std::string growing = "Subsequent paragraph after command.";
    h.view.growing = [&](std::size_t) { return &growing; };
    h.view.growingContinues = [&](std::size_t) { return true; };
    h.frame();
    h.frame();
    const PrLayoutNode root = prLayoutTreeRoot(h.tree);
    const PrLayoutNode first = h.findText(root, "First already-displayed paragraph.");
    const PrLayoutNode cmd = h.findTextStarting(root, "Weekly");
    const PrLayoutNode after = h.findText(root, "Subsequent paragraph after command.");
    CHECK(first != kPrLayoutNodeNone && cmd != kPrLayoutNodeNone && after != kPrLayoutNodeNone);
    if (first != kPrLayoutNodeNone && cmd != kPrLayoutNodeNone && after != kPrLayoutNodeNone) {
        CHECK(h.bounds(cmd).top > h.bounds(first).bottom);
        CHECK(h.bounds(after).top > h.bounds(cmd).bottom);
    }
}

// The usage card, LOCKED (AGENTS.md "The usage card"; owner, 2026-12-08: "never change this again."): each card of
// tests/driver/usage_card_cases.json, as the server sends it (its "**Usage**" mark, then its lines), draws exactly its
// lines, each as its name and its "x% used", and nothing else: no "Usage" title over them, no other text. The names
// share one left edge, and five more frames move and change nothing (still frames). Plant: draw the title again for a
// "% used" card (view.cpp `locked`), and this goes red.
std::vector<std::string> usageCards() {
    std::ifstream in(NEXUS_USAGE_CARDS, std::ios::binary);
    std::ostringstream all;
    all << in.rdbuf();
    const std::string text = all.str();
    std::vector<std::string> cards;
    static const std::regex card("\"card\": \"((?:[^\"\\\\]|\\\\.)*)\"");
    for (auto it = std::sregex_iterator(text.begin(), text.end(), card); it != std::sregex_iterator(); ++it) {
        std::string raw = (*it)[1], out;
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (raw[i] == '\\' && i + 1 < raw.size()) out += raw[++i] == 'n' ? '\n' : raw[i];
            else out += raw[i];
        }
        if (!out.empty()) cards.push_back(out);
    }
    return cards;
}

void usageCardDrawsTheLockedLines() {
    const auto cards = usageCards();
    CHECK(cards.size() >= 5);
    for (const std::string& card : cards) {
        Harness h;
        h.extent = h.view.extent = {900, 700};
        h.model.append(0, Entry{EntryKind::Person, "/usage"});
        h.model.append(0, Entry{EntryKind::Notice, "**Usage**\n" + card, 0, 2, 0, true});
        h.frame();
        h.frame();
        const PrLayoutNode entry = h.entries().back();
        std::vector<std::string> texts;
        textsUnder(h, entry, texts);
        // Each line "<name> <x>% used" is its two labels, in order, and that is all the card draws.
        std::vector<std::string> want;
        std::istringstream lines(card);
        for (std::string line; std::getline(lines, line);) {
            const auto gap = line.rfind(' ', line.size() - 6);
            want.push_back(line.substr(0, gap));
            want.push_back(line.substr(gap + 1));
        }
        std::vector<std::string> sorted = texts, wanted = want;
        std::sort(sorted.begin(), sorted.end());
        std::sort(wanted.begin(), wanted.end());
        if (sorted != wanted) {
            std::fprintf(stderr, "  usage card [%s] drew:", card.c_str());
            for (const auto& t : texts) std::fprintf(stderr, " [%s]", t.c_str());
            std::fprintf(stderr, "\n  LOCKED: AGENTS.md \"The usage card\" (owner, 2026-12-08: \"never change this again.\")\n");
        }
        CHECK(sorted == wanted);
        // The names align left, on one edge.
        std::vector<float> lefts;
        for (std::size_t i = 0; i < want.size(); i += 2)
            if (const auto n = h.findText(entry, want[i])) lefts.push_back(h.bounds(n).left);
        CHECK(!lefts.empty() && std::all_of(lefts.begin(), lefts.end(), [&](float x) { return std::abs(x - lefts.front()) < 0.5f; }));
        // Still frames: five more frames draw the same texts in the same places.
        std::vector<PrRect> first;
        for (const auto& t : want) first.push_back(h.bounds(h.findText(entry, t)));
        for (int f = 0; f < 5; ++f) {
            h.frame();
            const PrLayoutNode again = h.entries().back();
            std::vector<std::string> now;
            textsUnder(h, again, now);
            CHECK(now == texts);
            for (std::size_t i = 0; i < want.size(); ++i) {
                const PrRect b = h.bounds(h.findText(again, want[i]));
                CHECK(b.left == first[i].left && b.top == first[i].top && b.right == first[i].right && b.bottom == first[i].bottom);
            }
        }
    }
}

// `nexus_input_tests --usage-card-shot FILE`: every card of tests/driver/usage_card_cases.json, each answering a
// /usage, drawn at 2x as the window draws them (offscreen.h), to look at.
int usageCardShot(const char* path) {
    Harness h;
    h.extent = h.view.extent = {700, 2000};
    for (const std::string& card : usageCards()) {
        h.model.append(0, Entry{EntryKind::Person, "/usage"});
        h.model.append(0, Entry{EntryKind::Notice, "**Usage**\n" + card, 0, 2, 0, true});
    }
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
    for (int i = 0; i < 4; ++i) shot.frame();
    return shot.write(path, false) ? 0 : 1;
}

void scannerTwoThirdsAndGreyOverflowPill() {
    {
        Harness h;
        h.extent = h.view.extent = {1200, 900};
        h.model.append(0, Entry{EntryKind::AI, "Hello."});
        h.view.cursor = [](std::size_t) { return CursorState::Working; };
        h.view.activeAgents = [](std::size_t) { return 4u; };
        for (int i = 0; i < 3; ++i) h.frame();
        CHECK(std::abs(h.look.ui.scanner_share_percent - 100.0f / 1.5f) < 0.001f);
        const PrLayoutNode row = h.entries().back();
        int count = 0;
        for (auto n = prLayoutNodeFirstChild(h.tree, row); n != kPrLayoutNodeNone;
             n = prLayoutNodeNextSibling(h.tree, n)) ++count;
        CHECK(count == 4);
        CHECK(h.findTextStarting(row, "+") == kPrLayoutNodeNone);
    }
    {
        Harness h;
        h.extent = h.view.extent = {520, 900};
        h.model.append(0, Entry{EntryKind::AI, "Hello."});
        h.view.cursor = [](std::size_t) { return CursorState::Working; };
        h.view.activeAgents = [](std::size_t) { return 40u; };
        for (int i = 0; i < 3; ++i) h.frame();
        const PrRect aiBox = h.bounds(prLayoutNodeFirstChild(h.tree, h.entries().front()));
        const PrLayoutNode row = h.entries().back();
        std::vector<PrLayoutNode> children;
        for (auto n = prLayoutNodeFirstChild(h.tree, row); n != kPrLayoutNodeNone;
             n = prLayoutNodeNextSibling(h.tree, n)) children.push_back(n);
        CHECK(children.size() >= 2 && children.size() < 40);
        const unsigned lamps = unsigned(children.size() - 1);
        const std::string expected = "+" + std::to_string(40 - lamps);
        const PrLayoutNode pill = children.back();
        CHECK(h.findText(pill, expected) != kPrLayoutNodeNone);
        const PrRect firstBox = h.bounds(children.front());
        const PrRect lastLamp = h.bounds(children[children.size() - 2]);
        const PrRect pillBox = h.bounds(pill);
        CHECK(near(firstBox.left, aiBox.left));
        CHECK(pillBox.left >= lastLamp.right);
        // Fits inside the AI reply's 2/3rds right edge, and draws more lamps than a 50% cap on the same window.
        CHECK(pillBox.right <= aiBox.right + 1.5f);
        Harness half;
        half.extent = half.view.extent = {520, 900};
        half.view.windowApp.surface.ui.scanner_share_percent = 50;
        half.model.append(0, Entry{EntryKind::AI, "Hello."});
        half.view.cursor = [](std::size_t) { return CursorState::Working; };
        half.view.activeAgents = [](std::size_t) { return 40u; };
        for (int i = 0; i < 3; ++i) half.frame();
        unsigned halfChildren = 0;
        for (auto n = prLayoutNodeFirstChild(half.tree, half.entries().back()); n != kPrLayoutNodeNone;
             n = prLayoutNodeNextSibling(half.tree, n)) ++halfChildren;
        CHECK(children.size() > halfChildren);
    }
    // Person bubbles share the scanner's row while <= 50%, and step cleanly onto the lines above once the strip
    // grows past 50% (into the 50%..66.67% band), both for sent transcript messages and held/queued bubbles.
    for (const bool held : {false, true}) {
        Harness h;
        h.extent = h.view.extent = {900, 900};
        h.model.append(0, Entry{EntryKind::Person, "A right-aligned human message long enough to approach half width on desktop."});
        if (held) {
            h.model.set_draft(0, "Queued follow-up while wide fleet runs.");
            h.model.hold_draft(0);
        }
        h.view.cursor = [](std::size_t) { return CursorState::Working; };
        h.view.activeAgents = [](std::size_t) { return 40u; };
        for (int i = 0; i < 3; ++i) h.frame();
        const PrLayoutNode strip = prLayoutNodeLastChild(h.tree, h.view.conversation);
        CHECK(strip != kPrLayoutNodeNone);
        if (strip == kPrLayoutNodeNone) continue;
        PrRect bar{1e9f, 1e9f, -1e9f, -1e9f};
        for (auto n = prLayoutNodeFirstChild(h.tree, strip); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(h.tree, n)) {
            const PrRect b = h.bounds(n);
            bar = {std::min(bar.left, b.left), std::min(bar.top, b.top), std::max(bar.right, b.right), std::max(bar.bottom, b.bottom)};
        }
        const PrLayoutNode sentText = h.findTextStarting(h.window(), "A right-aligned human message");
        CHECK(sentText != kPrLayoutNodeNone);
        if (sentText != kPrLayoutNodeNone) CHECK(h.bounds(sentText).bottom <= bar.top + 0.5f);
        if (held) {
            const PrLayoutNode heldText = h.findTextStarting(h.window(), "Queued follow-up");
            CHECK(heldText != kPrLayoutNodeNone);
            if (heldText != kPrLayoutNodeNone) CHECK(h.bounds(heldText).bottom <= bar.top + 0.5f);
        }
    }
}

void scannerDecaySettingIsDrawn() {
    const auto none = scannerAt(0, 4, 0.5), shipped = scannerAt(0.7f, 4, 0.5), slower = scannerAt(1.5f, 4, 0.5);
    CHECK(none.size() == 4 && shipped.size() == 4 && slower.size() == 4);
    if (none.size() != 4 || shipped.size() != 4 || slower.size() != 4) return;
    std::printf("scanner lamp 0 blue at decay 0, 0.7 (shipped), 1.5: %.3f %.3f %.3f; head %.3f\n", double(none[0].b),
        double(shipped[0].b), double(slower[0].b), double(shipped[3].b));
    // A lamp's brightness falls with the square of its light (view.cpp scannerLamp: it cools as a bulb does), so the
    // glow 0.73 s on is a smaller step of blue than its light.
    CHECK(shipped[0].b > none[0].b + 0.12f && slower[0].b > shipped[0].b);
    const auto same = [](PrColor a, PrColor b) {
        return std::abs(a.r - b.r) < 0.001f && std::abs(a.g - b.g) < 0.001f && std::abs(a.b - b.b) < 0.001f;
    };
    CHECK(same(none[3], shipped[3]) && same(shipped[3], slower[3]));
    // A trail: the lamps behind the head fall off toward the oldest.
    CHECK(shipped[2].b > shipped[1].b && shipped[1].b > shipped[0].b && shipped[3].b > shipped[2].b);
    // Reduced motion holds the head still and leaves no glow, whatever the decay.
    const auto still = scannerAt(0, 4, 0.5, true), stillSlow = scannerAt(1.5f, 4, 0.5, true);
    CHECK(still.size() == stillSlow.size());
    for (size_t i = 0; i < std::min(still.size(), stillSlow.size()); ++i) CHECK(same(still[i], stillSlow[i]));
}

// A frame of the working scanner drawn at 2x (offscreen.h): its pixels, and each lamp's box in pixels.
struct ScannerFrame {
    std::vector<uint8_t> bytes;
    uint32_t width = 0, height = 0;
    std::vector<PrRect> lamps;
};

// The scanner of an AI working with `agents(frame)` agents, drawn frame by frame of made-up 60 Hz time from the moment
// it starts working, and frame `at` read back.
ScannerFrame scannerFrame(const std::function<unsigned(int)>& agents, int at) {
    const PrVec2 extent{520, 400};
    const float ratio = 2;
    Harness h;
    h.extent = h.view.extent = extent;
    h.model.append(0, Entry{EntryKind::AI, "Working with the agents."});
    unsigned count = agents(0);
    h.view.cursor = [](std::size_t) { return CursorState::Working; };
    h.view.activeAgents = [&count](std::size_t) { return count; };
    OffscreenFrame shot(h.view, h.fonts, extent, ratio, false);
    for (int f = 0; f <= at; ++f) {
        count = agents(f);
        shot.frame();
    }
    ScannerFrame out;
    out.width = uint32_t(extent.x * ratio);
    out.height = uint32_t(extent.y * ratio);
    PrLayoutTree* tree = prUiTree(shot.ui());
    PrLayoutNode last = kPrLayoutNodeNone;
    for (auto n = prLayoutNodeFirstChild(tree, h.view.conversation); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
        last = n;
    for (auto n = prLayoutNodeFirstChild(tree, last); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n)) {
        const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, n, PrLayoutCoordinates_Viewport));
        out.lamps.push_back({r.left * ratio, r.top * ratio, r.right * ratio, r.bottom * ratio});
    }
    if (!shot.pixels(out.bytes, false)) out.bytes.clear();
    return out;
}

// The pixels of two frames that differ outside `cell` (a lamp's box in pixels, widened by a pixel for its edge, and by
// `glow` pixels more for the glow round it).
int differingOutside(const ScannerFrame& a, const ScannerFrame& b, PrRect cell, float glow = 0) {
    cell = {cell.left - glow, cell.top - glow, cell.right + glow, cell.bottom + glow};
    if (a.bytes.size() != b.bytes.size() || a.bytes.empty()) return -1;
    int differing = 0;
    for (uint32_t y = 0; y < a.height; ++y)
        for (uint32_t x = 0; x < a.width; ++x) {
            const bool inside = x + 1 >= cell.left && x <= cell.right && y + 1 >= cell.top && y <= cell.bottom;
            if (!inside && std::memcmp(&a.bytes[(size_t(y) * a.width + x) * 4], &b.bytes[(size_t(y) * a.width + x) * 4], 4))
                ++differing;
        }
    return differing;
}

// A pip comes and goes whole (Glenn, 2026-11-30: "Please just add/remove pips as a whole, don't do anything else."):
// drawn at the same moment with one agent more, or one fewer, every pixel outside that agent's lamp is the same, so the
// head keeps its lamp and its timing, the afterglow and the lamps' places and sizes stay, and nothing tweens; the
// lamps already there are where they were. Changes come at several moments of a cycle, the head at the far end among
// them (on the lamp removed), and are read at once and later in the same cycle. The next cycle crosses the lamps
// there are. Plants: the head's span rescaled at once (the old (lamps - 1) * sweep), the spacing eased in from
// squeezed (the old scannerSpread tween). A change shows once it has held for scanner_count_hold (0.25 s, 15 frames:
// scannerCountThatComesAndGoesDrawsNothing), so each is read from the frame after it showed.
void scannerPipsComeAndGoWhole() {
    const int cycle = 90;   // frames in a cycle, scanner_seconds 1.5 at 60 Hz
    const int hold = 16;    // the frames until a change has held for scanner_count_hold, and one more
    for (const unsigned n : {1u, 3u}) {
        for (const int change : {cycle + 20 - hold, cycle + 47 - hold, cycle + 75 - hold}) {
            for (const int later : {0, 12}) {
                const int at = std::min(change + hold + later, 2 * cycle - 1);
                const auto steady = scannerFrame([n](int) { return n; }, at);
                const auto added = scannerFrame([n, change](int f) { return f < change ? n : n + 1; }, at);
                const auto full = scannerFrame([n](int) { return n + 1; }, at);
                const auto removed = scannerFrame([n, change](int f) { return f < change ? n + 1 : n; }, at);
                CHECK(steady.lamps.size() == n && added.lamps.size() == n + 1 && full.lamps.size() == n + 1 &&
                    removed.lamps.size() == n);
                if (steady.lamps.size() != n || added.lamps.size() != n + 1 || full.lamps.size() != n + 1 ||
                    removed.lamps.size() != n) continue;
                for (unsigned i = 0; i < n; ++i) {
                    CHECK(near(steady.lamps[i].left, added.lamps[i].left) && near(steady.lamps[i].right, added.lamps[i].right));
                    CHECK(near(full.lamps[i].left, removed.lamps[i].left) && near(full.lamps[i].right, removed.lamps[i].right));
                }
                // A lamp comes and goes with its own glow (view.cpp glowShadows): a bloom of blur 1.1 x scanner_glow_radius
                // points, which reaches three of its standard deviations (1.5 blurs) out, at 2x.
                const float glow = std::ceil(UiMetrics{}.scanner_glow_radius * 1.1f * 1.5f * 2);
                const int addedDiff = differingOutside(steady, added, added.lamps[n], glow);
                const int removedDiff = differingOutside(full, removed, full.lamps[n], glow);
                if (addedDiff || removedDiff)
                    std::fprintf(stderr, "%u -> %u lamps at frame %d, read at %d: %d pixels changed outside the new lamp; "
                        "%u -> %u: %d outside the removed one\n", n, n + 1, change, at, addedDiff, n + 1, n, removedDiff);
                CHECK(addedDiff == 0 && removedDiff == 0);
            }
        }
    }
    // The next cycle's head reaches the added lamp: at the far end it is the brightest.
    const auto next = scannerFrame([](int f) { return f < 90 + 20 ? 3u : 4u; }, 2 * 90 + 50);
    CHECK(next.lamps.size() == 4);
    if (next.lamps.size() == 4 && !next.bytes.empty()) {
        const auto blue = [&](const PrRect& r) {
            const uint32_t x = uint32_t((r.left + r.right) / 2), y = uint32_t((r.top + r.bottom) / 2);
            const uint8_t* p = &next.bytes[(size_t(y) * next.width + x) * 4];
            return int(p[0]) + p[1] + p[2];
        };
        std::printf("next cycle, head at the far end: lamp 0 %d, added lamp %d\n", blue(next.lamps[0]), blue(next.lamps[3]));
        CHECK(blue(next.lamps[3]) > blue(next.lamps[0]) + 60);
    }
}

// The sign-in code's ask card as a shot draws it, from a look that has not yet taken the policy's (as
// `nexus --screenshot --ask-code` found it, running no window frame): its fill is message_card's dark one, the window's dark cards', and its line
// reads light on it (Glenn, 2026-12-03: "Uh, the background should not be white man.").
void askCardFillIsDark() {
    const PrVec2 extent{1000, 600};
    const float ratio = 2;
    Harness h;
    h.extent = h.view.extent = extent;
    struct Asking final : Secrets {
        SecretAsk ask{LinkSecrets::kCodeAsk | 1, "a@example.com", "Sign-in code", "", "Paste the code here"};
        const SecretAsk* showing() override { return &ask; }
        std::string_view typed() override { return {}; }
        void type(std::string_view) override {}
        void submit() override {}
        void cancel() override {}
    } asking;
    h.view.secrets = &asking;
    // The look as a shot finds it, before it takes the policy's (`--screenshot` runs no window frame): the defaults.
    h.look.messageCard = MessageCardStyle{};
    OffscreenFrame shot(h.view, h.fonts, extent, ratio, false);
    for (int i = 0; i < 4; ++i) shot.frame();
    std::vector<uint8_t> bytes;
    CHECK(shot.pixels(bytes, false));
    CHECK(h.view.secretField != kPrLayoutNodeNone);
    if (bytes.empty() || h.view.secretField == kPrLayoutNodeNone) return;
    const PrRect pill = prLayoutRectToPx(prLayoutNodeBounds(prUiTree(shot.ui()), h.view.secretField, PrLayoutCoordinates_Viewport));
    const uint32_t width = uint32_t(extent.x * ratio);
    auto luma = [&](float x, float y) {
        const std::size_t at = (std::size_t(y * ratio) * width + std::size_t(x * ratio)) * 4;
        return (0.2126 * bytes[at] + 0.7152 * bytes[at + 1] + 0.0722 * bytes[at + 2]) / 255;
    };
    // The card's own fill: in its padding, beside the field's left end, and between the line and the field.
    const double beside = luma(pill.left - 6, (pill.top + pill.bottom) / 2);
    const double above = luma((pill.left + pill.right) / 2, pill.top - 6);
    std::printf("ask card fill luma: beside the field %.2f, above it %.2f\n", beside, above);
    CHECK(beside < 0.35 && above < 0.35);
    // The line over the field reads light on that fill: its brightest pixel is near white.
    double brightest = 0;
    for (float y = pill.top - 70; y < pill.top - 8; y += 0.5f)
        for (float x = pill.left; x < pill.right; x += 0.5f) brightest = std::max(brightest, luma(x, y));
    std::printf("ask card line's brightest luma %.2f\n", brightest);
    CHECK(brightest > 0.8);
}

// The working scanner of an AI with `agents(frame)` agents drawn frame by frame at `hz` from the moment it starts
// working, `frames` frames, and the pixels of frames `from` on read back, each with its lamps. `hold` is
// transcript_style scanner_count_hold where it is given (the shipped one otherwise).
std::vector<ScannerFrame> scannerFrames(const std::function<unsigned(int)>& agents, double hz, int frames, int from,
                                        float hold = -1) {
    const PrVec2 extent{520, 400};
    const float ratio = 2;
    Harness h;
    h.extent = h.view.extent = extent;
    // The offscreen frame draws with the harness's look as it stands (no beginWindowFrame): the setting goes there.
    if (hold >= 0) h.look.transcriptStyle.scannerCountHold = h.view.windowApp.transcriptStyle.scannerCountHold = hold;
    h.model.append(0, Entry{EntryKind::AI, "Working with the agents."});
    unsigned count = agents(0);
    h.view.cursor = [](std::size_t) { return CursorState::Working; };
    h.view.activeAgents = [&count](std::size_t) { return count; };
    OffscreenFrame shot(h.view, h.fonts, extent, ratio, false);
    std::vector<ScannerFrame> out;
    for (int f = 0; f < frames; ++f) {
        count = agents(f);
        shot.frameAt(1000 + f / hz, 1 / hz);
        if (f < from) continue;
        ScannerFrame frame;
        frame.width = uint32_t(extent.x * ratio);
        frame.height = uint32_t(extent.y * ratio);
        PrLayoutTree* tree = prUiTree(shot.ui());
        PrLayoutNode last = kPrLayoutNodeNone;
        for (auto n = prLayoutNodeFirstChild(tree, h.view.conversation); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            last = n;
        for (auto n = prLayoutNodeFirstChild(tree, last); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n)) {
            const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, n, PrLayoutCoordinates_Viewport));
            frame.lamps.push_back({r.left * ratio, r.top * ratio, r.right * ratio, r.bottom * ratio});
        }
        if (!shot.pixels(frame.bytes, false)) frame.bytes.clear();
        out.push_back(std::move(frame));
    }
    return out;
}

// Glenn, 2026-12-01: "In Stella I am still seeing phantom flashes of cells in the knight rider bar for a few frames",
// "The cells are always to the right.", "I really want this to be fixed. It looks terrible.": the agents working rise
// by one for 1, 2 or 5 frames and fall back (a count that comes and goes), at 60 Hz and at 120 Hz, and every frame
// drawn, through the blip and after it, is pixel for pixel the frame of the run with no change: no lamp shows for a
// moment at the strip's end. A dip for a moment is the same. Plant: the strip that draws every count at once (the window
// before scanner_count_hold), which drew the phantom lamp.
void scannerCountThatComesAndGoesDrawsNothing() {
    for (const double hz : {60.0, 120.0}) {
        const int blip = int(1.3 * hz), frames = blip + int(0.45 * hz), from = blip - 2;
        const auto steady = scannerFrames([](int) { return 3u; }, hz, frames, from);
        for (const int length : {1, 2, 5}) {
            for (const unsigned other : {4u, 2u}) {
                const auto blipped = scannerFrames([=](int f) { return f >= blip && f < blip + length ? other : 3u; },
                                                   hz, frames, from);
                CHECK(blipped.size() == steady.size());
                int differing = 0, lampsDiffer = 0;
                for (std::size_t i = 0; i < std::min(blipped.size(), steady.size()); ++i) {
                    if (blipped[i].lamps.size() != steady[i].lamps.size()) ++lampsDiffer;
                    if (blipped[i].bytes.empty() || blipped[i].bytes != steady[i].bytes) ++differing;
                }
                if (differing || lampsDiffer)
                    std::fprintf(stderr, "%.0f Hz, 3 -> %u agents for %d frame(s): %d frame(s) drawn differently, %d with "
                        "other lamps\n", hz, other, length, differing, lampsDiffer);
                CHECK(differing == 0 && lampsDiffer == 0);
            }
        }
        // The plant: with no hold the one frame's rise is a lamp at the strip's right end on that frame.
        const auto unheld = scannerFrames([=](int f) { return f == blip ? 4u : 3u; }, hz, frames, from, 0);
        const auto unheldSteady = scannerFrames([](int) { return 3u; }, hz, frames, from, 0);
        CHECK(unheld.size() > 2 && unheld[2].lamps.size() == 4 && unheld[2].bytes != unheldSteady[2].bytes);
    }
}

// The tabs not showing keep the same hold (view.cpp's tabs-not-showing loop): an AI whose agents rise just before its
// tab shows again draws the count that held, not the moment's, and one whose change held while away shows it at once
// when it comes back. Plant: a strip that takes the count it hears on the first frame it shows.
void scannerAwayKeepsTheHold() {
    const auto lamps = [](unsigned during, int frames) {
        Harness h;
        h.model.append(0, Entry{EntryKind::AI, "Hello."});
        h.model.append(1, Entry{EntryKind::AI, "Hello from emma."});
        h.view.cursor = [](std::size_t) { return CursorState::Working; };
        unsigned count = 2;
        h.view.activeAgents = [&count](std::size_t) { return count; };
        h.frame();
        const double start = h.time;
        while (h.time < start + 0.5) h.frame();
        h.commandDigit(2);
        while (h.time < start + 1.0) h.frame();
        count = during;
        for (int f = 1; f < frames; ++f) h.frame();
        h.commandDigit(1);
        h.frame();
        CHECK(h.model.active() == 0);
        std::size_t out = 0;
        for (auto n = prLayoutNodeFirstChild(h.tree, h.entries().back()); n != kPrLayoutNodeNone;
             n = prLayoutNodeNextSibling(h.tree, n)) ++out;
        return out;
    };
    CHECK(lamps(5, 2) == 2);    // five agents for the last two frames before it shows: still two lamps
    CHECK(lamps(5, 30) == 5);   // five held half a second while away: five lamps as it shows
}

// The sweep is a function of the time since the AI began working, not of when its tab was last shown (Glenn,
// 2026-11-30: "it should be tracked as a function of time so I can return and it is not reset to left."): working
// for 0.9 s, away on another tab for 0.7 s (its AI working too), back, the lamps are lit as the sweep never left would
// light them, its afterglow with them. Plant: the sweep restarted when its tab shows (the old scannerStarted = now).
void scannerKeepsItsTimeAcrossTabs() {
    const auto lit = [](bool away) {
        Harness h;
        h.model.append(0, Entry{EntryKind::AI, "Hello."});
        h.model.append(1, Entry{EntryKind::AI, "Hello from emma."});
        h.view.cursor = [](std::size_t) { return CursorState::Working; };
        h.view.activeAgents = [](std::size_t) { return 4u; };
        h.frame();
        const double start = h.time;
        while (h.time < start + 0.9) h.frame();
        if (away) h.commandDigit(2);
        while (h.time < start + 1.6) h.frame();
        if (away) h.commandDigit(1);
        while (h.time < start + 2.35) h.frame();
        CHECK(h.model.active() == 0);
        std::vector<PrColor> out;
        for (auto n = prLayoutNodeFirstChild(h.tree, h.entries().back()); n != kPrLayoutNodeNone;
             n = prLayoutNodeNextSibling(h.tree, n)) out.push_back(fillOf(h, n));
        return std::make_pair(h.time, out);
    };
    const auto [stayedAt, stayed] = lit(false);
    const auto [returnedAt, returned] = lit(true);
    CHECK(near(float(stayedAt - 1000), float(returnedAt - 1000)));
    CHECK(stayed.size() == 4 && returned.size() == 4);
    if (stayed.size() != 4 || returned.size() != 4) return;
    const auto same = [](PrColor a, PrColor b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; };
    for (unsigned i = 0; i < 4; ++i) {
        if (!same(stayed[i], returned[i]))
            std::fprintf(stderr, "lamp %u after the tab came back: blue %.3f, the sweep never left %.3f\n", i,
                double(returned[i].b), double(stayed[i].b));
        CHECK(same(stayed[i], returned[i]));
    }
    // The head is away from the first lamp: what came back is not a sweep started over.
    CHECK(stayed[0].b < stayed[3].b || stayed[0].b < stayed[2].b);
}

// The glow around a node at the last layout (view.cpp glowShadows): its outer shadows' alphas summed, its widest blur in
// px, and whether it has an inset rim (a scanner lamp's coloured rim round its white core).
struct GlowOf {
    double alpha = 0;
    float blur = 0;
    bool rim = false;
};
GlowOf glowOf(const Harness& h, PrLayoutNode node) {
    GlowOf out;
    if (node == kPrLayoutNodeNone) return out;
    const PrLayoutStyle record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
    const auto shadows = prLayoutDecorationStyleRecord(h.tree, record.groups[PrLayoutGroup_Decoration]).shadows;
    for (uint32_t i = 0; i < prLayoutShadowCount(h.tree, shadows); ++i) {
        const PrLayoutShadow s = prLayoutShadowAt(h.tree, shadows, i);
        if (s.inset) {
            out.rim = true;
            continue;
        }
        out.alpha += PrColor(s.color).a;
        out.blur = std::max(out.blur, s.blur);
    }
    return out;
}

// A window showing one AI working with `agents` agents, `phase` of a cycle into its sweep (scannerAt), its settings
// set by `configure` first, as the client policy gives them (ui_style).
struct GlowWindow {
    Harness h;
    GlowWindow(unsigned agents, double phase, const std::function<void(Harness&)>& configure = {}, CursorState state =
            CursorState::Working) {
        if (configure) configure(h);
        h.model.append(0, Entry{EntryKind::AI, "Hello."});
        h.view.cursor = [state](std::size_t) { return state; };
        h.view.activeAgents = [agents](std::size_t) { return agents; };
        h.frame();
        h.frame();
        const auto found = h.view.scanners.find(h.view.scannerKey(h.model.tab(h.model.active()).id));
        if (found != h.view.scanners.end())
            h.time = found->second.started + h.look.transcriptStyle.scannerSeconds * phase - 1.0 / 60;
        h.frame();
    }
    std::vector<PrLayoutNode> lamps() const {
        std::vector<PrLayoutNode> out;
        for (auto n = prLayoutNodeFirstChild(h.tree, h.entries().back()); n != kPrLayoutNodeNone;
             n = prLayoutNodeNextSibling(h.tree, n)) out.push_back(n);
        return out;
    }
    PrLayoutNode caret() const { return prLayoutNodeNextSibling(h.tree, h.view.prompt); }
};

// Each lit lamp of the scanner glows in its own light, and the glow scales with that light (Glenn, 2026-11-30: "Can
// you add some glow around the cursor, and the knight rider bar"): the head glows most, its afterglow less as it
// fades, and an unlit lamp not at all; the head burns near white inside its colour, with a coloured rim (ui_style
// scanner_core), and no lamp's light is whiter than the head's. Plants: no glow drawn; a glow the same on every lamp.
void scannerLampsGlowWithTheirLight() {
    // Eight lamps, the head at the last: a tail behind it, the first lamps long unlit.
    GlowWindow w(8, 0.5);
    const auto lamps = w.lamps();
    CHECK(lamps.size() == 8);
    if (lamps.size() != 8) return;
    std::vector<GlowOf> glows;
    for (const auto lamp : lamps) glows.push_back(glowOf(w.h, lamp));
    std::printf("scanner glow alpha by lamp:");
    for (const auto& g : glows) std::printf(" %.3f", g.alpha);
    std::printf("\n");
    const auto head = glows[7];
    CHECK(head.alpha > 0.5 && head.blur > 0 && head.rim);
    // The tail glows less as it fades, toward the oldest.
    CHECK(glows[6].alpha < head.alpha && glows[5].alpha < glows[6].alpha && glows[6].alpha > 0);
    // Unlit (the sweep just begun, the head at the first lamp): no glow, no rim.
    GlowWindow start(8, 0.02);
    const auto first = start.lamps();
    CHECK(first.size() == 8 && glowOf(start.h, first.front()).alpha > 0.5);
    if (first.size() == 8) CHECK(glowOf(start.h, first.back()).alpha == 0 && !glowOf(start.h, first.back()).rim);
    // The head's fill burns toward white: its smallest channel well above the unlit lamp's, and above the ink's own.
    const PrColor core = fillOf(w.h, lamps[7]), dark = fillOf(w.h, lamps[0]);
    const auto ink = nexus::style::rgb(w.h.look.transcriptStyle.scannerInk.value_or(w.h.look.tabs.selectedFill));
    CHECK(std::min({core.r, core.g, core.b}) > std::min({ink.r, ink.g, ink.b}) + 0.1f);
    CHECK(dark.b < 0.5f);
}

// The glow is drawn: offscreen at 2x, the pixels just above the head lamp are lit in the scanner's blue, more than
// just above a dimmer lamp of its tail, and above an unlit lamp they are the panel's own. Plant: a glow left out of
// the drawing.
void scannerGlowPixelsAroundTheLitLamps() {
    const auto shot = scannerFrame([](int) { return 8u; }, 96 + 30);
    CHECK(shot.lamps.size() == 8);
    if (shot.lamps.size() != 8) return;
    const auto above = [&](const PrRect& r) {
        const uint32_t x = uint32_t((r.left + r.right) / 2), y = uint32_t(r.top - 4);
        const uint8_t* p = &shot.bytes[(size_t(y) * shot.width + x) * 4];
        return int(p[2]);
    };
    // The brightest lamp by its middle pixel's blue is the head.
    size_t headAt = 0;
    int dimmest = 1 << 20;
    size_t dimAt = 0;
    const auto middle = [&](const PrRect& r) {
        const uint32_t x = uint32_t((r.left + r.right) / 2), y = uint32_t((r.top + r.bottom) / 2);
        const uint8_t* p = &shot.bytes[(size_t(y) * shot.width + x) * 4];
        return int(p[0]) + p[1] + p[2];
    };
    for (size_t i = 0; i < 8; ++i) {
        if (middle(shot.lamps[i]) > middle(shot.lamps[headAt])) headAt = i;
        if (middle(shot.lamps[i]) < dimmest) { dimmest = middle(shot.lamps[i]); dimAt = i; }
    }
    // The panel's own colour: far above the strip, between the lamps and the text.
    const PrRect& h0 = shot.lamps[headAt];
    const uint8_t* far = &shot.bytes[(size_t(h0.top - 20) * shot.width + uint32_t(h0.right + 40)) * 4];
    const int panel = far[2];
    std::printf("blue 2 pt above the head (lamp %zu): %d, above the dimmest (lamp %zu): %d, the panel %d\n", headAt,
        above(h0), dimAt, above(shot.lamps[dimAt]), panel);
    CHECK(above(h0) > panel + 12);
    CHECK(above(h0) > above(shot.lamps[dimAt]) + 8);
    CHECK(std::abs(above(shot.lamps[dimAt]) - panel) <= 3);
}

// The glow takes no room: every lamp, the caret, the reply's text and the prompt stand exactly where they stand with
// no glow at all (every glow setting 0), at two zooms, working with four agents, stopped, and broken. Plant: a glow
// drawn as margin or padding round a lamp.
void glowMovesNothing() {
    const auto none = [](Harness& h) {
        auto& ui = h.view.windowApp.surface.ui;
        ui.scanner_glow_strength = ui.scanner_glow_radius = ui.scanner_core = 0;
        ui.cursor_glow_strength = ui.cursor_glow_radius = 0;
    };
    for (const auto state : {CursorState::Working, CursorState::Idle, CursorState::Down}) {
        for (int zoom = 0; zoom < 2; ++zoom) {
            const auto zoomed = [zoom](const std::function<void(Harness&)>& more) {
                return [zoom, more](Harness& h) {
                    if (more) more(h);
                    if (zoom) h.larger();
                };
            };
            GlowWindow plain(4, 0.4, zoomed(none), state), lit(4, 0.4, zoomed({}), state);
            const auto all = [](const GlowWindow& w) {
                std::vector<PrRect> out;
                for (const auto n : w.lamps()) out.push_back(w.h.bounds(n));
                out.push_back(w.h.bounds(w.h.entries().back()));
                out.push_back(w.h.bounds(w.h.entries().front()));
                out.push_back(w.h.bounds(w.caret()));
                out.push_back(w.h.bounds(w.h.view.promptBox));
                return out;
            };
            const auto a = all(plain), b = all(lit);
            CHECK(a.size() == b.size());
            for (size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
                const bool same = a[i].left == b[i].left && a[i].top == b[i].top && a[i].right == b[i].right &&
                    a[i].bottom == b[i].bottom;
                if (!same)
                    std::fprintf(stderr, "glowMovesNothing: state %d zoom %d node %zu at %.2f,%.2f-%.2f,%.2f with the glow, "
                        "%.2f,%.2f-%.2f,%.2f without\n", int(state), zoom, i, double(b[i].left), double(b[i].top),
                        double(b[i].right), double(b[i].bottom), double(a[i].left), double(a[i].top), double(a[i].right),
                        double(a[i].bottom));
                CHECK(same);
            }
            // With every glow setting 0 nothing glows.
            for (const auto n : plain.lamps()) CHECK(glowOf(plain.h, n).alpha == 0 && !glowOf(plain.h, n).rim);
            CHECK(glowOf(plain.h, plain.caret()).alpha == 0);
        }
    }
    // The person's message last: the strip shares its row with the bubble (sendingKeepsBubbleOnScannerRow), its row
    // standing out by the glow's room on the left; its lamps stand where they stand with no glow.
    const auto person = [&](bool glows) {
        Harness h;
        if (!glows) none(h);
        h.model.append(0, Entry{EntryKind::Person, "Go."});
        h.view.cursor = [](std::size_t) { return CursorState::Working; };
        h.view.activeAgents = [](std::size_t) { return 4u; };
        h.frame();
        h.frame();
        std::vector<PrRect> out;
        for (const auto entry : h.entries())
            for (auto n = prLayoutNodeFirstChild(h.tree, entry); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(h.tree, n))
                out.push_back(h.bounds(n));
        return out;
    };
    const auto plainRow = person(false), litRow = person(true);
    CHECK(plainRow.size() == litRow.size() && plainRow.size() >= 5);
    for (size_t i = 0; i < std::min(plainRow.size(), litRow.size()); ++i)
        CHECK(plainRow[i].left == litRow[i].left && plainRow[i].top == litRow[i].top &&
            plainRow[i].right == litRow[i].right && plainRow[i].bottom == litRow[i].bottom);
}

// The cursors glow in their own colour (ui_style cursor_glow_radius, cursor_glow_strength): the broken red cell, the
// out-of-credits red as it breathes (more at its brightest than its dimmest), and the prompt's caret, more at the
// crest of its pulse than at its floor; reduced motion holds each glow still. The Lost outline has none: it is a
// hollow "unknown". Plants: the cursor glow not drawn; the caret's glow not following its pulse.
void cursorsGlow() {
    GlowWindow broken(1, 0, {}, CursorState::Down);
    const auto red = glowOf(broken.h, broken.h.entries().back());
    std::printf("broken cursor glow %.3f (blur %.2f px), caret %.3f\n", red.alpha, double(red.blur),
        glowOf(broken.h, broken.caret()).alpha);
    CHECK(red.alpha > 0.3 && red.blur > 0);
    GlowWindow lost(1, 0, {}, CursorState::Lost);
    CHECK(glowOf(lost.h, lost.lamps().empty() ? kPrLayoutNodeNone : lost.lamps().front()).alpha == 0);
    // No cursor (a tab whose state draws none): no glow and nothing breathing. Out of credits at rest now draws the grey
    // pip (Glenn, 2026-12-10), as the stopped cursor above.
    {
        Harness h;
        h.model.append(0, Entry{EntryKind::AI, "Hello."});
        h.view.cursor = [](std::size_t) { return CursorState::None; };
        h.frame();
        CHECK(h.entries().size() == 1 && !h.view.breathing);
    }
    // The caret: its glow is the one-pip lamp's (caretIsTheBluePipOutOfPhase), most at the pulse's crest and least at
    // its floor, the same at the same time.
    {
        Harness h({AIInfo{"alex", "m1"}}, true);
        h.display.headroom = h.display.potentialHeadroom = 4;
        const auto at = [&](double time) {
            h.time = time - 1.0 / 60;
            h.frame();
            return glowOf(h, prLayoutNodeNextSibling(h.tree, h.view.prompt)).alpha;
        };
        double low = 10, high = 0;
        for (int f = 0; f < 120; ++f) {
            low = std::min(low, at(10 + f / 60.0));
            high = std::max(high, at(10 + f / 60.0));
        }
        std::printf("caret glow at its floor %.3f, at its crest %.3f\n", low, high);
        CHECK(high > low + 0.1);
        CHECK(at(10.3) == at(10.3));
        // Reduced motion: the caret holds still, lit, and its glow with it.
        h.preferences.reducedMotion = true;
        const double still = at(10);
        CHECK(still > 0 && at(10.4) == still && at(10.9) == still);
    }
    // Reduced motion holds the scanner's glow still: the same glow at two times.
    {
        GlowWindow a(4, 0.2, [](Harness& h) { h.preferences.reducedMotion = true; });
        GlowWindow b(4, 0.7, [](Harness& h) { h.preferences.reducedMotion = true; });
        const auto la = a.lamps(), lb = b.lamps();
        CHECK(la.size() == lb.size());
        for (size_t i = 0; i < std::min(la.size(), lb.size()); ++i) CHECK(glowOf(a.h, la[i]).alpha == glowOf(b.h, lb[i]).alpha);
    }
}

// The prompt's caret is a one-pip knight rider bar in its orange, out of phase (Glenn, 2026-11-30: "make the prompt
// orange equivalent to a one pip knight rider bar (but have it out of phase, thanks!)"): drawn by the scanner's lamp
// (scannerLamp, lampGlow) on the scanner's clock (View::scanners), its light half a cycle from the blue pip's
// (scanner_glow.h PipPulse::opposite). With the scanner's ink set to the caret's orange, the caret's fill, glow and rim
// at any moment are exactly the one pip's half a cycle later; in their own inks the caret is orange and the pip blue,
// and the blue at its brightest has the orange at its dimmest. Plants: the caret in phase; the caret's own pulse and
// glow (promptPulse); the caret in the scanner's blue.
void caretIsTheBluePipOutOfPhase() {
    const auto sameInk = [](Harness& h) {
        h.display.headroom = h.display.potentialHeadroom = 4;
        h.view.windowApp.transcriptStyle.scannerInk = h.view.windowApp.surface.prompt.caretInk;
    };
    const auto same = [](PrColor a, PrColor b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; };
    for (const double phase : {0.0, 0.1, 0.25, 0.4, 0.5, 0.63, 0.8, 0.95, 1.3}) {
        GlowWindow now(1, phase, sameInk), later(1, phase + 0.5, sameInk);
        const auto lamps = later.lamps();
        CHECK(lamps.size() == 1 && now.caret() != kPrLayoutNodeNone);
        if (lamps.size() != 1 || now.caret() == kPrLayoutNodeNone) continue;
        const PrColor caret = fillOf(now.h, now.caret()), pip = fillOf(later.h, lamps[0]);
        const GlowOf caretGlow = glowOf(now.h, now.caret()), pipGlow = glowOf(later.h, lamps[0]);
        if (!same(caret, pip) || caretGlow.alpha != pipGlow.alpha)
            std::fprintf(stderr, "phase %.2f: caret %.3f %.3f %.3f glow %.3f, the pip half a cycle on %.3f %.3f %.3f glow %.3f\n",
                phase, double(caret.r), double(caret.g), double(caret.b), caretGlow.alpha, double(pip.r), double(pip.g),
                double(pip.b), pipGlow.alpha);
        CHECK(same(caret, pip));
        CHECK(caretGlow.alpha == pipGlow.alpha && caretGlow.blur == pipGlow.blur && caretGlow.rim == pipGlow.rim);
    }
    // Their own inks: the caret orange, the pip blue; opposite on one clock.
    const auto hdr = [](Harness& h) { h.display.headroom = h.display.potentialHeadroom = 4; };
    GlowWindow bright(1, 0.5, hdr), dim(1, 0.0, hdr);
    CHECK(bright.lamps().size() == 1 && dim.lamps().size() == 1);
    if (bright.lamps().size() != 1 || dim.lamps().size() != 1) return;
    const PrColor caretDim = fillOf(bright.h, bright.caret()), caretBright = fillOf(dim.h, dim.caret());
    const PrColor pipBright = fillOf(bright.h, bright.lamps()[0]), pipDim = fillOf(dim.h, dim.lamps()[0]);
    std::printf("blue pip bright %.3f / dim %.3f; orange caret then %.3f / %.3f\n", double(pipBright.b), double(pipDim.b),
        double(caretDim.r), double(caretBright.r));
    CHECK(caretBright.r > caretBright.b && pipBright.b > pipBright.r);
    CHECK(pipBright.b > pipDim.b + 0.3f && caretBright.r > caretDim.r + 0.3f);
    CHECK(glowOf(dim.h, dim.caret()).alpha > glowOf(bright.h, bright.caret()).alpha + 0.1);
}

// A frame of one AI working with one agent, drawn at 2x (offscreen.h) `phase` cycles into its sweep's third cycle, of
// made-up 60 Hz time from the moment it starts working: its pixels, and the blue pip's and the caret's boxes in pixels.
struct PipFrame {
    std::vector<uint8_t> bytes;
    uint32_t width = 0, height = 0;
    PrRect pip{}, caret{};
    bool drawn = false;
};
PipFrame pipFrame(double phase, const char* png = nullptr) {
    const PrVec2 extent{520, 400};
    const float ratio = 2;
    Harness h;
    h.extent = h.view.extent = extent;
    h.model.append(0, Entry{EntryKind::AI, "Working with one agent."});
    h.view.cursor = [](std::size_t) { return CursorState::Working; };
    h.view.activeAgents = [](std::size_t) { return 1u; };
    OffscreenFrame shot(h.view, h.fonts, extent, ratio, false);
    const int frames = int(std::lround((2 + phase) * h.view.windowApp.transcriptStyle.scannerSeconds * 60));
    for (int f = 0; f <= frames; ++f) shot.frame();
    PipFrame out;
    out.width = uint32_t(extent.x * ratio);
    out.height = uint32_t(extent.y * ratio);
    PrLayoutTree* tree = prUiTree(shot.ui());
    PrLayoutNode last = kPrLayoutNodeNone;
    for (auto n = prLayoutNodeFirstChild(tree, h.view.conversation); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
        last = n;
    const auto pip = prLayoutNodeFirstChild(tree, last), caret = prLayoutNodeNextSibling(tree, h.view.prompt);
    if (pip == kPrLayoutNodeNone || caret == kPrLayoutNodeNone) return out;
    const auto scaled = [&](PrLayoutNode n) {
        const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, n, PrLayoutCoordinates_Viewport));
        return PrRect{r.left * ratio, r.top * ratio, r.right * ratio, r.bottom * ratio};
    };
    out.pip = scaled(pip);
    out.caret = scaled(caret);
    out.drawn = shot.pixels(out.bytes, false);
    if (png && !shot.write(png, false)) out.drawn = false;
    return out;
}

// The pixels drawn: the frame pair at the blue pip's brightest and dimmest. In the first the middle of the blue pip is
// bright and the orange caret's dim; in the second the other way round. Plant: the caret in phase with the pip.
void caretPixelsAreOutOfPhase() {
    const auto blueBright = pipFrame(0.5), blueDim = pipFrame(0.0);
    CHECK(blueBright.drawn && blueDim.drawn);
    if (!blueBright.drawn || !blueDim.drawn) return;
    const auto middle = [](const PipFrame& f, const PrRect& r, int channel) {
        const uint32_t x = uint32_t((r.left + r.right) / 2), y = uint32_t((r.top + r.bottom) / 2);
        return int(f.bytes[(size_t(y) * f.width + x) * 4 + channel]);
    };
    const int pipOn = middle(blueBright, blueBright.pip, 2), pipOff = middle(blueDim, blueDim.pip, 2);
    const int caretOff = middle(blueBright, blueBright.caret, 0), caretOn = middle(blueDim, blueDim.caret, 0);
    std::printf("blue pip's blue %d bright / %d dim; the orange caret's red then %d / %d\n", pipOn, pipOff, caretOff, caretOn);
    CHECK(pipOn > pipOff + 60);
    CHECK(caretOn > caretOff + 60);
}

// `nexus_input_tests --pip-phase-shot DIR`: the frame pair of caretPixelsAreOutOfPhase, whole windows at 2x:
// DIR/pip-phase-blue-bright.png (the blue pip at its brightest, the orange caret at its dimmest) and
// DIR/pip-phase-blue-dim.png (the other way round).
int pipPhaseShot(const char* dir) {
    const std::string bright = std::string(dir) + "/pip-phase-blue-bright.png", dim = std::string(dir) + "/pip-phase-blue-dim.png";
    return pipFrame(0.5, bright.c_str()).drawn && pipFrame(0.0, dim.c_str()).drawn ? 0 : 1;
}

// Every glow setting is what the window draws (docs/configuration-audit.md: no inert setting): scanner_glow_strength
// and scanner_glow_radius change the head lamp's glow, scanner_core how white its core burns, cursor_glow_strength and
// cursor_glow_radius the broken cursor's glow and the caret's. Plant: any one of them left unread.
void glowSettingsAreDrawn() {
    const auto head = [](const std::function<void(UiMetrics&)>& set) {
        GlowWindow w(8, 0.5, [&](Harness& h) { set(h.view.windowApp.surface.ui); });
        const auto lamps = w.lamps();
        return std::make_pair(lamps.empty() ? GlowOf{} : glowOf(w.h, lamps.back()),
            lamps.empty() ? PrColor{} : fillOf(w.h, lamps.back()));
    };
    const auto shipped = head([](UiMetrics&) {});
    const auto fainter = head([](UiMetrics& ui) { ui.scanner_glow_strength /= 2; });
    const auto wider = head([](UiMetrics& ui) { ui.scanner_glow_radius *= 2; });
    const auto cool = head([](UiMetrics& ui) { ui.scanner_core = 0; });
    CHECK(fainter.first.alpha < shipped.first.alpha - 0.1 && fainter.first.alpha > 0);
    CHECK(wider.first.blur > shipped.first.blur * 1.5f && near(float(wider.first.alpha), float(shipped.first.alpha)));
    CHECK(std::min({cool.second.r, cool.second.g}) < std::min({shipped.second.r, shipped.second.g}) - 0.05f);
    CHECK(!cool.first.rim && shipped.first.rim);
    const auto cursors = [](const std::function<void(UiMetrics&)>& set) {
        GlowWindow w(1, 0, [&](Harness& h) { set(h.view.windowApp.surface.ui); }, CursorState::Down);
        return std::make_pair(glowOf(w.h, w.h.entries().back()), glowOf(w.h, w.caret()));
    };
    const auto base = cursors([](UiMetrics&) {});
    const auto faint = cursors([](UiMetrics& ui) { ui.cursor_glow_strength /= 2; });
    const auto wide = cursors([](UiMetrics& ui) { ui.cursor_glow_radius *= 2; });
    CHECK(faint.first.alpha < base.first.alpha - 0.1 && wide.first.blur > base.first.blur * 1.5f);
    // The caret is a one-pip scanner lamp (caretIsTheBluePipOutOfPhase): the scanner's glow settings are its, and the
    // state cursor's leave it alone.
    CHECK(faint.second.alpha == base.second.alpha && wide.second.blur == base.second.blur && base.second.alpha > 0);
    const auto scannerFaint = cursors([](UiMetrics& ui) { ui.scanner_glow_strength /= 2; });
    const auto scannerWide = cursors([](UiMetrics& ui) { ui.scanner_glow_radius *= 2; });
    CHECK(scannerFaint.second.alpha < base.second.alpha - 0.05 && scannerWide.second.blur > base.second.blur * 1.5f);
    // The scanner's settings leave the state cursor alone and the cursors' leave the scanner alone.
    const auto scannerOnly = cursors([](UiMetrics& ui) { ui.scanner_glow_strength = 0; ui.scanner_glow_radius = 0; });
    CHECK(scannerOnly.first.alpha == base.first.alpha && scannerOnly.second.alpha == 0);
    const auto cursorOnly = head([](UiMetrics& ui) { ui.cursor_glow_strength = 0; ui.cursor_glow_radius = 0; });
    CHECK(cursorOnly.first.alpha == shipped.first.alpha);
}

// `nexus_input_tests --pips-shot DIR`: the working scanner as agents come and go: three lamps, a fourth from frame
// 110, back to three from frame 230, drawn at 2x every 3 frames from frame 98 to 260 (offscreen.h), each frame's strip
// zoomed 3x and stacked top to bottom in DIR/scanner-pips.png, a red mark in the margin on the rows where the count
// changed. Prints each lamp's blue level per row.
int pipsShot(const char* dir) {
    constexpr uint32_t kZoom = 3, kPad = 8, kMark = 6;
    const auto agents = [](int f) { return f < 110 ? 3u : (f < 230 ? 4u : 3u); };
    std::vector<uint8_t> sheet;
    uint32_t cropW = 0, cropH = 0, rows = 0, x0 = 0, y0 = 0;
    for (int f = 98; f <= 260; f += 3) {
        const auto shot = scannerFrame(agents, f);
        if (shot.bytes.empty() || shot.lamps.empty()) return 1;
        std::printf("frame %3d:", f);
        for (const auto& r : shot.lamps) {
            const uint32_t x = uint32_t((r.left + r.right) / 2), y = uint32_t((r.top + r.bottom) / 2);
            std::printf(" %3d", shot.bytes[(size_t(y) * shot.width + x) * 4 + 2]);
        }
        std::printf("\n");
        if (!cropW) {
            x0 = uint32_t(std::max(0.f, shot.lamps.front().left - kPad));
            y0 = uint32_t(std::max(0.f, shot.lamps.front().top - kPad));
            cropW = std::min(shot.width - x0, uint32_t(6 * (shot.lamps.front().right - shot.lamps.front().left) * 2.2f) + 2 * kPad);
            cropH = std::min(shot.height - y0, uint32_t(shot.lamps.front().bottom - shot.lamps.front().top) + 2 * kPad);
        }
        const bool changed = agents(f) != agents(f - 3);
        const uint32_t rowW = (cropW + kMark) * kZoom;
        sheet.resize(size_t(rowW) * 4 * cropH * kZoom * (rows + 1));
        for (uint32_t y = 0; y < cropH * kZoom; ++y)
            for (uint32_t x = 0; x < rowW; ++x) {
                uint8_t* to = &sheet[((size_t(rows) * cropH * kZoom + y) * rowW + x) * 4];
                if (x < kMark * kZoom) {
                    const uint8_t mark[4] = {uint8_t(changed ? 220 : 0), 0, 0, 255};
                    std::memcpy(to, mark, 4);
                } else {
                    std::memcpy(to, &shot.bytes[(size_t(y0 + y / kZoom) * shot.width + x0 + (x / kZoom - kMark)) * 4], 4);
                }
            }
        ++rows;
    }
    return writePng(sheet, {(cropW + kMark) * kZoom, cropH * kZoom * rows}, (std::string(dir) + "/scanner-pips.png").c_str()) ? 0 : 1;
}

// `nexus_input_tests --scanner-shot DIR`: the working scanner of eight lamps, the second cycle of its sweep drawn at 2x
// every 6 frames of made-up 60 Hz time (offscreen.h), each frame's strip zoomed 3x and stacked top to bottom in
// DIR/scanner-sweep.png; the shipped ui_style scanner_decay_seconds. Prints each lamp's level per row.
int scannerShot(const char* dir) {
    const PrVec2 extent{520, 260};
    const float ratio = 2;
    const uint32_t w = uint32_t(extent.x * ratio), hgt = uint32_t(extent.y * ratio);
    Harness h;
    h.extent = h.view.extent = extent;
    h.model.append(0, Entry{EntryKind::AI, "Working with eight agents."});
    h.view.cursor = [](std::size_t) { return CursorState::Working; };
    h.view.activeAgents = [](std::size_t) { return 8u; };
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, extent, ratio, false);
    constexpr uint32_t kZoom = 3, kPad = 8;
    std::vector<uint8_t> sheet;
    uint32_t cropW = 0, cropH = 0, rows = 0;
    for (int f = 0; f < 180; ++f) {
        shot.frame();
        if (f < 90 || f % 6 != 0) continue;
        PrLayoutTree* tree = prUiTree(shot.ui());
        PrLayoutNode last = kPrLayoutNodeNone;
        for (auto n = prLayoutNodeFirstChild(tree, h.view.conversation); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            last = n;
        PrRect strip{1e9f, 1e9f, -1e9f, -1e9f};
        std::printf("frame %3d:", f);
        for (auto n = prLayoutNodeFirstChild(tree, last); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n)) {
            const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, n, PrLayoutCoordinates_Viewport));
            strip = {std::min(strip.left, r.left), std::min(strip.top, r.top), std::max(strip.right, r.right),
                std::max(strip.bottom, r.bottom)};
            PrLayoutStyle record = prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, n));
            std::printf(" %3d", int(std::lround(double(prLayoutDecorationStyleRecord(tree,
                record.groups[PrLayoutGroup_Decoration]).background.b) * 255)));
        }
        std::printf("\n");
        std::vector<uint8_t> bytes;
        if (!shot.pixels(bytes, false)) return 1;
        const uint32_t x0 = uint32_t(std::max(0.f, strip.left * ratio - kPad)), y0 = uint32_t(std::max(0.f, strip.top * ratio - kPad));
        const uint32_t cw = std::min(w - x0, uint32_t((strip.right - strip.left) * ratio) + 2 * kPad);
        const PrRect lamp = prLayoutRectToPx(prLayoutNodeBounds(tree, prLayoutNodeFirstChild(tree, last), PrLayoutCoordinates_Viewport));
        const uint32_t ch = std::min(hgt - y0, uint32_t((lamp.bottom - lamp.top) * ratio) + 2 * kPad);
        if (!cropW) { cropW = cw; cropH = ch; }
        sheet.resize(size_t(cropW * kZoom) * 4 * cropH * kZoom * (rows + 1));
        for (uint32_t y = 0; y < cropH * kZoom; ++y)
            for (uint32_t x = 0; x < cropW * kZoom; ++x)
                std::memcpy(&sheet[((size_t(rows) * cropH * kZoom + y) * cropW * kZoom + x) * 4],
                    &bytes[(size_t(y0 + y / kZoom) * w + x0 + x / kZoom) * 4], 4);
        ++rows;
    }
    return writePng(sheet, {cropW * kZoom, cropH * kZoom * rows}, (std::string(dir) + "/scanner-sweep.png").c_str()) ? 0 : 1;
}

// `nexus_input_tests --scanner-frames DIR [--fps N] [--seconds S] [--ink RRGGBB] [--hdr H]`: the working scanner of eight
// lamps drawn frame by frame at exact moments (a function of time, never real time), S seconds from a moment two cycles
// into its sweep so the afterglow is all there, N frames a second, at 2x, each frame cropped to the strip and a margin
// of the window around it: DIR/frame-00000.png (straight alpha), or with --hdr DIR/frame-00000.f16, raw RGBA half
// floats of the extended sRGB the renderer gives for a display of headroom H (as an XDR display's, the window draws its
// scanner brighter with it). --ink sets ui_style scanner_ink for the render (as the config does). With S a whole
// number of cycles the last frame is one frame short of the first. DIR/size.txt holds "width height".
int scannerFrames(int argc, char** argv) {
    const char* dir = argv[2];
    int fps = 60;
    double seconds = 1.5, headroom = 0;
    std::optional<unsigned> ink;
    for (int i = 3; i + 1 < argc; i += 2) {
        const std::string flag = argv[i];
        if (flag == "--fps") fps = std::atoi(argv[i + 1]);
        else if (flag == "--seconds") seconds = std::atof(argv[i + 1]);
        else if (flag == "--ink") ink = unsigned(std::strtoul(argv[i + 1], nullptr, 16));
        else if (flag == "--hdr") headroom = std::atof(argv[i + 1]);
        else { std::fprintf(stderr, "scanner-frames: unknown flag %s\n", flag.c_str()); return 2; }
    }
    if (fps < 1 || seconds <= 0) return 2;
    const PrVec2 extent{520, 260};
    const float ratio = 2;
    const uint32_t w = uint32_t(extent.x * ratio), hgt = uint32_t(extent.y * ratio);
    Harness h;
    h.extent = h.view.extent = extent;
    h.view.windowApp.transcriptStyle.scannerInk = ink; // as the ui_style config gives it (window_app.cpp)
    h.model.append(0, Entry{EntryKind::AI, "Working with eight agents."});
    h.view.cursor = [](std::size_t) { return CursorState::Working; };
    h.view.activeAgents = [](std::size_t) { return 8u; };
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, extent, ratio, false);
    if (headroom > 0) shot.setHeadroom(float(headroom));
    shot.frameAt(1000, 1.0 / 60); // the sweep starts here
    constexpr double kWarm = 3.0; // two cycles: the afterglow reaches back decay * ln 510 seconds, at most
    const int frames = int(std::lround(seconds * fps));
    uint32_t x0 = 0, y0 = 0, cw = 0, ch = 0;
    for (int f = 0; f < frames; ++f) {
        shot.frameAt(1000 + kWarm + double(f) / fps, 1.0 / fps);
        PrLayoutTree* tree = prUiTree(shot.ui());
        PrLayoutNode last = kPrLayoutNodeNone;
        for (auto n = prLayoutNodeFirstChild(tree, h.view.conversation); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            last = n;
        if (!cw) {
            PrRect strip{1e9f, 1e9f, -1e9f, -1e9f};
            for (auto n = prLayoutNodeFirstChild(tree, last); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n)) {
                const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, n, PrLayoutCoordinates_Viewport));
                strip = {std::min(strip.left, r.left), std::min(strip.top, r.top), std::max(strip.right, r.right),
                    std::max(strip.bottom, r.bottom)};
            }
            const float padX = 28 * ratio, padTop = 6 * ratio, padBottom = 20 * ratio;
            x0 = uint32_t(std::max(0.f, strip.left * ratio - padX));
            y0 = uint32_t(std::max(0.f, strip.top * ratio - padTop));
            cw = std::min(w - x0, uint32_t((strip.right - strip.left) * ratio + 2 * padX)) & ~1u;
            ch = std::min(hgt - y0, uint32_t((strip.bottom - strip.top) * ratio + padTop + padBottom)) & ~1u;
            std::FILE* size = std::fopen((std::string(dir) + "/size.txt").c_str(), "w");
            if (!size) return 1;
            std::fprintf(size, "%u %u\n", cw, ch);
            std::fclose(size);
        }
        char name[64];
        const size_t pixel = headroom > 0 ? 8 : 4;
        std::vector<uint8_t> bytes, crop(size_t(cw) * ch * pixel);
        if (!(headroom > 0 ? shot.pixelsHdr(bytes, false) : shot.pixels(bytes, false))) return 1;
        for (uint32_t y = 0; y < ch; ++y)
            std::memcpy(&crop[size_t(y) * cw * pixel], &bytes[(size_t(y0 + y) * w + x0) * pixel], size_t(cw) * pixel);
        if (headroom > 0) {
            std::snprintf(name, sizeof name, "/frame-%05d.f16", f);
            std::FILE* out = std::fopen((std::string(dir) + name).c_str(), "wb");
            if (!out) return 1;
            std::fwrite(crop.data(), 1, crop.size(), out);
            std::fclose(out);
        } else {
            std::snprintf(name, sizeof name, "/frame-%05d.png", f);
            if (!writePng(crop, {cw, ch}, (std::string(dir) + name).c_str())) return 1;
        }
    }
    return 0;
}

// `nexus_input_tests --nudge-shot DIR`: the scanner through a nudge (an empty Enter pressed while the AI works with
// nothing queued; Glenn, 2026-12-01: "make the whole knight rider display flash bright then quickly fade on the nudge
// too"; 2026-12-02: "extend the nudge so it flashes, then goes dark, before restarting the knight rider sweep left to
// right"), drawn at 2x through the window's offscreen frame on made-up time, the Enter pressed through the prompt as the
// window takes it: one frame before the press (the head mid-sweep), the frame after it (every lamp flashing), half way
// through the fade, in the dark, the frame the sweep restarts (its first lamp lit, on the left), and 0.4 s on. Writes
// DIR/nudge-0-before.png, nudge-1-flash.png, nudge-2-fade.png, nudge-3-dark.png, nudge-4-restart.png,
// nudge-5-sweep.png, each the strip cropped, and DIR/nudge-strip.png with the six stacked top to bottom in that order.
int nudgeShot(const char* dir) {
    const PrVec2 extent{520, 260};
    const float ratio = 2;
    const uint32_t w = uint32_t(extent.x * ratio), hgt = uint32_t(extent.y * ratio);
    Harness h;
    h.extent = h.view.extent = extent;
    h.model.append(0, Entry{EntryKind::AI, "Working with eight agents."});
    h.view.cursor = [](std::size_t) { return CursorState::Working; };
    h.view.activeAgents = [](std::size_t) { return 8u; };
    h.frame();
    OffscreenFrame shot(h.view, h.fonts, extent, ratio, false);
    shot.frameAt(1000, 1.0 / 60); // the sweep starts here
    const auto& style = h.view.windowApp.transcriptStyle;
    const double nudged = 1000 + 3 + 0.6;   // two cycles warm, then the head well along the strip
    for (double t = 1000 + 1.0 / 60; t < nudged - 1.0 / 60; t += 1.0 / 60) shot.frameAt(t, 1.0 / 60);
    struct Still {
        const char* name;
        double time;
    };
    const double fade = style.scannerNudgeSeconds, dark = style.scannerNudgeDarkSeconds, step = 1.0 / 60;
    const double restart = nudged + std::ceil((fade + dark) * 60) / 60;     // the first frame at or after the restart
    const Still stills[] = {{"nudge-0-before", nudged - step}, {"nudge-1-flash", nudged + step},
        {"nudge-2-fade", nudged + std::round(fade * 30) / 60}, {"nudge-3-dark", nudged + std::round((fade + dark / 2) * 60) / 60},
        {"nudge-4-restart", restart}, {"nudge-5-sweep", restart + 0.4}};
    uint32_t x0 = 0, y0 = 0, cw = 0, ch = 0;
    std::vector<uint8_t> strip;
    double last = nudged - 2.0 / 60;
    for (const Still& still : stills) {
        for (double t = last + 1.0 / 60; t < still.time - 1e-9; t += 1.0 / 60) {
            if (std::abs(t - nudged) < 1e-6) {
                // The press: Enter down and up into the window's UI, as the window takes keys (Harness::push).
                for (PrAppEventKind kind : {PrAppEventKind(PrAppEventKind_KeyDown), PrAppEventKind(PrAppEventKind_KeyUp)}) {
                    auto e = keyEvent(kind, PrAppKey_Enter, PrAppKeyCode_Enter);
                    e.time = t;
                    if (!editKeyTaken(h.view, shot.ui(), e)) prUiPushEvent(shot.ui(), kPrUiViewportMain, &e);
                }
            }
            shot.frameAt(t, 1.0 / 60);
        }
        shot.frameAt(still.time, 1.0 / 60);
        last = still.time;
        PrLayoutTree* tree = prUiTree(shot.ui());
        PrLayoutNode row = kPrLayoutNodeNone;
        for (auto n = prLayoutNodeFirstChild(tree, h.view.conversation); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            row = n;
        if (!cw) {
            PrRect lamps{1e9f, 1e9f, -1e9f, -1e9f};
            for (auto n = prLayoutNodeFirstChild(tree, row); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n)) {
                const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, n, PrLayoutCoordinates_Viewport));
                lamps = {std::min(lamps.left, r.left), std::min(lamps.top, r.top), std::max(lamps.right, r.right),
                    std::max(lamps.bottom, r.bottom)};
            }
            const float padX = 28 * ratio, padY = 16 * ratio;
            x0 = uint32_t(std::max(0.f, lamps.left * ratio - padX));
            y0 = uint32_t(std::max(0.f, lamps.top * ratio - padY));
            cw = std::min(w - x0, uint32_t((lamps.right - lamps.left) * ratio + 2 * padX)) & ~1u;
            ch = std::min(hgt - y0, uint32_t((lamps.bottom - lamps.top) * ratio + 2 * padY)) & ~1u;
        }
        std::vector<uint8_t> bytes, crop(size_t(cw) * ch * 4);
        if (!shot.pixels(bytes, false)) return 1;
        for (uint32_t y = 0; y < ch; ++y)
            std::memcpy(&crop[size_t(y) * cw * 4], &bytes[(size_t(y0 + y) * w + x0) * 4], size_t(cw) * 4);
        strip.insert(strip.end(), crop.begin(), crop.end());
        const std::string path = std::string(dir) + "/" + still.name + ".png";
        if (!writePng(crop, {cw, ch}, path.c_str())) return 1;
        std::printf("wrote %s (%.3f s after the press)\n", path.c_str(), still.time - nudged);
        if (still.time > nudged && std::abs(h.view.scanners[h.view.scannerKey(h.active().id)].nudged - nudged) > 1e-6) {
            std::fprintf(stderr, "the Enter did not nudge\n");
            return 1;
        }
    }
    const std::string path = std::string(dir) + "/nudge-strip.png";
    if (!writePng(strip, {cw, uint32_t(ch * std::size(stills))}, path.c_str())) return 1;
    std::printf("wrote %s: before, flash, fade, dark, restart, sweep, top to bottom\n", path.c_str());
    return 0;
}

// `nexus_input_tests --scanner-blip-shot DIR`: the scanner of an AI working with three agents whose count rises to four
// for two frames and falls back (Glenn, 2026-12-01: "phantom flashes of cells in the knight rider bar for a few
// frames"), drawn at 2x, 60 Hz made-up time, from the frame before the rise to three after it: DIR/blip-before.png with
// no hold (the window before scanner_count_hold: the phantom lamp at the right end), DIR/blip-after.png with the shipped
// hold, each the frames stacked top to bottom, and DIR/blip-before-N.png, DIR/blip-after-N.png for each frame.
int scannerBlipShot(const char* dir) {
    const double hz = 60;
    const int blip = int(1.3 * hz), first = blip - 1, frames = blip + 4;
    for (const bool held : {false, true}) {
        const auto drawn = scannerFrames([=](int f) { return f >= blip && f < blip + 2 ? 4u : 3u; }, hz, frames, first,
                                         held ? -1.f : 0.f);
        if (drawn.empty() || drawn[0].bytes.empty() || drawn[0].lamps.empty()) return 1;
        const uint32_t w = drawn[0].width;
        // Room for four lamps, whichever frame: the first lamp's left to the fourth's place, and the glow round them.
        const PrRect a = drawn[0].lamps.front(), b = drawn[0].lamps.back();
        const float pitch = drawn[0].lamps.size() > 1 ? drawn[0].lamps[1].left - a.left : (a.right - a.left) * 1.2f;
        const float pad = 48;
        const uint32_t x0 = uint32_t(std::max(0.f, a.left - pad)), y0 = uint32_t(std::max(0.f, a.top - pad));
        const uint32_t cw = std::min(w - x0, uint32_t(b.right + pitch * 2 - a.left + 2 * pad)) & ~1u;
        const uint32_t ch = std::min(drawn[0].height - y0, uint32_t(a.bottom - a.top + 2 * pad)) & ~1u;
        std::vector<uint8_t> strip;
        for (std::size_t i = 0; i < drawn.size(); ++i) {
            std::vector<uint8_t> crop(size_t(cw) * ch * 4);
            for (uint32_t y = 0; y < ch; ++y)
                std::memcpy(&crop[size_t(y) * cw * 4], &drawn[i].bytes[(size_t(y0 + y) * w + x0) * 4], size_t(cw) * 4);
            // A one-pixel grey rule under each frame, so the stacked frames read apart.
            for (uint32_t x = 0; x < cw; ++x) std::memset(&crop[(size_t(ch - 1) * cw + x) * 4], 0x60, 4);
            strip.insert(strip.end(), crop.begin(), crop.end());
            const std::string path = std::string(dir) + "/blip-" + (held ? "after" : "before") + "-" +
                std::to_string(int(first + i) - blip) + ".png";
            if (!writePng(crop, {cw, ch}, path.c_str())) return 1;
            std::printf("wrote %s: %zu lamps\n", path.c_str(), drawn[i].lamps.size());
        }
        const std::string path = std::string(dir) + "/blip-" + (held ? "after" : "before") + ".png";
        if (!writePng(strip, {cw, ch * uint32_t(drawn.size())}, path.c_str())) return 1;
        std::printf("wrote %s: frames %d to %d around the rise, top to bottom\n", path.c_str(), first - blip,
                    frames - 1 - blip);
    }
    return 0;
}

// `nexus_input_tests --cursor-states-shot DIR`: the state cursor in its four looks (cursor.h CursorLook) drawn at 2x
// (offscreen.h) under one reply, side by side, left to right: idle (solid grey: stopped, waiting for input), working
// (the pulse), lost (the hollow outline: nexus does not know right now) and broken (red). Writes
// DIR/cursor-<state>.png for each, DIR/cursor-states.png with the four together, and DIR/cursor-states-zoom.png, each
// cursor's neighbourhood enlarged four times, nearest pixel. Reads each cursor back from the drawing and exits 1
// unless idle is filled, lost is hollow (its middle the background, its edge ink) in idle's place, and the four
// differ.
// An RGBA8 picture, for the shots below.
struct Picture {
    std::vector<uint8_t> bytes;
    uint32_t width = 0, height = 0;
};

// The part of `from` (`width` px wide, drawn at `ratio`) around `r` (in points), `pad` px out on every side, each pixel
// made `zoom` by `zoom` (nearest).
Picture cropAround(const std::vector<uint8_t>& from, uint32_t width, uint32_t height, float ratio, PrRect r,
    uint32_t pad, uint32_t zoom) {
    const auto x0 = uint32_t(std::max(0.f, r.left * ratio - float(pad))), y0 = uint32_t(std::max(0.f, r.top * ratio - float(pad)));
    const auto x1 = std::min(width, uint32_t(r.right * ratio + float(pad))), y1 = std::min(height, uint32_t(r.bottom * ratio + float(pad)));
    Picture out;
    out.width = (x1 - x0) * zoom;
    out.height = (y1 - y0) * zoom;
    out.bytes.resize(size_t(out.width) * out.height * 4);
    for (uint32_t y = 0; y < out.height; ++y)
        for (uint32_t x = 0; x < out.width; ++x)
            std::memcpy(&out.bytes[(size_t(y) * out.width + x) * 4], &from[(size_t(y0 + y / zoom) * width + x0 + x / zoom) * 4], 4);
    return out;
}

// `parts` side by side (`across`) or top to bottom, a 4 px black line between them.
Picture joined(const std::vector<Picture>& parts, bool across) {
    Picture out;
    for (const auto& p : parts) {
        out.width = across ? out.width + p.width + 4 : std::max(out.width, p.width);
        out.height = across ? std::max(out.height, p.height) : out.height + p.height + 4;
    }
    out.bytes.assign(size_t(out.width) * out.height * 4, 0);
    for (size_t i = 3; i < out.bytes.size(); i += 4) out.bytes[i] = 255;
    uint32_t at = 0;
    for (const auto& p : parts) {
        for (uint32_t y = 0; y < p.height; ++y)
            std::memcpy(&out.bytes[((size_t(across ? y : at + y)) * out.width + (across ? at : 0)) * 4],
                &p.bytes[size_t(y) * p.width * 4], size_t(p.width) * 4);
        at += (across ? p.width : p.height) + 4;
    }
    return out;
}

// `nexus_input_tests --glow-shot DIR`: the glow around the cursors and the scanner's lamps (Glenn, 2026-11-30: "Can you
// add some glow around the cursor, and the knight rider bar"), drawn at 2x (offscreen.h, SDR) and enlarged 3x, nearest:
// DIR/glow-scanner.png, eight lamps at four moments of a sweep, top to bottom; DIR/glow-cursors.png, left to right the
// state cursor stopped (grey), working (one agent), broken (red), out of credits checking (red, breathing), unknown (the
// outline), then the prompt's caret; DIR/glow-frame.png, a whole window working with eight agents, unenlarged, and
// DIR/glow-person-row.png, one working with four under the person's last message, whose row the strip shares.
int glowShot(const char* dir) {
    constexpr uint32_t kZoom = 3, kPad = 28;
    const float ratio = 2;
    const PrVec2 extent{640, 420};
    const uint32_t w = uint32_t(extent.x * ratio), hgt = uint32_t(extent.y * ratio);
    const auto lastEntry = [](PrLayoutTree* tree, PrLayoutNode column) {
        PrLayoutNode last = kPrLayoutNodeNone;
        for (auto n = prLayoutNodeFirstChild(tree, column); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            last = n;
        return last;
    };
    const auto bounds = [](PrLayoutTree* tree, PrLayoutNode n) {
        return prLayoutRectToPx(prLayoutNodeBounds(tree, n, PrLayoutCoordinates_Viewport));
    };
    // The scanner, eight lamps, at four moments of its second cycle.
    {
        Harness h;
        h.extent = h.view.extent = extent;
        h.model.append(0, Entry{EntryKind::AI, "Working with eight agents."});
        h.view.cursor = [](std::size_t) { return CursorState::Working; };
        h.view.activeAgents = [](std::size_t) { return 8u; };
        h.frame();
        OffscreenFrame shot(h.view, h.fonts, extent, ratio, false);
        std::vector<Picture> rows;
        for (int f = 0; f <= 126; ++f) {
            shot.frame();
            if (f != 96 && f != 106 && f != 116 && f != 126) continue;
            PrLayoutTree* tree = prUiTree(shot.ui());
            const auto last = lastEntry(tree, h.view.conversation);
            PrRect strip{1e9f, 1e9f, -1e9f, -1e9f};
            for (auto n = prLayoutNodeFirstChild(tree, last); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n)) {
                const PrRect r = bounds(tree, n);
                strip = {std::min(strip.left, r.left), std::min(strip.top, r.top), std::max(strip.right, r.right),
                    std::max(strip.bottom, r.bottom)};
            }
            std::vector<uint8_t> bytes;
            if (!shot.pixels(bytes, false)) return 1;
            rows.push_back(cropAround(bytes, w, hgt, ratio, strip, kPad, kZoom));
            if (f == 126 && !shot.write((std::string(dir) + "/glow-frame.png").c_str(), false)) return 1;
        }
        auto sheet = joined(rows, false);
        // The strip sharing its row with the person's last message.
        Harness p;
        p.extent = p.view.extent = extent;
        p.model.append(0, Entry{EntryKind::Person, "Go on with the next part."});
        p.view.cursor = [](std::size_t) { return CursorState::Working; };
        p.view.activeAgents = [](std::size_t) { return 4u; };
        p.frame();
        OffscreenFrame personShot(p.view, p.fonts, extent, ratio, false);
        for (int f = 0; f < 100; ++f) personShot.frame();
        if (!personShot.write((std::string(dir) + "/glow-person-row.png").c_str(), false)) return 1;
        if (!writePng(sheet.bytes, {sheet.width, sheet.height}, (std::string(dir) + "/glow-scanner.png").c_str())) return 1;
    }
    // The cursors.
    {
        const CursorState states[] = {CursorState::Idle, CursorState::Working, CursorState::Down,
            CursorState::Lost};
        std::vector<Picture> cells;
        Picture caret;
        for (const auto state : states) {
            Harness h;
            h.extent = h.view.extent = extent;
            h.model.append(0, Entry{EntryKind::AI, "Finished."});
            h.view.cursor = [state](std::size_t) { return state; };
            h.view.activeAgents = [](std::size_t) { return 1u; };
            h.frame();
            OffscreenFrame shot(h.view, h.fonts, extent, ratio, false);
            for (int i = 0; i < 40; ++i) shot.frame();
            PrLayoutTree* tree = prUiTree(shot.ui());
            const auto last = lastEntry(tree, h.view.conversation);
            const auto first = prLayoutNodeFirstChild(tree, last);
            std::vector<uint8_t> bytes;
            if (!shot.pixels(bytes, false)) return 1;
            cells.push_back(cropAround(bytes, w, hgt, ratio, bounds(tree, first != kPrLayoutNodeNone ? first : last), kPad, kZoom));
            if (state == CursorState::Idle)
                caret = cropAround(bytes, w, hgt, ratio, bounds(tree, prLayoutNodeNextSibling(tree, h.view.prompt)), kPad, kZoom);
        }
        cells.push_back(caret);   // the caret, from the stopped cursor's window
        auto sheet = joined(cells, true);
        if (!writePng(sheet.bytes, {sheet.width, sheet.height}, (std::string(dir) + "/glow-cursors.png").c_str())) return 1;
    }
    return 0;
}

int cursorStatesShot(const char* dir) {
    struct Panel {
        const char* name;
        CursorState state;
        const char* text;
    };
    const Panel panels[] = {
        {"idle", CursorState::Idle, "Idle: stopped, waiting for input."},
        {"working", CursorState::Working, "Working: the AI is at work."},
        {"lost", CursorState::Lost, "Lost: nexus does not know right now."},
        {"broken", CursorState::Down, "Broken: the session needs fixing."},
    };
    const PrVec2 extent{420, 420};
    const float ratio = 2;
    const uint32_t w = uint32_t(extent.x * ratio), hgt = uint32_t(extent.y * ratio);
    constexpr uint32_t kZoom = 4, kCrop = 80;    // the crop around each cursor, in px of the 2x drawing
    std::vector<uint8_t> all(size_t(w) * 4 * hgt * 4), zoom(size_t(kCrop * kZoom) * 4 * kCrop * kZoom * 4);
    int status = 0;
    std::vector<uint32_t> middles;
    PrRect idleCell{};
    for (size_t p = 0; p < 4; ++p) {
        const Panel& panel = panels[p];
        Harness h;
        h.extent = h.view.extent = extent;
        h.model.append(0, Entry{EntryKind::AI, panel.text});
        h.view.cursor = [&](std::size_t) { return panel.state; };
        h.view.activeAgents = [](std::size_t) { return 1u; };
        h.frame();
        OffscreenFrame shot(h.view, h.fonts, extent, ratio, false);
        for (int i = 0; i < 30; ++i) shot.frame();
        PrLayoutTree* tree = prUiTree(shot.ui());
        PrLayoutNode last = kPrLayoutNodeNone;
        for (auto n = prLayoutNodeFirstChild(tree, h.view.conversation); n != kPrLayoutNodeNone; n = prLayoutNodeNextSibling(tree, n))
            last = n;
        const auto first = prLayoutNodeFirstChild(tree, last);
        const PrRect cell = prLayoutRectToPx(prLayoutNodeBounds(tree, first != kPrLayoutNodeNone ? first : last,
            PrLayoutCoordinates_Viewport));
        std::vector<uint8_t> bytes;
        if (!shot.pixels(bytes, false)) return 1;
        const auto pixel = [&](float x, float y) {
            const uint8_t* q = &bytes[(size_t(y * ratio) * w + size_t(x * ratio)) * 4];
            return uint32_t(q[0]) << 16 | uint32_t(q[1]) << 8 | q[2];
        };
        const float cx = (cell.left + cell.right) / 2, cy = (cell.top + cell.bottom) / 2;
        const uint32_t middle = pixel(cx, cy), outside = pixel(cell.right + 6, cy), edge = pixel(cell.left + 0.75f, cy);
        middles.push_back(middle);
        std::printf("%s: cell %.1f,%.1f %.1fx%.1f pt; middle #%06x, edge #%06x, background #%06x\n", panel.name,
            cell.left, cell.top, cell.right - cell.left, cell.bottom - cell.top, middle, edge, outside);
        if (panel.state == CursorState::Idle) {
            idleCell = cell;
            if (middle == outside) { std::printf("  idle is not filled\n"); status = 1; }
        }
        if (panel.state == CursorState::Lost) {
            if (middle != outside || edge == outside) { std::printf("  lost is not a hollow outline\n"); status = 1; }
            if (std::abs(cell.left - idleCell.left) > 0.5f || std::abs(cell.top - idleCell.top) > 0.5f ||
                std::abs((cell.right - cell.left) - (idleCell.right - idleCell.left)) > 0.5f) {
                std::printf("  lost is not where idle is, at its size\n");
                status = 1;
            }
        }
        for (uint32_t y = 0; y < hgt; ++y)
            std::memcpy(&all[(size_t(y) * w * 4 + p * w) * 4], &bytes[size_t(y) * w * 4], size_t(w) * 4);
        const auto x0 = uint32_t(std::max(0.f, cx * ratio - kCrop / 2.f)), y0 = uint32_t(std::max(0.f, cy * ratio - kCrop / 2.f));
        const uint32_t zw = kCrop * kZoom * 4;
        for (uint32_t y = 0; y < kCrop * kZoom; ++y)
            for (uint32_t x = 0; x < kCrop * kZoom; ++x)
                std::memcpy(&zoom[(size_t(y) * zw + p * kCrop * kZoom + x) * 4],
                    &bytes[(size_t(y0 + y / kZoom) * w + x0 + x / kZoom) * 4], 4);
        const std::string path = std::string(dir) + "/cursor-" + panel.name + ".png";
        if (!writePng(bytes, {w, hgt}, path.c_str())) return 1;
    }
    for (size_t a = 0; a < middles.size(); ++a)
        for (size_t b = a + 1; b < middles.size(); ++b)
            if (middles[a] == middles[b] && !(a == 2 || b == 2)) { std::printf("  %s and %s look alike\n", panels[a].name, panels[b].name); status = 1; }
    if (!writePng(all, {w * 4, hgt}, (std::string(dir) + "/cursor-states.png").c_str())) return 1;
    if (!writePng(zoom, {kCrop * kZoom * 4, kCrop * kZoom}, (std::string(dir) + "/cursor-states-zoom.png").c_str())) return 1;
    return status;
}

#ifdef NEXUS_TAKE_QUEUE_SHOT
// `nexus_input_tests --take-queue-shot DIR`: an empty Enter while the AI works with two prompts queued, end to end
// through the window and the server's own state machine. The window (this harness, the shipped client policy) sends
// the take-queue; the server's side is the real driver supervisor (src/server/supervisor.h) and the shipped server
// policy's take_queue, as Hub::takeQueueAction asks it. The driver's answer to the stop (the stopped turn's done) is
// played here, as no harness runs. The window then takes what the server did: the prompts it took leave the queue, and
// the next turn's one prompt shows. Draws DIR/take-queue-before.png and DIR/take-queue-after.png at 2x (offscreen.h),
// prints what each step did, and exits 1 unless the queue left as one prompt, in order, joined by a blank line.
int takeQueueShot(const char* dir) {
    namespace srv = nexus::server;
    Harness h;
    h.extent = h.view.extent = {900, 640};
    srv::Config config;
    config.name = "alex";
    config.command = {"drv"};
    config.cwd = "/w";
    config.configured = "the shot";
    config.limited = false;
    srv::Output started;
    srv::Supervisor sup(config, nexus::sync::DriverState{}, 1000, &started);
    nexus::policy::Host server("server");
    sup.prompt("Read the build log", 1001);
    sup.message(nexus::driver::Hello{1, "h"}, 1002);
    h.model.append(0, Entry{EntryKind::Person, "Read the build log"});
    h.model.append(0, Entry{EntryKind::AI, "Reading it now: 4,000 lines, starting from the top."});
    for (const char* prompt : {"Also check the CI run", "Then fix the first failure"}) {
        sup.queued(prompt, 1003);
        h.model.set_draft(0, prompt);
        h.model.queue(0);
    }
    h.view.cursor = [&](std::size_t) {
        return sup.phase() == srv::Phase::Idle ? CursorState::Idle : CursorState::Working;
    };
    int actions = 0;
    h.view.takeQueue = [&] {
        ++actions;
        std::string join, why;
        if (nexus::policy::takeQueue(server, {}, sup.state().openTurn != 0, sup.queue().size(), join, why))
            sup.takeQueue(join, 1004);
        if (!why.empty()) std::fprintf(stderr, "take_queue policy: %s\n", why.c_str());
    };
    const auto draw = [&](const char* name) {
        h.frame();
        h.frame();
        OffscreenFrame shot(h.view, h.fonts, h.extent, 2, false);
        for (int i = 0; i < 6; ++i) shot.frame();
        const std::string path = std::string(dir) + "/" + name;
        const bool ok = shot.write(path.c_str(), false);
        std::printf("%s: %s\n", ok ? "wrote" : "could not write", path.c_str());
        return ok;
    };
    if (!draw("take-queue-before.png")) return 1;
    std::printf("before: turn %llu open, %zu queued in the window, %zu on the server\n",
        static_cast<unsigned long long>(sup.state().openTurn), h.active().queue.size(), sup.queue().size());
    h.enter();
    std::printf("empty Enter: %d take-queue action(s) sent; the server's turn is %s\n", actions,
        sup.phase() == srv::Phase::Stopping ? "stopping" : "not stopping");
    const auto done = sup.message(nexus::driver::Done{1, nexus::driver::Outcome::Stopped, std::nullopt, std::nullopt}, 1005);
    for (std::size_t i = 0; i < done.taken; ++i) h.model.take_queued(0);
    h.model.append(0, Entry{EntryKind::Person, sup.openPrompt()});
    std::printf("stopped turn's done: %zu queued prompt(s) taken; turn %llu open with %s; %zu queued in the window\n",
        done.taken, static_cast<unsigned long long>(sup.state().openTurn), shown(sup.openPrompt()).c_str(),
        h.active().queue.size());
    if (!draw("take-queue-after.png")) return 1;
    const bool ok = actions == 1 && done.taken == 2 && sup.state().openTurn == 2 && sup.queue().empty() &&
        h.active().queue.empty() && sup.openPrompt() == "Also check the CI run\n\nThen fix the first failure";
    std::printf("%s\n", ok ? "ok: the queue left as one turn, in order, joined by a blank line" : "FAILED");
    return ok ? 0 : 1;
}
#endif

void sendingKeepsBubbleOnScannerRow() {
    Harness h;
    h.view.cursor = [](std::size_t) { return CursorState::Busy; };
    h.model.set_draft(0, "Same place");
    h.model.hold_draft(0);
    h.frame();
    h.frame();
    const auto held = h.bounds(h.findText(h.window(), "Same place"));
    const auto scanner = h.bounds(prLayoutNodeFirstChild(h.tree, h.entries().front()));
    const auto heldBubble = h.bounds(prLayoutNodeFirstChild(h.tree, h.entries().back()));
    const auto panel = h.bounds(h.view.conversation);
    CHECK(near(panel.right - heldBubble.right, panel.bottom - heldBubble.bottom));
    CHECK(near(heldBubble.bottom, scanner.bottom));
    CHECK(scanner.top < held.bottom + style::kBubblePadY && scanner.bottom > held.top);
    h.model.pop_held(0);
    h.model.append(0, Entry{EntryKind::Person, "Same place"});
    h.frame();
    h.frame();
    const auto sent = h.bounds(h.findText(h.window(), "Same place"));
    const auto sentBubble = h.bounds(prLayoutNodeFirstChild(h.tree, h.entries().front()));
    CHECK(near(panel.right - sentBubble.right, panel.bottom - sentBubble.bottom));
    CHECK(near(sentBubble.bottom, heldBubble.bottom));
    CHECK(near(held.top, sent.top) && near(held.left, sent.left));
}

// Nothing stands under or around an open prompt but its box: the link's line shows only in the prompt's place before
// it opens, and why a prompt was not sent shows at the end of the transcript.
void nothingAroundTheOpenPrompt() {
    Harness h;
    h.view.status = "No contact with studio for 7 s";
    h.view.problem = "This prompt is 40 KiB; the limit is 32 KiB.";
    h.frame();
    h.frame();
    PrLayoutNode footer = prLayoutNodeParent(h.tree, h.view.promptBox);
    CHECK(prLayoutNodeFirstChild(h.tree, footer) == h.view.promptBox);
    CHECK(prLayoutNodeNextSibling(h.tree, h.view.promptBox) == kPrLayoutNodeNone);
    CHECK(!h.hasText(prLayoutTreeRoot(h.tree), h.view.status));
    std::vector<PrLayoutNode> e = h.entries();
    CHECK(!e.empty() && h.hasText(e.back(), h.view.problem));
    h.view.problem.clear();
    h.view.promptOpen = false;
    h.view.status = "Connecting to studio";
    h.frame();
    CHECK(h.view.promptBox == kPrLayoutNodeNone && h.hasText(prLayoutTreeRoot(h.tree), "Connecting to studio"));
    const TranscriptStyle& shipped = h.look.transcriptStyle;
    checkTextPaint(h, "Connecting to studio", shipped.statusInk, shipped.fill);
    CHECK(h.entries().empty());
}

// Text cut to the prompt's room ends on a whole UTF-8 character, and the room is what an AI's draft leaves.
void promptCutKeepsWholeCharacters() {
    const std::string text = "ab\xC3\xA9" "c";      // a, b, e-acute (two bytes), c
    const PrStringView all{text.data(), text.size()};
    CHECK(cutText(all, 10).size == 5);
    CHECK(cutText(all, 4).size == 4);
    CHECK(cutText(all, 3).size == 2);               // not half of the e-acute
    CHECK(cutText(all, 0).size == 0);
    Harness h;
    CHECK(promptRoom(h.view, h.ui) == kPromptBytes - h.model.tab(h.model.active()).draft.size());
    h.model.set_draft(h.model.active(), std::string(kPromptBytes + 10, 'x'));
    CHECK(promptRoom(h.view, h.ui) == 0);
    CHECK(cutLine(1048576, 32768) == "1,015,808 of 1,048,576 bytes were left out: the prompt holds 32 KB.");
    CHECK(cutLine(1, 0) == "1 of 1 bytes were left out: the prompt holds 32 KB.");
}

// The room the prompt has counts its selection, which what comes in replaces: a full prompt all selected has room for
// a whole prompt, and typing over it replaces it.
void promptRoomCountsTheSelection() {
    Harness h;
    h.model.set_draft(h.model.active(), std::string(kPromptBytes, 'x'));
    h.frame();
    CHECK(promptRoom(h.view, h.ui) == 0);
    prUiTextEditSetSelection(h.ui, h.view.prompt, PrUiTextSelection{0, uint32_t(kPromptBytes)});
    h.frame();
    CHECK(promptRoom(h.view, h.ui) == kPromptBytes);
    prUiTextEditSetSelection(h.ui, h.view.prompt, PrUiTextSelection{uint32_t(kPromptBytes), 100});
    h.frame();
    CHECK(promptRoom(h.view, h.ui) == kPromptBytes - 100);
    h.type("y");
    CHECK(h.active().draft == std::string(100, 'x') + "y");
}

// The line about text cut to fit the prompt: at the end of the transcript of the tab it was cut on, with nothing
// around the prompt, on that tab only, until its draft changes. Text still on its way into the prompt when the line was
// made is not a change.
void cutLineStaysWithItsTabAndDraft() {
    Harness h;
    for (int i = 0; i < 400; ++i) {
        h.model.append(0, Entry{EntryKind::AI, "line " + std::to_string(i)});
    }
    h.model.set_draft(0, "abc");
    h.frame();
    h.frame();
    // Scrolled up: the line brings the transcript to its end, where it shows.
    PrRect port = h.bounds(h.view.transcript);
    PrVec2 middle{(port.left + port.right) / 2, (port.top + port.bottom) / 2};
    h.push(pointerEvent(PrAppEventKind_PointerMove, middle));
    h.push(scrollEvent(middle, PrVec2{0, -3000}));
    h.frame();
    promptCut(h.view, 10, 3, false);
    h.frame();
    h.frame();
    std::vector<PrLayoutNode> e = h.entries();
    CHECK(!e.empty() && h.hasText(e.back(), cutLine(10, 3)));
    if (!e.empty() && h.bounds(e.back()).bottom > port.bottom + 0.5f) {
        std::fprintf(stderr, "  cut line at %.1f..%.1f, out of the view %.1f..%.1f\n", double(h.bounds(e.back()).top),
            double(h.bounds(e.back()).bottom), double(port.top), double(port.bottom));
    }
    CHECK(!e.empty() && h.bounds(e.back()).bottom <= port.bottom + 0.5f && h.bounds(e.back()).top >= port.top);
    PrLayoutNode footer = prLayoutNodeParent(h.tree, h.view.promptBox);
    CHECK(prLayoutNodeFirstChild(h.tree, footer) == h.view.promptBox);
    CHECK(prLayoutNodeNextSibling(h.tree, h.view.promptBox) == kPrLayoutNodeNone);
    // emma's tab shows none; back on alex's it shows.
    h.commandDigit(2);
    h.frame();
    CHECK(!h.hasText(prLayoutTreeRoot(h.tree), cutLine(10, 3)));
    h.commandDigit(1);
    h.frame();
    CHECK(h.hasText(prLayoutTreeRoot(h.tree), cutLine(10, 3)));
    // The draft changes: the line goes.
    h.type("d");
    CHECK(h.view.cut.empty() && !h.hasText(prLayoutTreeRoot(h.tree), cutLine(10, 3)));
    // Cut text on its way in: its arrival keeps the line, the next edit ends it.
    promptCut(h.view, 20, 3, true);
    const std::string kept = "xyz";
    h.push(textEvent(PrAppEventKind_Paste, PrStringView{kept.data(), kept.size()}));
    h.frame();
    CHECK(h.active().draft == "abcdxyz");
    CHECK(h.view.cut == cutLine(20, 3) && !h.view.cutComing);
    h.frame();
    CHECK(h.hasText(prLayoutTreeRoot(h.tree), cutLine(20, 3)));
    h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace);
    CHECK(h.view.cut.empty());
    // A send changes the draft too.
    promptCut(h.view, 20, 3, false);
    h.enter();
    h.frame();
    CHECK(h.view.cut.empty());
}

// A long transcript declares only the entries in sight and a screen either side (view.h TranscriptItems), with tool
// runs kept together; scrolled to the top, the oldest entry shows, and back at the bottom the newest.
void longTranscriptDeclaresWhatIsInSight() {
    Harness h;
    for (int i = 0; i < 2000; ++i) {
        const EntryKind kind = i % 3 == 0 ? EntryKind::Person : i % 3 == 1 ? EntryKind::AI : EntryKind::Tool;
        h.model.append(0, Entry{kind, "entry " + std::to_string(i)});
    }
    h.frame();
    h.frame();
    std::vector<PrLayoutNode> e = h.entries();
    CHECK(e.size() < 80);
    CHECK(!e.empty() && h.hasText(e.back(), "entry 1999"));
    PrRect port = h.bounds(h.view.transcript);
    PrVec2 middle{(port.left + port.right) / 2, (port.top + port.bottom) / 2};
    h.push(pointerEvent(PrAppEventKind_PointerMove, middle));
    for (int i = 0; i < 40; ++i) {
        h.push(scrollEvent(middle, PrVec2{0, -1000000}));
        h.frame();
    }
    e = h.entries();
    CHECK(e.size() < 80);
    bool oldest = false;
    for (PrLayoutNode n : e)
        oldest = oldest || h.hasText(n, "entry 0");
    CHECK(oldest);
    for (int i = 0; i < 40; ++i) {
        h.push(scrollEvent(middle, PrVec2{0, 1000000}));
        h.frame();
    }
    e = h.entries();
    CHECK(!e.empty() && h.hasText(e.back(), "entry 1999"));
    CHECK(!e.empty() && h.bounds(e.back()).bottom <= port.bottom + 0.5f);
}

// A tab shown again with a scroll past the end of its content (kept from a taller layout) declares its last item, and
// the spacer above it stands for the items before it only: the column is as tall as with every item declared.
void scrollPastTheEndCountsTheLastItemOnce() {
    Harness h;
    for (int i = 0; i < 8; ++i) {
        h.model.append(0, Entry{EntryKind::AI, "line " + std::to_string(i)});
    }
    h.frame();
    h.frame();
    // Measure the messages themselves. The outer column also holds the collapsible divider gap.
    const float whole = h.height(h.view.conversation);
    CHECK(h.entries().size() == 8);        // every item declared, and measured
    h.commandDigit(2);
    h.frame();
    h.view.scrolls[0] = 1.0e6f;             // a scroll from a layout taller than this one
    h.rounds = 1;                           // the one round that declares from that scroll
    h.commandDigit(1);
    h.rounds = 8;
    std::vector<PrLayoutNode> e = h.entries();
    CHECK(e.size() == 2 && h.hasText(e.back(), "line 7"));     // the spacer, and the last item
    const float shown = h.height(h.view.conversation);
    if (shown < whole - 0.5f || shown > whole + 0.5f) {
        std::fprintf(stderr, "  column %.1f px with every item, %.1f px from past the end\n", double(whole),
            double(shown));
    }
    CHECK(shown > whole - 0.5f && shown < whole + 0.5f);
}

// A long history scrolled up from its end: each step declares items laid out for the first time, whose estimated
// heights the next round replaces with measured ones, in the spacer above as in the items. An entry in view stays where
// it is on screen as that happens.
void scrolledUpKeepsItsPlaceAsHeightsAreMeasured() {
    Harness h;
    const std::string paragraph = "a reply long enough to wrap over a few lines of the column, so that the estimate of "
        "its height from its length is not what the layout makes of it; ";
    for (int i = 0; i < 1500; ++i) {
        std::string text = "entry " + std::to_string(i) + ": ";
        for (int p = 0; p < 1 + i % 4; ++p) {
            text += paragraph;
        }
        h.model.append(0, Entry{i % 3 == 0 ? EntryKind::Person : EntryKind::AI, text});
    }
    h.frame();
    h.frame();
    PrRect port = h.bounds(h.view.transcript);
    PrVec2 middle{(port.left + port.right) / 2, (port.top + port.bottom) / 2};
    h.push(pointerEvent(PrAppEventKind_PointerMove, middle));
    const auto measured = [&] {
        std::size_t n = 0;
        for (float height : h.view.items[0].height) {
            n += height > 0 ? 1 : 0;
        }
        return n;
    };
    const std::size_t atFirst = measured();
    int moved = 0;
    for (int step = 0; step < 20; ++step) {
        h.push(scrollEvent(middle, PrVec2{0, -700}));
        h.frame();
        // The spacer above stands for items not yet laid out.
        std::vector<PrLayoutNode> e = h.entries();
        CHECK(e.size() < 200);
        // A tall card can span the viewport with its top already scrolled off. Its layout must remain anchored too.
        PrLayoutNode seen = kPrLayoutNodeNone;
        for (PrLayoutNode n : e) {
            const PrRect b = h.bounds(n);
            if (b.bottom > port.top && b.top < port.bottom && prLayoutNodeFirstChild(h.tree, n) != kPrLayoutNodeNone) {
                seen = n;
                break;
            }
        }
        CHECK(seen != kPrLayoutNodeNone);
        if (seen == kPrLayoutNodeNone) {
            continue;
        }
        const float before = h.bounds(seen).top;
        h.frame();      // what the last round declared is measured, and the estimates it stood on replaced
        const float after = h.bounds(seen).top;
        if (after < before - 0.5f || after > before + 0.5f) {
            ++moved;
            std::fprintf(stderr, "  step %d: an entry in view moved from %.1f to %.1f\n", step, double(before),
                double(after));
        }
    }
    CHECK(moved == 0);
    CHECK(measured() > atFirst + 20);
}

// With `queued` prompts in the tab's queue, drawn after the transcript: the column's last item is the newest queued
// prompt if there is one, else the newest entry.
void appendsFollowAtTheBottomAndHoldAViewScrolledUp(std::size_t queued, const char* idiom = "desktop") {
    Harness h;
    h.conversationOn(idiom);
    if (h.view.idiom == "phone") h.extent = h.view.extent = {402, 874};
    if (h.view.idiom == "pad") h.extent = h.view.extent = {1024, 900};
    // Enough entries that only those in sight and a screen either side are declared, with a spacer above them.
    constexpr int kLines = 600;
    for (int i = 0; i < kLines; ++i)
        h.model.append(0, Entry{EntryKind::AI, "line " + std::to_string(i)});
    for (std::size_t q = 0; q < queued; ++q) {
        h.model.set_draft(0, "held " + std::to_string(q));
        h.model.queue(0);
    }
    h.frame();
    h.frame();
    PrRect port = h.bounds(h.view.transcript);
    std::vector<PrLayoutNode> e = h.entries();
    // Only the entries in sight and a screen either side are declared (view.h TranscriptItems): the newest is last
    // before the queue.
    CHECK(e.size() > queued && h.hasText(e[e.size() - 1 - queued], "line " + std::to_string(kLines - 1)));
    CHECK(e.size() < std::size_t(kLines) / 2);     // the spacers are in play
    // At the bottom: the last item shows, at the foot of the transcript.
    CHECK(!e.empty() && h.bounds(e.back()).bottom <= port.bottom + 0.5f);
    CHECK(!e.empty() && h.bounds(e.back()).bottom > port.bottom - 2 * style::kU);
    h.model.append(0, Entry{EntryKind::AI, "newest"});
    h.frame();
    e = h.entries();
    CHECK(e.size() > queued && h.hasText(e[e.size() - 1 - queued], "newest"));
    CHECK(h.bounds(e.back()).bottom <= port.bottom + 0.5f);
    CHECK(h.bounds(e.back()).bottom > port.bottom - 2 * style::kU);
    // A new entry goes above the queued prompts; still at the bottom.
    CHECK(h.bounds(e[e.size() - 1 - queued]).bottom < h.bounds(e.back()).bottom + 0.5f);

    // Scrolled up: an entry in view stays where it is on screen while entries arrive below.
    PrVec2 middle{(port.left + port.right) / 2, (port.top + port.bottom) / 2};
    h.push(pointerEvent(PrAppEventKind_PointerMove, middle));
    h.push(scrollEvent(middle, PrVec2{0, -400}));
    h.frame();
    h.frame();
    e = h.entries();
    PrLayoutNode seen = kPrLayoutNodeNone;
    for (PrLayoutNode n : e) {
        PrRect b = h.bounds(n);
        if (b.top > port.top && b.bottom < port.bottom) {
            seen = n;
            break;
        }
    }
    CHECK(seen != kPrLayoutNodeNone);
    CHECK(h.bounds(e.back()).top > port.bottom);       // the newest is below the view: it did scroll up
    float before = h.bounds(seen).top;
    h.model.append(0, Entry{EntryKind::AI, "another"});
    h.model.append(0, Entry{EntryKind::Person, "and one more"});
    h.model.set_draft(0, "held later");
    h.model.queue(0);
    h.frame();
    float after = h.bounds(seen).top;
    if (after != before)
        std::fprintf(stderr, "  entry moved from %.1f to %.1f\n", double(before), double(after));
    CHECK(after > before - 0.5f && after < before + 0.5f);
}

// The harness with the sprint tab first, as the app runs, and `ais` AIs f1, f2, ...
Harness withSprint(std::size_t ais = 2) {
    return Harness(aisNamed(ais), false, true);
}

// An AI's tab chosen from the sprint tab, which has no prompt, before the frame, as a selection the server or a
// restored window makes: the frame's first round builds the prompt with no value in the last layout. The frame runs
// another round, so that its first frame shows the value in the bold weight, and Prax's debug build does not stop on
// a value of another frame (Builder::prompt).
void aPromptShownFirstIsBoldInItsFirstFrame() {
    Harness h = withSprint(2);
    h.view.windowApp.surface.prompt.bold = true;
    h.model.select_tab(0);
    h.frame();
    h.frame();
    CHECK(h.active().kind == TabKind::Dashboard);
    h.model.select_tab(1);
    h.frame();
    CHECK(h.active().kind != TabKind::Dashboard && h.view.prompt != kPrLayoutNodeNone);
    const auto value = prLayoutNodeFirstChild(h.tree, h.view.prompt);
    CHECK(value != kPrLayoutNodeNone);
    if (value == kPrLayoutNodeNone) return;
    const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, value));
    const auto font = prLayoutFontStyleRecord(h.tree, record.groups[PrLayoutGroup_Font]).font;
    CHECK(font && prTextFontStyle(font).weight == 700);
}

// Real key events, the production frame host and the actual Prax menu. Only the transport is fake.
void accountPickerIsAnExplicitChoice() {
    Harness h(aisNamed(2), true, true);
    test::FakeLink link;
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    host.connect(&link, "test");
    h.view.selected = [&] { host.personSelected(); };
    bool workUnsigned = false;
    std::vector<sync::EntryRef> notices;
    const auto publish = [&](const std::string& account, bool automatic = false, bool supportsAuto = false) {
        auto session = std::make_shared<sync::SessionView>();
        session->id = 17;
        session->entries = notices;
        session->info = {"f1", "codex", account, "", ""};
        session->info.autoAccount = automatic;
        link.state.phase = sync::LinkPhase::Connected;
        link.state.loopback = true;
        link.state.sessions = sync::Sessions({session});
        link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});   // the harness's, from the server
        link.state.sessions.setAIs({{"f1", {{"a", "Personal"}, {"b", "Work", workUnsigned}, {"c", "Archive", true}}, supportsAuto},
                                      {"f2"}});
        link.state.sessions.setNextAction(link.sent.size() + 1);
        link.changed = true;
        host.pollLink();
        h.frame();
    };
    publish("b");
    h.commandDigit(2);
    h.type("keep my draft");
    const auto tabId = h.active().id;
    int signIns = 0;
    h.view.activateSignIn = [&] { ++signIns; return true; };
    link.sent.clear();
    const auto arrow = [&](bool next, PrAppModifierFlags modifiers) {
        h.key(static_cast<PrAppKey>(next ? PrAppKey_Down : PrAppKey_Up),
            static_cast<PrAppKeyCode>(next ? PrAppKeyCode_ArrowDown : PrAppKeyCode_ArrowUp), modifiers);
        h.frame();
    };
    // One paragraph spans several visual lines. Both arrows stay in the editor.
    h.key(PrAppKey('A'), PrAppKeyCode_KeyA, style::kCommand);
    std::string paragraph;
    for (int i = 0; i < 40; ++i) paragraph += "wrapped prompt ";
    h.type(paragraph.c_str());
    h.frame();
    CHECK(h.view.promptRows > 1 && h.active().draft == paragraph);
    const auto end = prUiTextEditSelection(h.ui, h.view.prompt).caret;
    arrow(false, 0);
    const auto above = prUiTextEditSelection(h.ui, h.view.prompt).caret;
    CHECK(above > 0 && above < end && !h.view.accountPicker);
    arrow(true, 0);
    CHECK(prUiTextEditSelection(h.ui, h.view.prompt).caret == end && !h.view.accountPicker);
    h.enter(PrAppModifierFlag_Shift);
    h.type("next line");
    CHECK(h.active().draft == paragraph + "\nnext line" && link.sent.empty());
    h.key(PrAppKey('A'), PrAppKeyCode_KeyA, style::kCommand);
    h.type("keep my draft");
    arrow(true, style::kCommand);
    CHECK(!h.view.accountPicker && link.sent.empty() && h.active().draft == "keep my draft");
    // An empty prompt: Up and Down switch no account and open nothing (Glenn, 2026-12-02: no fast up/down switching).
    h.key(PrAppKey('A'), PrAppKeyCode_KeyA, style::kCommand);
    h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace);
    arrow(true, 0);
    arrow(false, 0);
    CHECK(link.sent.empty() && !h.view.accountPicker);
    CHECK(signIns == 0 && h.active().id == tabId);

}

void fableLimitOffersKeyboardAndMouseChoices() {
    Harness h(aisNamed(2), true, true);
    test::FakeLink link;
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    host.connect(&link, "test");
    h.view.selected = [&] { host.personSelected(); };
    const auto publish = [&](std::uint64_t request, std::string next, std::string model) {
        auto session = std::make_shared<sync::SessionView>();
        session->id = 19;
        session->info = {"f1", "claude", "first", "fable", ""};
        session->info.stopGeneration = 16;
        session->info.limitRequest = request;
        session->info.limitAccount = std::move(next);
        session->info.limitModel = std::move(model);
        link.state.phase = sync::LinkPhase::Connected;
        link.state.sessions = sync::Sessions({session});
        link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});   // the harness's, from the server
        link.state.sessions.setAIs({{"f1", {{"first"}, {"second"}}}, {"f2"}});
        link.changed = true;
        host.pollLink();
        h.frame();
    };
    publish(0, "", "");
    h.commandDigit(2);
    h.type("unsent draft");
    link.sent.clear();
    publish(87, "second", "opus");
    CHECK(h.hasOffer("Out of Fable. Switch to another account or drop to Opus?"));
    // The offer names its own keys as the keyboard prints them, so the help sheet need not (Glenn, 2026-12-02: "i have no
    // idea about the at a limit ones"). Plant: the chord's config spelling, "(Command+Shift+O)".
#if defined(__APPLE__)
    CHECK(h.hasOffer("Use Opus  ⌘⇧O") && h.view.windowApp.limitAccountLabel == "Switch to second  ⌘⇧A");
#else
    // On Linux and Windows the PC keyboard's words (style.h kKeyboardPlatform). Plant: drop "platform" from the
    // window event's state (the Mac's ⌘⇧ comes back).
    CHECK(h.hasOffer("Use Opus  Alt+Shift+O") &&
          h.view.windowApp.limitAccountLabel == "Switch to second  Alt+Shift+A");
#endif
    CHECK(h.view.promptBox == kPrLayoutNodeNone && h.active().draft == "unsent draft");
    CHECK(link.sent.empty());
    const auto old = h.view.displayedLimit;
    const auto mods = style::kCommand | PrAppModifierFlag_Shift;
    h.key(PrAppKey('O'), PrAppKeyCode_KeyO, mods);
    h.frame();
    CHECK(link.sent.size() == 1);
    if (link.sent.size() != 1) return;
    const auto& first = link.sent.front();
    CHECK(first.stopGeneration == 16);
    CHECK(first.kind == sync::ActionKind::ResolveLimit && first.session == 19 && first.request == 87);
    CHECK(first.account == "first" && first.text == "model" && first.aiName == "opus");
    // The choice made, the card is gone and the prompt back, never waiting for the server (fableChoiceNeverWaits).
    CHECK(h.findTextStarting(h.window(), "Out of Fable") == kPrLayoutNodeNone && h.limitCard() == kPrLayoutNodeNone &&
          h.view.promptBox != kPrLayoutNodeNone);
    h.key(PrAppKey('A'), PrAppKeyCode_KeyA, mods);
    CHECK(link.sent.size() == 1);

    publish(88, "second", "");
    CHECK(h.hasOffer("Out of Fable. Switch to another account?"));
    h.view.resolveLimit(old, "account");
    h.key(PrAppKey('O'), PrAppKeyCode_KeyO, mods);
    CHECK(link.sent.size() == 1);
    const auto button = h.findOffer(h.view.windowApp.limitAccountLabel);
    CHECK(button != kPrLayoutNodeNone);
    if (button == kPrLayoutNodeNone) return;
    const auto point = h.centre(button);
    h.pointer(PrAppEventKind_PointerDown, point);
    h.pointer(PrAppEventKind_PointerUp, point);
    CHECK(link.sent.size() == 2);
    if (link.sent.size() != 2) return;
    const auto& second = link.sent.back();
    CHECK(second.kind == sync::ActionKind::ResolveLimit && second.request == 88 &&
          second.text == "account" && second.aiName == "second" && second.account == "first");

    publish(89, "", "opus");
    CHECK(h.hasOffer("Out of Fable. Drop to Opus?"));
    h.commandDigit(3);
    h.key(PrAppKey('O'), PrAppKeyCode_KeyO, mods);
    CHECK(h.active().name == "f2" && link.sent.size() == 2);
    h.commandDigit(2);
    publish(0, "", "");
    CHECK(h.active().draft == "unsent draft" && h.view.promptBox != kPrLayoutNodeNone);
}

// The limit offer's choices are the selection dialog (2026-12-05: its buttons went with every modal's): the caption its
// heading, a row per choice, the first lit as it opens; Down and Up step the lit row on their press, wrapping; Enter
// picks it; Escape closes the dialog with nothing chosen, the caption staying alone and the chords still working.
// Plants: draw the choices as buttons in the footer again (no "limit" popup); drop the wrap; let Enter through with
// nothing picked.
void limitOfferIsTheSelection() {
    Harness h(aisNamed(2), true, true);
    test::FakeLink link;
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    host.connect(&link, "test");
    h.view.selected = [&] { host.personSelected(); };
    const auto publish = [&](std::uint64_t request) {
        auto session = std::make_shared<sync::SessionView>();
        session->id = 19;
        session->info = {"f1", "claude", "first", "fable", ""};
        session->info.limitRequest = request;
        session->info.limitAccount = request ? "second" : "";
        session->info.limitModel = request ? "opus" : "";
        link.state.phase = sync::LinkPhase::Connected;
        link.state.sessions = sync::Sessions({session});
        link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});
        link.state.sessions.setAIs({{"f1", {{"first"}, {"second"}}}, {"f2"}});
        link.changed = true;
        host.pollLink();
        h.frame();
    };
    publish(0);
    h.commandDigit(2);
    link.sent.clear();
    publish(87);
    h.frame();
    CHECK(h.limitCard() != kPrLayoutNodeNone);
    CHECK(h.view.accountRows.size() == 2 && h.view.limitHighlight == 0);
    h.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    h.frame();
    CHECK(h.view.limitHighlight == 1);
    h.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    h.frame();
    CHECK(h.view.limitHighlight == 0);                  // wraps from the last to the first
    h.key(PrAppKey_Up, PrAppKeyCode_ArrowUp);
    h.frame();
    CHECK(h.view.limitHighlight == 1);                  // and from the first to the last
    CHECK(link.sent.empty());
    h.enter();
    h.frame();
    CHECK(link.sent.size() == 1);
    if (link.sent.size() == 1) CHECK(link.sent.back().kind == sync::ActionKind::ResolveLimit && link.sent.back().text == "model");
    CHECK(h.limitCard() == kPrLayoutNodeNone);
    // Escape: the dialog goes, nothing chosen; the caption stays alone; the chord still picks.
    publish(88);
    h.frame();
    CHECK(h.limitCard() != kPrLayoutNodeNone);
    for (const auto kind : {PrAppEventKind_KeyDown, PrAppEventKind_KeyUp}) {   // to the host first, as the window does
        auto e = keyEvent(kind, PrAppKey_Escape, PrAppKeyCode_Escape, 0);
        e.time = h.time;
        if (!host.event(e)) h.push(e);
    }
    h.frame();
    h.frame();
    CHECK(h.limitCard() == kPrLayoutNodeNone && link.sent.size() == 1);
    CHECK(h.hasText(h.window(), "Out of Fable. Switch to another account or drop to Opus?"));
    h.key(PrAppKey('A'), PrAppKeyCode_KeyA, style::kCommand | PrAppModifierFlag_Shift);
    h.frame();
    CHECK(link.sent.size() == 2 && link.sent.back().text == "account");
}

// The Out of Fable card goes in the frame its choice is made, with a link that never answers (Glenn, 2026-12-03:
// "There should not be things where we sit and wait for a RTT before closing a dialog on some input."): the prompt is
// back at once; a send meanwhile is held in the window and goes once the server has taken the choice; a choice the
// server refuses (the session still at that limit once the choice is applied) puts it back in the held bubble and says
// so. Plants: show the card while `waiting` (window.star); refuse a send while the choice is on its way (submit); send
// it before the choice lands.
void fableChoiceNeverWaits(bool stop = false) {
    Harness h(aisNamed(2), true, true);
    test::FakeLink link;
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    host.connect(&link, "test");
    h.view.selected = [&] { host.personSelected(); };
    // The server's state: at limit `request` (0: none), having applied every action before `next` (0: says nothing).
    const auto publish = [&](std::uint64_t request, std::uint64_t next) {
        auto session = std::make_shared<sync::SessionView>();
        session->id = 19;
        session->info = {"f1", "claude", "first", "fable", ""};
        session->info.limitRequest = request;
        session->info.limitAccount = request ? "second" : "";
        session->info.limitModel = request ? "opus" : "";
        link.state.phase = sync::LinkPhase::Connected;
        link.state.sessions = sync::Sessions({session});
        link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});
        link.state.sessions.setAIs({{"f1", {{"first"}, {"second"}}}, {"f2"}});
        link.state.sessions.setNextAction(next);
        link.changed = true;
        host.pollLink();
        h.frame();
    };
    publish(0, 0);
    h.commandDigit(2);
    publish(87, link.sent.size() + 1);
    CHECK(h.hasOffer("Out of Fable. Switch to another account or drop to Opus?"));
    const auto mods = style::kCommand | PrAppModifierFlag_Shift;
    std::size_t sent = link.sent.size();
    h.key(PrAppKey('O'), PrAppKeyCode_KeyO, mods);      // one frame
    CHECK(link.sent.size() == sent + 1 && link.sent.back().kind == sync::ActionKind::ResolveLimit);
    CHECK(h.findTextStarting(h.window(), "Out of Fable") == kPrLayoutNodeNone && h.limitCard() == kPrLayoutNodeNone &&
          h.view.promptBox != kPrLayoutNodeNone);
    // Typed and sent with the choice still on its way: shown sending, nothing more on the link yet.
    h.type("after the choice");
    h.enter(style::kCommand);
    CHECK(link.sent.size() == sent + 1 && h.active().draft.empty() && h.active().held.empty());
    CHECK(std::any_of(h.view.outgoing.begin(), h.view.outgoing.end(), [](const auto& b) {
        return b.action == 0 && b.text.find("after the choice") != std::string::npos; }));
    if (stop) {
        h.view.stop();
        CHECK(link.sent.back().kind == sync::ActionKind::Stop && h.view.outgoing.empty());
        const auto stopped = link.sent.size();
        publish(0, stopped + 1);
        CHECK(link.sent.size() == stopped && h.active().held.empty());
        return;
    }
    // The server takes the choice: the limit is gone, and the prompt goes.
    publish(0, link.sent.size() + 1);
    CHECK(link.sent.size() == sent + 2 && link.sent.back().kind != sync::ActionKind::ResolveLimit &&
          link.sent.back().text.find("after the choice") != std::string::npos);
    // A choice the server refuses: applied, the limit still there. What was sent meanwhile comes back, unsent.
    publish(88, link.sent.size() + 1);
    sent = link.sent.size();
    h.key(PrAppKey('O'), PrAppKeyCode_KeyO, mods);
    CHECK(link.sent.size() == sent + 1 && h.view.promptBox != kPrLayoutNodeNone);
    h.type("not yet");
    h.enter(style::kCommand);
    CHECK(link.sent.size() == sent + 1);
    publish(88, link.sent.size() + 1);
    h.frame();
    CHECK(link.sent.size() == sent + 1 && h.active().held.find("not yet") != std::string::npos);
    CHECK(h.view.problem.find("did not happen") != std::string::npos);
    // The offer is back, as the selection dialog (its caption the dialog's heading).
    CHECK(h.findTextStarting(h.window(), "Out of Fable") != kPrLayoutNodeNone ||
          h.findTextStarting(h.limitCard(), "Out of Fable") != kPrLayoutNodeNone);
}

// An account switch never waits for the server (Glenn, 2026-12-03: "There should not be things where we sit and wait
// for a RTT before closing a dialog on some input."), with a link that never answers: the picker goes in the frame of
// the choice, and the prompt is the person's again at once: what is sent goes on the link after the switch, in order,
// and nothing says to wait ("Press Enter when the selected account appears" is gone). Plant: let a switch on its way
// take Enter again (signInTakesEnter, activateSignIn).
void accountSwitchNeverWaits() {
    Harness h(aisNamed(2), true, true);
    test::FakeLink link;
    FrameHost host;
    host.model = &h.model;
    host.view = &h.view;
    host.connect(&link, "test");
    h.view.selected = [&] { host.personSelected(); };
    // The server's state, its next action number the link's next: a link that never answers publishes it no more.
    auto publish = [&](const std::string& account) {
        auto session = std::make_shared<sync::SessionView>();
        session->id = 19;
        session->info = {"f1", "claude", account, "", ""};
        link.state.phase = sync::LinkPhase::Connected;
        link.state.sessions = sync::Sessions({session});
        link.state.sessions.setAIs({{"f1", {{"first", "First", false}, {"second", "Second", false}}}, {"f2"}});
        link.state.sessions.setNextAction(link.sent.size() + 1);
        link.changed = true;
        host.pollLink();
    };
    publish("first");
    for (std::size_t i = 0; i < h.model.tab_count(); ++i)
        if (h.model.tab(i).name == "f1") h.model.select_tab(i);
    h.frame();
    h.view.accountAction("focus:second");
    h.frame();
    CHECK(h.view.accountPicker.has_value());
    const std::size_t sent = link.sent.size();
    // The choice: the card goes in this frame, the switch on its way, and nothing waits for the server.
    h.view.accountAction("select:second");
    h.frame();
    CHECK(!h.view.accountPicker && link.sent.size() == sent + 1 && link.sent.back().kind == sync::ActionKind::SetAccount);
    CHECK(h.view.promptBox != kPrLayoutNodeNone);
    h.type("on the new account");
    h.enter(style::kCommand);
    CHECK(link.sent.size() == sent + 2 && link.sent.back().kind != sync::ActionKind::SetAccount &&
          link.sent.back().text.find("on the new account") != std::string::npos);
    CHECK(h.view.problem.find("Switching accounts") == std::string::npos &&
          h.findTextStarting(h.window(), "Switching accounts") == kPrLayoutNodeNone);
}

void arrowsFollowTheActiveTab() {
    Harness h = withSprint(2);
    std::vector<std::string> pickerCommands;
    h.view.pickerCommand = [&](const std::string& command) { pickerCommands.push_back(command); };
    auto right = [&] { h.key(PrAppKey_Right, PrAppKeyCode_ArrowRight, style::kCommand); };
    auto left = [&] { h.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft, style::kCommand); };
    auto up = [&] { h.key(PrAppKey_Up, PrAppKeyCode_ArrowUp, style::kCommand); };
    auto down = [&] { h.key(PrAppKey_Down, PrAppKeyCode_ArrowDown, style::kCommand); };
    h.commandDigit(1);
    up();
    CHECK(pickerCommands.empty());
    right();
    CHECK(h.active().name == "f1");
    h.type("unsent draft");
    // Command arrows scroll the transcript and preserve the active tab and draft.
    std::vector<std::string> accountActions;
    h.view.accountAction = [&](const std::string& action) { accountActions.push_back(action); };
    down();
    up();
    CHECK(pickerCommands.empty() && accountActions.empty());
    CHECK(h.active().name == "f1" && h.active().draft == "unsent draft");
    right();
    CHECK(h.active().name == "f2");
    h.commandT();
    CHECK(h.active().kind == TabKind::Terminal);
    down();
    CHECK(pickerCommands.empty() && accountActions.empty() && h.active().kind == TabKind::Terminal);
    h.model.open_extension("fixture", "Testing", "Plugin");
    h.frame();
    const auto plugin = h.model.active();
    const auto count = h.model.tab_count();
    right();
    const auto next = (plugin + 1) % count;
    CHECK(h.model.active() == next);
    left();
    CHECK(h.model.active() == (next + count - 1) % count);
    // Round the row's ends (tab_navigation_wrap, shipped true since 2026-12-09): Command-Left on the first tab, the
    // dashboard, selects the last, and Command-Right on the last the dashboard again.
    h.commandDigit(1);
    CHECK(h.active().kind == TabKind::Dashboard);
    left();
    CHECK(h.model.active() == count - 1);
    right();
    CHECK(h.active().kind == TabKind::Dashboard);
}

// ---- The client lock (client_lock.h, View::lockScreen) ----

// Every text in the window's tree.
std::vector<std::string> allTexts(const Harness& h) {
    std::vector<std::string> out;
    textsUnder(h, prLayoutTreeRoot(h.tree), out);
    return out;
}

bool anyTextHas(const std::vector<std::string>& texts, const std::string& part) {
    for (const auto& t : texts)
        if (t.find(part) != std::string::npos) return true;
    return false;
}

// Locked, the window draws the lock screen and nothing else (Glenn, 2026-11-25: "no dashboard, no talk to ais, no
// terminals. nothing."): no tab strip and no AI's name, no transcript, prompt or draft, no terminal, no Dashboard. The
// terminals and the board are serviced unseen. Typing reaches nothing; Return asks the system, Escape hides. Unlocked
// again, the same window shows the AIs' names and the draft, so the checks above can see them when they are there.
void lockedWindowDrawsOnlyTheLockScreen() {
    Harness h(std::vector<AIInfo>{AIInfo{"first", "m1"}, AIInfo{"second", "m2"}}, true, true);
    h.commandT();
    const std::size_t terminal = h.active().id;
    CHECK(h.active().kind == TabKind::Terminal);
    CHECK(h.model.select_tab(1));
    h.frame();
    CHECK(h.active().kind == TabKind::AI);
    h.type("secret plan");
    const std::string draft = h.active().draft;
    CHECK(draft == "secret plan");
    // Shown unlocked: the names and the draft are drawn.
    auto texts = allTexts(h);
    CHECK(anyTextHas(texts, "First") && anyTextHas(texts, "Second") && anyTextHas(texts, "secret plan"));

    int unlocks = 0;
    h.view.unlock = [&] { ++unlocks; };
    h.view.lockScreen = View::LockScreen{"nexus is locked", "Press Return or click here to unlock with Touch ID."};
    const auto shown = h.terminals.shown.size();
    const auto boardShows = h.board.shows;
    const auto boardHiddens = h.board.hiddens;
    const auto updates = h.terminals.updates[terminal];
    h.frame();
    h.frame();
    texts = allTexts(h);
    CHECK(texts.size() == 2);
    CHECK(anyTextHas(texts, "nexus is locked"));
    CHECK(anyTextHas(texts, "Touch ID"));
    for (const auto& t : texts)
        CHECK(t == "nexus is locked" || t == "Press Return or click here to unlock with Touch ID.");
    CHECK(!anyTextHas(texts, "First") && !anyTextHas(texts, "Second") && !anyTextHas(texts, "secret"));
    CHECK(h.view.prompt == kPrLayoutNodeNone && h.view.promptBox == kPrLayoutNodeNone);
    CHECK(h.view.transcript == kPrLayoutNodeNone && h.view.boardBox == kPrLayoutNodeNone);
    CHECK(h.terminals.shown.size() == shown);           // no terminal drawn
    CHECK(h.terminals.updates[terminal] > updates);     // its shell still serviced, unseen
    CHECK(h.board.shows == boardShows);                 // no Dashboard drawn
    CHECK(h.board.hiddens > boardHiddens);
    // Typed text, a tab key and a terminal key reach nothing.
    h.type("x");
    h.commandDigit(1);
    h.commandT();
    CHECK(h.model.active() == 1 && h.active().draft == draft);
    CHECK(h.terminals.running.size() == 1);
    CHECK(unlocks == 0 && h.hides == 0);
    h.enter();
    CHECK(unlocks == 1);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    CHECK(h.hides == 1);
    CHECK(h.active().draft == draft);

    // Unlocked: everything is back, the draft kept.
    h.view.lockScreen.reset();
    h.frame();
    h.frame();
    texts = allTexts(h);
    CHECK(anyTextHas(texts, "First") && anyTextHas(texts, "Second") && anyTextHas(texts, "secret plan"));
}

// ---- Pending attachments (src/attachments.h, models/PromptAttachments.tla) ----

// A loader the test runs by hand (FrameHost::attachmentLoader): a paste's load, and a send's upload, run only when
// the test says, on the test's thread, so that "typing during a load" is deterministic and no real time passes.
struct HandLoader {
    std::vector<std::function<void()>> jobs;
    void attach(FrameHost& host) {
        host.attachmentLoader = [this](std::function<void()> job) { jobs.push_back(std::move(job)); };
    }
    // Runs the job at `i` (in the order the jobs came), and the frame host takes its result in.
    void run(FrameHost& host, std::size_t i = 0) {
        auto job = std::move(jobs.at(i));
        jobs.erase(jobs.begin() + static_cast<std::ptrdiff_t>(i));
        job();
        host.pollAttachments();
    }
};

void bareHost(Harness& h, FrameHost& host, HandLoader& loader) {
    host.view = &h.view;
    host.model = &h.model;
    host.ui = h.ui;
    loader.attach(host);
    host.pollAttachments();
}

// Issue #1098: the one paragraph-image-paragraph fixture every image interaction is checked on. A reply of the AI
// "Above the picture.", a real 64 x 32 PNG it names by path (sent by the fake server, as `nexus-server reply-image`
// sends a file's bytes), and "Below the picture.". The clipboard is a recorder (View::copyClip and View::copy), the
// cues a list, the attachments' loads run by hand; no real time, sockets or network.
struct ImageFixture {
    Harness h{std::vector<AIInfo>{}};
    ImageLink link;
    FrameHost host;
    HandLoader loader;
    std::string png;
    std::vector<ClipContent> clips;
    std::vector<std::string> texts;
    std::vector<Chirp> cues;

    explicit ImageFixture(std::vector<std::string> replies = {
            "Above the picture.\n\n![chart](/ai/alex/chart.png)\n\nBelow the picture."}) {
        host.model = &h.model;
        host.view = &h.view;
        host.ui = h.ui;
        loader.attach(host);
        host.connect(&link, "test");
        link.ais({});
        host.pollLink();
        host.pollAttachments();
        std::vector<uint8_t> pixels(64 * 32 * 4, 0x40);
        std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> codecs(prCompressCodecSetCreateDefault(),
            prCompressCodecSetDestroy);
        const PrPixelView view{pixels.data(), 64 * 4, {64, 32}};
        png.assign(prPngEncode(view, 0, codecs.get(), nullptr, 0), '\0');
        prPngEncode(view, 0, codecs.get(), reinterpret_cast<uint8_t*>(png.data()), png.size());
        link.answers["/ai/alex/chart.png"] = {{}, ImageAnswer::Bytes, png};
        auto session = std::make_shared<sync::SessionView>();
        session->id = 41;
        session->info.aiName = kPrimaryChat;
        session->info.harness = "claude";
        for (const auto& reply : replies)
            session->entries.push_back(std::make_shared<const sync::SessionEntry>(sync::SessionEntry{EntryKind::AI, reply, true}));
        sync::Sessions state({session});
        state.setAIs({});
        host.showState(state, false);
        h.frame();
        h.frame();
        for (int i = 0; i < 3; ++i) {
            host.stepImages();
            h.frame();
            h.frame();
        }
        if (getenv("IQ_DEBUG")) {
            for (const auto& t : allTexts(h)) std::fprintf(stderr, "text: %s\n", t.c_str());
            for (const auto& [ref, slot] : h.view.images.slots()) std::fprintf(stderr, "slot %s %d %s\n", ref.path.c_str(), int(slot.state), slot.why.c_str());
            std::fprintf(stderr, "asked %zu\n", link.asked.size());
        }
        h.view.copyClip = [this](const ClipContent& c) { clips.push_back(c); return true; };
        h.view.copy = [this](const std::string& s) { texts.push_back(s); return true; };
        h.view.playChirp = [this](const Chirp& c) { cues.push_back(c); };
    }

    PrLayoutNode image() const {
        std::vector<PrLayoutNode> images;
        imageNodes(h, h.window(), images);
        return images.size() == 1 ? images.front() : kPrLayoutNodeNone;
    }
    PrVec2 centre(PrLayoutNode node) const {
        const PrRect b = h.bounds(node);
        return {(b.left + b.right) / 2, (b.top + b.bottom) / 2};
    }
    bool event(PrAppEvent e) {
        const bool taken = host.event(e);
        if (!taken) h.push(e);
        return taken;
    }
    void press(PrVec2 at, std::uint8_t button = 0, int clicks = 1, PrAppPointerType type = PrAppPointerType_Mouse) {
        auto e = pointerEvent(PrAppEventKind_PointerDown, at);
        e.pointer.button = button;
        e.pointer.clicks = std::uint8_t(clicks);
        e.pointer.type = type;
        event(e);
    }
    void lift(PrVec2 at, std::uint8_t button = 0, PrAppPointerType type = PrAppPointerType_Mouse) {
        auto e = pointerEvent(PrAppEventKind_PointerUp, at);
        e.pointer.button = button;
        e.pointer.type = type;
        event(e);
    }
    void key(PrAppKey k, PrAppKeyCode code, PrAppModifierFlags modifiers = 0) {
        event(keyEvent(PrAppEventKind_KeyDown, k, code, modifiers));
        event(keyEvent(PrAppEventKind_KeyUp, k, code, modifiers));
    }
    // The bloops played: the generic selection sound (sounds.select, the tab's), which a copy of an image plays, never
    // Command-C's sounds.copy (Glenn, 2026-12-10: "i like bloop").
    int copies() const {
        const Chirp& s = h.view.windowApp.surface.selectChirp;
        return int(std::count_if(cues.begin(), cues.end(), [&](const Chirp& c) {
            return c.startHz == s.startHz && c.endHz == s.endHz && c.durationMs == s.durationMs && c.gain == s.gain;
        }));
    }
    // What the transcript and the image menu draw, node by node (its text, its place and its fill), leaving out
    // whatever stands inside `skip`: two frames that give the same list look the same there. (The prompt's caret
    // breathes by design, so it is not in it.)
    std::vector<std::string> still(const PrRect* skip = nullptr) const {
        std::vector<std::string> out;
        std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
            const PrRect b = h.bounds(n);
            const bool inside = skip && b.left >= skip->left - 0.5f && b.right <= skip->right + 0.5f &&
                b.top >= skip->top - 0.5f && b.bottom <= skip->bottom + 0.5f;
            if (!inside) {
                std::string line = std::to_string(int(std::lround(b.left))) + "," + std::to_string(int(std::lround(b.top))) +
                    "," + std::to_string(int(std::lround(b.right))) + "," + std::to_string(int(std::lround(b.bottom)));
                if (prLayoutNodeKind(h.tree, n) == PrLayoutNodeKind_Text) {
                    const auto t = prLayoutNodeText(h.tree, n);
                    line += " " + std::string(t.data, t.size);
                } else {
                    auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
                    const auto d = prLayoutDecorationStyleRecord(h.tree, record.groups[PrLayoutGroup_Decoration]);
                    const PrColor c = prColorFromColor16(d.background);
                    line += " bg" + std::to_string(int(std::lround(c.r * 1000))) + "." + std::to_string(int(std::lround(c.g * 1000))) +
                        "." + std::to_string(int(std::lround(c.b * 1000))) + "." + std::to_string(int(std::lround(c.a * 1000)));
                }
                out.push_back(std::move(line));
            }
            for (auto c = prLayoutNodeFirstChild(h.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
                walk(c);
        };
        walk(h.view.transcript);
        if (h.view.imageMenu.node != kPrLayoutNodeNone) {
            out.push_back("menu");
            walk(h.view.imageMenu.node);
        }
        return out;
    }
    // The image nodes, top to bottom.
    std::vector<PrLayoutNode> images() const {
        std::vector<PrLayoutNode> out;
        imageNodes(h, h.window(), out);
        return out;
    }
    // The flash's opacity drawn over the image (the fixture's one, or `node`) now: the alpha of the white mark inside
    // its frame, or 0.
    float flash(PrLayoutNode node = kPrLayoutNodeNone) const {
        const PrRect at = h.bounds(node != kPrLayoutNodeNone ? node : image());
        float alpha = 0;
        std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
            const PrRect b = h.bounds(n);
            if (prLayoutNodeKind(h.tree, n) == PrLayoutNodeKind_Text) return;
            auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
            const auto d = prLayoutDecorationStyleRecord(h.tree, record.groups[PrLayoutGroup_Decoration]);
            const PrColor c = prColorFromColor16(d.background);
            if (near(b.left, at.left) && near(b.right, at.right) && near(b.top, at.top) && near(b.bottom, at.bottom) &&
                    c.r > 0.99f && c.g > 0.99f && c.b > 0.99f && c.a > 0)
                alpha = std::max(alpha, c.a);
            for (auto k = prLayoutNodeFirstChild(h.tree, n); k != kPrLayoutNodeNone; k = prLayoutNodeNextSibling(h.tree, k))
                walk(k);
        };
        walk(h.view.transcript);
        return alpha;
    }
};

// A double-click on the image quotes the image itself: its original bytes staged with the draft as a pasted image
// is, the draft's text and the clipboard untouched, the prompt focused, nothing moving; a double-click on its text
// quotes the text exactly as before.
void imageDoubleClickQuotesTheImage() {
    ImageFixture f;
    const auto image = f.image();
    CHECK(image);
    if (!image) return;
    f.h.model.set_draft(f.h.model.active(), "Draft kept.");
    f.h.view.prompted = ~std::size_t(0);
    f.h.frame();
    const auto before = f.still();
    f.press(f.centre(image), 0, 2);
    f.lift(f.centre(image));
    f.h.frame();
    const auto list = f.host.attachments().of(f.h.active().id);
    CHECK(list.size() == 1 && list[0]->name == "chart.png");
    f.loader.run(f.host);
    const auto ready = f.host.attachments().of(f.h.active().id);
    CHECK(ready.size() == 1 && ready[0]->state == AttachmentState::Ready && ready[0]->bytes && *ready[0]->bytes == f.png);
    CHECK(f.h.active().draft == "Draft kept.");
    CHECK(f.clips.empty() && f.texts.empty());
    CHECK(prUiFocus(f.h.ui) == f.h.view.prompt);
    // Still: frame after frame the transcript draws the same (the stamp above the prompt is the one change).
    f.h.frame();
    const auto shown = f.still();
    int moved = 0;
    for (int i = 0; i < 30; ++i) { f.h.frame(); moved += f.still() != shown; }
    CHECK(moved == 0);
    (void)before;
    // Text as ever: a double-click on a paragraph quotes it.
    const auto above = f.h.findText(f.h.window(), "Above the picture.");
    CHECK(above);
    if (!above) return;
    const PrRect b = f.h.bounds(above);
    f.press({b.right - 4, (b.top + b.bottom) / 2}, 0, 2);
    f.lift({b.right - 4, (b.top + b.bottom) / 2});
    f.h.frame();
    CHECK(f.h.active().draft == "Draft kept.\n\n> Above the picture.\n\n");
    CHECK(f.host.attachments().of(f.h.active().id).size() == 1);
}

// A right press on the image opens the one-row menu at the pointer; a click on Copy Image copies the original bytes
// (the very bytes the server sent), plays the selection bloop once (never sounds.copy), and flashes the image white, subtly, inside its
// frame alone; nothing outside the image changes and nothing moves. Escape closes the menu with nothing done, and the
// arrows and Enter copy as the click does. The menu stands still while it shows.
void imageMenuCopiesTheOriginal() {
    ImageFixture f;
    const auto image = f.image();
    CHECK(image);
    if (!image) return;
    const PrRect frame = f.h.bounds(image);
    const auto at = f.centre(image);
    const auto before = f.still();
    const auto beforeOutside = f.still(&frame);
    // A plain press on it opens nothing.
    f.press(at);
    f.lift(at);
    f.h.frame();
    CHECK(!f.h.hasText(f.h.window(), "Copy Image") && f.clips.empty());
    // The right press: the menu, and nothing copied; its lift where it went down leaves it open (a click).
    f.press(at, 1);
    f.lift(at, 1);
    f.h.frame();
    CHECK(f.h.hasText(f.h.window(), "Copy Image"));
    CHECK(f.clips.empty() && f.cues.empty());
    {
        const auto shown = f.still();
        int moved = 0;
        for (int i = 0; i < 30; ++i) { f.h.frame(); moved += f.still() != shown; }
        CHECK(moved == 0);
    }
    // Escape: closed, nothing done.
    f.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    f.h.frame();
    CHECK(!f.h.hasText(f.h.window(), "Copy Image") && f.clips.empty());
    CHECK(f.still() == before);
    // A click on the row copies.
    f.press(at, 1);
    f.lift(at, 1);
    f.h.frame();
    const auto row = f.h.findText(f.h.window(), "Copy Image");
    CHECK(row);
    if (!row) return;
    const auto onRow = f.centre(row);
    f.press(onRow);
    f.lift(onRow);
    CHECK(f.clips.size() == 1);
    if (f.clips.size() != 1) return;
    CHECK(f.clips[0].image && *f.clips[0].image == f.png);
    CHECK(f.clips[0].facts.width == 64 && f.clips[0].facts.height == 32);
    CHECK(f.clips[0].text == "[Image: chart (/ai/alex/chart.png)]");
    CHECK(f.clips[0].html.find("<img src=\"data:image/png;base64," + base64(f.png) + "\"") != std::string::npos);
    CHECK(f.copies() == 1 && f.cues.size() == 1);
    {
        const Chirp& copy = f.h.view.windowApp.surface.copyChirp;
        CHECK(std::none_of(f.cues.begin(), f.cues.end(), [&](const Chirp& c) {
            return c.startHz == copy.startHz && c.endHz == copy.endHz && c.durationMs == copy.durationMs;
        }));
    }
    // The flash: on the copy's frame already, rising to its peak, gone by ui_style image_copy_flash_ms; inside the
    // image's frame alone (the window outside it is the frame before the menu opened).
    const auto& ui = f.h.look.ui;
    f.h.frame();
    const float first = f.flash();
    CHECK(first > 0 && first <= ui.image_copy_flash_opacity + 0.01f);
    float peak = first;
    bool outsideStill = f.still(&frame) == beforeOutside;
    for (int i = 0; i < 12; ++i) {
        f.h.frame();
        peak = std::max(peak, f.flash());
        outsideStill = outsideStill && f.still(&frame) == beforeOutside;
    }
    CHECK(outsideStill);
    CHECK(peak > first && std::abs(peak - ui.image_copy_flash_opacity) < 0.02f);
    CHECK(f.flash() == 0);     // 12 frames of 1/60 s: 200 ms, past 150
    CHECK(f.still() == before);
    CHECK(f.copies() == 1);   // once per copy, never again for the frames after it
    // The arrows and Enter.
    f.press(at, 1);
    f.lift(at, 1);
    f.h.frame();
    f.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
    f.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    CHECK(f.clips.size() == 2 && f.copies() == 2);
    // Off: ui_flags image_copy false opens no menu, and the right press does what it did before (nothing).
    f.h.view.windowApp.surface.flags.image_copy = false;
    f.press(at, 1);
    f.lift(at, 1);
    f.h.frame();
    CHECK(!f.h.hasText(f.h.window(), "Copy Image") && f.clips.size() == 2);
}

// Two images of the same path, in two replies: a copy of one flashes that one alone (the flash is the copied image's
// frame, not its path), and the other stays as it was.
void imageCopyFlashesOnlyTheCopiedImage() {
    ImageFixture f({"First ![chart](/ai/alex/chart.png)", "Second\n\n![chart](/ai/alex/chart.png)"});
    auto images = f.images();
    CHECK(images.size() == 2);
    if (images.size() != 2) return;
    const auto at = f.centre(images[1]);
    f.press(at, 1);
    f.lift(at, 1);
    f.h.frame();
    const auto row = f.h.findText(f.h.window(), "Copy Image");
    CHECK(row);
    if (!row) return;
    f.press(f.centre(row));
    f.lift(f.centre(row));
    CHECK(f.clips.size() == 1 && f.copies() == 1);
    bool secondFlashed = false, firstFlashed = false;
    for (int i = 0; i < 12; ++i) {
        f.h.frame();
        images = f.images();
        if (images.size() != 2) break;
        secondFlashed = secondFlashed || f.flash(images[1]) > 0;
        firstFlashed = firstFlashed || f.flash(images[0]) > 0;
    }
    CHECK(secondFlashed && !firstFlashed);
}

// A selection from the paragraph above the image through the paragraph below copies once, in reading order: HTML with
// the image itself between the two paragraphs, and plain text with the image's words in its place. With no rich
// clipboard (copyClip unset) the plain text alone is the floor. A selection of text alone copies as ever.
void selectionAcrossTheImageCopiesEveryFlavour() {
    ImageFixture f;
    const auto above = f.h.findText(f.h.window(), "Above the picture.");
    const auto below = f.h.findText(f.h.window(), "Below the picture.");
    CHECK(above && below && f.image());
    if (!above || !below) return;
    const auto drag = [&](PrVec2 from, PrVec2 to) {
        f.press(from);
        f.event(pointerEvent(PrAppEventKind_PointerMove, to));
        f.lift(to);
        f.h.frame();
    };
    const PrRect a = f.h.bounds(above), b = f.h.bounds(below);
    const PrVec2 start{a.left + 1, (a.top + a.bottom) / 2}, end{b.right - 1, (b.top + b.bottom) / 2};
    drag(start, end);
    f.key(PrAppKey('C'), PrAppKeyCode_KeyC, style::kCommand);
    const std::string plain = "Above the picture.\n\n[Image: chart (/ai/alex/chart.png)]\n\nBelow the picture.";
    CHECK(f.clips.size() == 1 && f.texts.empty());
    if (f.clips.size() == 1) {
        CHECK(f.clips[0].text == plain);
        const auto& html = f.clips[0].html;
        const auto p1 = html.find("<p>Above the picture.</p>");
        const auto img = html.find("<img src=\"data:image/png;base64," + base64(f.png) + "\" alt=\"chart\">");
        const auto p2 = html.find("<p>Below the picture.</p>");
        CHECK(p1 != std::string::npos && img != std::string::npos && p2 != std::string::npos && p1 < img && img < p2);
        CHECK(!f.clips[0].image);
    }
    // The floor: no rich clipboard, the words in place.
    f.h.view.copyClip = nullptr;
    drag(start, end);
    f.key(PrAppKey('C'), PrAppKeyCode_KeyC, style::kCommand);
    CHECK(f.texts.size() == 1 && f.texts[0] == plain);
    // Text alone: the text, through copy, as ever.
    f.h.view.copyClip = [&](const ClipContent& c) { f.clips.push_back(c); return true; };
    drag(start, {a.right - 1, (a.top + a.bottom) / 2});
    f.key(PrAppKey('C'), PrAppKeyCode_KeyC, style::kCommand);
    CHECK(f.clips.size() == 1 && f.texts.size() == 2 && f.texts[1] == "Above the picture.");
}

// On a touch screen a finger held still on the image for ui_style image_long_press_ms (1000) copies it, as Copy Image
// does, with the same bloop and flash; 999 ms copies nothing, and a finger that moves past the slop (a scroll)
// copies nothing however long it stays. Time is the argument: the frame's time handed to the tick.
void imageLongPressCopiesOnTouch() {
    ImageFixture f;
    const auto image = f.image();
    CHECK(image);
    if (!image) return;
    const auto at = f.centre(image);
    const double t0 = f.h.view.time;
    f.press(at, 0, 1, PrAppPointerType_Touch);
    tickImageLongPress(f.h.view, f.h.ui, t0 + 0.999);
    CHECK(f.clips.empty() && f.cues.empty());
    tickImageLongPress(f.h.view, f.h.ui, t0 + 1.0);
    CHECK(f.clips.size() == 1 && f.clips[0].image && *f.clips[0].image == f.png && f.copies() == 1);
    tickImageLongPress(f.h.view, f.h.ui, t0 + 2.0);    // once per press
    CHECK(f.clips.size() == 1);
    f.lift(at, 0, PrAppPointerType_Touch);
    // Lifted at 999 ms: nothing.
    const double t1 = f.h.view.time;
    f.press(at, 0, 1, PrAppPointerType_Touch);
    tickImageLongPress(f.h.view, f.h.ui, t1 + 0.999);
    f.lift(at, 0, PrAppPointerType_Touch);
    tickImageLongPress(f.h.view, f.h.ui, t1 + 1.5);
    CHECK(f.clips.size() == 1);
    // Moved past the slop: a scroll, nothing.
    const double t2 = f.h.view.time;
    f.press(at, 0, 1, PrAppPointerType_Touch);
    auto move = pointerEvent(PrAppEventKind_PointerMove, {at.x, at.y + float(kSlopPixels) + 2});
    move.pointer.type = PrAppPointerType_Touch;
    f.event(move);
    tickImageLongPress(f.h.view, f.h.ui, t2 + 1.5);
    CHECK(f.clips.size() == 1 && f.copies() == 1);
    // A mouse held as long copies nothing: the long press is a finger's.
    const double t3 = f.h.view.time;
    f.lift(at, 0, PrAppPointerType_Touch);
    f.press(at);
    tickImageLongPress(f.h.view, f.h.ui, t3 + 1.5);
    f.lift(at);
    CHECK(f.clips.size() == 1);
    // A double tap quotes the image, as the double-click does (the touch screens' existing double tap).
    f.press(at, 0, 1, PrAppPointerType_Touch);
    f.lift(at, 0, PrAppPointerType_Touch);
    f.press(at, 0, 2, PrAppPointerType_Touch);
    f.lift(at, 0, PrAppPointerType_Touch);
    CHECK(f.host.attachments().of(f.h.active().id).size() == 1);
}

// A paste as main.cpp's pasted hands it over: a Paste event through the host first.
void pasteText(Harness& h, FrameHost& host, const std::string& text) {
    PrAppEvent e = textEvent(PrAppEventKind_Paste, PrStringView{text.data(), text.size()});
    if (!host.event(e)) h.push(e);
    h.frame();
}

// The pending attachments' stamps (View::attachmentStrip), top-most last: the square nodes of ui_style.attachment_stamp_size
// under the prompt's parent that are not inside another such square (an image fills its stamp, so it would count twice).
std::vector<PrLayoutNode> stampsOf(const Harness& h) {
    std::vector<PrLayoutNode> out;
    const float size = h.look.ui.attachment_stamp_size * h.look.ui.scale(h.look.textSteps);
    const auto square = [&](PrLayoutNode n) {
        const PrRect b = h.bounds(n);
        return std::abs((b.right - b.left) - size) < 0.6f && std::abs((b.bottom - b.top) - size) < 0.6f;
    };
    const std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
        if (n != h.view.promptBox && square(n)) {
            out.push_back(n);
            return;
        }
        for (auto c = prLayoutNodeFirstChild(h.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
            if (c != h.view.promptBox) walk(c);
    };
    for (auto c = prLayoutNodeFirstChild(h.tree, prLayoutNodeParent(h.tree, h.view.promptBox)); c != kPrLayoutNodeNone;
            c = prLayoutNodeNextSibling(h.tree, c))
        if (c != h.view.promptBox) walk(c);
    return out;
}

// What the tray shows at the last layout, as numbers a still-frames check can compare.
std::vector<float> trayShape(const Harness& h) {
    std::vector<float> out;
    for (const auto n : stampsOf(h)) {
        const PrRect b = h.bounds(n);
        out.insert(out.end(), {b.left, b.top, b.right, b.bottom});
    }
    return out;
}

// A file whose bytes come to more than the 32 MiB a file may be fails with the profile's sentence (ui_text
// clipboard_size, as a file refused for its size at the paste is), never C++'s own wording. Plant: the load's check
// says "Attachments support 32 MiB per file." of its own.
void attachmentTooLargeSaysThePolicysSentence() {
    Harness h;
    FrameHost host;
    HandLoader loader;
    bareHost(h, host, loader);
    h.view.windowApp.surface.words.clipboard_size = "Each file may be 32 MiB at most (fixture).";
    const auto id = host.beginAttachment("big.bin", 0);
    CHECK(id != 0);
    host.loadAttachment(id, [](std::string*) { return std::string(kMaxAttachmentBytes + 1, 'x'); });
    loader.run(host);
    const auto list = host.attachments().of(h.active().id);
    CHECK(list.size() == 1 && list[0]->state == AttachmentState::Failed &&
          list[0]->error == "Each file may be 32 MiB at most (fixture).");
}

// The hitch: a large paste returns before its load runs. The paste lists a loading attachment above the prompt and
// leaves the draft as it was; the load (its copy checked off the frame thread) has not run when the paste returns.
void pasteReturnsBeforeItsLoad() {
    Harness h;
    FrameHost host;
    HandLoader loader;
    bareHost(h, host, loader);
    h.type("before ");
    const std::string big(1024 * 1024, 'a');
    PrAppEvent e = textEvent(PrAppEventKind_Paste, PrStringView{big.data(), big.size()});
    CHECK(host.event(e));
    // Returned: the load is still to run, the draft untouched, and the strip says it is loading.
    CHECK(loader.jobs.size() == 1);
    CHECK(h.active().draft == "before ");
    const auto list = host.attachments().of(h.active().id);
    CHECK(list.size() == 1 && list[0]->state == AttachmentState::Loading && list[0]->name == "pasted.txt");
    h.frame();
    // Loading: one stamp in the tray and no words about it. Plant: draw the chip text again.
    CHECK(stampsOf(h).size() == 1);
    CHECK(!anyTextHas(allTexts(h), "pasted") && !anyTextHas(allTexts(h), "loading") && !anyTextHas(allTexts(h), "bytes"));
    loader.run(host);
    h.frame();
    CHECK(host.attachments().of(h.active().id)[0]->state == AttachmentState::Ready);
    // Ready, and not an image: still one stamp (a document glyph), still no name or size (Glenn, 2026-11-29).
    CHECK(stampsOf(h).size() == 1);
    CHECK(!anyTextHas(allTexts(h), "pasted") && !anyTextHas(allTexts(h), "1.0 MB") && !anyTextHas(allTexts(h), "bytes"));
    CHECK(h.active().draft == "before ");
}

// A read that ends after the window has closed and its App is gone (a quit during a paste's load: startRead's thread is
// detached, nothing joins it) wakes nothing: its wake holds the app's handle (appWake), never the App, and finds it
// null. The handle lives as long as the read's wake does, and goes with it. Plant: capture the handle by reference in
// appWake (as main.cpp's wake captured `[&a]`): the handle is gone with its owner while the read still holds the wake.
void attachmentReadAfterCloseWakesNothing() {
    Harness h;
    FrameHost host;
    HandLoader loader;
    bareHost(h, host, loader);
    struct Owner {
        AppHandle wakeApp = std::make_shared<std::atomic<PrApp*>>(nullptr);
    };
    auto owner = std::make_unique<Owner>();     // main.cpp's App, as nexusClientMain holds it
    const std::weak_ptr<std::atomic<PrApp*>> handle = owner->wakeApp;
    host.uploadWake = appWake(owner->wakeApp);
    CHECK(host.stageFile("notes.txt", "late"));
    CHECK(loader.jobs.size() == 1);
    // The window closes (closeWindow nulls the app), then the App goes, the read still running.
    *owner->wakeApp = nullptr;
    host.uploadWake = nullptr;
    owner.reset();
    CHECK(!handle.expired());                   // the read's wake still holds the handle
    if (handle.expired() || loader.jobs.size() != 1) return;
    loader.run(host);                           // the read ends: its wake finds the app null, and wakes nothing
    CHECK(loader.jobs.empty() && handle.expired());
}

// Typing goes on during a load, before and after the paste: the draft below the strip is the person's alone, and the
// load's end changes only its attachment, never the text or the caret.
void typingDuringALoadKeepsTheDraft() {
    Harness h;
    FrameHost host;
    HandLoader loader;
    bareHost(h, host, loader);
    h.type("one ");
    pasteText(h, host, std::string(8192, 'x'));
    h.type("two");
    CHECK(h.active().draft == "one two");
    const auto caret = prUiTextEditSelection(h.ui, h.view.prompt).caret;
    loader.run(host);
    h.frame();
    CHECK(h.active().draft == "one two");
    CHECK(prUiTextEditSelection(h.ui, h.view.prompt).caret == caret);
    h.type(" three");
    CHECK(h.active().draft == "one two three");
    // A small paste is text, in the draft at once, with no load: a quote, as a double-click's (pasteAsQuote).
    pasteText(h, host, " small");
    // (quoteForPrompt keeps a line's leading space, as a double-click quote does.)
    CHECK(h.active().draft == "one two three\n\n>  small\n\n" && loader.jobs.empty());
}

// Several pastes in flight: each listed in paste order at once, each turning ready or failed as its own load ends, in
// whatever order the loads end. A failed one shows why and stays until removed; the remove key at the prompt's start
// removes the last attachment, and a click removes the one clicked.
void severalPastesInFlight() {
    Harness h;
    FrameHost host;
    HandLoader loader;
    bareHost(h, host, loader);
    CHECK(host.stageFile("a.txt", "alpha"));
    const auto image = host.beginAttachment("pasted-image.png");
    host.loadAttachment(image, [](std::string* error) {
        *error = "The clipboard image could not be read within the 32 MiB limit.";
        return std::string();
    });
    CHECK(host.stageFile("c.txt", "gamma"));
    CHECK(loader.jobs.size() == 3);
    loader.run(host, 2);
    loader.run(host, 1);
    loader.run(host, 0);
    const auto list = host.attachments().of(h.active().id);
    CHECK(list.size() == 3 && list[0]->name == "a.txt" && list[1]->name == "pasted-image.png" && list[2]->name == "c.txt");
    CHECK(list[0]->state == AttachmentState::Ready && list[1]->state == AttachmentState::Failed &&
          list[2]->state == AttachmentState::Ready);
    h.frame();
    // Three stamps in the pile; the failure alone is said in words, and names no file.
    CHECK(stampsOf(h).size() == 3);
    CHECK(anyTextHas(allTexts(h), "Attachment failed: The clipboard image could not be read"));
    CHECK(!anyTextHas(allTexts(h), "pasted-image.png") && !anyTextHas(allTexts(h), "a.txt"));
    {
        // One row in paste order, each to the right of the one before, one spacing apart, on one line.
        const auto stamps = stampsOf(h);
        const auto first = h.bounds(stamps[0]), second = h.bounds(stamps[1]), third = h.bounds(stamps[2]);
        CHECK(second.left >= first.right && third.left >= second.right);
        CHECK(near(second.top, first.top) && near(third.top, second.top));
    }
    // The remove key with the caret at the start removes the last one; with text before the caret it edits the text.
    h.type("x");
    h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace);
    CHECK(h.active().draft.empty() && host.attachments().of(h.active().id).size() == 3);
    h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace);
    CHECK(host.attachments().of(h.active().id).size() == 2);
    // A click on a stamp removes nothing (Glenn, 2026-12-03: "eh... clicking on it removed it. please don't do
    // that."). Plant: remove the stamp clicked.
    h.frame();
    const auto stamps = stampsOf(h);
    CHECK(stamps.size() == 2);
    if (stamps.size() == 2) {
        h.pointer(PrAppEventKind_PointerDown, h.centre(stamps[1]));
        h.pointer(PrAppEventKind_PointerUp, h.centre(stamps[1]));
        CHECK(host.attachments().of(h.active().id).size() == 2);
    }
}

// An image is a thumbnail in its stamp, a text file a glyph; the tray is still from one frame to the next with none, one
// and three attachments (no flicker), and a tray of none is no tray. Plants: draw no tray; show the name; redo the
// layout every frame.
void trayStampsAreStillAndShowNoNames() {
    Harness h;
    FrameHost host;
    HandLoader loader;
    bareHost(h, host, loader);
    h.frame();
    h.frame();
    CHECK(stampsOf(h).empty());
    std::vector<uint8_t> pixels(64 * 32 * 4, 0x80);
    std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> codecs(prCompressCodecSetCreateDefault(),
        prCompressCodecSetDestroy);
    const PrPixelView image{pixels.data(), 64 * 4, {64, 32}};
    std::string png(prPngEncode(image, 0, codecs.get(), nullptr, 0), '\0');
    prPngEncode(image, 0, codecs.get(), reinterpret_cast<uint8_t*>(png.data()), png.size());
    const auto still = [&](std::size_t stamps) {
        h.frame();
        h.frame();
        CHECK(stampsOf(h).size() == stamps);
        const auto before = trayShape(h);
        const auto texts = allTexts(h);
        int moved = 0;
        for (int i = 0; i < 120; ++i) {
            h.frame();
            moved += trayShape(h) != before || allTexts(h) != texts;
        }
        CHECK(moved == 0);
        CHECK(!anyTextHas(allTexts(h), "bytes") && !anyTextHas(allTexts(h), ".png") && !anyTextHas(allTexts(h), ".txt"));
    };
    still(0);
    CHECK(host.stageFile("shot.png", png));
    loader.run(host);
    still(1);
    CHECK(host.stageFile("notes.txt", "words"));
    CHECK(host.stageFile("more.png", png));
    loader.run(host);
    loader.run(host);
    still(3);
    // The image stamp holds a decoded picture, the text file's none.
    const auto list = host.attachments().of(h.active().id);
    CHECK(list.size() == 3 && h.view.trayStamps.size() == 3);
    CHECK(h.view.trayStamps.at(list[0]->id).image && h.view.trayStamps.at(list[0]->id).picture && h.view.trayStamps.at(list[0]->id).picture->source != nullptr);
    CHECK(!h.view.trayStamps.at(list[1]->id).image && !h.view.trayStamps.at(list[1]->id).picture);
    // Removing one gives its picture back, and the row shrinks.
    host.removeAttachment(list[0]->id);
    still(2);
    CHECK(h.view.trayStamps.size() == 2);
}

// The prompt has no plus (owner, 2026-11-29): its box holds the text area and the insertion segment and nothing else,
// the area at the box's left text inset, in the same place at every still frame, and nothing in the box takes a click.
// A file dropped on the window reads its files (View::dropFiles), listed as attachments as a paste does.
void noPlusInThePrompt() {
    Harness h;
    h.frame();
    h.frame();
    const auto left = [&] { return h.bounds(h.view.prompt).left - h.bounds(h.view.promptBox).left; };
    const float k = style::textScale(h.look.textSteps);
    CHECK(prLayoutNodeFirstChild(h.tree, h.view.promptBox) == h.view.prompt);
    CHECK(near(left(), style::kPromptPadX * k + 1));
    const float before = left();
    h.frame();
    h.frame();
    CHECK(left() == before);
    std::size_t children = 0;
    for (auto c = prLayoutNodeFirstChild(h.tree, h.view.promptBox); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
        ++children;
    CHECK(children == 2);
    // A drag of files from another app over the window, dropped: the drop's source goes to View::dropFiles.
    std::vector<PrAppDataSource> drops;
    h.view.dropFiles = [&](PrAppDataSource source) { drops.push_back(source); };
    h.frame();
    const PrVec2 at = h.centre(h.view.promptBox);
    const auto drag = [&](PrAppEventKind kind) {
        PrAppEvent e{};
        e.kind = kind;
        e.drag.position = at;
        e.drag.forms = PrAppDataFormFlag_Files;
        e.drag.operations = PrAppDragOperationFlags(1u << PrAppDragOperation_Copy);
        e.drag.operation = PrAppDragOperation_Copy;
        e.drag.drop = kind == PrAppEventKind_Drop ? PrAppDataSource(77) : kPrAppDataSourceNone;
        h.push(e);
        h.frame();
    };
    drag(PrAppEventKind_DragEnter);
    drag(PrAppEventKind_DragOver);
    drag(PrAppEventKind_Drop);
    CHECK(drops == std::vector<PrAppDataSource>{77});
}

// A clipboard file or image whose read finishes after the lock starts, before the next frame takes the prompt away,
// is not staged (FrameHost::beginAttachment); a load in flight when the lock comes is cancelled, and its result, when
// it comes, lands nowhere, after the unlock too. What was ready stays, as the draft does.
void nothingStagedOnceLocked() {
    Harness h;
    FrameHost host;
    HandLoader loader;
    bareHost(h, host, loader);
    h.frame();
    CHECK(host.stageFile("before.txt", "unlocked"));
    loader.run(host);
    CHECK(host.stageFile("inflight.txt", "loading"));
    h.frame();
    const std::string draft = h.active().draft;
    h.view.lockScreen = View::LockScreen{"nexus is locked", ""};
    CHECK(!host.stageFile("after.txt", "locked"));
    CHECK(!host.stageFile("pasted-image.png", "png"));
    loader.run(host);
    h.view.lockScreen.reset();
    host.pollAttachments();
    h.frame();
    CHECK(h.active().draft == draft);
    const auto list = host.attachments().of(h.active().id);
    CHECK(list.size() == 1 && list[0]->name == "before.txt" && list[0]->state == AttachmentState::Ready);
    CHECK(loader.jobs.empty());
}

// A batch of files staged at once stays inside the 128 MiB budget from the start: each paste reserves its bytes as it
// is listed, so one that would go over is listed failed at once, saying why, and is never read; at most four reads run
// at a time, the rest waiting their turn; and what is ready, loading or still waiting all counts.
void stagingStaysInsideTheBudget() {
    Harness h;
    FrameHost host;
    HandLoader loader;
    bareHost(h, host, loader);
    h.frame();
    const std::string big(kMaxAttachmentBytes, 'x');
    for (int i = 0; i < 6; ++i)
        CHECK(host.stageFile("big" + std::to_string(i) + ".bin", big));
    auto states = [&] {
        std::string out;
        for (const auto* a : host.attachments().of(h.active().id))
            out += a->state == AttachmentState::Loading ? 'L' : a->state == AttachmentState::Ready ? 'R' : 'F';
        return out;
    };
    CHECK(states() == "LLLLFF");
    const auto list = host.attachments().of(h.active().id);
    CHECK(list.size() == 6 && list[5]->error.find("128 MiB") != std::string::npos);
    CHECK(loader.jobs.size() <= 4);
    while (!loader.jobs.empty()) loader.run(host);
    CHECK(states() == "RRRRFF");
    // Room again once one is removed: the next paste is read.
    host.removeAttachment(list[0]->id);
    CHECK(host.stageFile("next.bin", big));
    CHECK(states() == "RRRFFL" && loader.jobs.size() == 1);
    loader.run(host);
    CHECK(states() == "RRRFFR");

    // Many small files: at most four reads at a time, each taking the next as it ends, every one read in the end.
    Harness small;
    FrameHost smallHost;
    HandLoader smallLoader;
    bareHost(small, smallHost, smallLoader);
    small.frame();
    for (int i = 0; i < 10; ++i)
        CHECK(smallHost.stageFile("f" + std::to_string(i) + ".txt", "words"));
    CHECK(smallLoader.jobs.size() == 4);
    std::size_t most = 0;
    while (!smallLoader.jobs.empty()) {
        most = std::max(most, smallLoader.jobs.size());
        smallLoader.run(smallHost);
    }
    CHECK(most == 4);
    const auto done = smallHost.attachments().of(small.active().id);
    CHECK(done.size() == 10 && std::all_of(done.begin(), done.end(),
        [](const Attachment* a) { return a->state == AttachmentState::Ready; }));
}

// Enter and Command-Enter send the ready attachments with the text, each a line naming its path in incoming/ ahead of
// it; one still loading is not sent and stays above the now-empty prompt, finishing its load there and going with the
// next message. A failed upload puts the attachments back and holds the text again. No process: the upload's
// command answers as nexus-receive does.
void commandsDuringUpload(std::string stop = {}, bool fail = false, bool beforeWorker = false,
                          std::ostream* trace = nullptr) {
    Harness h(aisNamed(2), true, true);
    test::FakeLink link;
    FrameHost host;
    HandLoader loader;
    host.model = &h.model;
    host.view = &h.view;
    host.ui = h.ui;
    host.connect(&link, "test");
    loader.attach(host);
    h.view.selected = [&] { host.personSelected(); };
    int windowRestarts = 0;     // /restart in an AI's tab is that AI's, on the server: never the window's restart
    h.view.restartClient = [&] { ++windowRestarts; };
    bool uploadFails = fail;
    int discards = 0;
    std::vector<std::string> uploaded;
    host.uploadCommand = [&](const Command&, int, std::string_view input) {
        CommandResult reply;
        reply.end = CommandResult::End::Exited;
        // The header's third line is the file's name.
        std::string header(input.substr(0, 256));
        std::vector<std::string> lines;
        for (std::size_t at = 0, next; lines.size() < 3 && (next = header.find('\n', at)) != std::string::npos; at = next + 1)
            lines.push_back(header.substr(at, next - at));
        if (header.find("\n-1\n") != std::string::npos) {
            CHECK(header.ends_with("first.txt\n-1\nu1\n1\na"));
            ++discards;
            reply.out = "discarded\n";
            return reply;
        }
        uploaded.push_back(lines.size() == 3 ? lines[2] : "");
        if (uploadFails) {
            reply.code = 1;
            reply.err = "nexus-receive: the disk is full.";
        } else {
            reply.out = "incoming/u" + std::to_string(uploaded.size()) + "/" + uploaded.back() + "\n";
        }
        return reply;
    };
    auto session = std::make_shared<sync::SessionView>();
    session->id = 17;
    session->info = {"f1", "codex", "a", "", ""};
    session->info.stopGeneration = 7;
    link.state.phase = sync::LinkPhase::Connected;
    link.state.loopback = true;
    auto other = std::make_shared<sync::SessionView>();
    other->id = 18;
    other->info = {"f2", "codex", "a", "", ""};
    link.state.sessions = sync::Sessions({session, other});
    link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});
    link.state.sessions.setAIs({{"f1", {{"a", "Personal"}}}, {"f2"}});
    link.state.sessions.setNextAction(1);
    link.changed = true;
    host.pollLink();
    h.frame();
    h.commandDigit(2);
    host.pollAttachments();
    link.sent.clear();

    CHECK(host.stageFile("first.txt", "a"));
    loader.run(host);
    h.type("first");
    h.enter(style::kCommand);
    CHECK(loader.jobs.size() == 1);
    CHECK(host.stageFile("goal.txt", "b"));
    loader.run(host, 1);
    if (stop == "other") {
        // A stop on another AI must not clear this AI's waiting commands or worker.
        h.type("/name kept");
        h.enter();
        h.commandDigit(3);
        h.type("/stop");
        h.enter();
        CHECK(!link.sent.empty() && link.sent.back().kind == sync::ActionKind::Stop && link.sent.back().session == 18);
        link.sent.clear();
        loader.run(host);
        host.finishUpload();
        CHECK(link.sent.size() == 3 && link.sent[0].session == 17 && link.sent[0].text == "incoming/u1/first.txt\nfirst" &&
              link.sent[1].kind == sync::ActionKind::TakeQueue && link.sent[2].text == "/name kept");
        return;
    }
    if (!stop.empty()) {
        // Stop while the worker waits or after it has returned, before the frame consumes its result.
        auto sample = [&](const char* op) {
            if (!trace) return;
            *trace << (std::string(op) == "init" ? "" : ",\n") << "[op |-> \"" << op << "\", sent |-> <<";
            bool first = true;
            for (const auto& action : link.sent) {
                if (action.kind == sync::ActionKind::Stop) continue;
                *trace << (first ? "" : ", ") << (action.text == "new prompt" ? "\"fresh\"" : "\"stale\"");
                first = false;
            }
            *trace << ">>, blocked |-> " << (h.view.sendRefused(h.model.active(), "new prompt") ? "TRUE" : "FALSE") << "]";
        };
        sample("init");
        h.type("/goal second");
        h.enter();
        h.frame(); // recompute the policy for the now-empty draft
        sample("goal");
        if (fail) {
            h.type("/model opus medium");
            h.enter();
        }
        CHECK(link.sent.empty() && !h.view.outgoing.empty());
        if (!beforeWorker) loader.run(host);
        if (stop == "archive") h.view.archiveSession(session->id, false);
        else if (stop == "escape") h.key(PrAppKey_Escape, PrAppKeyCode_Escape, style::kCommand);
        else {
            h.type(stop.c_str());
            h.enter();
        }
        CHECK(!link.sent.empty() && h.view.outgoing.empty());
        if (stop == "/restart") {
            // The AI's restart: the one send of "/restart" to the session the tab shows, for the server to run the
            // stop's blank slate and start a fresh driver; the window's share of the stop (cancelUploads) done here.
            CHECK(link.sent.size() == 1 && link.sent[0].kind == sync::ActionKind::Send &&
                  link.sent[0].text == "/restart" && link.sent[0].session == session->id);
            CHECK(windowRestarts == 0);
        } else if (stop != "archive") {
            for (const auto& action : link.sent) CHECK(action.kind == sync::ActionKind::Stop);
        }
        if (fail) CHECK(h.view.problem.find("cancelled") != std::string::npos);
        sample("stop");
        const auto stops = link.sent.size();
        // The first worker still owns its bytes. It cannot block typing or wake its old session.
        CHECK(!h.view.sendRefused(h.model.active(), "new prompt"));
        h.type("new prompt");
        h.enter(style::kCommand);
        CHECK(link.sent.size() == stops + 1 && link.sent[stops].text == "new prompt");
        if ((stop == "/stop" || stop == "/restart") && link.sent.size() > stops)
            CHECK(link.sent[stops].stopGeneration == 8); // same-window stop (or restart, its blank slate) is ahead
        if (stop == "/restart") CHECK(link.sent[0].stopGeneration == 0);   // the restart itself is never refused stale
        sample("fresh");
        if (beforeWorker) loader.run(host);
        host.finishUpload();
        if (!loader.jobs.empty()) loader.run(host);
        host.finishUpload();
        sample("return");
        CHECK(discards == (!beforeWorker && !fail ? 1 : 0));
        CHECK(uploaded.size() == (beforeWorker ? 0U : 1U));
        CHECK(link.sent.size() == stops + 1 && loader.jobs.empty() && h.active().held.empty());
        CHECK(host.attachments().staged() == 0 && h.active().draft.empty() && h.view.problem.empty());
        if (stop == "/stop" && !trace) {
            // Acknowledged without an advance, e.g. the stop was a merge pass. Retire the local guess.
            link.state.sessions.setNextAction(link.sent.size() + 1);
            link.changed = true;
            host.pollLink();
            h.type("after ack");
            h.enter(style::kCommand);
            CHECK(link.sent.back().text == "after ack" && link.sent.back().stopGeneration == 7);
        }
        CHECK(windowRestarts == 0);
        return;
    }
    for (auto command : {"/model opus medium", "/effort high", "/clear", "/compact", "/goal second", "/name changed"}) {
        h.type(command);
        h.enter();
        CHECK(h.active().draft.empty() && link.sent.empty());
    }
    CHECK(!host.attachments().readyIn(h.active().id));
    CHECK(loader.jobs.size() == 1);
    for (auto query : {"/info", "/usage", "/name", "/agents"}) {
        h.type(query);
        h.enter();
        CHECK(!link.sent.empty() && link.sent.back().text == query);
    }
    CHECK(link.sent.size() == 4);
    link.sent.clear();
    // Another window stopped the AI while the first prompt was uploading. Nothing waiting
    // on it may acquire the new generation, including the bubble's TakeQueue.
    auto changed = std::make_shared<sync::SessionView>(*session);
    ++changed->info.stopGeneration;
    link.state.sessions.replaceSessions({changed, other});
    link.changed = true;
    host.pollLink();
    loader.run(host);
    host.finishUpload();
    // On first-upload failure the first prompt goes back to held. The queued commands
    // still drain exactly once, and the goal has only the files it took on Enter.
    const std::size_t offset = fail ? 0 : 2;
    if (fail) {
        CHECK(h.active().held == "first");
        CHECK(h.view.problem.find("the disk is full") != std::string::npos);
        const auto files = host.attachments().of(h.active().id);
        CHECK(files.size() == 1 && files[0]->name == "first.txt" && files[0]->state == AttachmentState::Ready);
        uploadFails = false;
    }
    CHECK(link.sent.size() == offset + 4);
    CHECK(loader.jobs.size() == 1);
    if (link.sent.size() != offset + 4 || loader.jobs.size() != 1) return;
    if (!fail) {
        CHECK(link.sent[0].text == "incoming/u1/first.txt\nfirst");
        CHECK(link.sent[1].kind == sync::ActionKind::TakeQueue);
    }
    CHECK(link.sent[offset].text == "/model opus medium");
    CHECK(link.sent[offset + 1].text == "/effort high");
    CHECK(link.sent[offset + 2].text == "/clear" && link.sent[offset + 3].text == "/compact");
    loader.run(host);
    host.finishUpload();
    CHECK(link.sent.size() == offset + 6 && link.sent[offset + 4].text == "/goal incoming/u2/goal.txt\nsecond" &&
          link.sent[offset + 5].text == "/name changed");
    for (const auto& sent : link.sent) CHECK(sent.stopGeneration == 7);
    // Only the successful first upload produced both action IDs used in the refusal snapshot.
    if (fail) return;
    h.type("new typing");
    link.state.sessions.setStaleActions({1, 7});
    link.state.sessions.setNextAction(9);
    link.changed = true;
    host.pollLink();
    CHECK(h.active().draft == "first\n\n/goal second\n\nnew typing");
    link.changed = true;
    host.pollLink();
    CHECK(h.active().draft == "first\n\n/goal second\n\nnew typing");
}

void sendCarriesTheLoadingOnesOver() {
    Harness h(aisNamed(2), true, true);
    test::FakeLink link;
    FrameHost host;
    HandLoader loader;
    host.model = &h.model;
    host.view = &h.view;
    host.ui = h.ui;
    host.connect(&link, "test");
    loader.attach(host);
    h.view.selected = [&] { host.personSelected(); };
    bool uploadFails = false;
    std::vector<std::string> uploaded;
    host.uploadCommand = [&](const Command&, int, std::string_view input) {
        CommandResult reply;
        reply.end = CommandResult::End::Exited;
        // The header's third line is the file's name.
        std::string header(input.substr(0, 256));
        std::vector<std::string> lines;
        for (std::size_t at = 0, next; lines.size() < 3 && (next = header.find('\n', at)) != std::string::npos; at = next + 1)
            lines.push_back(header.substr(at, next - at));
        uploaded.push_back(lines.size() == 3 ? lines[2] : "");
        if (uploadFails) {
            reply.code = 1;
            reply.err = "nexus-receive: the disk is full.";
        } else {
            reply.out = "incoming/u" + std::to_string(uploaded.size()) + "/" + uploaded.back() + "\n";
        }
        return reply;
    };
    auto session = std::make_shared<sync::SessionView>();
    session->id = 17;
    session->info = {"f1", "codex", "a", "", ""};
    link.state.phase = sync::LinkPhase::Connected;
    link.state.loopback = true;
    link.state.sessions = sync::Sessions({session});
    link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});
    link.state.sessions.setAIs({{"f1", {{"a", "Personal"}}}, {"f2"}});
    link.state.sessions.setNextAction(1);
    link.changed = true;
    host.pollLink();
    h.frame();
    h.commandDigit(2);
    host.pollAttachments();
    link.sent.clear();

    // A real 64 x 32 PNG, as a pasted image is encoded (main.cpp encodePng).
    std::vector<uint8_t> pixels(64 * 32 * 4, 0x80);
    std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> codecs(prCompressCodecSetCreateDefault(),
        prCompressCodecSetDestroy);
    const PrPixelView image{pixels.data(), 64 * 4, {64, 32}};
    std::string png(prPngEncode(image, 0, codecs.get(), nullptr, 0), '\0');
    prPngEncode(image, 0, codecs.get(), reinterpret_cast<uint8_t*>(png.data()), png.size());
    CHECK(host.stageFile("shot.png", png));
    CHECK(host.stageFile("notes.txt", "still loading"));
    loader.run(host, 0);                      // shot.png ready; notes.txt still loading
    // A server command runs as typed. Prepending the ready image's path to it would turn the command into
    // a prompt. Nor should the image cause a send sound for a command that sends no prompt.
    int sends = 0;
    h.view.playChirp = [&](const Chirp& cue) {
        if (&cue == &h.view.windowApp.surface.sendChirp) ++sends;
    };
    h.type("/model opus medium");
    h.enter();
    CHECK(link.sent.size() == 1 && link.sent.back().kind == sync::ActionKind::Send &&
          link.sent.back().text == "/model opus medium" && link.sent.back().session == 17);
    CHECK(sends == 0 && loader.jobs.size() == 1 && host.attachments().readyIn(h.active().id));
    if (loader.jobs.size() != 1) return;
    h.type("hello");
    h.enter(style::kCommand);
    // The upload of shot.png is the one job waiting; the strip keeps notes.txt, loading, above an empty prompt.
    CHECK(h.active().draft.empty());
    auto list = host.attachments().of(h.active().id);
    CHECK(list.size() == 1 && list[0]->name == "notes.txt" && list[0]->state == AttachmentState::Loading);
    CHECK(loader.jobs.size() == 2);
    // The upload is still pending. Even a full send of /info goes straight to the server, leaving
    // the pending bubble, the loading file and the upload alone.
    h.type("/info");
    h.enter(style::kCommand);
    CHECK(h.active().draft.empty() && h.view.problem.empty());
    CHECK(link.sent.size() == 2 && link.sent.back().kind == sync::ActionKind::Send &&
          link.sent.back().text == "/info" && link.sent.back().session == 17);
    CHECK(loader.jobs.size() == 2 && uploaded.empty());
    const auto sentBeforeUpload = link.sent.size();
    loader.run(host, 1);                      // the upload
    // While it uploads, the sending bubble already shows the image and not its "[shot.png (N bytes) #N]" line
    // (Glenn, 2026-11-29). Plant: draw the person's lines as they were (View sentPictures keeps the line).
    h.frame();
    CHECK(!anyTextHas(allTexts(h), "bytes)") && !anyTextHas(allTexts(h), "[shot.png") && anyTextHas(allTexts(h), "hello"));
    CHECK(h.view.sentPictures.size() == 1);
    host.finishUpload();
    CHECK(uploaded == std::vector<std::string>{"shot.png"});
    CHECK(link.sent.size() == sentBeforeUpload + 2);
    if (link.sent.size() != sentBeforeUpload + 2) return;
    const auto& uploadedPrompt = link.sent[sentBeforeUpload];
    CHECK(uploadedPrompt.kind == sync::ActionKind::Queue && uploadedPrompt.session == 17 &&
          uploadedPrompt.text == "incoming/u1/shot.png\nhello");
    CHECK(link.sent.back().kind == sync::ActionKind::TakeQueue && link.sent.back().session == 17);
    h.model.append(h.model.active(), Entry{EntryKind::Person, uploadedPrompt.text});
    h.frame();
    h.frame();
    const auto shown = h.view.sentPictures.find({h.active().id, "incoming/u1/shot.png"});
    CHECK(shown != h.view.sentPictures.end() && shown->second.picture && shown->second.picture->source != nullptr);
    {
        // The bubble holds the image first, then the text, and no line naming the file, its size or its path. Plant:
        // draw the image after the text, or leave the line in.
        const auto texts = allTexts(h);
        CHECK(!anyTextHas(texts, "bytes)") && !anyTextHas(texts, "shot.png") && !anyTextHas(texts, "incoming/"));
        const auto entry = h.entries().back();
        std::vector<PrLayoutNode> textNodes;
        const std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
            if (prLayoutNodeKind(h.tree, n) == PrLayoutNodeKind_Text) {
                const auto t = prLayoutNodeText(h.tree, n);
                if (std::string(t.data, t.size).find("hello") != std::string::npos) textNodes.push_back(n);
            }
            for (auto c = prLayoutNodeFirstChild(h.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
                walk(c);
        };
        walk(entry);
        CHECK(textNodes.size() == 1);
        if (textNodes.size() == 1)
            CHECK(h.bounds(textNodes[0]).top - h.bounds(entry).top >= 32);
        // Still frames: the bubble does not move from one frame to the next.
        const auto before = h.bounds(entry);
        for (int i = 0; i < 20; ++i) h.frame();
        const auto after = h.bounds(h.entries().back());
        CHECK(before.top == after.top && before.bottom == after.bottom && before.left == after.left && before.right == after.right);
        CHECK(!anyTextHas(allTexts(h), "bytes)"));
    }
    // notes.txt finishes its load in the next message's strip, and goes with the next send, alone.
    loader.run(host, 0);
    list = host.attachments().of(h.active().id);
    CHECK(list.size() == 1 && list[0]->state == AttachmentState::Ready);
    uploadFails = true;
    h.type("next");
    h.enter(style::kCommand);
    CHECK(host.attachments().of(h.active().id).empty() && loader.jobs.size() == 1);
    loader.run(host, 0);
    host.finishUpload();
    // The upload failed: nothing sent, the attachment back above the prompt, the text held again, and why shown.
    CHECK(link.sent.size() == sentBeforeUpload + 2);
    list = host.attachments().of(h.active().id);
    CHECK(list.size() == 1 && list[0]->name == "notes.txt" && list[0]->state == AttachmentState::Ready);
    CHECK(h.active().held == "next");
    CHECK(h.view.problem.find("the disk is full") != std::string::npos);
    // Sent again, with nothing typed: the attachment goes alone.
    uploadFails = false;
    h.model.pop_held(h.model.active());
    h.enter(style::kCommand);
    CHECK(loader.jobs.size() == 1);
    loader.run(host, 0);
    host.finishUpload();
    CHECK(link.sent.size() == sentBeforeUpload + 4);
    if (link.sent.size() == sentBeforeUpload + 4) {
        CHECK(link.sent[sentBeforeUpload + 2].text == "incoming/u3/notes.txt");
        CHECK(link.sent.back().kind == sync::ActionKind::TakeQueue && link.sent.back().session == 17);
    }
    CHECK(host.attachments().of(h.active().id).empty());
}

// A PNG of `width` by `height` grey pixels, as a pasted image is encoded (main.cpp encodePng).
std::string greyPng(int width, int height) {
    std::vector<uint8_t> pixels(std::size_t(width) * std::size_t(height) * 4, 0x80);
    std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> codecs(prCompressCodecSetCreateDefault(),
        prCompressCodecSetDestroy);
    const PrPixelView image{pixels.data(), uint32_t(width) * 4, {uint32_t(width), uint32_t(height)}};
    std::string png(prPngEncode(image, 0, codecs.get(), nullptr, 0), '\0');
    prPngEncode(image, 0, codecs.get(), reinterpret_cast<uint8_t*>(png.data()), png.size());
    return png;
}

// What draws behind an image, from the image up to `top` (not included): each box on the way, with no fill and no
// outline, so that nothing makes a bubble around it (Glenn, 2026-12-03: "I don't want the image surrounded by a bubble.
// Just make the image the bubble (no grey). rounded edges are good."). False at the first box that paints.
bool nothingBehind(const Harness& h, PrLayoutNode image, PrLayoutNode top) {
    for (auto n = image; n != kPrLayoutNodeNone && n != top; n = prLayoutNodeParent(h.tree, n)) {
        const auto style = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, n));
        const auto d = prLayoutDecorationStyleRecord(h.tree, style.groups[PrLayoutGroup_Decoration]);
        if (prColorFromColor16(d.background).a != 0) return false;
        if (d.outlineStyle != PrDrawBorderStyle_None && d.outlineWidth.raw != 0) return false;
        const auto box = prLayoutBoxStyleRecord(h.tree, style.groups[PrLayoutGroup_Box]);
        for (int side = 0; side < PrRectSide_Count; ++side)
            if (d.borderStyle[side] != PrDrawBorderStyle_None && box.border[side].raw != 0) return false;
    }
    return true;
}

// An image's corner, as the window rounds it: the text bubbles' radius, at most a quarter of its shorter side.
float imageCorner(const Harness& h, float width, float height) {
    return std::min(h.look.transcriptStyle.radius * h.look.ui.scale(h.look.textSteps), std::min(width, height) / 4);
}

// Whether `node` is rounded to `corner` at every corner (its own decoration's radii).
bool roundedTo(const Harness& h, PrLayoutNode node, float corner) {
    const auto style = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
    const auto d = prLayoutDecorationStyleRecord(h.tree, style.groups[PrLayoutGroup_Decoration]);
    for (const auto& r : d.radii)
        if (r.bits != prLayoutLengthPx(corner).bits) return false;
    return true;
}

// The replaced nodes (images) under `node` at the last layout.
std::vector<PrLayoutNode> imageNodesUnder(const Harness& h, PrLayoutNode node) {
    std::vector<PrLayoutNode> out;
    const std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
        if (prLayoutNodeKind(h.tree, n) == PrLayoutNodeKind_Replaced) out.push_back(n);
        for (auto c = prLayoutNodeFirstChild(h.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
            walk(c);
    };
    walk(node);
    return out;
}

// An image in a person's message is its own bubble (Glenn, 2026-12-03: "I don't want the image surrounded by a bubble.
// Just make the image the bubble (no grey). rounded edges are good."): in the message's entry, never inside the text's
// bubble, with nothing painted behind it, its corners the bubbles' radius (a quarter of its shorter side at most), on
// the edge the text's bubble stands on, and one attachmentSpacing (footer_padding) above the text's bubble. An image
// alone makes no text bubble. An image larger than a person's bubble at its widest fills that width, its ratio kept;
// a small one keeps its own size. Plants: the old grey bubble round the image (an image inside the text's bubble).
void sentImageStandsInFromTheCorner() {
    Harness h;
    const std::size_t tab = h.active().id;
    const float k = h.look.ui.scale(h.look.textSteps);
    const float ratio = std::max(1.f, h.display.pixelRatio);
    const float spacing = h.look.ui.footer_padding * k;
    h.view.keepSentPicture(tab, "incoming/u1/wide.png", std::make_shared<const std::string>(greyPng(2000, 1000)));
    h.view.keepSentPicture(tab, "incoming/u2/small.png", std::make_shared<const std::string>(greyPng(100, 50)));
    h.view.keepSentPicture(tab, "incoming/u3/alone.png", std::make_shared<const std::string>(greyPng(100, 50)));
    h.model.append(h.model.active(), Entry{EntryKind::Person, "incoming/u1/wide.png\nHere are benchmarks Eris is "
        "running on her erisinky with results, a line long enough to wrap the bubble to its widest."});
    h.model.append(h.model.active(), Entry{EntryKind::Person, "incoming/u2/small.png\nSmall one."});
    h.model.append(h.model.active(), Entry{EntryKind::Person, "incoming/u3/alone.png"});
    for (int i = 0; i < 4; ++i) h.frame();
    const auto close = [](float a, float b) { return std::fabs(a - b) <= 1.0f; };
    const auto entries = h.entries();
    CHECK(entries.size() >= 3);
    if (entries.size() < 3) return;
    // The entry's image and the bubble its text is in (none for an image alone).
    const auto parts = [&](PrLayoutNode entry, const char* text) {
        const auto images = imageNodesUnder(h, entry);
        CHECK(images.size() == 1);
        const auto image = images.empty() ? kPrLayoutNodeNone : images.front();
        const auto leaf = text ? h.findTextStarting(entry, text) : kPrLayoutNodeNone;
        PrLayoutNode bubble = kPrLayoutNodeNone;
        for (auto n = leaf; n != kPrLayoutNodeNone && n != entry; n = prLayoutNodeParent(h.tree, n))
            if (prLayoutNodeParent(h.tree, n) == entry) bubble = n;
        // The frame that clips the image is the image's parent; nothing behind it up to the entry.
        const auto frame = image ? prLayoutNodeParent(h.tree, image) : kPrLayoutNodeNone;
        CHECK(image != kPrLayoutNodeNone && nothingBehind(h, image, entry));
        if (frame != kPrLayoutNodeNone) {
            const auto b = h.bounds(frame);
            CHECK(roundedTo(h, frame, imageCorner(h, b.right - b.left, b.bottom - b.top)));
        }
        return std::pair{frame != kPrLayoutNodeNone ? h.bounds(frame) : PrRect{}, bubble};
    };
    {
        const auto entry = entries[entries.size() - 3];
        const auto [image, bubble] = parts(entry, "Here are benchmarks");
        CHECK(bubble != kPrLayoutNodeNone);
        if (bubble != kPrLayoutNodeNone) {
            const auto text = h.bounds(bubble);
            // Its own bubble above the text's, one spacing apart, on the text bubble's edge, as wide as it.
            CHECK(close(text.top - image.bottom, spacing));
            CHECK(close(image.right, text.right));
            CHECK(close(image.right - image.left, text.right - text.left));
            CHECK(close((image.bottom - image.top) * 2, image.right - image.left));
            CHECK(image.bottom <= text.top);
        }
    }
    {
        const auto entry = entries[entries.size() - 2];
        const auto [image, bubble] = parts(entry, "Small one.");
        CHECK(bubble != kPrLayoutNodeNone);
        if (bubble != kPrLayoutNodeNone) {
            CHECK(close(h.bounds(bubble).top - image.bottom, spacing));
            CHECK(close(image.right, h.bounds(bubble).right));
        }
        // 100 px stays its own size: never drawn larger than it is; its corner a quarter of its height.
        CHECK(close(image.right - image.left, 100 / ratio) && close(image.bottom - image.top, 50 / ratio));
    }
    {
        // An image alone: the entry holds the image and no text bubble.
        const auto entry = entries.back();
        const auto [image, bubble] = parts(entry, nullptr);
        std::size_t children = 0;
        for (auto c = prLayoutNodeFirstChild(h.tree, entry); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
            ++children;
        CHECK(children == 1);
        CHECK(close(image.right, h.bounds(entry).right));
    }
}

// The pending attachments above the prompt (View::attachmentStrip), as Glenn asked for them on 2026-12-03:
// - each image its own rounded bubble, nothing painted behind it ("Just make the image the bubble (no grey). rounded
//   edges are good."), its corner the bubbles' radius at most a quarter of the stamp;
// - the row on the left edge the prompt and the output card share ("align with the left of the prompt and output
//   windows.");
// - one spacing above it to the output card, below it to the prompt, and between stamps ("add a nice spacing
//   vertically between it and the prompt/output windows below/above", "same spacing if i paste a second image, it goes
//   to the right."), at least double the 6 points the row once had above the prompt ("verticla gap shoudl be at least
//   double this.");
// - a click on a stamp removes nothing and keeps the prompt's focus ("eh... clicking on it removed it. please don't do
//   that.", "no need for mouse only UI :)");
// - Command-Delete takes every one of them with the draft, text or none ("obviously if i go cmd-delete the images /
//   files queued up are removed."), the layout back to the empty prompt's, and the server's queue untouched.
// Plants: the grey tray back (a fill behind the stamps); the row at the footer's start; the old 6-point gap; the click
// that removes; Command-Delete that leaves the attachments.

// The held/queued bubble's dashed outline snaps a whole number of cycles to each bubble's rounded-rect perimeter so
// (left + r, top) never spawns a partial stub dash across the 64-step march, and pending_dash_length / gap bust the
// painter revision (src/pending_dash.h, view.cpp paintBubbleOutline).
void queuedBubbleDashOutlineUniformAcrossSteps() {
    struct SizeCase {
        float w, h, scale, dashUnits, gapUnits;
    };
    const std::vector<SizeCase> cases = {
        {263.f, 180.f, 2.0f, 3.f, 2.f},
        {263.f, 180.f, 2.222f, 3.f, 2.f},
        {80.f, 48.f, 1.5f, 3.f, 2.f},
        {160.f, 56.f, 2.0f, 3.f, 2.f},
        {480.f, 120.f, 2.0f, 3.f, 2.f},
        {900.f, 320.f, 2.0f, 5.f, 1.f},
        {263.f, 180.f, 2.0f, 1.f, 1.f},
    };

    PrPath* path = prPathCreate();
    PrPath* poly = prPathCreate();
    for (const auto& c : cases) {
        const float sw = 3.f * c.scale;
        const float outerR = 12.f * c.scale;
        for (unsigned step = 0; step < 64; ++step) {
            const auto d = pendingDashPattern(c.w, c.h, sw, outerR, c.dashUnits, c.gapUnits, step);
            CHECK(d.draw && d.dashed);
            prPathClear(path);
            prPathAddCornerRect(path,
                prCornerRectRound(PrRect{d.inset, d.inset, c.w - d.inset, c.h - d.inset}, d.radius));
            const float pat[2] = {d.dash, d.gap};
            auto stroke = prPathStrokeDefault();
            stroke.width = d.width;
            stroke.dashes = pat;
            stroke.dashCount = 2;
            stroke.dashOffset = d.dashOffset;
            PrPathPolyline outline{};
            prPathStrokeOutline(path, &stroke, 0.01f, &outline);
            prPathClear(poly);
            prPathAddPolyline(poly, &outline, prAffine2Identity());
            prPathPolylineReset(&outline);

            const uint32_t vc = prPathVerbCount(poly);
            const PrPathVerb* verbs = prPathVerbs(poly);
            const PrVec2* pts = prPathPoints(poly);
            unsigned contours = 0;
            float minDash = 1e9f, maxDash = 0.f;
            uint32_t pi = 0;
            bool inContour = false;
            PrVec2 first{}, prev{};
            float perim = 0.f;
            for (uint32_t vi = 0; vi < vc; ++vi) {
                switch (verbs[vi]) {
                    case PrPathVerb_Move:
                        first = prev = pts[pi++];
                        perim = 0.f;
                        inContour = true;
                        break;
                    case PrPathVerb_Line: {
                        const PrVec2 cur = pts[pi++];
                        perim += std::hypot(cur.x - prev.x, cur.y - prev.y);
                        prev = cur;
                        break;
                    }
                    case PrPathVerb_Close:
                        if (inContour) {
                            perim += std::hypot(first.x - prev.x, first.y - prev.y);
                            const float est = 0.5f * (perim - 2.f * d.width);
                            minDash = std::min(minDash, est);
                            maxDash = std::max(maxDash, est);
                            ++contours;
                            inContour = false;
                        }
                        break;
                    default: break;
                }
            }
            CHECK(contours == unsigned(d.count));
            // Every dash ribbon matches target dash length cleanly (zero chopped partial stub dash at (left + r, top)).
            CHECK(minDash >= 0.95f * d.dash && maxDash <= d.dash + 0.6f * d.width + 0.25f);
        }
    }
    prPathDestroy(poly);
    prPathDestroy(path);

    // Painter cache invalidation & offscreen render of a held bubble via Harness + OffscreenFrame.
    Harness h;
    h.type("queued bubble outline check");
    h.enter();
    const auto currentHeld = [&]() -> std::pair<PrLayoutNode, PrLayoutNode> {
        const auto entries = h.entries();
        if (entries.size() != 1) return {kPrLayoutNodeNone, kPrLayoutNodeNone};
        const auto bubble = prLayoutNodeFirstChild(h.tree, entries.back());
        const auto border = bubble != kPrLayoutNodeNone ? prLayoutNodeLastChild(h.tree, bubble) : kPrLayoutNodeNone;
        return {bubble, border};
    };
    const auto frameStill = [&](float dashLen, float dashGap) -> std::uint64_t {
        // Set before beginWindowFrame() because buildWindow's updateApplication() refreshes windowApp after painting.
        h.view.windowApp.transcriptStyle.pendingDashSeconds = 0;
        h.view.windowApp.transcriptStyle.pendingTextPulse = 0;
        h.view.windowApp.surface.ui.pending_dash_length = dashLen;
        h.view.windowApp.surface.ui.pending_dash_gap = dashGap;
        h.frame();
        CHECK(h.view.pendingDashStep == 0);
        const auto [bubble, border] = currentHeld();
        CHECK(bubble != kPrLayoutNodeNone && h.hasText(bubble, "queued bubble outline check"));
        CHECK(border != kPrLayoutNodeNone && prLayoutNodeKind(h.tree, border) == PrLayoutNodeKind_Replaced);
        return border != kPrLayoutNodeNone ? prLayoutNodeContent(h.tree, border).revision : 0;
    };

    const auto revDefault = frameStill(3.f, 2.f);
    if (revDefault == 0) return;
    const auto revLen = frameStill(4.f, 2.f);
    CHECK(revLen != revDefault);
    const auto revGap = frameStill(4.f, 1.f);
    CHECK(revGap != revLen);

    // Real OffscreenFrame render confirms alternating lit dashes and gaps on the top edge of the held bubble.
    frameStill(3.f, 2.f);
    const auto [heldNode, borderNode] = currentHeld();
    CHECK(heldNode != kPrLayoutNodeNone && borderNode != kPrLayoutNodeNone);
    if (heldNode == kPrLayoutNodeNone) return;
    const PrRect b = h.bounds(heldNode);
    const float k = h.look.ui.scale(h.look.textSteps);
    const auto d = pendingDashPattern(b.right - b.left, b.bottom - b.top,
        h.look.transcriptStyle.pendingOutlineWidth * k, h.look.transcriptStyle.radius * k, 3.f, 2.f, 0);
    OffscreenFrame shot(h.view, h.fonts, h.extent, 2.f, false);
    shot.frame();
    shot.frame();
    std::vector<uint8_t> rgba;
    CHECK(shot.pixels(rgba, false));
    CHECK(rgba.size() == size_t(h.extent.x * 2) * size_t(h.extent.y * 2) * 4);
    const uint32_t stride = uint32_t(h.extent.x * 2);
    const uint32_t yPx = uint32_t(std::lround((b.top + d.inset) * 2.f));
    const uint32_t xStart = uint32_t(std::ceil((b.left + d.inset + d.radius) * 2.f));
    const uint32_t xEnd = uint32_t(std::floor((b.right - d.inset - d.radius) * 2.f));
    const uint32_t caret = h.look.prompt.caretInk;
    const int cr = int((caret >> 16) & 0xff), cg = int((caret >> 8) & 0xff), cb = int(caret & 0xff);
    int lit = 0, dark = 0, transitions = 0;
    bool prevLit = false;
    for (uint32_t x = xStart; x <= xEnd; ++x) {
        const uint8_t* px = &rgba[(size_t(yPx) * stride + x) * 4];
        const bool isLit = std::abs(int(px[0]) - cr) + std::abs(int(px[1]) - cg) + std::abs(int(px[2]) - cb) < 48;
        if (x > xStart && isLit != prevLit) ++transitions;
        prevLit = isLit;
        if (isLit) ++lit; else ++dark;
    }
    CHECK(lit > 0 && dark > 0 && transitions >= 4);
}

void pendingImagesAreTheirOwnBubbles() {
    Harness h;
    FrameHost host;
    HandLoader loader;
    bareHost(h, host, loader);
    h.frame();
    h.frame();
    const float k = h.look.ui.scale(h.look.textSteps);
    const float size = h.look.ui.attachment_stamp_size * k;
    const float spacing = h.look.ui.footer_padding * k;
    const float corner = imageCorner(h, size, size);
    const float oldGap = 6 * k;     // the row's margin above the prompt before 2026-12-03
    CHECK(spacing >= 2 * oldGap);
    CHECK(corner < size / 2);       // never a circle
    const auto empty = h.bounds(h.view.promptBox);
    const auto emptyCard = h.bounds(h.view.transcript);
    // The checks of the row with n images.
    const auto row = [&](std::size_t n) {
        for (int i = 0; i < 3; ++i) h.frame();
        const auto stamps = stampsOf(h);
        CHECK(stamps.size() == n);
        CHECK(h.view.attachmentTray != kPrLayoutNodeNone);
        if (stamps.size() != n || h.view.attachmentTray == kPrLayoutNodeNone) return;
        const auto card = h.bounds(h.view.transcript);
        const auto prompt = h.bounds(h.view.promptBox);
        const auto first = h.bounds(stamps.front());
        // One left edge: the prompt's and the output card's.
        CHECK(near(first.left, prompt.left));
        CHECK(near(first.left, card.left));
        CHECK(near(prompt.left, empty.left));
        // The same spacing above, below and between.
        CHECK(near(first.top - card.bottom, spacing));
        CHECK(near(prompt.top - first.bottom, spacing));
        CHECK(near(first.top - card.bottom, prompt.top - first.bottom));
        for (std::size_t i = 1; i < n; ++i) {
            const auto a = h.bounds(stamps[i - 1]), b = h.bounds(stamps[i]);
            CHECK(near(b.left - a.right, spacing));
            CHECK(near(b.top, a.top));
        }
        for (const auto stamp : stamps) {
            const auto images = imageNodesUnder(h, stamp);
            CHECK(images.size() == 1);
            CHECK(roundedTo(h, stamp, corner));
            // Nothing painted behind the image, up to the footer that holds the prompt.
            if (!images.empty()) CHECK(nothingBehind(h, images.front(), prLayoutNodeParent(h.tree, h.view.promptBox)));
        }
        // The prompt stays where it was; the card gives up the row and one spacing, no more.
        CHECK(near(prompt.top, empty.top));
        CHECK(near(emptyCard.bottom - card.bottom, size + spacing));
    };
    const auto paste = [&](int w, int hgt) {
        const std::string png = greyPng(w, hgt);
        const auto id = host.beginAttachment("pasted-image.png");
        CHECK(id != 0);
        host.loadAttachment(id, [png](std::string*) { return png; });
        loader.run(host);
    };
    paste(300, 200);
    row(1);
    paste(200, 300);
    row(2);
    paste(64, 32);
    row(3);
    // Still frames: the row does not move or change while nothing happens (no flicker).
    {
        const auto before = trayShape(h);
        int moved = 0;
        for (int i = 0; i < 60; ++i) {
            h.frame();
            moved += trayShape(h) != before;
        }
        CHECK(moved == 0);
    }
    // A click on a stamp: nothing removed, the draft as it was, the prompt keeps the focus.
    h.type("words");
    CHECK(prUiFocus(h.ui) == h.view.prompt);
    {
        const auto stamps = stampsOf(h);
        CHECK(stamps.size() == 3);
        if (!stamps.empty()) {
            h.pointer(PrAppEventKind_PointerDown, h.centre(stamps[1 % stamps.size()]));
            h.pointer(PrAppEventKind_PointerUp, h.centre(stamps[1 % stamps.size()]));
        }
        h.frame();
        CHECK(host.attachments().of(h.active().id).size() == 3);
        CHECK(stampsOf(h).size() == 3);
        CHECK(h.active().draft == "words");
        CHECK(prUiFocus(h.ui) == h.view.prompt);
    }
    // And a file beside the images; a prompt already queued on the server stays as it is.
    CHECK(host.stageFile("notes.txt", "words"));
    loader.run(host);
    h.model.set_draft(h.model.active(), "queued");
    h.model.queue(h.model.active());
    const auto queued = h.active().queue;
    h.model.set_draft(h.model.active(), "words");
    h.frame();
    h.frame();
    CHECK(host.attachments().of(h.active().id).size() == 4);
    // Command-Delete: every attachment gone on the key, the draft too, the row's room given back at once.
    h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace, style::kCommand);
    CHECK(host.attachments().of(h.active().id).empty());
    CHECK(h.active().draft.empty());
    CHECK(h.active().queue == queued);
    h.frame();
    CHECK(stampsOf(h).empty() && h.view.attachmentTray == kPrLayoutNodeNone);
    CHECK(h.view.trayStamps.empty());
    CHECK(near(h.bounds(h.view.promptBox).top, empty.top) && near(h.bounds(h.view.transcript).bottom, emptyCard.bottom));
    // With no text at all, only images waiting: Command-Delete takes them too.
    paste(300, 200);
    paste(200, 300);
    row(2);
    CHECK(h.active().draft.empty());
    h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace, style::kCommand);
    CHECK(host.attachments().of(h.active().id).empty());
    h.frame();
    CHECK(stampsOf(h).empty() && near(h.bounds(h.view.promptBox).top, empty.top));
}

// The picture loads the test runs by hand (View::pictureLoads.runner): kept until the test says, so that "no frame
// waits on a load" is a fact of the frames drawn while it has not run, on the test's thread, with no real time.
struct HandPictures {
    std::vector<std::function<void()>> jobs;
    explicit HandPictures(View& view) {
        view.pictureLoads.runner = [this](std::function<void()> job) { jobs.push_back(std::move(job)); };
    }
    void runAll() {
        auto now = std::move(jobs);
        jobs.clear();
        for (auto& job : now) job();
    }
};

// The replaced nodes (images) under `node` at the last layout, with their bounds.
std::vector<PrRect> imagesUnder(const Harness& h, PrLayoutNode node) {
    std::vector<PrRect> out;
    const std::function<void(PrLayoutNode)> walk = [&](PrLayoutNode n) {
        if (prLayoutNodeKind(h.tree, n) == PrLayoutNodeKind_Replaced) out.push_back(h.bounds(n));
        for (auto c = prLayoutNodeFirstChild(h.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
            walk(c);
    };
    walk(node);
    return out;
}

// A pasted image, a large pasted text and a large dropped file, each sent with Enter (Glenn, 2026-12-02: "I got two big
// hangs, when i pasted a screenshot, and then when I pressed enter on it", "please these must both be in the
// background, and don't load the same image twice pls!", "same for large attachments, text files etc."):
// - the paste returns at once (its bytes load off the frame thread) and so does the send (its upload runs off it);
// - the image's picture (its decode and upload, PictureLoads) is never made on the frame thread: while its load has not
//   run, frame after frame draws the stamp's loading glyph and, in the bubble, a box of the image's size, and the frames
//   go on;
// - each attachment is loaded once: one read per attachment, and the image's one picture serves the stamp, the sending
//   bubble (by its marker) and the sent bubble (by its path in incoming/). The text and the file load no picture.
// Plants: open the picture in the draw (the stamp shows the image before its load runs); load the bubble's picture
// apart from the stamp's (a second load); drop the placeholder box (the bubble's text moves when the picture comes).
void attachmentsNeverWaitAndLoadOnce() {
    Harness h(aisNamed(2), true, true);
    HandPictures pictures(h.view);
    test::FakeLink link;
    FrameHost host;
    HandLoader loader;
    host.model = &h.model;
    host.view = &h.view;
    host.ui = h.ui;
    host.connect(&link, "test");
    loader.attach(host);
    h.view.selected = [&] { host.personSelected(); };
    std::vector<std::string> uploaded;
    host.uploadCommand = [&](const Command&, int, std::string_view input) {
        CommandResult reply;
        reply.end = CommandResult::End::Exited;
        std::string header(input.substr(0, 256));
        std::vector<std::string> lines;
        for (std::size_t at = 0, next; lines.size() < 3 && (next = header.find('\n', at)) != std::string::npos; at = next + 1)
            lines.push_back(header.substr(at, next - at));
        uploaded.push_back(lines.size() == 3 ? lines[2] : "");
        reply.out = "incoming/u" + std::to_string(uploaded.size()) + "/" + uploaded.back() + "\n";
        return reply;
    };
    auto session = std::make_shared<sync::SessionView>();
    session->id = 17;
    session->info = {"f1", "codex", "a", "", ""};
    link.state.phase = sync::LinkPhase::Connected;
    link.state.loopback = true;
    link.state.sessions = sync::Sessions({session});
    link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});
    link.state.sessions.setAIs({{"f1", {{"a", "Personal"}}}, {"f2"}});
    link.state.sessions.setNextAction(1);
    link.changed = true;
    host.pollLink();
    h.frame();
    h.commandDigit(2);
    host.pollAttachments();
    link.sent.clear();
    const std::size_t tab = h.active().id;
    // The loads before the attachments (the help banner's, from the window's first frame).
    const auto base = h.view.pictureLoads.started();
    const auto loads = [&] { return h.view.pictureLoads.started() - base; };

    // The screenshot: pasted as the clipboard's PNG (main.cpp imagePng), its bytes loaded off the frame thread.
    const std::string png = greyPng(1200, 600);
    const auto shot = host.beginAttachment("pasted-image.png");
    CHECK(shot != 0);
    host.loadAttachment(shot, [png](std::string*) { return png; });
    CHECK(loader.jobs.size() == 1 && host.attachments().find(shot)->state == AttachmentState::Loading);
    loader.run(host);
    CHECK(host.attachments().find(shot)->state == AttachmentState::Ready);
    // Its picture: one load asked for, not run. Frame after frame goes on without it, the stamp loading. Plant: open
    // the picture in the draw, and the stamp holds the image now.
    for (int i = 0; i < 5; ++i) h.frame();
    CHECK(loads() == 1 && pictures.jobs.size() == 1);
    const float stamp = h.look.ui.attachment_stamp_size * h.look.ui.scale(h.look.textSteps);
    const auto stampImages = [&] {
        int n = 0;
        for (const auto node : stampsOf(h))
            for (const auto& b : imagesUnder(h, node))
                n += std::abs((b.right - b.left) - stamp) < 0.6f && std::abs((b.bottom - b.top) - stamp) < 0.6f;
        return n;
    };
    CHECK(stampsOf(h).size() == 1 && stampImages() == 0);
    CHECK(h.view.trayStamps.at(shot).picture && !h.view.trayStamps.at(shot).picture->done);
    pictures.runAll();
    h.frame();
    CHECK(stampImages() == 1 && h.view.trayStamps.at(shot).picture->source != nullptr);
    const auto stampPicture = h.view.trayStamps.at(shot).picture;

    // Enter: the send returns at once, its upload still to run, and the sending bubble draws the stamp's own picture by
    // its marker: no second load. Plant: a picture of its own for the bubble (two loads).
    h.type("look");
    h.enter(style::kCommand);
    CHECK(h.active().draft.empty() && loader.jobs.size() == 1);
    for (int i = 0; i < 3; ++i) h.frame();
    CHECK(loads() == 1 && pictures.jobs.empty());
    CHECK(!h.entries().empty() && imagesUnder(h, h.entries().back()).size() == 1);
    loader.run(host);
    host.finishUpload();
    CHECK(uploaded == std::vector<std::string>{"pasted-image.png"});
    CHECK(link.sent.size() >= 2 && link.sent.back().kind == sync::ActionKind::TakeQueue);
    if (link.sent.size() < 2) return;
    const auto& uploadedPrompt = link.sent[link.sent.size() - 2];
    CHECK(uploadedPrompt.kind == sync::ActionKind::Queue && uploadedPrompt.text == "incoming/u1/pasted-image.png\nlook");
    h.model.append(h.model.active(), Entry{EntryKind::Person, uploadedPrompt.text});
    for (int i = 0; i < 3; ++i) h.frame();
    CHECK(loads() == 1 && pictures.jobs.empty());
    const auto sent = h.view.sentPictures.find({tab, "incoming/u1/pasted-image.png"});
    CHECK(sent != h.view.sentPictures.end() && sent->second.picture == stampPicture);
    CHECK(imagesUnder(h, h.entries().back()).size() == 1);

    // An image sent before its picture loaded: the bubble holds a box of the image's size, the text under it, and
    // neither moves when the picture comes. Plant: no box (the text starts at the top and moves down).
    const std::string second = greyPng(800, 400);
    const auto other = host.beginAttachment("pasted-image.png");
    host.loadAttachment(other, [second](std::string*) { return second; });
    loader.run(host);
    h.type("early");
    h.enter(style::kCommand);
    for (int i = 0; i < 3; ++i) h.frame();
    CHECK(loads() == 2 && pictures.jobs.size() == 1);
    const auto entry = h.entries().back();
    const auto text = h.findTextStarting(entry, "early");
    CHECK(text != kPrLayoutNodeNone);
    CHECK(imagesUnder(h, entry).empty());
    const PrRect before = text != kPrLayoutNodeNone ? h.bounds(text) : PrRect{};
    CHECK(before.top - h.bounds(entry).top >= 32);
    pictures.runAll();
    h.frame();
    CHECK(imagesUnder(h, h.entries().back()).size() == 1);
    const auto after = h.findTextStarting(h.entries().back(), "early");
    CHECK(after != kPrLayoutNodeNone && h.bounds(after).top == before.top && h.bounds(after).left == before.left);
    loader.run(host);
    host.finishUpload();

    // A large pasted text and a large dropped file: one read each, off the frame thread; no picture; the send uploads the
    // bytes that read loaded (no second read), and returns at once.
    pasteText(h, host, std::string(256 * 1024, 't'));
    const std::string file(2 * 1024 * 1024, 'f');
    const auto dropped = host.beginAttachment("notes.txt", file.size());
    host.loadAttachment(dropped, [file](std::string*) { return file; });
    CHECK(loader.jobs.size() == 2);
    for (int i = 0; i < 3; ++i) h.frame();
    loader.run(host);
    loader.run(host);
    for (int i = 0; i < 3; ++i) h.frame();
    CHECK(loader.jobs.empty() && pictures.jobs.empty() && loads() == 2);
    h.enter(style::kCommand);
    CHECK(loader.jobs.size() == 1);     // the upload, and nothing read again
    for (int i = 0; i < 3; ++i) h.frame();
    loader.run(host);
    host.finishUpload();
    CHECK(uploaded.size() == 4 && uploaded[2] == "pasted.txt" && uploaded[3] == "notes.txt");
    CHECK(pictures.jobs.empty() && loads() == 2);
}

// Session isolation (roadmap session-isolation): an error belongs to the session of the tab it was written for. An
// upload that fails after the person moved to another AI's tab says why on its own tab, never in the other's
// transcript, and a prompt refused on one tab leaves no line on another; each shows again when its tab does. Plant:
// view.problem drawn on whichever tab shows (main before this fix).
void problemStaysWithItsTab() {
    Harness h(aisNamed(2), true, true);
    test::FakeLink link;
    FrameHost host;
    HandLoader loader;
    host.model = &h.model;
    host.view = &h.view;
    host.ui = h.ui;
    host.connect(&link, "test");
    loader.attach(host);
    h.view.selected = [&] { host.personSelected(); };
    host.uploadCommand = [&](const Command&, int, std::string_view) {
        CommandResult reply;
        reply.end = CommandResult::End::Exited;
        reply.code = 1;
        reply.err = "nexus-receive: the disk is full.";
        return reply;
    };
    auto one = std::make_shared<sync::SessionView>();
    one->id = 17;
    one->info = {"f1", "codex", "a", "", ""};
    auto two = std::make_shared<sync::SessionView>();
    two->id = 18;
    two->info = {"f2", "codex", "a", "", ""};
    link.state.phase = sync::LinkPhase::Connected;
    link.state.loopback = true;
    link.state.sessions = sync::Sessions({one, two});
    link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});
    link.state.sessions.setAIs({{"f1", {{"a", "Personal"}}}, {"f2", {{"a", "Personal"}}}});
    link.state.sessions.setNextAction(1);
    link.changed = true;
    host.pollLink();
    h.frame();
    h.commandDigit(2);
    host.pollAttachments();
    h.frame();
    CHECK(h.active().name == "f1");
    const auto f1 = h.active().id;
    CHECK(host.stageFile("notes.txt", "for f1"));
    loader.run(host, 0);
    h.type("to f1");
    h.enter(style::kCommand);
    CHECK(loader.jobs.size() == 1);
    // The person moves to f2's tab; the upload ends there, failed.
    h.commandDigit(3);
    h.frame();
    CHECK(h.active().name == "f2");
    loader.run(host, 0);
    host.finishUpload();
    h.frame();
    h.frame();
    CHECK(!anyTextHas(allTexts(h), "the disk is full"));
    CHECK(h.view.problem.empty());
    // Back on f1: its own failure, and its text held again there.
    h.commandDigit(2);
    h.frame();
    CHECK(h.active().id == f1 && h.active().held == "to f1");
    CHECK(anyTextHas(allTexts(h), "the disk is full"));
    // f1's error stays with f1 when f2 shows again, and is there when f1 does.
    h.commandDigit(3);
    h.frame();
    CHECK(!anyTextHas(allTexts(h), "the disk is full"));
    h.commandDigit(2);
    h.frame();
    CHECK(anyTextHas(allTexts(h), "the disk is full"));
}

// A send that never went takes its press's blip back (FrameHost::blipped_): its prompt never shows, so the next prompt
// that does (one the turn's end takes from the queue, say) blips as ever. Two ways a send never goes: its upload fails,
// or the model-limit choice it waited for is refused. Plant: drop the unblip in FrameHost::finishUpload's failure, or
// in sendAfterChoice's not-landed path; that case's next prompt shows silently.
void failedSendLeavesTheNextBlip() {
    for (const bool upload : {true, false}) {
        Harness h(aisNamed(2), true, true);
        test::FakeLink link;
        FrameHost host;
        HandLoader loader;
        host.model = &h.model;
        host.view = &h.view;
        host.ui = h.ui;
        host.connect(&link, "test");
        loader.attach(host);
        h.view.selected = [&] { host.personSelected(); };
        host.uploadCommand = [&](const Command&, int, std::string_view) {
            CommandResult reply;
            reply.end = CommandResult::End::Exited;
            reply.code = 1;
            reply.err = "nexus-receive: the disk is full.";
            return reply;
        };
        const auto& sounds = h.view.windowApp.surface;
        std::vector<std::string> played;
        h.view.playChirp = [&](const Chirp& cue) { played.push_back(&cue == &sounds.sendChirp ? "send" : "other"); };
        std::size_t persons = 0;
        // The server's state: f1's session at limit `request` (0: none), with `persons` prompts shown.
        const auto publish = [&](std::uint64_t request) {
            auto session = std::make_shared<sync::SessionView>();
            session->id = 19;
            session->info = {"f1", "claude", "first", "fable", ""};
            session->info.limitRequest = request;
            session->info.limitAccount = request ? "second" : "";
            session->info.limitModel = request ? "opus" : "";
            for (std::size_t i = 0; i < persons; ++i)
                session->entries.push_back(std::make_shared<const sync::SessionEntry>(
                    sync::SessionEntry{EntryKind::Person, "p" + std::to_string(i)}));
            link.state.phase = sync::LinkPhase::Connected;
            link.state.loopback = true;
            link.state.sessions = sync::Sessions({session});
            link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});
            link.state.sessions.setAIs({{"f1", {{"first"}, {"second"}}}, {"f2"}});
            link.state.sessions.setNextAction(link.sent.size() + 1);
            link.changed = true;
            host.pollLink();
            h.frame();
        };
        publish(0);
        h.commandDigit(2);
        host.pollAttachments();
        h.frame();
        CHECK(h.active().name == "f1");
        if (upload) {
            CHECK(host.stageFile("notes.txt", "for f1"));
            loader.run(host, 0);
            h.type("with a file");
            h.enter(style::kCommand);
            CHECK(loader.jobs.size() == 1);
            if (loader.jobs.size() != 1) continue;
            loader.run(host, 0);
            host.finishUpload();
            h.frame();
            CHECK(h.active().held.find("with a file") != std::string::npos);
        } else {
            publish(88);
            h.key(PrAppKey('O'), PrAppKeyCode_KeyO, style::kCommand | PrAppModifierFlag_Shift);
            h.type("not yet");
            h.enter(style::kCommand);
            publish(88);                    // the choice applied, refused: the session is still at its limit
            h.frame();
            CHECK(h.active().held.find("not yet") != std::string::npos);
            CHECK(h.view.problem.find("did not happen") != std::string::npos);
            publish(0);
        }
        // A prompt shows that this window's press did not send (the turn's end took it from the queue): it blips.
        played.clear();
        persons = 1;
        publish(0);
        std::printf("failed %s, then a prompt shows: played %zu\n", upload ? "upload" : "limit choice", played.size());
        CHECK((played == std::vector<std::string>{"send"}));
    }
}

// ---- Terminal tabs ----

// Command-T adds a terminal tab at the end, shows it below the strip at the window's full width, with no prompt and
// no transcript; its label is empty until its shell sets a title.
void commandTAddsAndShowsATerminal() {
    Harness h;
    h.type("draft");
    h.commandT();
    CHECK(h.model.tab_count() == 3);
    CHECK(h.model.active() == 2 && h.active().kind == TabKind::Terminal && h.active().id == 2);
    CHECK(h.terminals.running.count(2) == 1);
    CHECK(!h.terminals.shown.empty() && h.terminals.shown.back() == 2);
    CHECK(h.terminals.parent == h.window());    // the terminal's view fills the room the strip leaves in the window
    CHECK(h.view.prompt == kPrLayoutNodeNone && h.view.promptBox == kPrLayoutNodeNone);
    CHECK(h.view.transcript == kPrLayoutNodeNone);
    CHECK(h.model.tab(0).draft == "draft");
    h.frame();
    std::vector<std::string> l = h.labels();
    CHECK(l.size() == 3 && l[2].empty());
    // The fake terminal draws nothing below the strip and its divider.
    PrLayoutNode window = h.window();
    const auto divider = prLayoutNodeNextSibling(h.tree, prLayoutNodeFirstChild(h.tree, window));
    CHECK(divider != kPrLayoutNodeNone);
    // Past the divider only the help banner's one-pixel warm-up box may follow (helpBannerWarm, which makes the sheet's
    // banner texture before the sheet first opens); it draws nothing a person can see.
    auto below = prLayoutNodeNextSibling(h.tree, divider);
    if (below != kPrLayoutNodeNone && below == h.view.help.bannerNode) below = prLayoutNodeNextSibling(h.tree, below);
    CHECK(below == kPrLayoutNodeNone);
    h.terminals.titles[2] = "~/src";
    h.frame();
    l = h.labels();
    CHECK(l.size() == 3 && l[2] == "~/src");
    // Typing reaches no draft: keys on a terminal tab are the terminal's.
    h.type("ls");
    CHECK(h.model.tab(0).draft == "draft" && h.model.tab(1).draft.empty() && h.active().draft.empty());
    // Back on an AI, its prompt shows its draft again.
    h.commandDigit(1);
    CHECK(h.view.promptBox != kPrLayoutNodeNone);
    h.type("!");
    CHECK(h.model.tab(0).draft == "draft!");
}

// Command-W on an AI's tab does nothing at all, whatever terminals are open.
void commandWOnAAIDoesNothing() {
    Harness h;
    h.type("keep");
    h.commandW();
    CHECK(h.model.tab_count() == 2 && h.model.active() == 0 && h.active().draft == "keep");
    h.commandT();
    h.commandDigit(2);
    h.commandW();
    CHECK(h.ids() == "0 1 2" && h.model.active() == 1);
    CHECK(h.terminals.closed.empty() && h.terminals.running.count(2) == 1);
    CHECK(h.hides == 0 && h.stops == 0);
}

// Command-W on a terminal's tab ends its shell and removes it: the tab selected before it shows.
void commandWClosesTheTerminal() {
    Harness h;
    h.commandT();   // 2
    h.commandT();   // 3
    h.commandT();   // 4
    CHECK(h.ids() == "0 1 2 3 4" && h.model.active() == 4);
    h.commandDigit(4);  // id 3, between two terminals
    h.commandW();
    CHECK(h.ids() == "0 1 2 4" && h.model.active() == 2 && h.active().id == 2);   // immediately left
    CHECK((h.terminals.closed == std::vector<std::size_t>{3}));
    CHECK(h.terminals.shown.back() == 2);
    h.commandW();       // no terminal left of this one
    CHECK(h.ids() == "0 1 4" && h.model.active() == 2 && h.active().id == 4);
    h.commandW();
    CHECK(h.ids() == "0 1" && h.model.active() == 0);   // alex, shown before the first terminal; not emma beside it
    CHECK((h.terminals.closed == std::vector<std::size_t>{3, 2, 4}) && h.terminals.running.empty());
    h.commandW();       // an AI: nothing
    CHECK(h.ids() == "0 1" && h.model.active() == 0);
    h.commandT();
    CHECK(h.ids() == "0 1 5");  // a new terminal takes a new id
}

// Repeated Command-W walks left, then right, then returns to the AI visited before the consoles. Each press closes one
// tab; a held Command-W's repeats close nothing more (Glenn, 2026-12-04: "it really should be keyed only on PRESS").
void commandWDrainsTheConsoleGroup() {
    Harness h;
    for (int i = 0; i < 5; ++i) h.commandT();
    auto clickTab = [&](std::size_t index) {
        const auto at = h.centre(h.tabs()[index]);
        h.pointer(PrAppEventKind_PointerDown, at);
        h.pointer(PrAppEventKind_PointerUp, at);
        h.frame();
    };
    clickTab(1); // Emma
    clickTab(4); // middle console
    for (const auto id : {4u, 3u, 2u, 5u, 6u}) {
        CHECK(h.active().id == id);
        h.push(keyEvent(PrAppEventKind_KeyDown, 'W', PrAppKeyCode_KeyW, style::kCommand));
        h.frame();
        const std::string after = h.ids();
        for (int i = 0; i < 3; ++i) {
            auto repeat = keyEvent(PrAppEventKind_KeyDown, 'W', PrAppKeyCode_KeyW, style::kCommand);
            repeat.keyboard.repeat = true;
            h.push(repeat);
            h.frame();
            CHECK(h.ids() == after);
        }
        h.push(keyEvent(PrAppEventKind_KeyUp, 'W', PrAppKeyCode_KeyW, style::kCommand));
        h.frame();
    }
    h.commandW();
    CHECK(h.ids() == "0 1" && h.active().id == 1);
    CHECK((h.terminals.closed == std::vector<std::size_t>{4, 3, 2, 5, 6}));
}

// Undo close (Glenn, 2026-12-05: "Let's learn what we can from rex and incorporate its good ideas"): Command-W on a
// terminal's tab takes the tab away at once, as before, and keeps its shell running; Command-Shift-T brings it back in
// its place, shown and selected in the frame of the press, with the shell it had (rekeyed to the new tab's id, its
// title with it). Plants: end the shell on Command-W (closed holds 3), or reopen at the group's end (the tab at 4).
void commandShiftTReopensTheClosedTerminal() {
    Harness h;
    h.terminals.reopens = true;
    h.commandT();   // 2
    h.commandT();   // 3
    h.commandT();   // 4
    h.terminals.titles[3] = "make";
    h.commandDigit(4);  // id 3, between two terminals
    h.commandW();
    CHECK(h.ids() == "0 1 2 4" && h.active().id == 2);
    CHECK(h.terminals.closed.empty() && h.terminals.running.count(3) == 1);
    CHECK(h.view.closedTerminals.ids() == std::vector<std::size_t>{3});
    // Kept unseen: serviced each round as a hidden tab is, so that its shell runs on.
    const int before = h.terminals.updates[3];
    h.frame();
    CHECK(h.terminals.updates[3] > before);
    h.commandShiftT();
    CHECK(h.ids() == "0 1 2 5 4");                                // in its place, between the two
    CHECK(h.model.active() == 3 && h.active().kind == TabKind::Terminal && h.active().id == 5);
    CHECK((h.terminals.rekeys == std::vector<std::pair<std::size_t, std::size_t>>{{3, 5}}));
    CHECK(h.terminals.running.count(5) == 1 && h.terminals.running.count(3) == 0);
    CHECK(!h.terminals.shown.empty() && h.terminals.shown.back() == 5);    // in the frame of the press
    CHECK(h.terminals.closed.empty() && h.view.closedTerminals.empty());
    CHECK(h.terminals.title(5) == "make");
    // Nothing kept: Command-Shift-T does nothing.
    h.commandShiftT();
    CHECK(h.ids() == "0 1 2 5 4" && h.active().id == 5);
}

// Several closed come back newest first, each in its place; a terminal closed at the end comes back at the end.
void commandShiftTReopensNewestFirst() {
    Harness h;
    h.terminals.reopens = true;
    h.commandT();   // 2
    h.commandT();   // 3
    h.commandW();   // 3
    h.commandDigit(3);
    h.commandW();   // 2
    CHECK(h.ids() == "0 1" && h.terminals.closed.empty());
    h.commandShiftT();
    CHECK(h.ids() == "0 1 4" && h.active().id == 4);
    h.commandShiftT();
    CHECK(h.ids() == "0 1 4 5" && h.active().id == 5);
    CHECK((h.terminals.rekeys == std::vector<std::pair<std::size_t, std::size_t>>{{2, 4}, {3, 5}}));
}

// The shell is kept for the window answer's terminal_undo_close_seconds (600 as shipped) and no longer: then it ends
// as a close ended it before, and Command-Shift-T brings nothing back. Time is the frames' (Harness::time).
void aClosedTerminalEndsAfterItsGrace() {
    Harness h;
    h.terminals.reopens = true;
    CHECK(h.view.windowApp.surface.terminalUndoCloseSeconds == 600);
    h.commandT();   // 2
    h.commandW();
    CHECK(h.terminals.closed.empty());
    h.time += 590;
    h.frame();
    CHECK(h.terminals.closed.empty() && h.terminals.running.count(2) == 1);
    h.time += 10;
    h.frame();
    CHECK((h.terminals.closed == std::vector<std::size_t>{2}) && h.terminals.running.empty());
    h.commandShiftT();
    CHECK(h.ids() == "0 1" && h.terminals.rekeys.empty());
}

// A kept shell that ends on its own (exit in a build script) is closed and is not brought back; one that cannot be
// kept (still starting, failed, or a line in its place) ends on Command-W at once, as before.
void aKeptShellThatEndsIsNotReopened() {
    Harness h;
    h.terminals.reopens = true;
    h.commandT();   // 2
    h.commandW();
    h.terminals.finished.insert(2);
    h.frame();
    CHECK((h.terminals.closed == std::vector<std::size_t>{2}) && h.view.closedTerminals.empty());
    h.commandShiftT();
    CHECK(h.ids() == "0 1");
    h.commandT();   // 3
    h.terminals.problems[3] = "WSL2 is not installed.";
    h.frame();
    h.commandW();
    CHECK((h.terminals.closed == std::vector<std::size_t>{2, 3}) && h.view.closedTerminals.empty());
}

// terminal_undo_close_seconds 0 turns undo close off: Command-W ends the shell at once, as before.
void undoCloseOffEndsAtOnce() {
    Harness h;
    h.terminals.reopens = true;
    auto host = std::make_shared<policy::Host>("client");
    std::string why;
    CHECK(host->adoptLayer("./input-test.bundle.json", R"({"version":1,"settings":{"terminal_undo_close_seconds":0}})",
        why) != 0 && why.empty());
    h.view.application = host;
    h.frame();
    CHECK(h.view.windowApp.surface.terminalUndoCloseSeconds == 0);
    h.commandT();   // 2
    h.commandW();
    CHECK((h.terminals.closed == std::vector<std::size_t>{2}) && h.view.closedTerminals.empty());
}

// How many closed terminals are kept is the window answer's terminal_undo_close_kept (16 as shipped): past it, a close
// ends the oldest kept shell at once.
void theKeptCountIsTheAnswers() {
    Harness h;
    h.terminals.reopens = true;
    CHECK(h.view.windowApp.surface.terminalUndoCloseKept == 16);
    auto host = std::make_shared<policy::Host>("client");
    std::string why;
    CHECK(host->adoptLayer("./input-test.bundle.json", R"({"version":1,"settings":{"terminal_undo_close_kept":1}})",
        why) != 0 && why.empty());
    h.view.application = host;
    h.frame();
    CHECK(h.view.windowApp.surface.terminalUndoCloseKept == 1);
    h.commandT();   // 2
    h.commandT();   // 3
    h.commandW();   // 3 kept
    CHECK(h.terminals.closed.empty() && h.view.closedTerminals.size() == 1);
    h.commandW();   // 2 kept, 3 ends
    CHECK((h.terminals.closed == std::vector<std::size_t>{3}) && h.view.closedTerminals.size() == 1);
    h.commandShiftT();
    CHECK(h.ids() == "0 1 4" && (h.terminals.rekeys == std::vector<std::pair<std::size_t, std::size_t>>{{2, 4}}));
}

// A terminal that closes while another tab shows (its shell ended) leaves the selection where it is.
void anEndedTerminalElsewhereKeepsTheSelection() {
    Harness h = withSprint();
    h.commandT();               // id 3
    h.commandDigit(2);          // f1
    h.terminals.finished.insert(3);
    h.frame();
    CHECK(h.ids() == "2 0 1" && h.active().name == "f1");
}

// On a terminal's tab, Escape asks for no hide and Command-Escape does nothing; Command-digits, the text scale's keys,
// Command-T and Command-W still work.
void escapeOnATerminalHidesNothing() {
    Harness h;
    h.commandT();
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape, style::kCommand);
    h.key(PrAppKey_Enter, PrAppKeyCode_Enter);
    CHECK(h.hides == 0 && h.stops == 0);
    CHECK(h.model.active() == 2);
    h.larger();
    CHECK(h.look.textSteps == 1 && near(h.terminals.scale, style::textScale(1)));
    h.smaller();
    CHECK(h.look.textSteps == 0 && near(h.terminals.scale, 1));
    h.commandDigit(1);
    CHECK(h.model.active() == 0);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);    // an AI again: Escape hides
    CHECK(h.hides == 1);
}

// Terminals that do not show are serviced every round; the one that shows is declared instead.
void hiddenTerminalsAreServiced() {
    Harness h;
    h.commandT();   // 2
    h.commandT();   // 3, shows
    h.terminals.updates.clear();
    h.frame();
    CHECK(h.terminals.updates[2] > 0 && h.terminals.updates[3] == 0);
    h.commandDigit(1);
    h.terminals.updates.clear();
    h.frame();
    CHECK(h.terminals.updates[2] > 0 && h.terminals.updates[3] > 0);
}

// A terminal that opens from an AI's tab takes the focus, so that what is typed reaches its shell. With the centred
// account menu (the shipped profile), an AI's panels stand in one element that holds the prompt, and the terminal's
// view is the same node: the terminal found the focus within it while the focus stood on the gone prompt, asked for
// none, and the frame ended with no focus while the terminal counted itself focused, so the keys typed next went
// nowhere (a shell that never saw them).
void aTerminalTakesTheFocusFromTheAITabBefore() {
    Harness h;
    h.terminals.ui = h.ui;
    CHECK(h.view.windowApp.surface.items.has_value());  // the AI's panels, round the prompt
    CHECK(h.view.prompt != kPrLayoutNodeNone && prUiFocus(h.ui) == h.view.prompt);
    h.commandT();   // 2, shows
    CHECK(h.active().kind == TabKind::Terminal);
    CHECK(h.terminals.node != kPrLayoutNodeNone);
    if (h.terminals.focused && prUiFocus(h.ui) != h.terminals.node)
        std::fprintf(stderr, "  the terminal counts itself focused, and the focus is %llu, not its view %llu\n",
            static_cast<unsigned long long>(prUiFocus(h.ui)), static_cast<unsigned long long>(h.terminals.node));
    CHECK(!h.terminals.focused || prUiFocus(h.ui) == h.terminals.node);
    h.frame();
    CHECK(h.terminals.focused && prUiFocus(h.ui) == h.terminals.node);
    // Back to the AI and to the terminal again: the same.
    h.commandDigit(1);
    CHECK(h.active().kind == TabKind::AI && prUiFocus(h.ui) == h.view.prompt);
    h.commandDigit(3);
    CHECK(h.active().kind == TabKind::Terminal);
    CHECK(!h.terminals.focused || prUiFocus(h.ui) == h.terminals.node);
    h.frame();
    CHECK(h.terminals.focused && prUiFocus(h.ui) == h.terminals.node);
}

// A terminal whose shell ended closes by itself, shown or not.
void anEndedTerminalCloses() {
    Harness h;
    h.commandT();   // 2
    h.commandT();   // 3, shows
    h.terminals.finished.insert(2);
    h.frame();
    CHECK(h.ids() == "0 1 3" && h.model.active() == 2 && h.active().id == 3);
    h.terminals.finished.insert(3);
    h.frame();
    CHECK(h.ids() == "0 1" && h.model.active() == 0);   // alex, selected before the terminals
    CHECK((h.terminals.closed == std::vector<std::size_t>{2, 3}));
    CHECK(h.view.promptBox != kPrLayoutNodeNone);
}

// A terminal whose shell cannot run on this machine at all (on Windows, no WSL2: terminal_launch.h) shows its one line
// in place of a shell, declares no terminal, and stays: it does not close by itself, Escape still hides nothing there,
// and Command-W closes it.
void aTerminalWithNoShellShowsItsLine() {
    Harness h;
    h.commandT();   // 2
    const std::string line = "WSL2 is not installed: wsl.exe was not found. Install it with `wsl --install` in "
        "PowerShell and restart Windows, then open a new terminal tab";
    h.terminals.problems[2] = line;
    h.terminals.shown.clear();
    h.frame();
    h.frame();
    CHECK(h.hasText(prLayoutTreeRoot(h.tree), line));
    CHECK(h.terminals.shown.empty());
    CHECK(h.ids() == "0 1 2" && h.active().id == 2);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    CHECK(h.hides == 0);
    CHECK(h.ids() == "0 1 2");
    h.commandW();
    CHECK(h.ids() == "0 1" && h.model.active() == 0);
    CHECK(!h.hasText(prLayoutTreeRoot(h.tree), line));
}

// A shell that cannot start leaves no tab, and the tab that showed before shows again.
void aTerminalThatCannotStartLeavesNoTab() {
    Harness h;
    h.terminals.refuse = true;
    h.commandT();
    CHECK(h.ids() == "0 1" && h.model.active() == 0);
    h.terminals.refuse = false;
    h.commandT();
    CHECK(h.ids() == "0 1 3");
}

// Terminals stand after the AIs: a drag across the zones changes nothing; a drag among terminals reorders them;
// Command-digits follow positions.
// /restart restarts the tab's AI's driver: it reaches the window's seam that sends "/restart" to the server
// (view.restartAI, frame_host.cpp; Drivers::restartAI decides), never the window's own restart and never the AI as a
// prompt. /restart window reaches the window's restart seam (main.cpp, client_restart.h). Either leaves no draft
// behind, the other tabs keep theirs; anything else after /restart is one line naming both, the draft kept; and where
// the window cannot do either it says so.
void slashRestartRestartsTheWindowOnly() {
    Harness h;
    int restarts = 0, aiRestarts = 0;
    h.view.restartClient = [&] { ++restarts; };
    h.view.restartAI = [&] { ++aiRestarts; };
    h.model.set_draft(1, "emma's unsent words");
    h.type("/restart");
    h.enter();
    h.frame();
    CHECK(aiRestarts == 1 && restarts == 0 && h.active().draft.empty() && h.active().transcript.empty() &&
          h.active().queue.empty());
    CHECK(h.model.tab(1).draft == "emma's unsent words");
    h.type("  /restart  ");
    h.enter(style::kCommand);
    h.frame();
    CHECK(aiRestarts == 2 && restarts == 0 && h.active().draft.empty());
    h.type("/restart window");
    h.enter();
    h.frame();
    CHECK(restarts == 1 && aiRestarts == 2 && h.active().draft.empty() && h.active().transcript.empty());
    // Anything else after it is refused with a line that names both forms, and the draft stays.
    h.type("/restart now");
    h.enter();
    h.frame();
    CHECK(restarts == 1 && aiRestarts == 2 && h.active().draft == "/restart now" && h.active().transcript.empty());
    CHECK(h.view.problem.find("/restart window") != std::string::npos);
    h.model.set_draft(h.model.active(), {});
    // A window with no server says so for /restart, and one with no restart of its own (iOS, Windows) for /restart
    // window; neither sends anything.
    h.view.restartAI = nullptr;
    h.type("/restart");
    h.enter();
    h.frame();
    CHECK(h.active().transcript.empty() && h.view.problem.find("no nexus server") != std::string::npos);
    h.model.set_draft(h.model.active(), {});
    h.view.restartClient = nullptr;
    h.type("/restart window");
    h.enter();
    h.frame();
    CHECK(h.active().draft.empty() && h.active().transcript.empty());
    CHECK(h.view.problem.find("not supported here") != std::string::npos);
}

// /restart clears what the server holds (the person's stop's blank slate, then a fresh driver), never what the window
// holds: a bubble held in the tab (typed, Enter, not sent) stays held, and another tab's draft stays (AGENTS.md LOCKED
// rules 6 and 9: a held bubble goes only by the person's send or Command-Delete; drafts are the window's). Plant: clear
// the tab's held text in view.cpp's RestartAI branch.
void restartKeepsTheWindowsHeldBubbleAndDrafts() {
    Harness h;
    int aiRestarts = 0;
    h.view.restartAI = [&] { ++aiRestarts; };
    h.model.set_draft(1, "emma's unsent words");
    h.type("held for later");
    h.enter();
    CHECK(h.active().held == "held for later" && h.active().draft.empty());
    h.type("/restart");
    h.enter();
    h.frame();
    CHECK(aiRestarts == 1 && h.active().held == "held for later" && h.active().draft.empty() &&
          h.active().transcript.empty());
    CHECK(h.model.tab(1).draft == "emma's unsent words");
}

// Under the client rules of 1.0.69 and before, applied on the owner's machine (~/.nexus/client/policy.bundle.json),
// "/restart" is the window's restart: a draft of exactly "/restart" still reaches the AI's restart (view.cpp
// nativeCommand, ahead of the policy), never the window's and never the AI as a prompt. The bundle is the packaged one
// with that row put back. Plant: drop the nativeCommand guard from view.cpp promptKey.
void oldRulesRestartIsTheAIs() {
    std::string why;
    std::string bundle = policy::packagedBundle("client", why);
    CHECK(why.empty() && !bundle.empty());
    const std::string now = "\\\"op\\\": \\\"restart_ai\\\"";
    const auto at = bundle.find(now);
    CHECK(at != std::string::npos);
    if (at == std::string::npos) return;
    bundle.replace(at, now.size(), "\\\"op\\\": \\\"restart\\\"");
    const std::string path = "./old-restart-rules.bundle.json";
    {
        std::ofstream out(path, std::ios::binary);
        out << bundle;
    }
    auto host = std::make_shared<policy::Host>("client");
    CHECK(host->adopt(path, why) != 0 && why.empty());
    Harness h;
    h.view.application = host;
    int restarts = 0, aiRestarts = 0;
    h.view.restartClient = [&] { ++restarts; };
    h.view.restartAI = [&] { ++aiRestarts; };
    h.frame();
    h.type("/restart");
    h.enter();
    h.frame();
    CHECK(aiRestarts == 1 && restarts == 0 && h.active().draft.empty() && h.active().transcript.empty());
}

// The person's /stop, /stop all and /restart, typed exactly in an AI's tab, and Command-Escape, are never refused
// (AGENTS.md "Stopping"; Glenn, 2026-12-11): the window acts on them natively, ahead of the client policy (view.cpp
// nativeCommand, window_app.cpp lockStopKey), so rules that answer them with a notice, a send to the AI, nothing, or
// that fail (a bundle the server pushed, say) change nothing: each still stops, stops all, or sends the AI's restart,
// and never the window's restart. The rules are the packaged ones with a row planted first in prompt_key, and with
// Command-Escape bound to help. Plant: drop the nativeCommand guard from promptKey, or lockStopKey from the window app.
void stopAndRestartOutrunThePolicy() {
    std::string why;
    const std::string packaged = policy::packagedBundle("client", why);
    CHECK(why.empty() && !packaged.empty());
    const std::string at = R"(if event == \"prompt_key\":\n)";
    const std::string escape = R"((\"Command+Escape\", \"stop\"))";
    CHECK(packaged.find(at) != std::string::npos && packaged.find(escape) != std::string::npos);
    if (packaged.find(at) == std::string::npos || packaged.find(escape) == std::string::npos) return;
    const char* answers[] = {
        R"(return [{\"op\": \"notice\", \"text\": \"planted\"}])",
        R"(return [{\"op\": \"send\"}])",
        R"(return [])",
        R"(fail(\"planted\"))",
    };
    int variant = 0;
    for (const char* answer : answers) {
        std::string bundle = packaged;
        bundle.insert(bundle.find(at) + at.size(),
            std::string(R"(        if \" \".join(state[\"text\"].split()) in [\"/stop\", \"/stop all\", \"/restart\"]:\n)") +
            "            " + answer + R"(\n)");
        bundle.replace(bundle.find(escape), escape.size(), R"((\"Command+Escape\", \"help\"))");
        const std::string path = "./planted-stop-rules-" + std::to_string(variant++) + ".bundle.json";
        {
            std::ofstream out(path, std::ios::binary);
            out << bundle;
        }
        auto host = std::make_shared<policy::Host>("client");
        CHECK(host->adopt(path, why) != 0 && why.empty());
        Harness h;
        h.view.application = host;
        int stopAlls = 0, aiRestarts = 0, windowRestarts = 0;
        h.view.stopAll = [&] { ++stopAlls; };
        h.view.restartAI = [&] { ++aiRestarts; };
        h.view.restartClient = [&] { ++windowRestarts; };
        h.frame();
        h.type("/stop");
        h.enter();
        h.frame();
        CHECK(h.stops == 1 && stopAlls == 0 && h.active().draft.empty() && h.active().transcript.empty());
        h.type("  /stop   all ");
        h.enter();
        h.frame();
        CHECK(h.stops == 1 && stopAlls == 1 && h.active().draft.empty() && h.active().transcript.empty());
        h.type("/restart");
        h.enter();
        h.frame();
        CHECK(aiRestarts == 1 && windowRestarts == 0 && h.active().draft.empty() && h.active().transcript.empty());
        h.key(PrAppKey_Escape, PrAppKeyCode_Escape, style::kCommand);
        CHECK(h.stops == 2 && !h.view.help.open);
        std::remove(path.c_str());
    }
}

// /help opens the help sheet over the whole window: the slash commands and the keyboard, each in groups, one short row
// per command or key, made from the live command table and bindings. /restart is among the commands. (Its keys, scroll
// and frames: test_help_overlay.cpp.)
void helpIsASheet() {
    Harness h;
    h.type("/help");
    h.enter();
    h.frame();
    h.frame();
    CHECK(h.view.help.open && h.active().draft.empty());
    const auto& sheet = h.view.help.sheet;
    CHECK(sheet.sections.size() == 1 && sheet.sections[0].title.empty() &&   // no heading: the groups flow
          sheet.sections[0].groups.at(0).title == "Essentials");
    CHECK(sheet.ungrouped.empty());
    std::size_t rows = 0;
    for (const auto& section : sheet.sections)
        for (const auto& group : section.groups) {
            CHECK(!group.title.empty() && !group.rows.empty());
            for (const auto& row : group.rows) {
                ++rows;
                // One idea a row: a short plain line.
                CHECK(!row.text.empty() && row.text.size() <= 36 && row.text.find('\n') == std::string::npos);
            }
        }
    CHECK(rows >= 30);
    const std::string help = helpText(sheet);
    for (const char* word : {"/goal <text>", "/account <email>", "/loud", "Command+Escape", "Shift+Enter",
                             "Command+Backspace", "double-click", "Quote in prompt"})
        CHECK(help.find(word) != std::string::npos);
    // Click-drag is off the sheet (Glenn, 2026-12-02: "Remove click drag from help. that's obvious."; 2afa4f0a).
    CHECK(help.find("click-drag") == std::string::npos);
    CHECK(h.view.help.layer != kPrLayoutNodeNone);
    CHECK(h.hasText(h.view.help.layer, "Conversation") && h.hasText(h.view.help.layer, "Essentials"));
    CHECK(h.hasText(h.view.help.layer, "/loud"));
}

void dragsStayInTheirZone() {
    Harness h;
    h.commandT();   // 2
    h.commandT();   // 3
    h.commandT();   // 4
    h.frame();
    h.dragTab(3, 0);        // a terminal before an AI
    CHECK(h.ids() == "0 1 2 3 4");
    h.dragTab(3, 1);        // between the AIs' end and ... still an AI's place
    CHECK(h.ids() == "0 1 2 3 4");
    h.dragTab(0, 3);        // an AI among the terminals
    CHECK(h.ids() == "0 1 2 3 4");
    h.dragTab(1, 4);        // an AI to the end
    CHECK(h.ids() == "0 1 2 3 4");
    h.dragTab(4, 2);        // among the terminals
    CHECK(h.ids() == "0 1 4 2 3");
    h.dragTab(0, 1);        // among the AIs
    CHECK(h.ids() == "1 0 4 2 3");
    h.commandDigit(3);
    CHECK(h.active().id == 4);
    h.commandDigit(1);
    CHECK(h.active().id == 1);
    h.commandDigit(5);
    CHECK(h.active().id == 3);
}

// ---------------------------------------------------------------------------------------------------------------------
// The sprint tab, first, as the app runs.

// The sprint tab is first, titled "Dashboard" (tab_labels), shown at launch and Command-1; the AIs are Command-2 onward, and the
// terminals follow them. Its page shows, below the strip, and no prompt.
void sprintTabIsFirstAndCommandOne() {
    Harness h = withSprint();
    CHECK((h.labels() == std::vector<std::string>{"Dashboard", "F1", "F2"}));
    CHECK(h.active().kind == TabKind::Dashboard);
    CHECK(h.board.shows > 0 && h.view.prompt == kPrLayoutNodeNone && h.view.promptBox == kPrLayoutNodeNone);
    CHECK(h.board.extent.x == 1000 && h.board.extent.y > 600 && h.board.extent.y < 780);
    h.commandDigit(2);
    CHECK(h.active().name == "f1" && h.view.prompt != kPrLayoutNodeNone);
    int hidden = h.board.hiddens;
    h.frame();
    CHECK(h.board.hiddens > hidden);
    h.commandT();
    CHECK(h.model.tab(3).kind == TabKind::Terminal && h.active().kind == TabKind::Terminal);
    h.commandDigit(4);
    CHECK(h.active().kind == TabKind::Terminal);
    h.commandDigit(1);
    CHECK(h.active().kind == TabKind::Dashboard);
}

// The dashboard reload has no key by default (Glenn, 2026-12-02: "Remove the \"reload this dashboard' it's not really
// necessary."): Command-R on the dashboard does nothing, and /help has no such row. A person who binds it
// (reload_dashboard_keys, Glenn, 2026-11-30: "add this functionality for any dashboard with cmd-r") reloads the page
// once per press, on the dashboard only: on an AI's tab and a terminal's it is not bound: no reload, the AI's draft as
// it was, no tab change. /help lists it then.
void commandRReloadsOnlyTheDashboard() {
    Harness h = withSprint();
    CHECK(h.active().kind == TabKind::Dashboard && h.board.reloads == 0);
    h.key(PrAppKey('R'), PrAppKeyCode_KeyR, style::kCommand);
    h.frame();
    CHECK(h.board.reloads == 0);
    {
        HelpSheet sheet;
        std::string why;
        policy::Host shipped("client");
        CHECK(helpSheetOf(shipped, sheet, why) && helpText(sheet).find("Reload") == std::string::npos);
    }
    auto host = std::make_shared<policy::Host>("client");
    std::string why;
    CHECK(host->adoptLayer("./input-test.bundle.json", R"({"version":1,"settings":{"reload_dashboard_keys":["Command+R"]}})",
        why) != 0 && why.empty());
    h.view.application = host;
    h.frame();
    h.key(PrAppKey('R'), PrAppKeyCode_KeyR, style::kCommand);
    CHECK(h.board.reloads == 1 && h.active().kind == TabKind::Dashboard);
    h.key(PrAppKey('R'), PrAppKeyCode_KeyR, style::kCommand);
    CHECK(h.board.reloads == 2);
    h.commandDigit(2);
    CHECK(h.active().kind == TabKind::AI);
    h.type("draft");
    const auto active = h.model.active();
    h.key(PrAppKey('R'), PrAppKeyCode_KeyR, style::kCommand);
    h.frame();
    CHECK(h.board.reloads == 2 && h.model.active() == active && h.active().draft == "draft");
    h.commandT();
    CHECK(h.active().kind == TabKind::Terminal);
    h.key(PrAppKey('R'), PrAppKeyCode_KeyR, style::kCommand);
    CHECK(h.board.reloads == 2 && h.active().kind == TabKind::Terminal);
    h.commandDigit(1);
    h.key(PrAppKey('R'), PrAppKeyCode_KeyR, style::kCommand);
    CHECK(h.board.reloads == 3);
    // /help names the key.
    h.commandDigit(2);
    h.model.set_draft(h.model.active(), {});
    h.type("/help");
    h.enter();
    h.frame();
    h.frame();
    CHECK(helpText(h.view.help.sheet).find("Reload dashboard  (Command+R)") != std::string::npos);
}

// Choosing the sprint tab takes its page back to the board: Command-1 from another tab and on the sprint tab itself, and
// a click on its tab, selected already or not. Another tab's key, or a click on another tab, does not.
void choosingTheSprintTabGoesHome() {
    Harness h = withSprint();
    CHECK(h.board.homes == 0);
    h.commandDigit(1);
    CHECK(h.board.homes == 1);
    h.commandDigit(2);
    CHECK(h.board.homes == 1);
    h.commandDigit(1);
    CHECK(h.board.homes == 2 && h.active().kind == TabKind::Dashboard);
    PrVec2 at = h.centre(h.tabs()[0]);
    h.pointer(PrAppEventKind_PointerDown, at);
    h.pointer(PrAppEventKind_PointerUp, at);
    h.frame();
    CHECK(h.board.homes == 3 && h.active().kind == TabKind::Dashboard);
    at = h.centre(h.tabs()[1]);
    h.pointer(PrAppEventKind_PointerDown, at);
    h.pointer(PrAppEventKind_PointerUp, at);
    h.frame();
    CHECK(h.board.homes == 3 && h.active().name == "f1");
    at = h.centre(h.tabs()[0]);
    h.pointer(PrAppEventKind_PointerDown, at);
    h.pointer(PrAppEventKind_PointerUp, at);
    h.frame();
    CHECK(h.board.homes == 4 && h.active().kind == TabKind::Dashboard);
    // The selection shows on the key, whether or not the page has prepared its frame (Glenn, 2026-12-02: every visual
    // change driven by input happens on the input event); the preparation goes on behind it and ends once ready, and a
    // key to another tab meanwhile selects that one at once and ends it. Plant: return from view.cpp select while the
    // board is not prepared (the old wait); the dashboard is not selected and the first check below fails.
    h.commandDigit(2);
    h.board.ready = false;
    h.commandDigit(1);
    CHECK(h.active().kind == TabKind::Dashboard && h.view.pendingBoardId);
    h.frame();
    CHECK(h.active().kind == TabKind::Dashboard && h.view.pendingBoardId);
    h.commandDigit(3);
    CHECK(h.active().name == "f2" && !h.view.pendingBoardId);
    h.commandDigit(1);
    CHECK(h.active().kind == TabKind::Dashboard && h.view.pendingBoardId);
    h.board.ready = true;
    h.frame();
    CHECK(h.active().kind == TabKind::Dashboard && !h.view.pendingBoardId);
}

// Command-digit selects by strip position from the sprint tab and from an AI's, at launch and after coming back to
// the sprint tab from an AI (whose prompt had the focus); a digit past the last tab changes nothing.
void commandDigitsWorkFromTheSprintTab() {
    Harness h = withSprint(3);
    CHECK((h.labels() == std::vector<std::string>{"Dashboard", "F1", "F2", "F3"}));
    const auto positions = [&] {
        std::vector<float> left;
        const auto names = h.labels();
        const auto tabs = h.tabs();
        const auto gap = [&](std::size_t i) { return h.bounds(tabs[i]).left - h.bounds(tabs[i-1]).right; };
        CHECK(near(gap(1), gap(2)) && near(gap(2), gap(3)));
        for (std::size_t i = 0; i < names.size(); ++i)
            left.push_back(h.bounds(h.findText(h.tabs()[i], names[i])).left);
        return left;
    };
    const auto original = positions();
    h.commandDigit(3);
    CHECK(positions() == original);
    CHECK(h.active().name == "f2");
    h.commandDigit(2);
    CHECK(h.active().name == "f1");
    h.commandDigit(1);
    CHECK(h.active().kind == TabKind::Dashboard);
    h.commandDigit(2);
    CHECK(h.active().name == "f1");
    h.commandDigit(1);
    CHECK(h.active().kind == TabKind::Dashboard);
    h.commandDigit(3);
    CHECK(h.active().name == "f2");
    h.commandDigit(9);
    CHECK(h.active().name == "f2");
    h.commandDigit(1);
    h.commandDigit(9);
    CHECK(h.active().kind == TabKind::Dashboard);
    h.commandDigit(4);
    CHECK(h.active().name == "f3");
}

// With Caps Lock on, Command-1 still selects the first tab, the sprint tab, and Command-2 the first AI: Prax's key
// bindings leave Caps Lock out of the modifiers they compare (ui.cpp 820-824), so nexus filters nothing.
void commandOneWithCapsLockSelectsTheSprintTab() {
    Harness h = withSprint();
    h.commandDigit(2, PrAppModifierFlag_CapsLock);
    CHECK(h.active().name == "f1");
    h.commandDigit(1, PrAppModifierFlag_CapsLock);
    CHECK(h.model.active() == 0 && h.active().kind == TabKind::Dashboard);
}

// Exactly the active tab is drawn selected, in whichever strip it stands: the other strip shows none selected.
void onlyTheActiveTabShowsSelected() {
    Harness h = withSprint();
    // The colours as the tree holds them, in 16-bit floats.
    const PrColor chosen = prColorFromColor16(prColor16FromColor(h.kit->looks[PrKitLookId_TabChosen].text));
    const PrColor plain = prColorFromColor16(prColor16FromColor(h.kit->looks[PrKitLookId_Tab].text));
    auto same = [](PrColor a, PrColor b) { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; };
    CHECK(!same(chosen, plain));
    auto inks = [&] {
        std::string out;
        for (PrLayoutNode t : h.tabs()) {
            PrLayoutStyle record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, t));
            PrColor ink = prColorFromColor16(prLayoutColorStyleRecord(h.tree, record.groups[PrLayoutGroup_Color]).color);
            out += same(ink, chosen) ? "x" : same(ink, plain) ? "-" : "?";
        }
        return out;
    };
    h.frame();
    CHECK(inks() == "x--");
    h.commandDigit(2);
    h.frame();
    CHECK(inks() == "-x-");
    CHECK(h.view.keyboardTabSelection);
    for (const auto node : {h.tabs().front(), h.tabs().back()}) {
        auto style = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
        auto decoration = prLayoutDecorationStyleRecord(h.tree, style.groups[PrLayoutGroup_Decoration]);
        CHECK(prColorFromColor16(decoration.background).a == 0);
    }
    h.commandDigit(3);
    h.frame();
    CHECK(inks() == "--x");
    h.commandDigit(1);
    h.frame();
    CHECK(inks() == "x--");
}

// Typing, Enter and Command-Enter on the sprint tab change no draft and send nothing.
void sprintTabTakesNoText() {
    Harness h = withSprint();
    h.type("hello");
    h.enter();
    h.enter(style::kCommand);
    for (std::size_t i = 0; i < h.model.tab_count(); ++i) {
        CHECK(h.model.tab(i).draft.empty() && h.model.tab(i).transcript.empty() && h.model.tab(i).queue.empty());
    }
    CHECK(h.view.prompt == kPrLayoutNodeNone);
}

// The sprint tab is never carried, nothing lands before it, and the AIs still reorder behind it.
void sprintTabNeverMoves() {
    Harness h = withSprint(3);
    h.dragTab(0, 2);
    CHECK(h.ids() == "3 0 1 2" && h.saves == 0);
    h.dragTab(2, 0);
    CHECK(h.model.tab(0).kind == TabKind::Dashboard && h.saves == 0);
    h.dragTab(1, 3);
    CHECK(h.ids() == "3 1 2 0" && h.saves == 1);
    CHECK((h.labels() == std::vector<std::string>{"Dashboard", "F2", "F3", "F1"}));
}

// The owner's report: alex dragged to the end of the AIs, the overlay hidden on the sprint tab and shown again
// comes up focused on alex. A press focuses the tab it lands on (ui.cpp PointerDown), the sprint tab has no prompt to
// take the focus back, and Escape makes the focus visible (ui.cpp routeKey): the ring stood on alex, and Enter or Space
// reaching the tree selected alex. Hiding and showing keep the selected tab, and the keyboard focus is on it.
void hideAndShowKeepTheSelectedTab() {
    Harness h(std::vector<AIInfo>{{"alex", "m"}, {"emma", "m"}, {"f3", "m"}}, true, true);
    std::vector<PrLayoutNode> t = h.tabs();
    PrVec2 start = h.centre(t[1]);
    PrVec2 end{h.bounds(t.back()).right + 80, start.y};      // past the last tab: alex to the end
    h.pointer(PrAppEventKind_PointerDown, start);
    h.pointer(PrAppEventKind_PointerMove, PrVec2{start.x + 10, start.y});
    h.pointer(PrAppEventKind_PointerMove, end);
    h.pointer(PrAppEventKind_PointerUp, end);
    CHECK((h.labels() == std::vector<std::string>{"Dashboard", "Emma", "F3", "Alex"}));
    CHECK(h.active().kind == TabKind::Dashboard);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);             // hide
    CHECK(h.hides == 1);
    h.frame();                                               // shown again
    h.frame();
    CHECK(h.active().kind == TabKind::Dashboard);
    CHECK(prUiFocus(h.ui) != h.tabs()[3]);                   // no ring on alex
    CHECK(prUiFocus(h.ui) == h.tabs()[0]);                   // the focus is on the sprint tab
    h.key(PrAppKey(' '), PrAppKeyCode_Space, 0, " ");
    h.enter();
    CHECK(h.active().kind == TabKind::Dashboard);
    // On an AI's tab the same: the AI stays selected, and the prompt has the focus.
    h.commandDigit(2);
    CHECK(h.active().name == "emma");
    h.dragTab(1, 3);                                         // emma to the end, past alex
    CHECK((h.labels() == std::vector<std::string>{"Dashboard", "F3", "Alex", "Emma"}));
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    h.frame();
    CHECK(h.active().name == "emma" && prUiFocus(h.ui) == h.view.prompt);
}

// Plain Left and Right on the focused tab step as Command-Left/Right do, round the row's ends and across its strips
// (Glenn, 2026-12-09: "can you please make it so that the tab menu left/right wraps around selection", "in all
// cases"). The sprint tab has no prompt, so a press leaves the focus on it (keepFocusOnTheActiveTab), and it is alone in
// its strip, where the kit stops both ways: Left there selects the last tab, F3, and Right the first AI, alex, each with
// the tab cue once, on the press, and the window then stands still. Plants: leave the kit's stop at a strip's ends (the
// sprint tab keeps the selection); step on the key's lift.
void plainArrowsOnTheFocusedTabWrap() {
    for (const bool right : {false, true}) {
        Harness h(std::vector<AIInfo>{{"alex", "m"}, {"emma", "m"}, {"f3", "m"}}, true, true);
        int tabCues = 0;
        h.view.playChirp = [&](const Chirp& cue) { tabCues += &cue == &h.view.windowApp.surface.tabChirp; };
        CHECK(h.active().kind == TabKind::Dashboard);
        const PrVec2 at = h.centre(h.tabs()[0]);
        h.pointer(PrAppEventKind_PointerDown, at);
        h.pointer(PrAppEventKind_PointerUp, at);
        CHECK(h.active().kind == TabKind::Dashboard && prUiFocus(h.ui) == h.tabs()[0]);
        const auto key = right ? PrAppKey_Right : PrAppKey_Left;
        const auto code = right ? PrAppKeyCode_ArrowRight : PrAppKeyCode_ArrowLeft;
        h.push(keyEvent(PrAppEventKind_KeyDown, key, code, 0));
        h.frame();
        const std::size_t want = right ? 1 : h.model.tab_count() - 1;
        if (h.model.active() != want)
            std::fprintf(stderr, "%s on the focused sprint tab: tab %zu, not %zu\n", right ? "Right" : "Left",
                         h.model.active(), want);
        CHECK(h.model.active() == want && tabCues == 1);
        h.push(keyEvent(PrAppEventKind_KeyUp, key, code, 0));
        for (int i = 0; i < 60; ++i) h.frame();
        CHECK(h.model.active() == want && tabCues == 1);
    }
}

// A launch with a saved order that puts alex last shows the sprint tab, with no focus on alex.
void launchWithAlexLastShowsTheSprintTab() {
    std::vector<AIInfo> loaded{{"alex", "m"}, {"emma", "m"}, {"rowan", "m"}};
    Harness h(applyTabOrder(loaded, {"rowan", "emma", "alex"}), true, true);
    CHECK((h.labels() == std::vector<std::string>{"Dashboard", "Rowan", "Emma", "Alex"}));
    CHECK(h.active().kind == TabKind::Dashboard);
    h.key(PrAppKey(' '), PrAppKeyCode_Space, 0, " ");
    CHECK(h.active().kind == TabKind::Dashboard && prUiFocus(h.ui) != h.tabs()[3]);
}

// Each change of the selected tab, and only a change, asks for the selection to be saved: a drag keeps the selected tab
// and saves only the order.
void selectionChangesAreSaved() {
    Harness h = withSprint(3);
    int selections = 0;
    h.view.selected = [&selections] { ++selections; };
    h.frame();
    const int first = selections;               // the first round saves what it shows
    CHECK(first <= 1);
    h.commandDigit(3);
    CHECK(selections == first + 1);
    h.frame();
    h.dragTab(1, 3);                            // a move keeps f2 selected
    CHECK(h.active().name == "f2" && selections == first + 1 && h.saves == 1);
    h.commandDigit(1);
    CHECK(selections == first + 2);
}

// Command-W leaves the sprint tab; Escape hides the overlay there; Command-Escape stops nothing.
void sprintTabKeysCloseNothing() {
    Harness h = withSprint();
    h.commandW();
    CHECK(h.model.tab_count() == 3 && h.active().kind == TabKind::Dashboard);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
    CHECK(h.hides == 1);
    h.key(PrAppKey_Escape, PrAppKeyCode_Escape, style::kCommand);
    CHECK(h.stops == 0);
}

// With no page to show, the tab says why: never a blank tab.
void sprintTabSaysWhyThereIsNoPage() {
    Harness h = withSprint();
    h.board.page = false;
    h.frame();
    h.frame();
    CHECK(h.hasText(prLayoutTreeRoot(h.tree), h.board.problem));
    // A load that failed is one short line, never the detail (Glenn, 2026-11-29: "that's a nasty error message there
    // (long and farty)").
    h.board.failedLoad = true;
    h.frame();
    h.frame();
    CHECK(h.hasText(prLayoutTreeRoot(h.tree), "Dashboard unavailable") && !h.hasText(prLayoutTreeRoot(h.tree), h.board.problem));
    h.board.failedLoad = false;
    h.view.board = nullptr;
    h.frame();
    h.frame();
    CHECK(h.hasText(prLayoutTreeRoot(h.tree), "this build has no dashboard"));
}

void connectingUsesWhiteCursorPulse() {
    Harness h = withSprint();
    h.board.page = false;
    h.view.connecting = true;
    h.view.status = "Connecting to test-host";
    h.display.headroom = h.display.potentialHeadroom = 4;
    auto colorAt = [&](double time) {
        h.time = time;
        h.frame(); h.frame();
        const auto leaf = h.findText(h.window(), "Connecting to nexus");
        CHECK(leaf && !h.hasText(h.window(), h.board.problem) && !h.hasText(h.window(), h.view.status));
        if (!leaf) return PrColor{};
        const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, prLayoutNodeParent(h.tree, leaf)));
        const auto font = prLayoutFontStyleRecord(h.tree, record.groups[PrLayoutGroup_Font]);
        CHECK(prTextFontStyle(font.font).size >= 2 * h.look.ui.body_size);
        return prColorFromColor16(prLayoutColorStyleRecord(h.tree, record.groups[PrLayoutGroup_Color]).color);
    };
    const auto low = colorAt(0);
    const auto high = colorAt(.55);
    CHECK(low.r < 1 && high.r > 1 && high.r == high.g && high.g == high.b);
    CHECK(h.view.energyAnimating);
    h.preferences.reducedMotion = true;
    const auto steady = colorAt(0);
    CHECK(!h.view.energyAnimating && steady.r == colorAt(.55).r);
    h.view.connecting = false;
    h.frame(); h.frame();
    CHECK(h.hasText(h.window(), h.board.problem) && !h.hasText(h.window(), "Connecting to nexus"));
}

// The text scale's keys zoom the page.
void textKeysZoomTheBoard() {
    Harness h = withSprint();
    h.larger();
    CHECK(h.board.scale > 1);
    h.smaller();
    h.smaller();
    CHECK(h.board.scale < 1);
}

// Directory diagnostics never become a footer on the dashboard.
void dashboardKeepsRosterDiagnosticsOffscreen() {
    Harness h(std::vector<AIInfo>{}, false, true);
    h.view.notice = "No AIs to show.\nnova-config failed";
    h.frame();
    h.frame();
    CHECK(h.model.tab_count() == 1 && h.board.shows > 0);
    CHECK(!h.hasText(prLayoutTreeRoot(h.tree), h.view.notice));
}

// The dashboard waits on the server: while it has no page, the link's line shows under the board's, so a link that
// failed (here, a server whose host key changed) says why on the tab that shows, rather than waiting in silence.
void aFailedLinkShowsOnTheDashboard() {
    Harness h(std::vector<AIInfo>{}, false, true);
    h.board.page = false;
    h.board.problem = "waiting for nexus-server to say which dashboards it offers";
    h.view.status = "glenn@studio: ssh to glenn@studio: the server's ecdsa-sha2-nistp256 host key is not the one kept";
    h.frame();
    h.frame();
    const PrLayoutNode root = prLayoutTreeRoot(h.tree);
    CHECK(h.board.shows > 0 && h.hasText(root, h.board.problem) && h.hasText(root, h.view.status));
    const std::string failed = h.view.status;
    h.view.status.clear();
    h.frame();
    CHECK(h.hasText(root, h.board.problem) && !h.hasText(root, failed));
}

// A tablet (View::idiom "pad", any OS): the prompt box, the transcript's column and the header's first tab share one
// left edge, ui_style.tablet_edge (20 pt) from the window's side, and the box and the column one right edge as far from
// the other side, at any width (owner, 2026-12-03: "check the padding on left/right below"; "it seems excessive on the
// ipad. wasting a lot of space on a smaller screen"). A desktop keeps the policy's width. Plant: the old 0.9 share of
// the policy's width (81 pt a side at 1376 points), or the first tab at the strip's own leading.
void tabletSharesOneEdge() {
    const auto near = [](float a, float b) { return std::fabs(a - b) <= 1.f; };
    for (const PrVec2 extent : {PrVec2{1376, 1032}, PrVec2{1032, 1376}, PrVec2{744, 1133}}) {
        Harness h(aisNamed(3), true);
        h.extent = h.view.extent = extent;
        h.view.idiom = "pad";
        h.frame(); h.frame(); h.frame();
        const float edge = h.look.ui.tablet_edge;
        CHECK(edge == 20);
        const PrRect box = h.bounds(h.view.promptBox);
        const PrRect column = h.bounds(h.view.items[h.active().id].column);
        const PrRect tab = h.bounds(h.view.tabNodes.front());
        CHECK(near(box.left, edge) && near(box.right, extent.x - edge));
        CHECK(near(column.left, edge) && near(column.right, extent.x - edge));
        CHECK(near(tab.left, edge));
        if (!near(box.left, edge) || !near(box.right, extent.x - edge) || !near(column.left, edge) ||
            !near(column.right, extent.x - edge) || !near(tab.left, edge))
            std::fprintf(stderr, "tablet %gx%g: prompt %g..%g, column %g..%g, first tab at %g\n", extent.x, extent.y,
                box.left, box.right, column.left, column.right, tab.left);
    }
    // A desktop at the same width keeps the policy's prompt width, centred.
    Harness h(aisNamed(3), true);
    h.extent = h.view.extent = {1376, 1032};
    h.frame(); h.frame(); h.frame();
    const PrRect box = h.bounds(h.view.promptBox);
    CHECK(near(box.right - box.left, 1376 * h.view.windowApp.surface.prompt.width / 100));
}

// An AI reply's paragraphs and its bullets wrap at transcript_style.reply_measure (default 160 characters, so that on
// a desktop two thirds binds first: desktopRepliesWrapAtTwoThirds), the same width. Set to 75 here, where it binds. A paragraph that still runs near the column, or a bullet that still wraps at reply_width, fails.
void replyParagraphsAndBulletsShareTheMeasure() {
    CHECK(TranscriptStyle{}.replyMeasure == 160.f);
    TranscriptStyle style;
    std::string why;
    CHECK(readTranscriptStyleJson("{}", style, why) && style.replyMeasure == 160.f);
    CHECK(readTranscriptStyleJson(R"({"reply_measure":40})", style, why) && style.replyMeasure == 40.f);
    why.clear();
    CHECK(!readTranscriptStyleJson(R"({"reply_measure":0})", style, why));
    why.clear();
    CHECK(!readTranscriptStyleJson(R"({"reply_measure":401})", style, why));
    why.clear();
    CHECK(!readTranscriptStyleJson(R"({"reply_line":75})", style, why));

    std::string paragraph, bullet;
    for (int i = 0; i < 40; ++i) {
        paragraph += "nana ";
        bullet += "item ";
    }
    const std::string source = paragraph + "\n\n- " + bullet;
    auto lineWidth = [](Harness& h, const char* prefix) {
        const auto leaf = h.findTextStarting(h.window(), prefix);
        const auto raw = leaf ? prLayoutNodeText(h.tree, leaf) : PrStringView{};
        PrLayoutRect lines[8]{};
        const auto n = leaf ? prLayoutNodeTextRangeBoxes(h.tree, leaf, 0, static_cast<uint32_t>(raw.size),
                                                         PrLayoutCoordinates_Viewport, lines, 8)
                            : 0u;
        if (!leaf || n < 2) {
            std::fprintf(stderr, "reply measure: no wrap for %s (lines %u)\n", prefix, n);
            return -1.f;
        }
        return prLayoutUnitToPx(lines[0].right) - prLayoutUnitToPx(lines[0].left);
    };

    Harness h;
    h.extent = h.view.extent = {2400, 1600};
    h.view.windowApp.transcriptStyle.replyMeasure = 75.f;
    h.model.append(0, {EntryKind::AI, source});
    h.frame();
    h.frame();
    const float para = lineWidth(h, "nana");
    const float bull = lineWidth(h, "item");
    const PrRect columnBox = h.bounds(h.view.items[h.active().id].column);
    const float column = columnBox.right - columnBox.left;
    const float k = h.look.ui.scale(h.look.textSteps);
    const float measure = replyMeasurePx(h.look.transcriptStyle.replyMeasure, h.look.ui.body_size, k);
    const float oldBullet = column * (100.f / 1.5f) / 100.f;
    const float word = h.look.ui.body_size * k * 3.f;
    std::fprintf(stderr, "reply measure default: para %g bullet %g measure %g column %g oldBullet %g word %g\n",
        para, bull, measure, column, oldBullet, word);
    CHECK(para > 0 && bull > 0);
    CHECK(std::fabs(para - bull) <= word);
    CHECK(std::fabs(para - measure) <= word && std::fabs(bull - measure) <= word);
    CHECK(std::fabs(para - column) > 200.f);
    CHECK(std::fabs(bull - oldBullet) > 200.f && std::fabs(para - oldBullet) > 200.f);

    h.view.windowApp.transcriptStyle.replyMeasure = 40.f;
    h.frame();
    h.frame();
    const float para40 = lineWidth(h, "nana");
    const float bull40 = lineWidth(h, "item");
    const float measure40 = replyMeasurePx(40.f, h.look.ui.body_size, h.look.ui.scale(h.look.textSteps));
    std::fprintf(stderr, "reply measure 40: para %g bullet %g measure %g\n", para40, bull40, measure40);
    CHECK(std::fabs(para40 - bull40) <= word);
    CHECK(std::fabs(para40 - measure40) <= word && std::fabs(bull40 - measure40) <= word);
    CHECK(para40 < para - 200.f && bull40 < bull - 200.f);
}

// The measure (75 characters here, where it binds) is the prose's alone. A fenced code block in the same reply keeps the reply's whole width (reply_width),
// as it had before the measure, and wraps there; a reply that is one plain paragraph (no Markdown, drawn as one label)
// takes the measure as a Markdown paragraph does. Red when the measure narrows the code or misses the plain reply.
void replyMeasureLeavesCodeWholeAndTakesPlainReplies() {
    std::string prose, code, plain;
    for (int i = 0; i < 40; ++i) {
        prose += "nana ";
        code += "code_" + std::to_string(i) + " = 1; ";
        plain += "plain ";
    }
    const auto firstLine = [](Harness& h, const char* prefix) {
        const auto leaf = h.findTextStarting(h.window(), prefix);
        const auto raw = leaf ? prLayoutNodeText(h.tree, leaf) : PrStringView{};
        PrLayoutRect lines[16]{};
        const auto n = leaf ? prLayoutNodeTextRangeBoxes(h.tree, leaf, 0, static_cast<uint32_t>(raw.size),
                                                         PrLayoutCoordinates_Viewport, lines, 16)
                            : 0u;
        if (!leaf || n < 2) {
            std::fprintf(stderr, "reply measure: no wrap for %s (lines %u)\n", prefix, n);
            return -1.f;
        }
        return prLayoutUnitToPx(lines[0].right) - prLayoutUnitToPx(lines[0].left);
    };
    Harness h;
    h.extent = h.view.extent = {2400, 1600};
    h.view.windowApp.transcriptStyle.replyMeasure = 75.f;
    h.model.append(0, {EntryKind::AI, prose + "\n\n```\n" + code + "\n```"});
    h.frame();
    h.frame();
    const float k = h.look.ui.scale(h.look.textSteps);
    const float measure = replyMeasurePx(h.look.transcriptStyle.replyMeasure, h.look.ui.body_size, k);
    const float word = h.look.ui.body_size * k * 3.f;
    const auto entries = h.entries();
    CHECK(entries.size() == 1);
    if (entries.size() != 1) return;
    const auto reply = h.bounds(prLayoutNodeFirstChild(h.tree, entries[0]));
    const float replyWidth = reply.right - reply.left;
    const float para = firstLine(h, "nana");
    const float codeLine = firstLine(h, "code_0");
    std::fprintf(stderr, "reply measure code: para %g code %g measure %g reply %g\n", para, codeLine, measure, replyWidth);
    CHECK(para > 0 && std::fabs(para - measure) <= word);
    // The code's first line runs to the reply's own width, well past the measure.
    CHECK(codeLine > measure + 200.f);
    CHECK(codeLine <= replyWidth + 1.f && codeLine > replyWidth - word * 2);

    Harness one;
    one.extent = one.view.extent = {2400, 1600};
    one.view.windowApp.transcriptStyle.replyMeasure = 75.f;
    plain.pop_back();   // no trailing space: the source is the one plain paragraph, drawn as one label
    one.model.append(0, {EntryKind::AI, plain});
    one.frame();
    one.frame();
    const float plainLine = firstLine(one, "plain");
    std::fprintf(stderr, "reply measure plain: line %g measure %g\n", plainLine, measure);
    CHECK(plainLine > 0 && std::fabs(plainLine - measure) <= word);
}

// The orphan rule in the window: a closed AI reply paragraph at the measure never ends on one short word alone. Words
// run on "word word ... end." for every count from 8 to 40, more than two lines' worth, so some counts leave "end." alone
// in the greedy wrap; there the break puts "word end." on the last line, as a leaf of its own. Both paths are covered:
// a reply that is one plain label and a Markdown paragraph. The open (streaming) entry keeps the greedy wrap, so no word
// moves down and back up as the text grows. Each break is found once: further rounds make no text layout. Red when an
// orphan is left, when the growing text breaks, or when a round shapes again.
void replyOrphansInTheWindow() {
    const auto lastTwoOnOneLine = [](Harness& h, PrLayoutNode under) {
        PrLayoutNode leaf = h.findText(under, "word end.");
        if (!leaf) {
            // No break: the paragraph is one leaf, ending in "word end.".
            leaf = h.findTextStarting(under, "word");
        }
        if (!leaf) return false;
        const auto raw = prLayoutNodeText(h.tree, leaf);
        if (raw.size < 9) return false;
        PrLayoutRect boxes[8]{};
        const auto n = prLayoutNodeTextRangeBoxes(h.tree, leaf, uint32_t(raw.size - 9), uint32_t(raw.size),
            PrLayoutCoordinates_Viewport, boxes, 8);
        if (n == 0) return false;
        for (uint32_t i = 1; i < n && i < 8; ++i)
            if (std::abs(prLayoutUnitToPx(boxes[i].top) - prLayoutUnitToPx(boxes[0].top)) > 0.5f) return false;
        return true;
    };
    int broken = 0, brokenMarkdown = 0;
    std::vector<int> orphaned;
    for (int words = 8; words <= 40; ++words) {
        std::string paragraph;
        for (int i = 0; i < words; ++i) paragraph += "word ";
        paragraph += "end.";
        for (const bool markdown : {false, true}) {
            Harness h;
            h.extent = h.view.extent = {2400, 1600};
            h.model.append(0, {EntryKind::AI, markdown ? paragraph + "\n\nA *second* paragraph." : paragraph});
            h.frame();
            h.frame();
            const auto entries = h.entries();
            CHECK(entries.size() == 1);
            if (entries.size() != 1) continue;
            const bool split = h.findText(entries[0], "word end.") != kPrLayoutNodeNone;
            if (split) (markdown ? brokenMarkdown : broken) += 1;
            if (!lastTwoOnOneLine(h, entries[0])) {
                std::fprintf(stderr, "reply orphan: %d words (%s) end on one word alone\n", words, markdown ? "markdown" : "plain");
                CHECK(false);
            }
            const auto layouts = h.view.typesetLayouts;
            for (int i = 0; i < 3; ++i) h.frame();
            CHECK(h.view.typesetLayouts == layouts);
            if (split && !markdown) orphaned.push_back(words);
        }
    }
    std::fprintf(stderr, "reply orphan: %d plain and %d Markdown paragraphs took the break\n", broken, brokenMarkdown);
    CHECK(broken > 0 && brokenMarkdown > 0);
    // The same words still streaming: greedy, no break, so nothing moves as the next word arrives.
    for (const int words : orphaned) {
        std::string live;
        for (int i = 0; i < words; ++i) live += "word ";
        live += "end.";
        Harness h;
        h.extent = h.view.extent = {2400, 1600};
        h.view.growing = [&](std::size_t id) -> const std::string* { return id == h.model.tab(0).id ? &live : nullptr; };
        h.model.append(0, {EntryKind::Person, "go"});
        h.frame();
        h.frame();
        CHECK(h.findText(h.window(), "word end.") == kPrLayoutNodeNone);
        CHECK(h.findTextStarting(h.window(), "word word") != kPrLayoutNodeNone);
    }
}

// On a desktop an AI reply's prose wraps at two thirds of the conversation's width (transcript_style.reply_width), at
// every common window width up to a 6K display's full screen: the measure (transcript_style.reply_measure) never binds
// first and holds a reply to under half the window (Glenn, 2026-12-02: "It seems you have set the AI to have a 50% width
// limit on text, but it's supposed to be 2/3rds"). On an iPad and an iPhone (View::fullWidthMessages) it takes the
// column's whole width.
void desktopRepliesWrapAtTwoThirds() {
    struct Case { bool mobile; float viewport; };
    // Desktop windows from the shipped default to a 6K display's full screen; an iPhone, and an iPad's widths.
    for (const auto [mobile, viewport] : {Case{false, 1000.f}, Case{false, 1600.f}, Case{false, 2560.f}, Case{false, 3008.f},
             Case{true, 402.f}, Case{true, 1024.f}, Case{true, 1366.f}}) {
        Harness h;
        h.extent = h.view.extent = {viewport, 1400};
        h.conversationOn(mobile ? (viewport < 600 ? "phone" : "pad") : "desktop");
        std::string reply;
        for (int i = 0; i < 12; ++i) reply += "The nightly went red in the link walk when the window reconnected early. ";
        h.model.append(0, {EntryKind::AI, reply});
        h.frame();
        h.frame();
        const auto entries = h.entries();
        CHECK(!entries.empty());
        if (entries.empty()) continue;
        float left = 1e9f, right = -1e9f;
        std::vector<PrLayoutNode> stack{entries.back()};
        while (!stack.empty()) {
            const auto node = stack.back();
            stack.pop_back();
            if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) {
                const auto raw = prLayoutNodeText(h.tree, node);
                PrLayoutRect lines[64]{};
                const auto n = prLayoutNodeTextRangeBoxes(h.tree, node, 0, uint32_t(raw.size), PrLayoutCoordinates_Viewport, lines, 64);
                for (uint32_t i = 0; i < n && i < 64; ++i) {
                    left = std::min(left, prLayoutUnitToPx(lines[i].left));
                    right = std::max(right, prLayoutUnitToPx(lines[i].right));
                }
            }
            for (auto c = prLayoutNodeFirstChild(h.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
                stack.push_back(c);
        }
        const PrRect column = h.bounds(h.view.items[h.active().id].column);
        const float text = right - left, share = text / (column.right - column.left);
        // Two thirds of the column less the panel's padding, and a word's slack at a line's end; on a phone the padding and
        // that slack are a larger part of the column, and two thirds would still leave it under 0.67.
        const bool ok = mobile ? share > 0.75f : share > 0.58f && share < 2.f / 3.f + 0.01f;
        CHECK(ok);
        if (!ok) std::fprintf(stderr, "reply text %g of column %g (%g) in a %g window (mobile %d)\n", text,
            column.right - column.left, share, viewport, int(mobile));
    }
}

// An iPhone's compact width (View::fullWidthMessages): an AI's reply takes the transcript column's whole width, where
// the policy's reply_width (two thirds by default) wraps it at about half the screen. The column holds the panel's
// padding, so the whole width is the panel's inside: a reply half as wide again, and most of the column.
void compactWidthRepliesTakeTheWholeColumn() {
    Harness h;
    h.extent = h.view.extent = {402, 874};
    const std::string reply = "The nightly went red in the link walk: seed 17 loses a diff when the window reconnects "
        "while the server is still sending the state it had before the link was made again.";
    h.model.append(0, {EntryKind::AI, reply});
    h.frame();
    h.frame();
    const auto near = [](float a, float b) { return std::fabs(a - b) <= 1.f; };
    const auto widths = [&](float* text, float* column) {
        // The reply's lines, across every leaf it is drawn in (an orphan break draws a paragraph as two leaves).
        const auto entries = h.entries();
        const PrLayoutNode first = entries.empty() ? kPrLayoutNodeNone : h.findTextStarting(entries.back(), "The nightly");
        CHECK(first != kPrLayoutNodeNone);
        if (first == kPrLayoutNodeNone) return;
        float left = 1e9f, right = -1e9f;
        std::vector<PrLayoutNode> stack{entries.back()};
        while (!stack.empty()) {
            const auto node = stack.back();
            stack.pop_back();
            if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) {
                const auto raw = prLayoutNodeText(h.tree, node);
                PrLayoutRect lines[16]{};
                const auto n = prLayoutNodeTextRangeBoxes(h.tree, node, 0, uint32_t(raw.size), PrLayoutCoordinates_Viewport, lines, 16);
                for (uint32_t i = 0; i < n && i < 16; ++i) {
                    left = std::min(left, prLayoutUnitToPx(lines[i].left));
                    right = std::max(right, prLayoutUnitToPx(lines[i].right));
                }
            }
            for (auto c = prLayoutNodeFirstChild(h.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
                stack.push_back(c);
        }
        const PrRect c = h.bounds(h.view.items[h.active().id].column);
        *text = right - left;
        *column = c.right - c.left;
    };
    float text = 0, column = 0;
    widths(&text, &column);
    CHECK(column > 100 && text < column * 0.7f);
    h.conversationOn("phone");
    h.frame();
    h.frame();
    float fullText = 0, fullColumn = 0;
    widths(&fullText, &fullColumn);
    CHECK(near(fullColumn, column) && fullText > text * 1.4f && fullText > fullColumn * 0.8f);
    if (!(fullText > text * 1.4f && fullText > fullColumn * 0.8f))
        std::fprintf(stderr, "reply %g of column %g -> %g of %g\n", text, column, fullText, fullColumn);
}

} // namespace

// The test bundle in tests/policy/window.cmake returns one candidate appearance per active tab.
void checkTranscriptStyleValidation(nexus::policy::Host& host) {
    nexus::WindowApplication window;
    window.update(host, "ai", "", true, false, 0, 1, "verify-sign-in", {"a", "Work \"team\"", "selected@example.test"});
    CHECK(window.overlayOpacity == 0.25f && window.messageCard.emailInk == 0x557799);
    window.update(host, "ai", "", true, false, 0, 1, "verify-sign-in", {"b", "Work \"team\"", "second@example.test"});
    CHECK(window.overlayOpacity != 0.25f && window.signInAccount.name == "b");
    // A window application the window rejects falls back to the stock one, which is the shipped profile's
    // (policy/rules/config.json transcript_style).
    nexus::policy::Host stockHost("client");
    nexus::WindowApplication stock;
    stock.update(stockHost, "ai", "", true, false, 0, 1, "validate-style");
    const nexus::TranscriptStyle shipped = stock.transcriptStyle;
    CHECK(shipped.ink == 0xffffff && shipped.noticeInk == 0xffffff && shipped.fill == 0x252525);
    CHECK(shipped.toolPrompts.count("Bash") == 1);
    for (std::size_t i = 0; i < 14; ++i) {
        window.update(host, "ai", "", true, false, i, 14, "validate-style");
        CHECK((window.overlayOpacity == 0.125f) == (i < 4));
        nexus::TranscriptStyle expected = i < 4 ? nexus::TranscriptStyle{} : shipped;
        if (i == 2) {
            expected.ink = expected.personInk = 0xaabbcc;
            expected.radius = 0;
        } else if (i == 3) {
            expected.radius = 64;
        }
        CHECK(window.transcriptStyle == expected);
    }
}

void cleanNoticePresentation() {
    Harness h({AIInfo{"test", "m1"}});
    const std::vector<std::string> routine = {
        "work's sign-in was not finished in 10 minutes: show nexus's window to sign in again",
        "work was signed in in the browser",
        "Signed in to work as subscriber@example.test.",
        "The previous harness session belongs to a different account. Starting fresh.",
        // The delivery notices builds 1.0.54 and before wrote, still in an older store (docs/formats.md, "The removed
        // delivery notice"; Glenn, 2026-12-07: "I don't want to see this").
        "This reply arrived while your latest message was still awaiting confirmation.",
        "Reply from background work that began before your message.",
        "Reply started before delivery of your latest message was confirmed."
    };
    for (const auto& text : routine) h.model.append(0, {EntryKind::Notice, text});
    // An account switch is no longer routine: it shows, as its blue bubble's one line (Glenn, 2026-11-30: "If you auto
    // switch to another account, show it to me"; AGENTS.md; `window_input` switchNoticeBubble pins the bubble itself).
    const std::string switchPrefix(kAccountSwitchPrefix);
    h.model.append(0, Entry{EntryKind::Notice, switchPrefix + "subscriber@example.test (work)",
                            static_cast<std::uint32_t>(switchPrefix.size() + 23)});
    h.model.append(0, {EntryKind::Person, "Hello"});
    h.model.append(0, {EntryKind::AI, "Ready."});
    const std::string failure = "The prompt was not sent. Reconnect to the server and retry.";
    h.model.append(0, {EntryKind::Notice, failure});
    h.frame(); h.frame();
    for (const auto& text : routine) CHECK(!h.hasText(h.window(), text));
    CHECK(h.hasText(h.window(), "Switched to subscriber@example.test"));
    CHECK(h.hasText(h.window(), "Hello") && h.hasText(h.window(), "Ready."));
    CHECK(h.hasText(h.window(), failure));
    CHECK(h.active().transcript.size() == routine.size() + 4);
    checkTextPaint(h, failure, 0xffffff, h.look.transcriptStyle.fill);
    h.model.append(0, {EntryKind::Notice, "**Model:** `model-a`"});
    h.model.append(0, {EntryKind::Person, "Next request"});
    h.model.append(0, {EntryKind::Tool, "Edit: /tmp/example.cpp"});
    h.model.append(0, {EntryKind::Tool, "Bash: build"});
    h.frame(); h.frame();
    const auto infoBubble = checkTextPaint(h, "Model:", 0xffffff, h.look.transcriptStyle.fill);
    const auto personBubble = checkTextPaint(h, "Next request", 0xffffff, h.look.transcriptStyle.fill);
    checkTextPaint(h, "model-a", 0xffffff, h.look.transcriptStyle.codeFill);
    CHECK(h.bounds(infoBubble).left < h.bounds(personBubble).left);
    CHECK(h.bounds(infoBubble).right - h.bounds(infoBubble).left < h.extent.x / 2);
    checkTextPaint(h, "Edit example.cpp", 0x86c5ff, h.look.transcriptStyle.fill);
    checkTextPaint(h, "$ build", 0x86c5ff, h.look.transcriptStyle.fill);
    h.type("/help"); h.enter(); h.frame();
    CHECK(h.view.help.open && helpText(h.view.help.sheet).find("/goal <text>") != std::string::npos);
}

// The active goal (Builder::goalOverlay; Glenn, 2026-12-02: "It should be a visual outline, of ONLY THE GOAL TEXT",
// "put the goal TOP center", "inside the output window.", "bold.", "white.", "outline is the glowing prompt color.
// (orange)." and "it can be at most 1/3rd of the display."): only the goal's text, its outline hugging it, centred at
// the output area's top, over the transcript and taking no layout space. Plant: the label back, the box back in the
// footer, the outline round a wider box, or the box in the transcript's flow, and this goes red.
void activeGoalOverlay() {
    Harness h({AIInfo{"test", "m1"}, AIInfo{"other", "m2"}}, true);
    h.display.headroom = h.display.potentialHeadroom = 4;
    h.view.savingPower = true; // The laptop is idle on battery for every pulse check below.
    std::string goal = "Keep improving the client.";
    int cancels = 0;
    h.view.goal = [&](std::size_t id) { return id == h.model.tab(0).id ? goal : std::string(); };
    h.view.cancelGoal = [&] { ++cancels; goal.clear(); };
    for (int n = 0; n < 3; ++n) h.model.append(0, {EntryKind::AI, "A reply."});
    h.type("held message"); h.enter(); h.type("draft");
    // The transcript's layout with no goal, then with one: the same, to the pixel.
    std::string shown = goal;
    goal.clear(); h.frame(); h.frame();
    CHECK(h.view.goalBox == kPrLayoutNodeNone);
    const auto held = h.findText(h.window(), "held message");
    CHECK(held != kPrLayoutNodeNone);
    if (!held) return;
    const PrRect before[] = {h.bounds(h.view.transcript), h.bounds(h.view.conversation), h.bounds(held),
                             h.bounds(h.view.promptBox)};
    goal = shown; h.frame(); h.frame();
    const PrRect after[] = {h.bounds(h.view.transcript), h.bounds(h.view.conversation), h.bounds(held),
                            h.bounds(h.view.promptBox)};
    for (int i = 0; i < 4; ++i)
        CHECK(near(before[i].left, after[i].left) && near(before[i].top, after[i].top) &&
              near(before[i].right, after[i].right) && near(before[i].bottom, after[i].bottom));
    const auto box = h.view.goalBox;
    CHECK(box != kPrLayoutNodeNone);
    if (!box) return;
    // Nothing but the text: one child, the goal's own text, and no label.
    CHECK(h.findText(box, goal) != kPrLayoutNodeNone && !h.hasText(h.window(), "Active goal · every 5 minutes"));
    const auto text = h.findText(box, goal);
    if (!text) return;
    const auto& s = h.look.transcriptStyle;
    float k = h.look.ui.scale(h.look.textSteps);
    const auto checkPlace = [&] {
        k = h.look.ui.scale(h.look.textSteps);
        // The panel's top at rest: where it stands, or, overflowing (its column taller than it), footer_padding under the
        // line it then meets (the panel's top less its outline).
        const auto column = h.bounds(prLayoutNodeParent(h.tree, h.view.conversation)), panel = h.bounds(h.view.transcript);
        const bool flush = column.bottom - column.top > panel.bottom - panel.top + 0.5f;
        const float rest = flush ? panel.top + h.look.ui.output_border_width + h.look.ui.footer_padding * k : panel.top;
        const auto leaf = h.findText(h.view.goalBox, h.view.goal(h.model.tab(0).id));
        const auto b = h.bounds(h.view.goalBox), t = h.bounds(prLayoutNodeParent(h.tree, leaf)), line = h.bounds(leaf);
        const auto area = h.bounds(h.view.transcript);
        const float inset = (s.goalOutlineWidth + s.goalPadding) * k;
        // The outline hugs the text: its bounds are the text's plus the padding and the outline, evenly, and the text's
        // box is as wide as its widest line (to the pixel the measure spares).
        CHECK(near(b.left, t.left - inset) && near(b.right, t.right + inset));
        CHECK(near(b.top, t.top - inset) && near(b.bottom, t.bottom + inset));
        CHECK((t.right - t.left) - (line.right - line.left) < 2.5f);
        // Centred across the output area, inside it, footer_padding below its top edge.
        CHECK(near((b.left + b.right) / 2, (area.left + area.right) / 2));
        // footer_padding under the panel's top at rest, which is where it stands until the transcript overflows.
        CHECK(near(b.top, rest + h.look.ui.footer_padding * k));
        if (!near(b.left, t.left - inset) || !near(b.top, t.top - inset) || !near(b.top, rest + h.look.ui.footer_padding * k))
            std::fprintf(stderr, "goal box %g %g %g %g text %g %g %g %g line %g %g area %g %g %g %g rest %g inset %g k %g\n",
                b.left, b.top, b.right, b.bottom, t.left, t.top, t.right, t.bottom, line.left, line.right,
                area.left, area.top, area.right, area.bottom, rest, inset, k);
        CHECK(b.right - b.left <= (area.right - area.left) * s.goalMaxWidthFraction + 0.5f);
        CHECK(b.bottom - b.top <= (area.bottom - area.top) * s.goalMaxHeightFraction + 0.5f);
    };
    checkPlace();
    // Bold, in goal_ink.
    {
        const auto r = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, prLayoutNodeParent(h.tree, text)));
        const auto font = prLayoutFontStyleRecord(h.tree, r.groups[PrLayoutGroup_Font]).font;
        CHECK(font && near(prTextFontStyle(font).weight, h.look.ui.bold_weight));
        CHECK(colorMatches(prColorFromColor16(prLayoutColorStyleRecord(h.tree, r.groups[PrLayoutGroup_Color]).color), s.goalInk));
    }
    // Drawn over the transcript: fixed (no layout space), stacked over the bubbles, and after the transcript in the tree.
    {
        const auto layer = prLayoutNodeParent(h.tree, box);
        const auto r = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, layer));
        CHECK(prLayoutBoxStyleRecord(h.tree, r.groups[PrLayoutGroup_Box]).position == PrLayoutPosition_Fixed);
        CHECK(prLayoutEffectStyleRecord(h.tree, r.groups[PrLayoutGroup_Effect]).zIndex >= 2);
        CHECK(prLayoutColorStyleRecord(h.tree, r.groups[PrLayoutGroup_Color]).pointerEvents == PrLayoutPointerEvents_None);
        // After the transcript among the window's children.
        auto branch = h.view.transcript;
        while (branch != kPrLayoutNodeNone && prLayoutNodeParent(h.tree, branch) != prLayoutNodeParent(h.tree, layer))
            branch = prLayoutNodeParent(h.tree, branch);
        bool layerAfter = false;   // not `after`, a name the test already has (MSVC C4456)
        for (auto n = branch; n != kPrLayoutNodeNone && !layerAfter; n = prLayoutNodeNextSibling(h.tree, n))
            layerAfter = n == layer;
        CHECK(branch != kPrLayoutNodeNone && layerAfter);
    }
    // The outline is the prompt caret's orange, pulsing, past SDR on a display with headroom.
    auto borderColor = [&] {
        const auto r = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, h.view.goalBox));
        const auto b = prLayoutBoxStyleRecord(h.tree, r.groups[PrLayoutGroup_Box]);
        CHECK(near(prLayoutUnitToPx(b.border[0]), s.goalOutlineWidth * k));
        return prColorFromColor16(prLayoutDecorationStyleRecord(h.tree, r.groups[PrLayoutGroup_Decoration]).borderColor[0]);
    };
    h.time = 1000.0; h.frame(); const auto one = borderColor();
    h.time = 1000.0 + s.scannerSeconds / 2; h.frame(); const auto two = borderColor();
    const auto high = one.r > two.r ? one : two, low = one.r > two.r ? two : one;
    CHECK(high.r > 1 && high.r > high.g && high.g > high.b && low.r < high.r);
    CHECK(h.view.energyAnimating && windowWantsFrame(h.view));
    // It does not move as the transcript grows and scrolls under it.
    const auto top = h.bounds(box);
    for (int n = 0; n < 30; ++n) h.model.append(0, {EntryKind::AI, "Another reply."});
    h.frame(); h.frame();
    CHECK(near(h.bounds(h.view.goalBox).top, top.top) && near(h.bounds(h.view.goalBox).left, top.left));
    prLayoutNodeSetScroll(h.tree, h.view.transcript, PrLayoutVec{prLayoutUnitFromPx(0), prLayoutUnitFromPx(40)});
    h.frame();
    CHECK(near(h.bounds(h.view.goalBox).top, top.top));
    // Hide mode, on and off, shows it.
    for (const bool hide : {true, false}) {
        h.view.hideMode = hide; h.frame(); h.frame();
        CHECK(h.view.goalBox != kPrLayoutNodeNone);
    }
    // Larger text: the same placement rules at the new scale.
    h.larger(); h.frame(); h.frame();
    checkPlace();
    h.smaller(); h.frame(); h.frame();
    // A long goal wraps inside a third of the area's width, and past a third of its height ends with "…".
    goal.clear();
    for (int n = 0; n < 60; ++n) goal += "Keep improving the client and verify each change. ";
    h.frame(); h.frame();
    {
        std::string drawn;
        const std::function<void(PrLayoutNode)> collect = [&](PrLayoutNode n) {
            if (prLayoutNodeKind(h.tree, n) == PrLayoutNodeKind_Text) {
                const PrStringView t = prLayoutNodeText(h.tree, n);
                if (t.data) drawn.append(t.data, t.size);
            }
            for (auto c = prLayoutNodeFirstChild(h.tree, n); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c)) collect(c);
        };
        collect(h.view.goalBox);
        CHECK(drawn.size() < goal.size() && drawn.ends_with("…") && goal.starts_with(drawn.substr(0, drawn.size() - 3)));
        const auto b = h.bounds(h.view.goalBox), area = h.bounds(h.view.transcript);
        CHECK(b.right - b.left <= (area.right - area.left) * s.goalMaxWidthFraction + 0.5f);
        CHECK(b.bottom - b.top <= (area.bottom - area.top) * s.goalMaxHeightFraction + 0.5f);
        CHECK(b.bottom - b.top > (area.bottom - area.top) * s.goalMaxHeightFraction / 2);
    }
    goal = shown;
    // Only in the tab whose session has a goal.
    h.model.select_tab(1); h.frame(); h.frame();
    CHECK(h.view.goalBox == kPrLayoutNodeNone);
    h.model.select_tab(0); h.frame(); h.frame();
    CHECK(h.view.goalBox != kPrLayoutNodeNone);
    // Command-Delete asks the server to stop it; it goes when the state says it went.
    h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace, style::kCommand); h.frame();
    CHECK(cancels == 1 && h.active().held.empty() && h.active().draft.empty());
    h.frame();
    CHECK(h.view.goalBox == kPrLayoutNodeNone);
}

void promptReturnsToLatest() {
    Harness h({AIInfo{"test", "m1"}});
    for (int i = 0; i < 100; ++i) h.model.append(0, {EntryKind::AI, "History " + std::to_string(i)});
    h.frame(); h.frame();
    for (const auto mods : {PrAppModifierFlags(0), style::kCommand}) {
        h.type("Continue working.");
        const auto port = h.bounds(h.view.transcript);
        const PrVec2 middle{(port.left + port.right) / 2, (port.top + port.bottom) / 2};
        h.push(pointerEvent(PrAppEventKind_PointerMove, middle));
        for (int n = 0; n < 8; ++n) { h.push(scrollEvent(middle, {0, -1000000})); h.frame(); }
        PrLayoutScrollInfo before{};
        CHECK(prLayoutNodeScrollInfo(h.tree, h.view.transcript, &before));
        CHECK(before.offset.y.raw < before.range.bottom.raw);
        h.key(PrAppKey_Enter, PrAppKeyCode_Enter, mods);
        h.frame(); h.frame();
        PrLayoutScrollInfo after{};
        CHECK(prLayoutNodeScrollInfo(h.tree, h.view.transcript, &after));
        CHECK(after.offset.y.raw == after.range.bottom.raw);
        CHECK(h.hasText(h.window(), "History 99"));
    }
}

// With no system fonts available Prax lays out the label but the text leaf has no glyph bounds.
// Check the reserved clock box in that case and the actual text wherever it is measured.
PrRect clockBounds(const Harness& h, PrLayoutNode clock) {
    const auto text = h.bounds(clock);
    return text.right > text.left ? text : h.bounds(prLayoutNodeParent(h.tree, clock));
}

// Keep the selection still while only the viewport changes. A reveal using the previous layout
// sees an already-visible tab and leaves the selected end of the strip off screen after shrinking.
void resizeKeepingHeaderSelection(Harness& h, bool captioned) {
    const auto selected = h.model.tab_count() - 1;
    h.model.select_tab(selected);
    h.extent = h.view.extent = {740, 780};
    h.frame(); h.frame();
    h.extent = h.view.extent = {360, 780};
    h.frame();
    if (!h.look.tabs.reserveWidth) h.frame();
    CHECK(h.model.active() == selected);
    CHECK(h.view.headerTabs != kPrLayoutNodeNone);
    if (h.view.headerTabs == kPrLayoutNodeNone) return;
    const auto lane = h.bounds(h.view.headerTabs);
    const auto tab = h.bounds(h.view.tabNodes[selected]);
    CHECK(tab.left >= lane.left - 1 && tab.right <= lane.right + 1);
    CHECK(lane.right <= h.extent.x + 1);
    if (captioned) {
        CHECK(h.view.accountAnchor != kPrLayoutNodeNone);
        if (h.view.accountAnchor == kPrLayoutNodeNone) return;
        CHECK(h.hasText(h.view.accountAnchor, "Work"));
        const auto button = h.bounds(h.view.accountAnchor);
        CHECK(button.left >= tab.left - 1 && button.right <= tab.right + 1);
    }
}

// A narrow unnotched header must scroll only its tab lane. Phones use the AI list instead.
void narrowHeader() {
    Harness held(aisNamed(18), true);
    resizeKeepingHeaderSelection(held, false);
    // The single AI group without clock or + needs the same full-width row and divider.
    for (const auto form : {"desktop", "pad", "single"}) {
        const bool single = std::string_view(form) == "single";
        const bool tablet = std::string_view(form) == "pad";
        Harness h(aisNamed(18), true, !single);
        h.view.idiom = tablet ? "pad" : "desktop";
        h.view.device.systemShowsClock = tablet;
        h.view.calendar = {5, 27, 11, 2026, 10, 45, 0, !single};
        for (const float width : {520.f, 390.f}) {
            h.extent = h.view.extent = {width, 780};
            for (const auto selected : {h.model.tab_count() - 1, std::size_t(8), std::size_t(0)}) {
                h.model.select_tab(selected);
                h.frame();    // no second frame to repair a reveal based on the old width
                const auto tab = h.bounds(h.view.tabNodes[selected]);
                const auto clock = h.findText(h.window(), "Fri 27 Nov 10:45 AM");
                CHECK((clock == kPrLayoutNodeNone) == (tablet || single));
                // The date can clip inside its label. The label itself cannot cover the selected tab.
                const float end = clock == kPrLayoutNodeNone ? width : h.bounds(prLayoutNodeParent(h.tree, clock)).left;
                CHECK(end <= width);
                CHECK(tab.left >= -1 && tab.right <= end + 1);
                CHECK(h.bounds(h.window()).right <= width + 1);
                CHECK(h.view.headerTabs != kPrLayoutNodeNone);
                if (h.view.headerTabs == kPrLayoutNodeNone) continue;
                const auto lane = h.bounds(h.view.headerTabs);
                CHECK(near(h.bounds(prLayoutNodeParent(h.tree, h.view.headerTabs)).right, width));
                CHECK(lane.left >= -1 && lane.right <= end + 1);
                CHECK(tab.left >= lane.left - 1 && tab.right <= lane.right + 1);
                PrLayoutScrollInfo info{};
                CHECK(prLayoutNodeScrollInfo(h.tree, h.view.headerTabs, &info));
                CHECK(info.range.right.raw > 0);
            }
        }
    }
}

void notchAwareHeader() {
    Harness h(aisNamed(18), true, true);
    h.view.calendar = {5, 27, 11, 2026, 10, 45, 0, true};
    h.view.headerNotch = {440, 0, 560, 38};
    h.frame(); h.frame();
    CHECK(h.view.headerTabs != kPrLayoutNodeNone);
    auto lane = h.bounds(h.view.headerTabs);
    CHECK(near(lane.left, 0) && near(lane.right, 428));
    auto clock = h.findText(h.window(), "Fri 27 Nov 10:45 AM");
    CHECK(clock != kPrLayoutNodeNone);
    CHECK(clockBounds(h, clock).left >= 572 && clockBounds(h, clock).right <= h.extent.x);
    const auto header = prLayoutNodeParent(h.tree, h.view.headerTabs);
    CHECK(colorMatches(fillOf(h, header), 0x000000));
    CHECK(near(fillOf(h, header).a, 1));
    // Selecting a tab beyond the lane scrolls it into view, preserving order and selection.
    h.model.select_tab(h.model.tab_count() - 1);
    h.frame(); h.frame();
    lane = h.bounds(h.view.headerTabs);
    CHECK(h.bounds(h.view.tabNodes.back()).left >= lane.left - 1);
    CHECK(h.bounds(h.view.tabNodes.back()).right <= lane.right + 1);
    h.model.select_tab(0); h.frame(); h.frame();
    CHECK(h.bounds(h.view.tabNodes.front()).left >= lane.left - 1);
    CHECK(h.bounds(h.view.tabNodes.front()).right <= lane.right + 1);
    // Narrow view: use the full width below the obstruction, keeping the divider and content below it.
    h.model.select_tab(1);
    h.extent = h.view.extent = {600, 780};
    h.view.headerNotch = {240, 0, 360, 38};
    h.frame(); h.frame();
    CHECK(h.bounds(h.view.headerTabs).top >= 38);
    clock = h.findText(h.window(), "Fri 27 Nov 10:45 AM");
    CHECK(clockBounds(h, clock).top >= 38);
    CHECK(clockBounds(h, clock).right <= h.extent.x);
    CHECK(h.bounds(h.view.transcript).top > clockBounds(h, clock).bottom);
    h.model.select_tab(0); h.frame(); h.frame();
    CHECK(near(h.board.extent.y, h.extent.y - h.view.headerHeight));
    // Moving to an unobscured monitor restores the full-width header.
    h.view.headerNotch = {};
    h.extent = h.view.extent = {1000, 780};
    h.frame(); h.frame();
    CHECK(h.view.headerTabs != kPrLayoutNodeNone && h.bounds(h.view.headerTabs).right > 572);
    CHECK(h.bounds(h.view.tabNodes.front()).top < 38);
}

// The header's clock on a device whose system shows the time (DeviceFacts::systemShowsClock: iOS, iPadOS and Android,
// phone and tablet alike): none, and the tabs keep the room; a desktop keeps its clock (owner, 2026-12-03, of the iPad:
// "on ipad there is no reason to show the time/date, because ipad does that already"; and "OK please remove the time
// from the android too"). Plant: draw the clock whatever the fact says.
void noClockWhereTheSystemShowsIt() {
    const std::string clockText = "Fri 27 Nov 10:45 AM";
    // The desktop and the tablet draw the header strip, the clock in it unless the system shows one. The phone's form
    // (its menu of AIs, an AI's page) has no clock of its own in either case.
    for (const bool systemShows : {false, true}) {
        for (const char* idiom : {"desktop", "pad", "phone"}) {
            Harness h(aisNamed(3), true, true);
            h.view.idiom = idiom;
            h.view.device.systemShowsClock = systemShows;
            h.view.calendar = {5, 27, 11, 2026, 10, 45, 0, true};
            h.frame(); h.frame();
            const bool strip = std::string_view(idiom) != "phone";
            CHECK(h.hasText(h.window(), clockText) == (strip && !systemShows));
        }
    }
    // This build's own fact: a desktop build shows the clock, an iOS or Android build does not.
#if (defined(__APPLE__) && TARGET_OS_IPHONE) || defined(__ANDROID__)
    CHECK(buildDeviceFacts().systemShowsClock);
#else
    CHECK(!buildDeviceFacts().systemShowsClock);
#endif
}

// The compact header (t-compact-header): the shipped strip is 52 points tall with 42-point pills (5 points top and
// bottom inside the 52-point strip), the clock stays centred on the tab labels, the notch is still avoided, and nothing
// about the header changes from one still frame to the next. Plant: put the strip or pills away from 52 / 42, or move
// the clock off the row's centre, or let the lane overlap the housing.
void compactHeader() {
    constexpr float kNow = 52, kBorder = 1, kDivider = 2, kPill = 42;
    const std::string clockText = "Fri 27 Nov 10:45 AM";
    const auto middle = [](const PrRect& r) { return (r.top + r.bottom) / 2; };
    {
        Harness h(aisNamed(3), true, true);
        h.view.calendar = {5, 27, 11, 2026, 10, 45, 0, true};
        h.frame(); h.frame();
        CHECK(near(h.look.tabs.height, kNow));
        CHECK(near(h.look.tabs.tabHeight, kPill));
        CHECK(near(h.view.headerHeight, kNow + kBorder + kDivider));
        // The pills are 42 points tall, sitting in the middle of the 52-point strip (5 points top and bottom).
        for (const auto tab : h.view.tabNodes) {
            CHECK(near(h.height(tab), kPill));
            CHECK(std::abs(middle(h.bounds(tab)) - (kNow + kBorder) / 2) < 1.5f);
        }
        // A press at each corner of a pill (inside it) and at its centre selects it: the hit target is unchanged.
        for (std::size_t i = 0; i < h.view.tabNodes.size(); ++i) {
            const PrRect b = h.bounds(h.view.tabNodes[i]);
            for (const PrVec2 at : {PrVec2{b.left + 2, b.top + 2}, PrVec2{b.right - 2, b.bottom - 2},
                                    PrVec2{(b.left + b.right) / 2, (b.top + b.bottom) / 2}}) {
                h.model.select_tab(i == 0 ? 1 : 0);
                h.frame(); h.frame();
                h.pointer(PrAppEventKind_PointerDown, at);
                h.pointer(PrAppEventKind_PointerUp, at);
                h.frame();
                CHECK(h.model.active() == i);
            }
        }
        // The clock is centred on the tab labels.
        const auto clock = h.findText(h.window(), clockText);
        CHECK(clock != kPrLayoutNodeNone);
        const auto label = h.findText(h.window(), h.labels().at(0));
        CHECK(label != kPrLayoutNodeNone);
        if (clock != kPrLayoutNodeNone && label != kPrLayoutNodeNone)
            CHECK(std::abs(middle(h.bounds(clock)) - middle(h.bounds(label))) < 2.0f);
        // Still frames: 240 frames with no input change no position and no height.
        const auto snapshot = [&] {
            std::vector<float> out{h.view.headerHeight};
            for (const auto tab : h.view.tabNodes) {
                const PrRect b = h.bounds(tab);
                out.insert(out.end(), {b.left, b.top, b.right, b.bottom});
            }
            const PrRect c = clockBounds(h, h.findText(h.window(), clockText));
            out.insert(out.end(), {c.left, c.top, c.right, c.bottom});
            return out;
        };
        const auto first = snapshot();
        int changed = 0;
        for (int i = 0; i < 240; ++i) { h.frame(); changed += snapshot() != first; }
        CHECK(changed == 0);
    }
    {
        // A notched display, the housing between the lanes: the tabs and the clock keep to their sides and the header
        // is no shorter than the housing; a housing taller than the strip lengthens the header, not the tabs.
        Harness h(aisNamed(18), true, true);
        h.view.calendar = {5, 27, 11, 2026, 10, 45, 0, true};
        h.view.headerNotch = {440, 0, 560, 38};
        h.frame(); h.frame();
        CHECK(near(h.view.headerHeight, kNow + kBorder + kDivider));
        CHECK(h.view.headerTabs != kPrLayoutNodeNone);
        CHECK(h.bounds(h.view.headerTabs).right <= 428 + 1);
        const auto clock = h.findText(h.window(), clockText);
        CHECK(clock != kPrLayoutNodeNone && clockBounds(h, clock).left >= 572 - 1);
        CHECK(near(h.height(h.view.tabNodes.front()), kPill));
        h.view.headerNotch = {440, 0, 560, 100};
        h.frame(); h.frame();
        CHECK(near(h.view.headerHeight, 100 + kDivider));
        CHECK(h.bounds(h.view.headerTabs).right <= 428 + 1);
        // Too narrow for lanes: the header goes below the housing.
        h.extent = h.view.extent = {600, 780};
        h.view.headerNotch = {240, 0, 360, 38};
        h.frame(); h.frame();
        CHECK(near(h.view.headerHeight, 38 + kNow + kBorder + kDivider));
        CHECK(h.bounds(h.view.headerTabs).top >= 38 - 1);
        CHECK(clockBounds(h, h.findText(h.window(), clockText)).top >= 38 - 1);
    }
    {
        // Larger text: the strip scales with it and the pills with their own height.
        Harness h(aisNamed(3), true, true);
        h.view.calendar = {5, 27, 11, 2026, 10, 45, 0, true};
        h.larger(); h.larger(); h.larger();
        h.frame(); h.frame();
        const float k = h.look.ui.scale(h.look.textSteps);
        CHECK(k > 1);
        CHECK(near(h.view.headerHeight, kNow * k + kBorder + kDivider));
        CHECK(near(h.height(h.view.tabNodes.front()), kPill * k));
    }
}

void idlePulseAndConfiguration(const char* active, const char* disabled) {
    Harness h({AIInfo{"test", "m1"}}, true);
    CHECK(h.look.transcriptStyle.glyphPeak == 1);
    h.view.calendar = {5, 27, 11, 2026, 10, 45, 0, true};
    h.frame(); h.frame();
    const auto clock = h.findText(h.window(), "Fri 27 Nov 10:45 AM");
    CHECK(clock != kPrLayoutNodeNone);
    if (clock) {
        CHECK(h.bounds(clock).left > h.extent.x / 2);
        CHECK(h.bounds(clock).bottom < h.bounds(h.view.transcript).top);
    }
    h.view.calendar.hour = 0; h.frame(); h.frame();
    CHECK(h.hasText(h.window(), "Fri 27 Nov 12:45 AM"));
    h.view.calendar.hour = 12; h.frame(); h.frame();
    CHECK(h.hasText(h.window(), "Fri 27 Nov 12:45 PM"));
    h.view.savingPower = true;
    h.view.lastInput = -100;
    h.type("held pulse"); h.enter();
    const auto ink = [&] {
        const auto leaf = h.findText(h.window(), "held pulse");
        CHECK(leaf != kPrLayoutNodeNone);
        const auto node = prLayoutNodeParent(h.tree, leaf);
        const auto record = prLayoutStyleRecord(h.tree, prLayoutNodeStyle(h.tree, node));
        return prColorFromColor16(prLayoutColorStyleRecord(h.tree, record.groups[PrLayoutGroup_Color]).color).r;
    };
    h.time = 28 - 1.0 / 60; h.frame(); const auto bright = ink();
    h.time = 29.4 - 1.0 / 60; h.frame(); const auto dim = ink();
    CHECK(bright > dim && h.view.energyAnimating);
    h.time = 280 - 1.0 / 60; h.frame(); CHECK(std::abs(ink() - bright) < 0.01);
    h.time = 281.4 - 1.0 / 60; h.frame(); CHECK(std::abs(ink() - dim) < 0.01);
    h.preferences.reducedMotion = true;
    h.frame(); const auto steady = ink();
    h.time += 1.4; h.frame(); CHECK(std::abs(ink() - steady) < 0.01 && !h.view.energyAnimating);
    h.preferences.reducedMotion = false;
    const std::string live = std::string(active) + ".live";
    std::filesystem::copy_file(active, live, std::filesystem::copy_options::overwrite_existing);
    h.view.application->watch(live);
    // Watching normally begins before the first frame. Advance the context when attaching it to this live rig.
    h.view.calendar.minute = 46;
    const auto wait = [&](bool enabled) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        do {
            h.frame();
            if (h.look.ui.body_size == 30 && h.look.transcriptStyle.idleAnimations == enabled) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        } while (std::chrono::steady_clock::now() < until);
        h.frame(); h.frame();
        CHECK(h.look.ui.body_size == 30 && h.look.transcriptStyle.idleAnimations == enabled);
    };
    wait(true);
    CHECK(h.look.colors.background == 0x102030 && h.look.transcriptStyle.panelFill == 0x304050);
    auto canvas = fillOf(h, h.window()); canvas.a = 1;
    CHECK(colorMatches(canvas, 0x102030));
    CHECK(colorMatches(fillOf(h, h.view.transcript), 0x304050));
    CHECK(near(fillOf(h, h.window()).a, 0.9f));
    CHECK(near(h.kit->theme.types[PrKitTextRole_Body].size, 30));
    CHECK(h.look.ui.bubble_padding_x == 12 && h.look.ui.entry_gap == 22);
    CHECK(h.look.words.server_title == "Choose a host" && h.look.transcriptStyle.goalInk == 0x123456 &&
        h.look.transcriptStyle.goalMaxWidthFraction == 0.5f);   // and the retired goal_label is still read, not refused
    CHECK(h.look.transcriptStyle.goalOutlineWidth == 6 && !h.look.transcriptStyle.toolChevron);
    CHECK(h.look.transcriptStyle.toolInks.at("Edit") == 0x9876ab);
    h.model.pop_held(h.model.active()); h.type("custom send key");
    h.key('S', PrAppKeyCode_KeyS, style::kCommand); h.frame();
    CHECK(h.active().draft.empty() && h.active().held == "custom send key");
    // Restore the text measured above, then reload just the animation switch.
    h.model.pop_held(h.model.active());
    h.model.restore_held(h.model.active(), "held pulse");
    CHECK(h.rewriteWatched(disabled, live));
    wait(false);
    CHECK(!h.hasText(h.window(), "Fri 27 Nov 12:46 PM"));
    h.view.headerNotch = {440, 0, 560, 38}; h.frame(); h.frame();
    CHECK(!h.view.windowApp.surface.flags.notch_aware && near(h.bounds(h.view.headerTabs).right, h.extent.x));
    h.time = 28; h.frame(); const auto off = ink();
    h.time = 29.4; h.frame(); CHECK(std::abs(ink() - off) < 0.01 && !h.view.energyAnimating);
    CHECK(uiFormat("{account} / {value}", {{"account", "{value}"}, {"value", "safe"}}) == "{value} / safe");
}

// The header's separator is one line, the same across the window's whole width: under the tabs, under the clock and
// over the conversation panel once its history overflows and it meets the divider (Glenn, 2026-11-29: "There appears
// to be some extra line thickness under the time. Not wanted."). The window is drawn at 2x as the window draws it
// (offscreen.h) and the rows around the divider are read back: each whole row of the divider
// is one colour from edge to edge, and each whole row just below the divider matches, at every column, the
// row a little further down (the panel's sides run through both; no rule runs across). With `png`, the drawing is
// written there to look at.
void headerSeparatorIsOneUniformLine(const char* png) {
    Harness h({AIInfo{"alex", "m1"}});
    h.view.calendar = {0, 29, 11, 2026, 22, 34, 0, true};
    for (int i = 0; i < 80; ++i)
        h.model.append(0, Entry{EntryKind::AI, "line " + std::to_string(i)});
    h.frame();
    const float ratio = 2;
    OffscreenFrame shot(h.view, h.fonts, h.extent, ratio, false);
    for (int i = 0; i < 2; ++i) shot.frame();
    // History from its top, so that no text stands by the divider.
    prLayoutNodeSetScroll(prUiTree(shot.ui()), h.view.transcript, {prLayoutUnitFromPx(0), prLayoutUnitFromPx(0)});
    for (int i = 0; i < 3; ++i) shot.frame();
    PrLayoutTree* tree = prUiTree(shot.ui());
    const auto bounds = [&](PrLayoutNode node) {
        return prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    };
    CHECK(h.view.headerHeight > 0);
    // History overflows: the panel meets the divider, its top edge under the divider's last row.
    CHECK(std::abs(bounds(h.view.transcript).top - (h.view.headerHeight - h.look.ui.output_border_width)) < 0.01f);
    std::vector<uint8_t> bytes;
    CHECK(shot.pixels(bytes, false));
    if (png != nullptr) CHECK(shot.write(png, false));
    const PrUVec2 size{uint32_t(h.extent.x * ratio), uint32_t(h.extent.y * ratio)};
    if (bytes.size() != size_t(size.x) * size.y * 4) return;
    const auto pixel = [&](uint32_t x, uint32_t y) {
        const uint8_t* p = &bytes[(size_t(y) * size.x + x) * 4];
        return uint32_t(p[0]) << 16 | uint32_t(p[1]) << 8 | p[2];
    };
    // The divider's whole rows, where the tab strip's own rule lies too.
    const auto first = uint32_t(std::ceil((h.view.headerHeight - h.look.ui.tab_divider_height) * ratio));
    const auto last = uint32_t(std::floor(h.view.headerHeight * ratio));
    for (uint32_t y = first; y < last; ++y) {
        uint32_t odd = size.x;
        for (uint32_t x = 1; x < size.x && odd == size.x; ++x)
            if (pixel(x, y) != pixel(0, y)) odd = x;
        if (odd != size.x)
            std::fprintf(stderr, "header row %u: #%06x at x 0 but #%06x at x %u\n", y, pixel(0, y), pixel(odd, y), odd);
        CHECK(odd == size.x);
    }
    // Below the divider: no rule across, only what the rows further down show at the same column.
    const uint32_t below = uint32_t(6 * ratio);
    const auto under = uint32_t(std::ceil(h.view.headerHeight * ratio));
    for (uint32_t y = under; y < under + uint32_t(3 * ratio); ++y) {
        uint32_t odd = size.x;
        for (uint32_t x = 0; x < size.x && odd == size.x; ++x)
            if (pixel(x, y) != pixel(x, y + below)) odd = x;
        if (odd != size.x)
            std::fprintf(stderr, "row %u under the divider: #%06x at x %u but #%06x %u rows lower\n", y, pixel(odd, y), odd,
                pixel(odd, y + below), below);
        CHECK(odd == size.x);
    }
    // Still frames draw the line the same: from the divider's first row to the rows checked below it, nothing moves (the
    // tab's glow and the cursor, above and below, animate).
    const auto rowBytes = size_t(size.x) * 4;
    for (int still = 0; still < 3; ++still) {
        shot.frame();
        std::vector<uint8_t> again;
        CHECK(shot.pixels(again, false) && again.size() == bytes.size());
        if (again.size() != bytes.size()) break;
        const auto from = bytes.begin() + std::ptrdiff_t(first * rowBytes);
        const auto to = bytes.begin() + std::ptrdiff_t((under + uint32_t(3 * ratio)) * rowBytes);
        CHECK(std::equal(from, to, again.begin() + (from - bytes.begin())));
    }
}

// Quotes, pasted images and large pastes are as they were (Glenn, 2026-12-01: "quotes are already handled the way you
// do it just fine." "and images." "and pastes of large text files etc."): a quote in the prompt stays one quote block in
// the regular weight with its bar, the Markdown typed after it rendering; an image and a large paste (Markdown in it or
// not) are stamps in the tray above the prompt, the draft untouched, and the tray still.
void promptMarkdownLeavesQuotesImagesAndPastesAlone() {
    {
        QuoteHarness q;
        auto& h = q.h;
        q.doubleClick("First paragraph of words.");
        h.type("Why *that* one?");
        h.frame();
        CHECK(h.view.promptQuoteBars.size() == 1);
        const auto faces = promptFaces(h);
        const auto quoted = faceFor(faces, "First paragraph of words.");
        CHECK(quoted && quoted->style.weight == h.look.ui.normal_weight && upright(quoted));
        CHECK(italic(faceFor(faces, "that")) && (hiddenTexts(faces) == std::vector<std::string>{"*", "*"}));
        h.enter();
        h.enter();
        CHECK(!h.active().transcript.empty() &&
              h.active().transcript.back().text == "> First paragraph of words.\n\nWhy *that* one?");
    }
    Harness h;
    FrameHost host;
    HandLoader loader;
    bareHost(h, host, loader);
    h.type("see *this* ");
    std::vector<uint8_t> pixels(64 * 32 * 4, 0x80);
    std::unique_ptr<PrCompressCodecSet, decltype(&prCompressCodecSetDestroy)> codecs(prCompressCodecSetCreateDefault(),
        prCompressCodecSetDestroy);
    const PrPixelView image{pixels.data(), 64 * 4, {64, 32}};
    std::string png(prPngEncode(image, 0, codecs.get(), nullptr, 0), '\0');
    prPngEncode(image, 0, codecs.get(), reinterpret_cast<uint8_t*>(png.data()), png.size());
    CHECK(host.stageFile("shot.png", png));
    loader.run(host);
    std::string big;
    while (big.size() < 8192) big += "*x* **y** `z` ";
    pasteText(h, host, big);
    loader.run(host);
    h.frame();
    h.frame();
    CHECK(h.active().draft == "see *this* ");
    const auto list = host.attachments().of(h.active().id);
    CHECK(list.size() == 2 && stampsOf(h).size() == 2);
    if (list.size() == 2) CHECK(h.view.trayStamps.at(list[0]->id).image && !h.view.trayStamps.at(list[1]->id).image);
    CHECK(italic(faceFor(promptFaces(h), "this")));
    const auto tray = trayShape(h);
    int moved = 0;
    for (int i = 0; i < 30; ++i) {
        h.frame();
        moved += trayShape(h) != tray;
    }
    CHECK(moved == 0);
}

// nexus_input_tests --prompt-markdown-cost: how long the prompt's parse takes (chatSourceRuns and chatInlineSpans) for
// the largest draft (kPromptBytes) and for 1 MB, printed. A measurement to read, not a test: it reads the clock.


int promptMarkdownCost() {
    for (std::size_t size : {std::size_t(kPromptBytes), std::size_t(1024 * 1024)}) {
        std::string text;
        while (text.size() + 40 < size) text += "Some *words* and **more** with `code`, 2*3.\n";
        const auto start = std::chrono::steady_clock::now();
        const int times = 10;
        std::size_t spans = 0;
        for (int i = 0; i < times; ++i) spans += chatInlineSpans(chatSourceRuns(text, true), text).size();
        const auto ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / times;
        std::printf("%zu bytes: %.2f ms a parse (%zu spans)\n", text.size(), ms, spans / times);
    }
    // A whole frame of the open prompt holding the largest draft: plain text, and text full of spans.
    for (const char* unit : {"plain words and more words here. ", "Some *words* and **more** with `code`, 2*3.\n"}) {
        Harness h;
        h.frame();
        h.frame();
        std::string draft;
        while (draft.size() + 64 < kPromptBytes) draft += unit;
        h.model.set_draft(0, draft);
        h.frame();
        h.frame();
        auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < 5; ++i) h.frame();
        const auto idle = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 5;
        h.key(PrAppKey_End, PrAppKeyCode_End, style::kCommand);
        start = std::chrono::steady_clock::now();
        h.type("x");
        const auto typed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        start = std::chrono::steady_clock::now();
        h.key(PrAppKey_Left, PrAppKeyCode_ArrowLeft);
        const auto moved = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::printf("%zu bytes of \"%.12s\": %.1f ms a frame, %.1f ms a key typed, %.1f ms a caret move (%llu restyles)\n",
                    draft.size(), unit, idle, typed, moved, (unsigned long long)h.view.promptRestyles);
    }
    return 0;
}


// Stella's reply as the store holds it (2026-12-02, one entry, no line feed in its last paragraph): inline code chips
// mid-paragraph and a link to a file path at its end. The orphan rule counted the paragraph's lines short of the drawn
// ones (a chip's padding, and the space ending the words before a chip, were not on its line), so its break landed in
// the middle of a drawn line, and "Initial" / "request" / "overlap record" each stood alone. The break only ever moves
// a word onto the last line: closed, the reply has as many lines as the same text still streaming (no break). Red when
// the break adds a line at any of the widths.
const std::string kStellaReply =
    "**I marked the current omega‑0 run as incident-affected and excluded it from LoopCD selection.** It will finish "
    "normally so all four card outcomes are preserved. A clean repeat will use the same cards, hosts, seeds and two-hour "
    "deadlines.\n\nThe build times were reported to the minute, so I used **18:40:00–18:42:00 UTC** as the conservative "
    "overlap window. Among the first 103 terminal records, requests `103` and `112` on rank 23 and `111` on rank 4 "
    "overlapped it. All three returned HTTP 200. That establishes successful delivery; it doesn’t tell us how much of "
    "each card’s deadline the competing build consumed. The final count awaits streams that were still open. "
    "[Initial request overlap record](/Volumes/nova/ai/stella/working/stella/work/inky-baseline-174/reports/"
    "loopcd-mini-w4/omega0-build-incident-initial.json)";

// The reply's drawn lines: its text boxes' tops, a chip's (a few pixels lower) on the line it sits in.
int replyLineCount(Harness& h, PrLayoutNode under) {
    std::vector<float> tops;
    std::vector<PrLayoutNode> stack{under};
    while (!stack.empty()) {
        const auto node = stack.back();
        stack.pop_back();
        if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) {
            const auto raw = prLayoutNodeText(h.tree, node);
            PrLayoutRect lines[32]{};
            const auto n = prLayoutNodeTextRangeBoxes(h.tree, node, 0, uint32_t(raw.size), PrLayoutCoordinates_Viewport, lines, 32);
            for (uint32_t i = 0; i < n && i < 32; ++i) tops.push_back(prLayoutUnitToPx(lines[i].top));
        }
        for (auto c = prLayoutNodeFirstChild(h.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
            stack.push_back(c);
    }
    std::sort(tops.begin(), tops.end());
    int count = 0;
    float last = -1e9f;
    for (const float top : tops) {
        if (top - last > 12.f) ++count;
        last = top;
    }
    return count;
}

int stellaReplyLines(float width, bool streaming, const char* shot = nullptr) {
    std::string live = kStellaReply;
    Harness h;
    h.extent = h.view.extent = {width, 1600};
    h.model.append(0, {EntryKind::Person, "go"});
    if (streaming) h.view.growing = [&](std::size_t id) -> const std::string* { return id == h.model.tab(0).id ? &live : nullptr; };
    else h.model.append(0, {EntryKind::AI, live});
    h.frame();
    h.frame();
    const auto entries = h.entries();
    CHECK(entries.size() >= 2 && h.findTextStarting(entries.back(), "**") == kPrLayoutNodeNone &&
        h.hasText(entries.back(), "18:40:00–18:42:00 UTC"));
    if (entries.size() < 2) return -1;
    if (shot) {
        OffscreenFrame frame(h.view, h.fonts, h.extent, 2, false);
        for (int i = 0; i < 6; ++i) frame.frame();
        if (frame.write(shot, false)) std::printf("%s\n", shot);
    }
    return replyLineCount(h, entries.back());
}

void replyOrphanBreakAddsNoLine() {
    int added = 0, widths = 0;
    for (float width = 1000; width <= 1600; width += 40) {
        const int closed = stellaReplyLines(width, false), streaming = stellaReplyLines(width, true);
        ++widths;
        if (closed != streaming) {
            std::fprintf(stderr, "reply orphan: at width %g the closed reply has %d lines, streaming %d\n", width, closed, streaming);
            ++added;
        }
    }
    std::fprintf(stderr, "reply orphan: %d of %d widths added a line\n", added, widths);
    CHECK(added == 0);
}

// `nexus_input_tests --stella-shot PATH`: Stella's reply, closed, drawn at 2x at the width of the report.
int stellaShot(const char* path) {
    stellaReplyLines(1400, false, path);
    return failures ? 1 : 0;
}

// The profile's knobs reach what the window draws (Glenn: "The more minimal the binary is on client and server, the
// more customizable we can be, without having to redeploy it."): with nothing set it draws today's words, colours and
// hidden tools (the shipped profile, config.json); a profile's ui_text, ui_colors, ui_style and
// transcript_style.hidden_tool_prefixes replace them. Plant: put back any of the literals (kOutOfCredits, the bubble's
// OKLCH fill, 0xffffff, the C++ day names, the four tool prefixes, an image notice); its check here fails.
void profileKnobsReachTheWindow() {
    Harness h;
    h.model.append(0, Entry{EntryKind::Notice, "Usage limit reached."});
    h.model.append(0, Entry{EntryKind::Tool, "Agent: scout the bench"});
    h.model.append(0, Entry{EntryKind::Tool, "Custom: hidden by the profile"});
    std::optional<CreditsShown> credits = CreditsShown{1796090400, "ada@example.com"};
    h.view.outOfCredits = [&](std::size_t id) { return id == h.model.tab(0).id ? credits : std::nullopt; };
    h.view.cursor = [](std::size_t) { return CursorState::None; };
    const auto frames = [&] { for (int i = 0; i < 3; ++i) h.frame(); };
    const auto fillAround = [&](PrLayoutNode text) {
        PrColor fill{};
        for (auto n = prLayoutNodeParent(h.tree, text); n != h.window() && fill.a == 0; n = prLayoutNodeParent(h.tree, n))
            fill = fillOf(h, n);
        return fill;
    };
    const auto near8 = [](PrColor c, unsigned hex) {
        const PrColor want = style::rgb(hex);
        return std::abs(c.r - want.r) < 0.004f && std::abs(c.g - want.g) < 0.004f && std::abs(c.b - want.b) < 0.004f;
    };
    frames();
    // Shipped: today's words and colours.
    const UiText shipped;
    const auto out = h.findText(h.window(), shipped.credits_out);
    CHECK(out != kPrLayoutNodeNone && shipped.credits_out == "Out of credits");
    CHECK(h.findTextStarting(h.window(), "Resets at "));
    CHECK(near8(fillAround(out), 0x831a18));
    CHECK(prColorFromColor16(inkOf(h, prLayoutNodeParent(h.tree, out))).r == 1);
    CHECK(!h.findTextStarting(h.window(), "Agent: "));
    CHECK(h.findTextStarting(h.window(), "Custom: "));

    // A profile's own.
    auto& surface = h.view.windowApp.surface;
    surface.words.credits_out = "Plus de crédits";
    surface.words.credits_resets_at = "Retour {weekday}|{month}";
    surface.clockNames.weekdays.fill("jour");
    surface.clockNames.months.fill("mois");
    surface.colors.credits_fill = 0x203040;
    surface.colors.credits_ink = 0x00ff00;
    h.view.windowApp.transcriptStyle.hiddenToolPrefixes = {"Custom:"};
    frames();
    const auto mine = h.findText(h.window(), "Plus de crédits");
    CHECK(mine != kPrLayoutNodeNone && h.findText(h.window(), shipped.credits_out) == kPrLayoutNodeNone);
    CHECK(h.findText(h.window(), "Retour jour|mois") != kPrLayoutNodeNone);
    CHECK(!h.findTextStarting(h.window(), "Resets at "));
    CHECK(mine != kPrLayoutNodeNone && near8(fillAround(mine), 0x203040));
    if (mine != kPrLayoutNodeNone) {
        const PrColor ink = prColorFromColor16(inkOf(h, prLayoutNodeParent(h.tree, mine)));
        CHECK(ink.r == 0 && ink.g == 1 && ink.b == 0);
    }
    CHECK(h.findTextStarting(h.window(), "Agent: "));
    CHECK(!h.findTextStarting(h.window(), "Custom: "));
    // An image notice is the profile's too (a reply's image, in a tab with no session).
    h.model.append(0, Entry{EntryKind::AI, "The chart:\n\n![chart](/ai/alex/c.png)"});
    frames();
    CHECK(h.hasText(h.window(), "[Image not shown: chart (/ai/alex/c.png): this tab has no session yet.]"));
    surface.words.image_named = "{alt} @ {path}";
    surface.words.image_no_session = "<{image}: pas de session>";
    frames();
    CHECK(h.hasText(h.window(), "<chart @ /ai/alex/c.png: pas de session>"));
}


// A long AI entry is laid out by its pieces (EntryPiece, docs/frame-budget.md "Long entries"), each piece an item of the
// transcript: every word of it stands where the whole entry, laid out as one item (View::wholeEntries), sets it. Its
// paragraphs, lists and headings; a code block cut between lines; a table cut between rows, whose pieces take the
// whole table's columns. Each entry is long enough to be cut into several pieces, in a window tall enough to show all
// of it.
void longEntriesLayOutAsWhole() {
    struct Word { std::string text; float left, top; };
    const auto words = [](Harness& h, std::size_t& items) {
        std::vector<Word> out;
        const auto column = h.entries();
        items = column.size();
        std::vector<PrLayoutNode> stack(column.rbegin(), column.rend());
        float origin = 0;
        bool first = true;
        while (!stack.empty()) {
            const auto node = stack.back();
            stack.pop_back();
            const PrRect b = h.bounds(node);
            if (b.bottom - b.top <= 0 && prLayoutNodeKind(h.tree, node) != PrLayoutNodeKind_Text) continue;   // sizing rows
            if (prLayoutNodeKind(h.tree, node) == PrLayoutNodeKind_Text) {
                const auto raw = prLayoutNodeText(h.tree, node);
                const std::string_view text(raw.data, raw.size);
                for (std::size_t at = 0; at < text.size();) {
                    if (text[at] == ' ' || text[at] == '\n') { ++at; continue; }
                    std::size_t end = at;
                    while (end < text.size() && text[end] != ' ' && text[end] != '\n') ++end;
                    PrLayoutRect box[2]{};
                    if (prLayoutNodeTextRangeBoxes(h.tree, node, uint32_t(at), uint32_t(end), PrLayoutCoordinates_Viewport, box, 2) > 0) {
                        const float top = prLayoutUnitToPx(box[0].top);
                        if (first) { origin = top; first = false; }
                        out.push_back(Word{std::string(text.substr(at, end - at)), prLayoutUnitToPx(box[0].left), top - origin});
                    }
                    at = end;
                }
            }
            std::vector<PrLayoutNode> children;
            for (auto c = prLayoutNodeFirstChild(h.tree, node); c != kPrLayoutNodeNone; c = prLayoutNodeNextSibling(h.tree, c))
                children.push_back(c);
            stack.insert(stack.end(), children.rbegin(), children.rend());
        }
        return out;
    };
    std::string prose, code = "Before the code.\n\n```cpp\n", table = "| card | state | owner | title |\n| --- | :---: | --- | --- |\n";
    for (int i = 0; i < 120; ++i) {
        if (i % 10 == 0) prose += "## Part " + std::to_string(i / 10) + "\n\n";
        prose += i % 3 == 0 ? "- an item about line " + std::to_string(i) + ", with `code` and **bold** words in it\n" :
            "Line " + std::to_string(i) + " of the report says what changed and why, in a sentence long enough to wrap "
            "across the reply's measure at least once.\n\n";
    }
    for (int i = 0; i < 300; ++i) code += "    const auto value" + std::to_string(i) + " = compute(input[" + std::to_string(i) + "]);\n";
    code += "```\n\nAfter the code.";
    for (int i = 0; i < 300; ++i)
        table += "| card " + std::to_string(i * 37) + " | " + (i % 7 ? "landed" : "in review, waiting") + " | rowan | a title " +
            std::string(std::size_t(i % 23), 'w') + " long enough to wrap |\n";
    for (const auto& [name, text] : {std::pair{"prose", prose}, std::pair{"code", code}, std::pair{"table", table}}) {
        CHECK(text.size() > kPieceEntryBytes);
        std::vector<Word> laid[2];
        std::size_t items[2]{};
        for (const bool whole : {false, true}) {
            Harness h;
            h.extent = h.view.extent = {2400, 60000};
            h.view.wholeEntries = whole;
            h.model.append(0, {EntryKind::Person, "go"});
            h.model.append(0, {EntryKind::AI, text});
            for (int i = 0; i < 4; ++i) h.frame();
            laid[whole] = words(h, items[whole]);
        }
        std::fprintf(stderr, "long entries: %s: %zu words, %zu items in pieces, %zu whole\n", name, laid[0].size(), items[0], items[1]);
        CHECK(items[0] > items[1] + 2);     // cut into pieces
        CHECK(laid[0].size() == laid[1].size());
        if (laid[0].size() != laid[1].size()) continue;
        int moved = 0;
        for (std::size_t i = 0; i < laid[0].size(); ++i) {
            const auto& a = laid[0][i];
            const auto& b = laid[1][i];
            if (a.text != b.text || std::abs(a.left - b.left) > 0.5f || std::abs(a.top - b.top) > 0.5f) {
                if (moved++ < 5)
                    std::fprintf(stderr, "long entries: %s: word %zu \"%s\" at (%.1f, %.1f) in pieces, \"%s\" at (%.1f, %.1f) whole\n",
                        name, i, a.text.c_str(), a.left, a.top, b.text.c_str(), b.left, b.top);
            }
        }
        CHECK(moved == 0);
    }
}

// The default run: every case below, in order. The pull request runs the fast ones as shards side by side, each well
// inside its 2 minutes: `--shard K/N` runs the fast cases whose place among them modulo N is K (ctest
// window_input_shard_K, tests/window/CMakeLists.txt; tier_pr in tests/tiers.txt). `--slow` runs the cases marked slow,
// each over 5 s alone on a Mac at -O0 (2026-12-03: 81 s, 14 s, 13 s and 8 s), in the nightly (window_input_slow). The
// shards and the slow run are every case, each once. `--list` names each one, "slow" after the slow ones.
struct InputCase { const char* name; void (*run)(); bool slow = false; };
const InputCase kInputCases[] = {
    {"sprintTabIsFirstAndCommandOne", [] { sprintTabIsFirstAndCommandOne(); }},
    {"pasteQuotesAsADoubleClickDoes", [] { pasteQuotesAsADoubleClickDoes(); }},
    {"askCardFillIsDark", [] { askCardFillIsDark(); }},
    {"choosingTheSprintTabGoesHome", [] { choosingTheSprintTabGoesHome(); }},
    {"commandRReloadsOnlyTheDashboard", [] { commandRReloadsOnlyTheDashboard(); }},
    {"commandDigitsWorkFromTheSprintTab", [] { commandDigitsWorkFromTheSprintTab(); }},
    {"commandOneWithCapsLockSelectsTheSprintTab", [] { commandOneWithCapsLockSelectsTheSprintTab(); }},
    {"arrowsFollowTheActiveTab", [] { arrowsFollowTheActiveTab(); }},
    {"accountPickerIsAnExplicitChoice", [] { accountPickerIsAnExplicitChoice(); }},
    {"fableLimitOffersKeyboardAndMouseChoices", [] { fableLimitOffersKeyboardAndMouseChoices(); }},
    {"fableChoiceNeverWaits", [] { fableChoiceNeverWaits(); fableChoiceNeverWaits(true); }},
    {"limitOfferIsTheSelection", [] { limitOfferIsTheSelection(); }},
    {"accountSwitchNeverWaits", [] { accountSwitchNeverWaits(); }},
    {"onlyTheActiveTabShowsSelected", [] { onlyTheActiveTabShowsSelected(); }},
    {"sprintTabTakesNoText", [] { sprintTabTakesNoText(); }},
    {"sprintTabNeverMoves", [] { sprintTabNeverMoves(); }},
    {"hideAndShowKeepTheSelectedTab", [] { hideAndShowKeepTheSelectedTab(); }},
    {"plainArrowsOnTheFocusedTabWrap", [] { plainArrowsOnTheFocusedTabWrap(); }},
    {"launchWithAlexLastShowsTheSprintTab", [] { launchWithAlexLastShowsTheSprintTab(); }},
    {"selectionChangesAreSaved", [] { selectionChangesAreSaved(); }},
    {"sprintTabKeysCloseNothing", [] { sprintTabKeysCloseNothing(); }},
    {"sprintTabSaysWhyThereIsNoPage", [] { sprintTabSaysWhyThereIsNoPage(); }},
    {"connectingUsesWhiteCursorPulse", [] { connectingUsesWhiteCursorPulse(); }},
    {"textKeysZoomTheBoard", [] { textKeysZoomTheBoard(); }},
    {"dashboardKeepsRosterDiagnosticsOffscreen", [] { dashboardKeepsRosterDiagnosticsOffscreen(); }},
    {"tabletSharesOneEdge", [] { tabletSharesOneEdge(); }},
    {"compactWidthRepliesTakeTheWholeColumn", [] { compactWidthRepliesTakeTheWholeColumn(); }},
    {"desktopRepliesWrapAtTwoThirds", [] { desktopRepliesWrapAtTwoThirds(); }},
    {"aFailedLinkShowsOnTheDashboard", [] { aFailedLinkShowsOnTheDashboard(); }},
    {"typingFillsTheActiveDraft", [] { typingFillsTheActiveDraft(); }},
    {"enterHoldsAndEmptyEnterSendsExactlyTheText", [] { enterHoldsAndEmptyEnterSendsExactlyTheText(); }},
    {"emptyEnterWhileWorkingTakesTheQueue", [] { emptyEnterWhileWorkingTakesTheQueue(); }},
    {"emptyEnterNudgeFlashesTheScanner", [] { emptyEnterNudgeFlashesTheScanner(); }},
    {"idleNudgeFlashesTheStoppedCell", [] { idleNudgeFlashesTheStoppedCell(); }},
    {"logoutRequiresAnExplicitEnterAndNeverBecomesChat", [] { logoutRequiresAnExplicitEnterAndNeverBecomesChat(); }},
    {"enterInThePromptLeavesSignInToTheAccountMenu", [] { enterInThePromptLeavesSignInToTheAccountMenu(); }},
    {"commandEnterSendsTheHeldAndTheDraft", [] { commandEnterSendsTheHeldAndTheDraft(); }},
    {"commandShiftArrowsSelectPromptEdges", [] { commandShiftArrowsSelectPromptEdges(); }},
    {"shiftEnterInsertsOneLineFeed", [] { shiftEnterInsertsOneLineFeed(); }},
    {"blankDraftsSendNothing", [] { blankDraftsSendNothing(); }},
    {"commandDigitSelectsATabAndTypesNothing", [] { commandDigitSelectsATabAndTypesNothing(); }},
    {"commandZeroSelectsTheTenthTab", [] { commandZeroSelectsTheTenthTab(); }},
    {"capsLockKeepsTheBindings", [] { capsLockKeepsTheBindings(); }},
    {"eachTabKeepsItsDraft", [] { eachTabKeepsItsDraft(); }},
    {"enterWhileComposingCommitsOnly", [] { enterWhileComposingCommitsOnly(); }},
    {"textKeysScaleTheTranscriptAndThePrompt", [] { textKeysScaleTheTranscriptAndThePrompt(); }},
    {"textScaleIsClamped", [] { textScaleIsClamped(); }},
    {"textScaleChangesAreSaved", [] { textScaleChangesAreSaved(); }},
    {"textKeysWorkWithCapsLock", [] { textKeysWorkWithCapsLock(); }},
    {"lockedWindowDrawsOnlyTheLockScreen", [] { lockedWindowDrawsOnlyTheLockScreen(); }},
    {"nothingStagedOnceLocked", [] { nothingStagedOnceLocked(); }},
    {"stagingStaysInsideTheBudget", [] { stagingStaysInsideTheBudget(); }},
    {"pasteReturnsBeforeItsLoad", [] { pasteReturnsBeforeItsLoad(); }},
    {"attachmentReadAfterCloseWakesNothing", [] { attachmentReadAfterCloseWakesNothing(); }},
    {"attachmentTooLargeSaysThePolicysSentence", [] { attachmentTooLargeSaysThePolicysSentence(); }},
    {"noPlusInThePrompt", [] { noPlusInThePrompt(); }},
    {"typingDuringALoadKeepsTheDraft", [] { typingDuringALoadKeepsTheDraft(); }},
    {"severalPastesInFlight", [] { severalPastesInFlight(); }},
    {"trayStampsAreStillAndShowNoNames", [] { trayStampsAreStillAndShowNoNames(); }},
    {"commandsDuringUpload", [] { commandsDuringUpload(); commandsDuringUpload("", true); }},
    {"stopDuringUpload", [] {
        commandsDuringUpload("escape", false, true);
        commandsDuringUpload("other");
        commandsDuringUpload("/stop");
        commandsDuringUpload("/stop all", true);
        commandsDuringUpload("/stop", false, true);
        commandsDuringUpload("archive", false, true);
        // /restart is the stop's blank slate on the server, then a fresh driver: the window cancels that AI's uploads
        // as /stop does, after the worker returned and before it ran.
        commandsDuringUpload("/restart");
        commandsDuringUpload("/restart", false, true);
    }},
    {"sendCarriesTheLoadingOnesOver", [] { sendCarriesTheLoadingOnesOver(); }},
    {"sentImageStandsInFromTheCorner", [] { sentImageStandsInFromTheCorner(); }},
    {"pendingImagesAreTheirOwnBubbles", [] { pendingImagesAreTheirOwnBubbles(); }},
    {"queuedBubbleDashOutlineUniformAcrossSteps", [] { queuedBubbleDashOutlineUniformAcrossSteps(); }},
    {"attachmentsNeverWaitAndLoadOnce", [] { attachmentsNeverWaitAndLoadOnce(); }},
    {"problemStaysWithItsTab", [] { problemStaysWithItsTab(); }},
    {"failedSendLeavesTheNextBlip", [] { failedSendLeavesTheNextBlip(); }},
    {"escapeHidesAndCommandEscapeStops", [] { escapeHidesAndCommandEscapeStops(); }},
    {"forwardedCommandEscapeStops", [] { forwardedCommandEscapeStops(); }},
    {"typedStopTargetsActiveTurn", [] { typedStopTargetsActiveTurn(); }},
    {"quitCommandQuitsTheClientOnly", [] { quitCommandQuitsTheClientOnly(); }},
    {"escapeWindowedHidesNothing", [] { escapeWindowedHidesNothing(); }},
    {"escapeWhileComposingDoesNotHide", [] { escapeWhileComposingDoesNotHide(); }},
    {"everyBindingRunsOncePerPress", [] { everyBindingRunsOncePerPress(); }},
    {"heldHideKeyNeverFlickers", [] { heldHideKeyNeverFlickers(); }},
    {"dragMovesATab", [] { dragMovesATab(); }},
    {"clickBelowThresholdSelects", [] { clickBelowThresholdSelects(); }},
    {"clickSelectsATab", [] { clickSelectsATab(); }},
    {"savedOrderOnRelaunch", [] { savedOrderOnRelaunch(); }},
    {"escapeCancelsADrag", [] { escapeCancelsADrag(); }},
    {"draftAndScrollStayWithTheirAI", [] { draftAndScrollStayWithTheirAI(); }},
    {"dragWithOneTabDoesNothing", [] { dragWithOneTabDoesNothing(); }},
    {"insertionCaretAndPromptMargins", [] { insertionCaretAndPromptMargins(); }},
    {"emptyPromptAndTranscriptShowNoText", [] { emptyPromptAndTranscriptShowNoText(); }},
    {"promptIsARoundedBoxHoldingThePlus", [] { promptIsARoundedBoxHoldingThePlus(); }},
    {"promptSegmentTracksInsertionAndUsesHeadroom", [] { promptSegmentTracksInsertionAndUsesHeadroom(); }},
    {"newGlyphsFadeWithoutRelightingOldText", [] { newGlyphsFadeWithoutRelightingOldText(); }},
    {"aPromptShownFirstIsBoldInItsFirstFrame", [] { aPromptShownFirstIsBoldInItsFirstFrame(); }},
    {"noModelUnderThePrompt", [] { noModelUnderThePrompt(); }},
    {"switchNoticeBubble", [] { switchNoticeBubble(); }},
    {"switchRunIsOneBubble", [] { switchRunIsOneBubble(); }},
    {"compactionBubble", [] { compactionBubble(); }},
    {"compactionRunIsOneBubble", [] { compactionRunIsOneBubble(); }},
    {"nothingDrawsUnderTheScanner", [] { nothingDrawsUnderTheScanner(); }},
    {"compactionStyleIsPolicy", [] { compactionStyleIsPolicy(); }},
    {"noAttentionDotOnTabs", [] { noAttentionDotOnTabs(); }},
    {"driverErrorShowsItsDetailOneClickAway", [] { driverErrorShowsItsDetailOneClickAway(); }},
    {"namedBusBubbles", [] { namedBusBubbles(); }},
    {"transcriptEdgesAreShared", [] { transcriptEdgesAreShared(); }},
    {"copyMarkdownConversation", [] { copyMarkdownConversation(); }},
    {"aFingerDragSelectsNothing", [] { aFingerDragSelectsNothing(); }},
    {"checkMarkdownQuote", [] { Harness h; checkMarkdownQuote(h, false); }},
    {"outputParagraphSelection", [] { outputParagraphSelection(); }},
    {"quoteSelectionIntoPrompt", [] { quoteSelectionIntoPrompt(); }},
    {"busMessagesShowWhole", [] { busMessagesShowWhole(); }},
    {"copyButtons", [] { copyButtons(); }},
    {"findInTranscript", [] { findInTranscript(); }},
    {"listItemSelectionLeavesOutTheMarker", [] { listItemSelectionLeavesOutTheMarker(); }},
    {"markdownTablesKeepColumns", [] { markdownTablesKeepColumns(); }},
    {"markdownTableRowsMeetAndWrap", [] { markdownTableRowsMeetAndWrap(); }},
    {"markdownTablesSizeColumnsToContent", [] { markdownTablesSizeColumnsToContent(); }},
    {"markdownTablesKeepFormattingAndCopy", [] { markdownTablesKeepFormattingAndCopy(); }},
    {"markdownTablesFitANarrowWindow", [] { markdownTablesFitANarrowWindow(); }},
    {"usageReportBubble", [] { usageReportBubble(); }},
    {"markdownListsAndLinks", [] { markdownListsAndLinks(); }},
    {"replyParagraphsAndBulletsShareTheMeasure", [] { replyParagraphsAndBulletsShareTheMeasure(); }},
    {"replyMeasureLeavesCodeWholeAndTakesPlainReplies", [] { replyMeasureLeavesCodeWholeAndTakesPlainReplies(); }},
    {"replyOrphansInTheWindow", [] { replyOrphansInTheWindow(); }},
    {"replyOrphanBreakAddsNoLine", [] { replyOrphanBreakAddsNoLine(); }},
    {"longEntriesLayOutAsWhole", [] { longEntriesLayOutAsWhole(); }},
    {"promptShowsLinksAsTyped", [] { promptShowsLinksAsTyped(); }},
    {"toolLinesShowLinks", [] { toolLinesShowLinks(); }},
    {"longReplyFirstLineSitsOnTheBubble", [] { longReplyFirstLineSitsOnTheBubble(); }},
    {"longInlineCommandWrapsInTheReply", [] { longInlineCommandWrapsInTheReply(); }},
    {"personBubblesWrapFromTheRight", [] { personBubblesWrapFromTheRight(); }},
    {"sentBubblesBalanceTheirLines", [] { sentBubblesBalanceTheirLines(); }},
    {"sentQuoteBalancesWithItsReply", [] { sentQuoteBalancesWithItsReply(); }},
    {"longRunsEndWell", [] { longRunsEndWell(); }},
    {"sentQuoteGeometry", [] { sentQuoteGeometry(); }},
    {"capturedQuoteReflowsAndBalances", [] { capturedQuoteReflowsAndBalances(); }},
    {"sentTextDrawsNothingOfItsOwn", [] { sentTextDrawsNothingOfItsOwn(); }},
    {"sentBubblesBalanceShortWraps", [] { sentBubblesBalanceShortWraps(); }},
    {"sentBalanceMeasuresOnce", [] { sentBalanceMeasuresOnce(); }},
    {"workLinesClipAtReplyWidth", [] { workLinesClipAtReplyWidth(); }},
    {"mobileWidthFollowsLivePolicy", [] { mobileWidthFollowsLivePolicy(); }},
    {"warningsUseReplyWidthFromTheLeft", [] { warningsUseReplyWidthFromTheLeft(); }},
    {"conversationBubblesAndSignInCard", [] { conversationBubblesAndSignInCard(); }},
    {"signInCardInTheShippedMenu", [] { signInCardInTheShippedMenu(); }},
    {"signInCardWithOneAccount", [] { signInCardWithOneAccount(); }},
    {"overlayKeepsAllButTheBackgroundOpaque", [] { overlayKeepsAllButTheBackgroundOpaque(); }},
    {"longUnbrokenTextWraps", [] { longUnbrokenTextWraps(); }},
    {"noAIsShowsTheNotice", [] { noAIsShowsTheNotice(); }},
    {"primaryChatUsesTheOrdinaryComposer", [] { primaryChatUsesTheOrdinaryComposer(); }},
    {"commandEnterNudgesBeforeQueueEcho", [] { commandEnterNudgesBeforeQueueEcho(); }},
    {"sentWhileWorkingShowsQueuedThenTheSecondEnterNudges", [] { sentWhileWorkingShowsQueuedThenTheSecondEnterNudges(); }},
    {"goalShowsOnThePress", [] { goalShowsOnThePress(); }},
    {"stopShowsNoGreyAheadOfTheServer", [] { stopShowsNoGreyAheadOfTheServer(); }},
    {"copySoundsOncePerPress", [] { copySoundsOncePerPress(); }},
    {"refusedSendMakesNoBlip", [] { refusedSendMakesNoBlip(); }},
    {"busyStartsOnThePress", [] { busyStartsOnThePress(); }},
    {"replyImagesShowThroughTheServer", [] { replyImagesShowThroughTheServer(); }},
    {"imageDoubleClickQuotesTheImage", [] { imageDoubleClickQuotesTheImage(); }},
    {"imageMenuCopiesTheOriginal", [] { imageMenuCopiesTheOriginal(); }},
    {"imageCopyFlashesOnlyTheCopiedImage", [] { imageCopyFlashesOnlyTheCopiedImage(); }},
    {"selectionAcrossTheImageCopiesEveryFlavour", [] { selectionAcrossTheImageCopiesEveryFlavour(); }},
    {"imageLongPressCopiesOnTouch", [] { imageLongPressCopiesOnTouch(); }},
    {"longTranscriptDeclaresWhatIsInSight", [] { longTranscriptDeclaresWhatIsInSight(); }},
    {"promptCutKeepsWholeCharacters", [] { promptCutKeepsWholeCharacters(); }},
    {"promptRoomCountsTheSelection", [] { promptRoomCountsTheSelection(); }},
    {"cutLineStaysWithItsTabAndDraft", [] { cutLineStaysWithItsTabAndDraft(); }},
    {"scrollPastTheEndCountsTheLastItemOnce", [] { scrollPastTheEndCountsTheLastItemOnce(); }},
    {"scrolledUpKeepsItsPlaceAsHeightsAreMeasured", [] { scrolledUpKeepsItsPlaceAsHeightsAreMeasured(); }},
    {"phoneScroll", [] { appendsFollowAtTheBottomAndHoldAViewScrolledUp(0, "phone"); }},
    {"tabletScroll", [] { appendsFollowAtTheBottomAndHoldAViewScrolledUp(0, "pad"); }},
    {"appendsFollowAtTheBottomAndHoldAViewScrolledUp(0)", [] { appendsFollowAtTheBottomAndHoldAViewScrolledUp(0); }},
    {"appendsFollowAtTheBottomAndHoldAViewScrolledUp(3)", [] { appendsFollowAtTheBottomAndHoldAViewScrolledUp(3); }},
    {"toolLinesAreOneCompactLine", [] { toolLinesAreOneCompactLine(); }},
    {"workGroupsShowTheLatestThreeLines", [] { workGroupsShowTheLatestThreeLines(); }},
    {"aDoubleClickOnAWorkGroupQuotesEveryLine", [] { aDoubleClickOnAWorkGroupQuotesEveryLine(); }},
    {"aDoubleClickOnAWorkGroupDrawsNoPopup", [] { aDoubleClickOnAWorkGroupDrawsNoPopup(); }},
    {"aDoubleClickQuotesEveryKindOfBlock", [] { aDoubleClickQuotesEveryKindOfBlock(); }},
    {"hideModeKeepsOnlyProseKinds", [] { hideModeKeepsOnlyProseKinds(); }},
    {"hideModeClassificationIsPolicy", [] { hideModeClassificationIsPolicy(); }},
    {"peerTalkStockShowsProseAndHidesBusAndTools", [] { peerTalkStockShowsProseAndHidesBusAndTools(); }},
    {"commandAnswersShowInHideMode", [] { commandAnswersShowInHideMode(); }},
    {"commandHTogglesHideMode", [] { commandHTogglesHideMode(); }},
    {"hideModeDoesNotShuffleWhenNothingVisibleChanges", [] { hideModeDoesNotShuffleWhenNothingVisibleChanges(); }},
    {"hideModeKeepsTheTopEntryInPlace", [] { hideModeKeepsTheTopEntryInPlace(); }},
    {"hideModeChangesWithoutFlicker", [] { hideModeChangesWithoutFlicker(); }, true},
    {"aReplyCutByATakenMessageDrawsWhole", [] { aReplyCutByATakenMessageDrawsWhole(); }},
    {"markupCutByATakenMessageDrawsWhole", [] { markupCutByATakenMessageDrawsWhole(); }},
    {"aLinkCompletingLateDoesNotJump", [] { aLinkCompletingLateDoesNotJump(); }, true},
    {"growingTextShowsAfterTheTranscript", [] { growingTextShowsAfterTheTranscript(); }},
    {"stateCursorUnderTheLastText", [] { stateCursorUnderTheLastText(); }},
    {"lostDrawsTheOutlineNotTheIdleSquare", [] { lostDrawsTheOutlineNotTheIdleSquare(); }},
    {"stateCursorChangesNeverFlicker", [] { stateCursorChangesNeverFlicker(); }},
    {"scannerDecaySettingIsDrawn", [] { scannerDecaySettingIsDrawn(); }},
    {"scannerPipsComeAndGoWhole", [] { scannerPipsComeAndGoWhole(); }, true},
    {"scannerCountThatComesAndGoesDrawsNothing", [] { scannerCountThatComesAndGoesDrawsNothing(); }, true},
    {"scannerAwayKeepsTheHold", [] { scannerAwayKeepsTheHold(); }},
    {"scannerKeepsItsTimeAcrossTabs", [] { scannerKeepsItsTimeAcrossTabs(); }},
    {"scannerLampsGlowWithTheirLight", [] { scannerLampsGlowWithTheirLight(); }},
    {"scannerGlowPixelsAroundTheLitLamps", [] { scannerGlowPixelsAroundTheLitLamps(); }},
    {"glowMovesNothing", [] { glowMovesNothing(); }},
    {"cursorsGlow", [] { cursorsGlow(); }},
    {"caretIsTheBluePipOutOfPhase", [] { caretIsTheBluePipOutOfPhase(); }},
    {"caretPixelsAreOutOfPhase", [] { caretPixelsAreOutOfPhase(); }},
    {"glowSettingsAreDrawn", [] { glowSettingsAreDrawn(); }},
    {"compactToolLabelsKeepTheirSourceEntries", [] { compactToolLabelsKeepTheirSourceEntries(); }},
    {"nativeBusSendIsPrivateInHistory", [] { nativeBusSendIsPrivateInHistory(); }},
    {"scannerHasPromptPadding", [] { scannerHasPromptPadding(); }},
    {"promptTextStartsOnTheAIEdge", [] { promptTextStartsOnTheAIEdge(); }},
    {"sendingKeepsBubbleOnScannerRow", [] { sendingKeepsBubbleOnScannerRow(); }},
    {"nothingAroundTheOpenPrompt", [] { nothingAroundTheOpenPrompt(); }},
    {"commandTAddsAndShowsATerminal", [] { commandTAddsAndShowsATerminal(); }},
    {"commandWOnAAIDoesNothing", [] { commandWOnAAIDoesNothing(); }},
    {"commandWClosesTheTerminal", [] { commandWClosesTheTerminal(); }},
    {"commandShiftTReopensTheClosedTerminal", [] { commandShiftTReopensTheClosedTerminal(); }},
    {"commandShiftTReopensNewestFirst", [] { commandShiftTReopensNewestFirst(); }},
    {"aClosedTerminalEndsAfterItsGrace", [] { aClosedTerminalEndsAfterItsGrace(); }},
    {"aKeptShellThatEndsIsNotReopened", [] { aKeptShellThatEndsIsNotReopened(); }},
    {"undoCloseOffEndsAtOnce", [] { undoCloseOffEndsAtOnce(); }},
    {"theKeptCountIsTheAnswers", [] { theKeptCountIsTheAnswers(); }},
    {"commandWDrainsTheConsoleGroup", [] { commandWDrainsTheConsoleGroup(); }},
    {"anEndedTerminalElsewhereKeepsTheSelection", [] { anEndedTerminalElsewhereKeepsTheSelection(); }},
    {"escapeOnATerminalHidesNothing", [] { escapeOnATerminalHidesNothing(); }},
    {"hiddenTerminalsAreServiced", [] { hiddenTerminalsAreServiced(); }},
    {"aTerminalTakesTheFocusFromTheAITabBefore", [] { aTerminalTakesTheFocusFromTheAITabBefore(); }},
    {"anEndedTerminalCloses", [] { anEndedTerminalCloses(); }},
    {"aTerminalThatCannotStartLeavesNoTab", [] { aTerminalThatCannotStartLeavesNoTab(); }},
    {"aTerminalWithNoShellShowsItsLine", [] { aTerminalWithNoShellShowsItsLine(); }},
    {"dragsStayInTheirZone", [] { dragsStayInTheirZone(); }},
    {"slashRestartRestartsTheWindowOnly", [] { slashRestartRestartsTheWindowOnly(); }},
    {"oldRulesRestartIsTheAIs", [] { oldRulesRestartIsTheAIs(); }},
    {"stopAndRestartOutrunThePolicy", [] { stopAndRestartOutrunThePolicy(); }},
    {"restartKeepsTheWindowsHeldBubbleAndDrafts", [] { restartKeepsTheWindowsHeldBubbleAndDrafts(); }},
    {"helpIsASheet", [] { helpIsASheet(); }},
    {"scannerTwoThirdsAndGreyOverflowPill", [] { scannerTwoThirdsAndGreyOverflowPill(); }},
};
constexpr std::size_t kInputCaseCount = sizeof(kInputCases) / sizeof(kInputCases[0]);

// Which cases a run takes: every one, the fast ones of a shard, or the slow ones.
enum class CaseRun { All, Shard, Slow };

int runCases(CaseRun which, std::size_t shard = 0, std::size_t shards = 1) {
    std::size_t ran = 0, fast = 0;
    for (const auto& c : kInputCases) {
        const bool take = which == CaseRun::All || (which == CaseRun::Slow && c.slow) ||
            (which == CaseRun::Shard && !c.slow && fast % shards == shard);
        if (!c.slow) ++fast;
        if (!take) continue;
        c.run();
        ++ran;
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    if (ran == 0) {
        std::fprintf(stderr, "no case ran\n");
        return 1;
    }
    std::printf("window input tests passed: %zu cases\n", ran);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 4 && std::string_view(argv[3]).ends_with("/UploadOrderTraceData.tla")) {
        std::ofstream trace(argv[3]);
        trace << "---- MODULE UploadOrderTraceData ----\nTrace == <<\n";
        commandsDuringUpload("/stop", false, std::string_view(argv[1]) == "1", &trace);
        trace << "\n>>\n====\n";
        trace.close();
        return failures || !trace ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--list") {
        for (const auto& c : kInputCases) std::printf("%s%s\n", c.name, c.slow ? " slow" : "");
        return 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--slow") return runCases(CaseRun::Slow);
    // One case by its name (--list), for a run by hand.
    if (argc == 3 && std::string(argv[1]) == "--case") {
        for (const auto& c : kInputCases) {
            if (std::string(c.name) != argv[2]) continue;
            c.run();
            if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
            return failures ? 1 : 0;
        }
        std::fprintf(stderr, "--case %s: no such case (--list)\n", argv[2]);
        return 2;
    }
    if (argc == 3 && std::string(argv[1]) == "--shard") {
        unsigned k = 0, n = 0;
        char rest = 0;
        if (std::sscanf(argv[2], "%u/%u%c", &k, &n, &rest) != 2 || n == 0 || k >= n || n > kInputCaseCount) {
            std::fprintf(stderr, "--shard %s: give K/N, 0 <= K < N <= %zu\n", argv[2], kInputCaseCount);
            return 2;
        }
        return runCases(CaseRun::Shard, k, n);
    }
    if (argc == 3 && std::string(argv[1]) == "--stella-shot") return stellaShot(argv[2]);
    if (argc == 2 && std::string(argv[1]) == "--long-entries") { longEntriesLayOutAsWhole(); if (failures) std::fprintf(stderr, "%d checks failed\n", failures); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--reply-orphans") { replyOrphansInTheWindow(); replyOrphanBreakAddsNoLine(); if (failures) std::fprintf(stderr, "%d checks failed\n", failures); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--bubble-widths") {
        personBubblesWrapFromTheRight();
        desktopRepliesWrapAtTwoThirds();
        mobileWidthFollowsLivePolicy();
        warningsUseReplyWidthFromTheLeft();
        workLinesClipAtReplyWidth();
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--balanced-bubbles") { sentBubblesBalanceTheirLines(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--quote-bubbles") { sentQuoteBalancesWithItsReply(); longRunsEndWell(); sentQuoteGeometry(); capturedQuoteReflowsAndBalances(); sentTextDrawsNothingOfItsOwn(); if (failures) std::fprintf(stderr, "%d checks failed\n", failures); return failures ? 1 : 0; }
    if (argc == 3 && std::string(argv[1]) == "--balanced-shot") return balancedShot(argv[2]);
    if ((argc == 3 || argc == 4) && std::string(argv[1]) == "--quote-shot")
        return quoteShot(argv[2], argc == 4 ? std::strtof(argv[3], nullptr) : 1600.f);
    if (argc == 2 && std::string(argv[1]) == "--reply-measure") { replyParagraphsAndBulletsShareTheMeasure(); replyMeasureLeavesCodeWholeAndTakesPlainReplies(); if (failures) std::fprintf(stderr, "%d checks failed\n", failures); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--balance") { sentBubblesBalanceShortWraps(); sentBalanceMeasuresOnce(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--sent-image") { sentImageStandsInFromTheCorner(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--image-quote-copy") {
        imageDoubleClickQuotesTheImage();
        imageMenuCopiesTheOriginal();
        imageCopyFlashesOnlyTheCopiedImage();
        selectionAcrossTheImageCopiesEveryFlavour();
        imageLongPressCopiesOnTouch();
        if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--image-bubbles") {
        sentImageStandsInFromTheCorner();
        pendingImagesAreTheirOwnBubbles();
        if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--attachments-once") { attachmentsNeverWaitAndLoadOnce(); if (failures) std::fprintf(stderr, "%d checks failed\n", failures); return failures ? 1 : 0; }
    if (argc == 3 && std::string(argv[1]) == "--prompt-shot") return promptShot(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--quote-gap-shot") return quoteGapShot(argv[2]);
    if (argc == 4 && std::string(argv[1]) == "--markdown-spacing-shot") return markdownSpacingShot(argv[2], argv[3]);
    if (argc == 2 && std::string(argv[1]) == "--markdown-spacing") {
        markdownHeadingsHoldTheirContent();
        if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
        return failures ? 1 : 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--prompt-markdown-shot") return promptMarkdownShot(argv[2]);
    if (argc == 4 && std::string(argv[1]) == "--prompt-markdown-shot") return promptMarkdownShot(argv[2], std::atoi(argv[3]));
    if (argc == 4 && std::string(argv[1]) == "--draft-shot") return draftShot(argv[2], argv[3]);
    if (argc == 5 && std::string(argv[1]) == "--draft-shot") return draftShot(argv[2], argv[3], std::strtof(argv[4], nullptr));
    if (argc == 2 && std::string(argv[1]) == "--prompt-markdown-cost") return promptMarkdownCost();
    if (argc == 2 && std::string(argv[1]) == "--prompt-markdown") {
        promptShowsMarkdownAsTyped();
        promptDrawsEmphasisAsTyped();
        promptEmphasisLeavesTheRestInTheNormalInk();
        promptCaretStaysOnTheLineAfterASpan();
        promptFacesMatchTheBubble();
        promptHidesOnlyWhatTheBubbleParses();
        promptCodeDoesNotJump();
        promptMarkersShowWhileEditingThere();
        promptParsesOncePerText();
        promptStylesAtMostItsSpanBound();
        promptMarkdownLeavesQuotesImagesAndPastesAlone();
        if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
        return failures ? 1 : 0;
    }
    if (argc == 4 && std::string(argv[1]) == "--prompt-quote-shot") return promptQuoteShot(argv[2], argv[3]);
    if (argc == 4 && std::string(argv[1]) == "--transcript-quote-shot") return transcriptQuoteShot(argv[2], argv[3]);
    if (argc == 2 && std::string(argv[1]) == "--sent-weight") {
        personTextIsTheRegularWeight();
        if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--prompt-quotes") {
        promptQuoteRendersAsAQuote();
        promptQuoteDeletesWhole();
        promptArrowsStepOverAQuote();
        promptQuoteSendsTheSameBytes();
        promptQuotesKeepTheirOrder();
        transcriptQuoteIsABarNotABox();
        transcriptQuoteLooksLikeThePrompts();
        quoteTextIsTheRegularWeight();
        quoteBarStandsOnTheTextEdge();
        quoteLinesAreSpacedAsBodyText();
        quoteStandsOneGapFromItsText();
        if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
        return failures ? 1 : 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--edges-shot") return edgesShot(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--align-shot") return alignShot(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--cursor-states-shot") return cursorStatesShot(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--glow-shot") return glowShot(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--pip-phase-shot") return pipPhaseShot(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--scanner-shot") return scannerShot(argv[2]);
    if (argc >= 3 && std::string(argv[1]) == "--scanner-frames") return scannerFrames(argc, argv);
    if (argc == 3 && std::string(argv[1]) == "--nudge-shot") return nudgeShot(argv[2]);
    if ((argc == 3 || argc == 4) && std::string(argv[1]) == "--queue-shot") return queueShot(argv[2], argc == 4);
    if (argc == 3 && std::string(argv[1]) == "--held-paragraphs-shot") return heldParagraphsShot(argv[2]);
    if (argc == 2 && std::string(argv[1]) == "--nudge") { commandEnterNudgesBeforeQueueEcho(); emptyEnterWhileWorkingTakesTheQueue(); emptyEnterNudgeFlashesTheScanner(); idleNudgeFlashesTheStoppedCell(); sentWhileWorkingShowsQueuedThenTheSecondEnterNudges(); if (failures) std::fprintf(stderr, "%d checks failed\n", failures); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--immediate") {
        goalShowsOnThePress();
        stopShowsNoGreyAheadOfTheServer();
        copySoundsOncePerPress();
        refusedSendMakesNoBlip();
        busyStartsOnThePress();
        if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
        return failures ? 1 : 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--scanner-blip-shot") return scannerBlipShot(argv[2]);
    if (argc == 2 && std::string(argv[1]) == "--glow") {
        scannerLampsGlowWithTheirLight();
        scannerGlowPixelsAroundTheLitLamps();
        glowMovesNothing();
        cursorsGlow();
        caretIsTheBluePipOutOfPhase();
        caretPixelsAreOutOfPhase();
        glowSettingsAreDrawn();
        if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--scanner") {
        midTurnNoticeOrdersBelowDisplayedGrowingText();
        scannerTwoThirdsAndGreyOverflowPill();
        scannerDecaySettingIsDrawn();
        scannerPipsComeAndGoWhole();
        scannerCountThatComesAndGoesDrawsNothing();
        scannerAwayKeepsTheHold();
        scannerKeepsItsTimeAcrossTabs();
        return failures ? 1 : 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--pips-shot") return pipsShot(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--usage-card-shot") return usageCardShot(argv[2]);
    if (argc == 2 && std::string(argv[1]) == "--usage-card") {
        usageCardDrawsTheLockedLines();
        if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--profile-knobs") {
        profileKnobsReachTheWindow();
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--out-of-credits") {
        outOfCreditsBubbleShowsInHideMode();
        switchChecksCreditsFrameByFrame();
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--cursor-states") {
        lostDrawsTheOutlineNotTheIdleSquare();
        stateCursorChangesNeverFlicker();
        return failures ? 1 : 0;
    }
#ifdef NEXUS_TAKE_QUEUE_SHOT
    if (argc == 3 && std::string(argv[1]) == "--take-queue-shot") return takeQueueShot(argv[2]);
#endif
    if (argc == 3 && std::string(argv[1]) == "--hide-shot") return hideShot(argv[2]);
    if (argc == 3 && std::string(argv[1]) == "--tables-shot") return tablesShot(argv[2]);
    if (argc == 2 && std::string(argv[1]) == "--tables") {
        markdownTablesKeepColumns();
        markdownTableRowsMeetAndWrap();
        markdownTablesSizeColumnsToContent();
        markdownTablesKeepFormattingAndCopy();
        markdownTablesFitANarrowWindow();
        return failures ? 1 : 0;
    }
    if (argc == 3 && std::string(argv[1]) == "--work-shot") return workShot(argv[2]);
    if (argc == 2 && std::string(argv[1]) == "--work") {
        workGroupsShowTheLatestThreeLines();
        aDoubleClickOnAWorkGroupQuotesEveryLine();
        aDoubleClickOnAWorkGroupDrawsNoPopup();
        aDoubleClickQuotesEveryKindOfBlock();
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--cut-replies") {
        aReplyCutByATakenMessageDrawsWhole();
        markupCutByATakenMessageDrawsWhole();
        aLinkCompletingLateDoesNotJump();
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--peer") {
        peerTalkStockShowsProseAndHidesBusAndTools();
        peerTalkHiddenShowsNothing();
        peerShownDecides();
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--hide") {
        hideModeKeepsOnlyProseKinds();
        hideModeClassificationIsPolicy();
        peerTalkStockShowsProseAndHidesBusAndTools();
        commandAnswersShowInHideMode();
        commandHTogglesHideMode();
        hideModeDoesNotShuffleWhenNothingVisibleChanges();
        hideModeKeepsTheTopEntryInPlace();
        hideModeChangesWithoutFlicker();
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--reload") { commandRReloadsOnlyTheDashboard(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--align") { promptTextStartsOnTheAIEdge(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--reply-band") { longReplyFirstLineSitsOnTheBubble(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--edges") { transcriptEdgesAreShared(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--notch") { notchAwareHeader(); narrowHeader(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--no-ais") { noAIsShowsTheNotice(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--problem-tab") { problemStaysWithItsTab(); return failures ? 1 : 0; }
    if ((argc == 2 || argc == 3) && std::string(argv[1]) == "--header-line") {
        headerSeparatorIsOneUniformLine(argc == 3 ? argv[2] : nullptr);
        return failures ? 1 : 0;
    }
    if (argc == 2 && std::string(argv[1]) == "--compact-header") { compactHeader(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--system-clock") { noClockWhereTheSystemShowsIt(); return failures ? 1 : 0; }
    if (argc == 4 && std::string(argv[1]) == "--ui-config") { idlePulseAndConfiguration(argv[2], argv[3]); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--list-select") { listItemSelectionLeavesOutTheMarker(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--goal") { activeGoalOverlay(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--clean-notices") { cleanNoticePresentation(); return failures ? 1 : 0; }
    if (argc == 2 && std::string(argv[1]) == "--prompt-follow") { promptReturnsToLatest(); return failures ? 1 : 0; }
    if ((argc == 3 || argc == 4) && std::string(argv[1]) == "--centered-accounts") {
        Harness h = withSprint(1);
        h.view.application->watch(argv[2]);
        test::FakeLink link;
        FrameHost host;
        host.model = &h.model;
        host.view = &h.view;
        host.connect(&link, "localhost");
        const auto publish = [&](const std::string& name, uint64_t ack, bool signedOut = false) {
            auto session = std::make_shared<sync::SessionView>();
            session->id = 17;
            session->info = {"f1", "codex", name, "model-a", ""};
            session->info.catalog = R"({"default":"model-a","models":{"model-a":["low","high"],"model-b":["high"]}})";
            if (signedOut) session->entries.push_back(std::make_shared<sync::SessionEntry>(
                EntryKind::Notice, "Signed out of b in nexus."));
            link.state.phase = sync::LinkPhase::Connected;
            link.state.loopback = true;
            link.state.sessions = sync::Sessions({session});
            link.state.sessions.setDashboards({{"Dashboard", "http://dashboard.test/"}});   // the harness's, from the server
            link.state.sessions.setAIs({{"f1", {{"a", "A", false, "a@example.test"},
                {"b", "B", signedOut, "b@example.test"}, {"c", "C", true, "c@example.test"}}, true}, {"f2", {}, true}});
            link.state.sessions.setNextAction(ack);
            link.changed = true;
            host.pollLink();
            h.frame();
        };
        publish("b", 1);
        h.commandDigit(2);
        const auto beforeChoices = link.sent.size();
        h.type("/model");
        h.enter();
        h.frame();
        CHECK(h.view.choiceKind == "model" && h.view.accountRows.size() == 2 && link.sent.size() == beforeChoices);
        CHECK(near(fillOf(h, prLayoutNodePreviousSibling(h.tree, prLayoutNodeParent(h.tree, h.view.accountMenu))).a, 0.5f));
        CHECK(prUiFocus(h.ui) == h.view.accountRows.front());
        CHECK(host.event(textEvent(PrAppEventKind_Paste, {"stray text", 10})));
        CHECK(h.active().draft.empty());
        h.key(PrAppKey_Down, PrAppKeyCode_ArrowDown);
        h.frame();
        CHECK(h.view.choiceValue == "model-b");
        h.enter();
        h.frame();
        CHECK(h.view.choiceKind.empty() && !link.sent.empty() && link.sent.back().text == "/model model-b");
        h.type("/effort");
        h.enter();
        h.frame();
        // The /model sent shows from its press (ac50e98d), before the server takes it: the effort picker offers
        // model-b's efforts, "high" alone.
        CHECK(h.view.choiceKind == "effort" && h.view.accountRows.size() == 1);
        CHECK(near(fillOf(h, prLayoutNodePreviousSibling(h.tree, prLayoutNodeParent(h.tree, h.view.accountMenu))).a, 0.5f));
        CHECK(prUiFocus(h.ui) == h.view.accountRows.front());
        CHECK(host.event(textEvent(PrAppEventKind_Paste, {"stray text", 10})));
        CHECK(h.active().draft.empty());
        h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        h.frame();
        CHECK(h.view.choiceKind.empty() && h.hides == 0 && prUiFocus(h.ui) == h.view.prompt);
        h.type("/model model-");
        h.key(PrAppKey_Tab, PrAppKeyCode_Tab);
        h.frame();
        CHECK(h.active().draft == "/model model-a");
        h.key(PrAppKey_Tab, PrAppKeyCode_Tab);
        h.frame();
        CHECK(h.active().draft == "/model model-b");
        h.enter();
        h.frame();
        CHECK(!link.sent.empty() && link.sent.back().text == "/model model-b");
        h.type("/effort h");
        h.key(PrAppKey_Tab, PrAppKeyCode_Tab);
        h.frame();
        CHECK(h.active().draft == "/effort high");
        h.enter();
        h.frame();
        CHECK(!link.sent.empty() && link.sent.back().text == "/effort high");
        // Command-M opens the model picker over a draft, which stays; a repeat steps to the next model; Enter applies
        // it as /model, and the draft comes back. Command-E opens the effort picker; Escape leaves the draft as it was.
        h.type("keep this");
        h.key('M', PrAppKeyCode_KeyM, style::kCommand);
        h.frame();
        CHECK(h.view.choiceKind == "model" && h.active().draft == "keep this");
        // The picker opens on model-b, the model sent (shown from its press); a repeat steps on, wrapping to model-a.
        h.key('M', PrAppKeyCode_KeyM, style::kCommand);
        h.frame();
        CHECK(h.view.choiceValue == "model-a");
        h.enter();
        h.frame();
        CHECK(h.view.choiceKind.empty() && !link.sent.empty() && link.sent.back().text == "/model model-a");
        CHECK(h.active().draft == "keep this");
        h.key('E', PrAppKeyCode_KeyE, style::kCommand);
        h.frame();
        CHECK(h.view.choiceKind == "effort" && h.active().draft == "keep this");
        h.key('M', PrAppKeyCode_KeyM, style::kCommand);
        h.frame();
        CHECK(h.view.choiceKind == "model");
        h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        h.frame();
        CHECK(h.view.choiceKind.empty() && h.hides == 0 && h.active().draft == "keep this");
        h.model.set_draft(h.model.active(), {});
        // /close closes at once, never asking (Glenn, 2026-12-08); on the AI's one session it does what /clear does:
        // /clear goes up as the person's text to the session, nothing else is sent, and the prompt is left empty.
        h.type("/close");
        const auto beforeClose = link.sent.size();
        h.enter();
        h.frame();
        CHECK(link.sent.size() == beforeClose + 1);
        if (link.sent.size() == beforeClose + 1)
            CHECK(link.sent[beforeClose].kind == sync::ActionKind::Send && link.sent[beforeClose].session == 17 &&
                  link.sent[beforeClose].text == "/clear");
        CHECK(h.active().draft.empty());
        CHECK(h.look.prompt.width == 98 && h.view.windowApp.centeredAccounts && h.look.transcriptStyle.glyphPeak == 3);
        link.sent.clear();
        h.type("first held");
        h.enter();
        h.frame();
        CHECK(link.sent.empty() && h.active().draft.empty() && h.active().held == "first held");
        h.type("second held");
        h.enter();
        h.frame();
        CHECK(h.active().held == "first held\n\nsecond held" && link.sent.empty());
        h.type("current last");
        h.key(PrAppKey_Enter, PrAppKeyCode_Enter, style::kCommand);
        h.frame();
        CHECK(link.sent.size() == 1 && link.sent[0].text == "first held\n\nsecond held\n\ncurrent last");
        h.type("another held");
        h.enter();
        h.enter();
        h.frame();
        CHECK(link.sent.size() == 2 && link.sent.back().text == "another held" && h.active().held.empty());
        h.type("first unsent");
        h.enter();
        h.type("second unsent");
        h.enter();
        h.type("keep working");
        h.key(PrAppKey_Enter, PrAppKeyCode_Enter, PrAppModifierFlag_Shift);
        h.type("second line");
        prUiTextEditSetSelection(h.ui, h.view.prompt, {3, 3});
        const auto beforeClear = link.sent.size();
        h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace, style::kCommand);
        h.frame();
        CHECK(h.active().draft.empty() && h.active().held.empty() && link.sent.size() == beforeClear && prUiFocus(h.ui) == h.view.prompt);
        h.type("draft");
        link.sent.clear();
        const auto down = [&](PrAppModifierFlags mods) {
            h.key(PrAppKey_Down, PrAppKeyCode_ArrowDown, mods);
            h.frame();
        };
        down(style::kCommand);
        CHECK(h.view.accountPicker && h.view.accountPicker->highlighted == 1);
        CHECK(h.hasText(h.tabs()[h.model.active()], "F1") && h.view.accountAnchor == kPrLayoutNodeNone);
        CHECK(h.view.accountRows.size() == 3);
        if (h.view.accountRows.size() != 3) return 1;
        for (unsigned i = 0; i < 3; ++i)
            CHECK(h.hasText(h.view.accountRows[i], std::string(1, static_cast<char>('a' + i)) + "@example.test"));
        const auto menu = h.bounds(h.view.accountMenu);
        CHECK(std::abs((menu.left + menu.right) / 2 - h.extent.x / 2) < 2);
        CHECK(std::abs((menu.top + menu.bottom - h.extent.y) / 2) < 2);
        CHECK(colorMatches(fillOf(h, h.view.accountMenu), h.look.messageCard.fill));
        down(style::kCommand);
        CHECK(h.view.accountPicker && h.view.accountPicker->highlighted == 2 && link.sent.empty());
        CHECK(near(h.bounds(h.view.accountMenu).left, menu.left) && near(h.bounds(h.view.accountMenu).right, menu.right));
        h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        h.frame();
        h.type(" kept");
        CHECK(!h.view.accountPicker && h.hides == 0 && h.active().draft == "draft kept" && link.sent.empty());
        down(style::kCommand);
        down(style::kCommand);
        h.enter();
        h.frame();
        CHECK(link.sent.size() == 1 && link.sent[0].kind == sync::ActionKind::SignInClaim &&
              link.sent[0].account == "c" && link.sent[0].session == 17);
        publish("c", link.sent.size() + 1, true);
        CHECK(!h.view.accountPicker && h.view.accountRows.size() == 3);
        CHECK(h.hasText(h.view.accountMenu, "Account") && !h.hasText(h.view.accountMenu, "Please sign in"));
        CHECK(h.view.transcript != kPrLayoutNodeNone);
        CHECK(h.hasText(h.view.accountMenu, "c@example.test"));
        h.view.askedTextSteps = 3;
        h.frame();
        const float lineHeight = h.kit->theme.types[PrKitTextRole_Body].lineHeight;
        CHECK(h.kit->theme.types[PrKitTextRole_Strong].weight == 700);
        const float rowOpacity = fillOf(h, h.view.accountRows[2]).a;
        CHECK(rowOpacity > 0.4f && rowOpacity < 0.85f);  // half-opacity selection plus its SDR pulse and flash
        checkTextPaint(h, "a@example.test", h.look.messageCard.ink, h.look.messageCard.fill);
        const auto card = h.bounds(h.view.accountMenu);
        CHECK(std::abs((card.top + card.bottom - h.extent.y) / 2) < 2);
        const auto selectedRow = h.bounds(h.view.accountRows[2]);
        CHECK(selectedRow.left - card.left < 0.25f * lineHeight);
        CHECK(card.right - selectedRow.right < 0.25f * lineHeight);
        const auto backdrop = h.bounds(prLayoutNodeFirstChild(h.tree, h.view.accountMenu));
        const float extra = (card.bottom - card.top) * h.look.messageCard.verticalExtension / 100;
        CHECK(near(card.top - backdrop.top, extra) && near(backdrop.bottom - card.bottom, extra));
        const float extension = (card.right - card.left) * h.look.messageCard.sideExtension / 100;
        CHECK(std::abs(card.left - backdrop.left - extension) < 2);
        CHECK(std::abs(backdrop.right - card.right - extension) < 2);

        const auto otherAI = h.centre(h.tabs()[2]);
        // The menu's layer is the whole window (centreOverWholeWindow: every modal centred over the entire window) and
        // passes the pointer through to the strip; the dim behind it starts below the strip, so the other AI's tab
        // stays in sight and takes the click below.
        const auto layer = h.bounds(prLayoutNodeParent(h.tree, h.view.accountMenu));
        const auto dim = h.bounds(prLayoutNodePreviousSibling(h.tree, prLayoutNodeParent(h.tree, h.view.accountMenu)));
        CHECK(layer.top <= 0.5f && layer.left <= 0.5f && layer.bottom >= h.extent.y - 0.5f && layer.right >= h.extent.x - 0.5f);
        CHECK(dim.top >= h.bounds(h.tabs()[2]).bottom);
        h.pointer(PrAppEventKind_PointerDown, otherAI);
        h.pointer(PrAppEventKind_PointerUp, otherAI);
        h.frame();
        CHECK(h.active().name == "f2" && h.view.accountMenu == kPrLayoutNodeNone);
        h.commandDigit(2);
        h.frame();
        auto previous = h.bounds(h.findText(h.view.accountMenu, "Account"));
        for (auto row : h.view.accountRows) {
            const auto bounds = h.bounds(row);
            CHECK(bounds.bottom - bounds.top >= 1.4f * lineHeight);
            CHECK(bounds.top - previous.bottom >= 0.1f * lineHeight);
            previous = bounds;
        }
        const auto sent = link.sent.size();
        h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        h.frame();
        CHECK(h.view.accountMenu == kPrLayoutNodeNone && h.hides == 0 && prUiFocus(h.ui) == h.view.prompt);
        h.type(" again");
        h.enter();
        h.frame();
        CHECK(h.hasText(h.view.accountMenu, "Account") && !h.hasText(h.view.accountMenu, "Please sign in"));
        CHECK(h.view.transcript != kPrLayoutNodeNone);
        CHECK(link.sent.size() == sent && h.active().draft == "draft kept again");
        // The card carries no status text (Glenn, 2026-12-01: "Stop showing me status text in the popup"): a sign-in's
        // failure is a notice in the conversation, never a caption in the card.
        const std::string failure = "Could not sign in to c@example.test. You signed in to Claude as other@example.test, "
                                    "and no account here has that email.";
        h.model.append(h.model.active(), {EntryKind::Notice, failure});
        h.model.append(h.model.active(), {EntryKind::Notice, "c needs signing in: try again"});
        h.frame();
        CHECK(h.view.accountMenu != kPrLayoutNodeNone && !h.hasText(h.view.accountMenu, failure));
        CHECK(!h.hasText(h.view.accountMenu, "Could not sign in") && !h.hasText(h.view.accountMenu, "Signing in to"));
        h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace, style::kCommand);
        h.frame();
        CHECK(h.active().draft == "draft kept again" && h.view.accountMenu != kPrLayoutNodeNone);
        h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        h.frame();
        h.key(PrAppKey_Backspace, PrAppKeyCode_Backspace, style::kCommand);
        h.frame();
        h.type("/account");
        h.enter();
        h.frame();
        // /account opens the account card of the account menu, never the account picker.
        CHECK(h.active().draft.empty() && !h.view.accountPicker);
        CHECK(h.view.accounts.dialog == AccountMenuView::Dialog::Select);
        CHECK(link.sent.size() == sent);
        const int hidesBeforeEscape = h.hides;
        h.key(PrAppKey_Escape, PrAppKeyCode_Escape);
        h.frame();
        // Escape is the dialog's: it closes, the overlay stays, and the prompt has the focus again.
        CHECK(h.view.accounts.dialog == AccountMenuView::Dialog::None && h.hides == hidesBeforeEscape);
        CHECK(prUiFocus(h.ui) == h.view.prompt);
        h.type("/help");
        h.enter();
        h.frame();
        CHECK(h.active().draft.empty() && link.sent.size() == sent);
        CHECK(h.view.transcript != kPrLayoutNodeNone && h.view.accountMenu == kPrLayoutNodeNone);
        CHECK(h.view.help.open);
        CHECK(helpText(h.view.help.sheet).find("Hide or show AI chatter") != std::string::npos);
        CHECK(helpText(h.view.help.sheet).find("Open terminal") != std::string::npos);
        CHECK(helpText(h.view.help.sheet).find("/account <email>") != std::string::npos);
        CHECK(h.hasText(h.view.help.layer, "Essentials") && h.hasText(h.view.help.layer, "/goal <text>"));
        closeHelp(h.view);   // as Escape does (FrameHost: test_help_overlay.cpp)
        h.frame();
        h.model.append(h.model.active(), {EntryKind::Notice, "local history"});
        h.model.set_draft(h.model.active(), "/clear");
        h.frame();
        h.enter();
        h.frame();
        CHECK(link.sent.size() == sent && h.active().draft.empty() && h.active().transcript.empty());
        CHECK(h.view.accountMenu == kPrLayoutNodeNone && prUiFocus(h.ui) == h.view.prompt);
        down(style::kCommand);
        CHECK(h.view.accountPicker && h.view.accountPicker->highlighted == 2);
        if (argc == 4) {
            CHECK(h.rewriteWatched(argv[3], argv[2]));
            CHECK(h.hasText(h.tabs()[h.model.active()], "Session"));
            h.frame();
            CHECK(h.look.tabs.fill == 0x112233 && h.look.tabs.selectedWeight == 500);
            CHECK(h.look.prompt.caretHeight == 18 && h.look.prompt.caretAspect == 0.75f && h.look.prompt.caretSeconds == 2);
            CHECK(h.look.prompt.caretCurve.size() == 4);
            CHECK(h.look.prompt.caretCurve.at(1).second == 0);
            CHECK(h.look.transcriptStyle.scannerCurve.size() == 3);
            CHECK(h.look.transcriptStyle.scannerCurve.front().second == 1);
            CHECK(h.look.transcriptStyle.scannerGap == 8);
            CHECK(h.look.prompt.fill == 0x221144 && h.look.prompt.width == 72 );
            CHECK(h.look.messageCard.fill == 0x223344 && h.look.messageCard.selectorWidthEm == 19);
            std::string error;
            const auto hotkey = overlayBinding(*h.view.application, error);
            CHECK(error.empty() && hotkey.code == PrAppKeyCode_KeyJ && hotkey.modifiers == (style::kCommand | PrAppModifierFlag_Shift));
            CHECK(h.view.accountRows.size() == 1 && h.hasText(h.view.accountMenu, "Use my work account"));
            h.key(PrAppKey('K'), PrAppKeyCode_KeyK, style::kCommand);
            h.frame();
            CHECK(link.sent.size() == sent + 1 && link.sent.back().kind == sync::ActionKind::SetAccount &&
                  link.sent.back().text == "b");
        }
        return failures ? 1 : 0;
    }
    if (argc == 5 && std::string(argv[1]) == "--group-drag") {
        Harness h = withSprint(1);
        h.view.nativeTabs.emplace("text_editor", drawTabTextArea);
        h.view.application->watch(argv[2]);
        const auto activate = [&](const char* bundle) {
            auto before = h.view.windowApp.layoutGeneration;
            CHECK(h.rewriteWatched(bundle, argv[2]));
            CHECK(h.view.windowApp.layoutGeneration != before);
        };
        activate(argv[3]);
        h.key('L', PrAppKeyCode_KeyL, style::kCommand);
        h.key('R', PrAppKeyCode_KeyR, style::kCommand);
        h.key('Y', PrAppKeyCode_KeyY, style::kCommand);
        h.commandT();
        h.frame();
        // Tools [script, terminal], Chat [AI, native], Review [sprint, second instance of same native renderer].
        CHECK(h.model.tab_count() == 6);
        if (h.model.tab_count() != 6) return 1;
        CHECK(h.ids() == "4 5 0 2 1 3");
        const auto active = h.active().id;
        h.dragTab(5, 0);
        h.dragTab(0, 5);
        CHECK(h.ids() == "4 5 0 2 1 3" && h.active().id == active);
        h.dragTab(3, 2);
        CHECK(h.ids() == "4 5 2 0 1 3");
        const auto point = h.centre(h.tabs()[5]);
        h.pointer(PrAppEventKind_PointerDown, point);
        h.pointer(PrAppEventKind_PointerUp, point);
        CHECK(h.active().type == "right");
        // Move and select entirely by keyboard. The default fence rejects a step into the next group.
        const auto reorder = PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift);
        h.key(PrAppKey_PageUp, PrAppKeyCode_PageUp, reorder);
        CHECK(h.ids() == "4 5 2 0 3 1" && h.active().type == "right");
        h.key(PrAppKey_PageUp, PrAppKeyCode_PageUp, reorder);
        CHECK(h.ids() == "4 5 2 0 3 1" && h.active().type == "right");
        h.key(PrAppKey_PageDown, PrAppKeyCode_PageDown, reorder);
        CHECK(h.ids() == "4 5 2 0 1 3" && h.active().type == "right");
        activate(argv[4]);
        h.dragTab(5, 0);
        CHECK(h.ids() == "3 4 5 2 0 1" && h.active().group == "Tools" && h.active().type == "right");
        h.dragTab(0, 5);  // the other direction is still forbidden
        CHECK(h.ids() == "3 4 5 2 0 1");
        activate(argv[3]);
        CHECK(h.active().group == "Review" && h.active().type == "right");
        CHECK(h.ids() == "4 5 2 0 3 1");
        h.commandDigit(1);  // select across groups, then reorder and close using only the keys
        h.commandDigit(5);
        h.key(PrAppKey_PageDown, PrAppKeyCode_PageDown, reorder);
        CHECK(h.active().type == "right" && h.model.active() == 5);
        h.key('W', PrAppKeyCode_KeyW, style::kCommand);
        CHECK(h.model.tab_count() == 5 && h.active().type == "words");
        return failures ? 1 : 0;
    }
    if (argc == 4 && std::string(argv[1]) == "--group-close") {
        auto h = withSprint();
        h.view.application->watch(argv[2]);
        h.commandW();
        CHECK(h.active().kind == TabKind::Dashboard && h.model.tab_count() == 3);
        h.commandDigit(2);
        h.commandW();
        CHECK(h.active().kind == TabKind::AI && h.model.tab_count() == 3);
        h.commandT();
        const auto first = h.active().id;
        h.commandT();
        h.commandW();
        CHECK(h.active().id == first && h.model.tab_count() == 4);
        CHECK(h.terminals.closed.size() == 1);
        CHECK(h.rewriteWatched(argv[3], argv[2]));
        CHECK(!h.view.windowApp.closable.value_or(true));
        h.commandW();
        CHECK(h.active().id == first && h.terminals.running.count(first) && h.terminals.closed.size() == 1);
        h.commandDigit(1);
        h.commandW();
        CHECK(h.model.tab_count() == 3 && h.active().id == first);
        h.commandDigit(1);
        h.commandW();
        CHECK(h.model.tab_count() == 2 && h.active().id == first);
        h.key('P', PrAppKeyCode_KeyP, style::kCommand);
        CHECK(h.active().type == "pinned");
        h.commandW();
        CHECK(h.active().type == "pinned" && h.model.tab_count() == 3);
        return failures ? 1 : 0;
    }
    if (argc == 3 || argc == 4) {
        Harness h;
        CHECK(h.view.nativeTabs.empty());
        h.view.nativeTabs.emplace("text_editor", drawTabTextArea);
        h.view.application->watch(argv[1]);
        // Before the fork is activated the window runs the shipped profile, which holds on Enter (hold_on_enter):
        // the line is held, and the empty Enter after it sends it.
        h.type("before");
        h.enter();
        CHECK(h.active().held == "before" && h.active().transcript.empty());
        h.enter();
        CHECK(h.active().transcript.size() == 1 && h.active().held.empty());
        // The running window observes the activation.
        CHECK(h.rewriteWatched(argv[2], argv[1], std::chrono::seconds(2)));
        CHECK(h.view.windowApp.types.count("editor"));
        CHECK(near(h.view.windowApp.overlayOpacity * 100, 35.0f));
        h.frame();
        CHECK(h.look.messageCard.fill == 0xedf2ea && h.look.messageCard.ink == 0x192218);
        CHECK(h.look.messageCard.radius == 24 && h.kit->theme.types[PrKitTextRole_Display].size == 38);
        { Harness styled; styled.view.application->watch(argv[1]);
          for (int i=0; i<100 && !styled.view.windowApp.types.count("editor"); ++i) { styled.frame(); std::this_thread::sleep_for(std::chrono::milliseconds(10)); }
          checkMarkdownQuote(styled, true); }
        CHECK(h.kit->theme.palette.bg0.a == 1);   // ordinary window
        h.look.overlay = true;
        prUiForget(h.ui, &h.look);
        h.frame();
        CHECK(near(h.kit->theme.palette.bg0.a * 100, 35.0f));
        CHECK(near(fillOf(h, h.window()).a * 100, 35.0f));
        CHECK(h.kit->theme.palette.text1.a == 1);
        std::string accountCommand;
        h.view.accountCommand = [&](const std::string& name) { accountCommand = name; };
        h.key(PrAppKey_Up, PrAppKeyCode_ArrowUp, style::kCommand);
        CHECK(accountCommand == "custom");
        h.type("after");
        h.enter();
        CHECK(h.active().transcript.size() == 1);
        CHECK((h.active().queue == std::vector<std::string>{"edited after"}));
        h.frame();
        h.key('K', PrAppKeyCode_KeyK, style::kCommand);
        CHECK(h.view.askedTextSteps == 2);
        h.key('E', PrAppKeyCode_KeyE, style::kCommand);
        CHECK(h.active().kind == TabKind::Extension && h.active().type == "editor" && h.active().group == "Writing");
        h.type("native buffer");
        CHECK(h.active().draft == "native buffer");
        std::string service, payload;
        h.view.requestService = [&](const std::string& target, const std::string& text) {
            service = target;
            payload = text;
            return std::string();
        };
        h.key(PrAppKey_Enter, PrAppKeyCode_Enter, style::kCommand);
        CHECK(service == "text-tools" && payload == "native buffer" && h.active().draft == payload);
        h.key('W', PrAppKeyCode_KeyW, PrAppModifierFlags(style::kCommand | PrAppModifierFlag_Shift));
        CHECK(h.active().type == "word-counter" && h.active().group == "Tools");
        h.type("script buffer");
        CHECK(h.active().draft == "script buffer");
        CHECK(!h.model.move_tab(h.model.active(), h.model.active() - 1));
        h.key(PrAppKey_Enter, PrAppKeyCode_Enter, style::kCommand);
        CHECK(service == "word-count" && payload == "script buffer");
        h.key('W', PrAppKeyCode_KeyW, style::kCommand);
        CHECK(h.active().type == "editor" && h.active().draft == "native buffer");
        CHECK(h.view.windowApp.autoAccountLabel == "rotate");
        checkTranscriptStyleValidation(*h.view.application);
        if (argc == 4) {
            // The new harness starts on stock, then reads the live fork. Entries remain in the model across each reload.
            Harness styled;
            styled.view.accountCaption = [] { return "Fixture account"; };
            styled.model.append(0, {EntryKind::Person, "Fixture question"});
            styled.model.append(0, {EntryKind::AI, "Fixture chat"});
            styled.model.set_draft(0, "Fixture queued");
            styled.model.queue(0);
            styled.model.append(0, {EntryKind::Notice, "Fixture notice"});
            styled.model.append(0, {EntryKind::Tool, "Bash: git status"});
            styled.frame();
            styled.frame();
            // The shipped profile shows notices and tools, a Bash line as a shell command (tool_prompts).
            CHECK(styled.hasText(styled.window(), "Fixture notice") && styled.hasText(styled.window(), "$ git status"));
            CHECK(!styled.hasText(styled.window(), "Bash: git status"));
            const std::string styleFile = std::string(argv[1]) + ".styles";
            styled.view.application->watch(styleFile);
            const auto restyle = [&](const char* bundle, bool notices) {
                CHECK(styled.rewriteWatched(bundle, styleFile));
                styled.frame();
                styled.frame();
                const auto& colors = styled.view.windowApp.transcriptStyle;
                CHECK(colors.fill == 0x102030 && colors.showNotices == notices && colors.showTools == notices);
            };
            restyle(argv[2], false);
            {
                Harness captioned(aisNamed(18), true);
                captioned.view.application = styled.view.application;
                captioned.view.accountCaption = [] { return "Work"; };
                resizeKeepingHeaderSelection(captioned, true);
            }
            checkTextPaint(styled, "Fixture question", 0x9a9a9a, 0x102030);
            checkTextPaint(styled, "Fixture queued", 0x9a9a9a, 0x102030);
            checkTextPaint(styled, "Fixture chat", 0xf0e0d0, styled.look.tabs.fill);
            CHECK(styled.view.accountAnchor && styled.hasText(styled.view.accountAnchor, "Fixture account"));
            checkTextPaint(styled, "Fixture account", 0xcfdfa0, 0x102030);
            CHECK(!styled.hasText(styled.window(), "Fixture notice") && !styled.hasText(styled.window(), "Bash: git status"));
            restyle(argv[3], true);
            CHECK(styled.hasText(styled.window(), "Fixture notice") && !styled.hasText(styled.window(), "Bash: git status"));
            checkTextPaint(styled, "$ git status", 0xdc7334, 0x102030);
            checkTextPaint(styled, "Fixture notice", 0xffa0a0, 0x102030);
            CHECK(styled.active().transcript.size() == 4 && styled.entries().size() == 5);
            styled.view.promptOpen = false;
            styled.view.status = "Fixture transport status";
            styled.frame();
            styled.frame();
            CHECK(styled.view.windowApp.transcriptStyle.fill == 0x102030);
            CHECK(styled.look.transcriptStyle.fill == 0x102030);
            checkTextPaint(styled, "Fixture transport status", 0xcfdfa0, 0x102030);
        }
        return failures ? 1 : 0;
    }
    return runCases(CaseRun::All);
}
