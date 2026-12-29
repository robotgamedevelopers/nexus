// The window host (window_host.h) over the real scripting host and the real window shell, with a painter that records
// what it is asked, so that it runs on every compiler: the game's frame is called once for each change and never for a
// still window; a failing script, a refused tree and a failing event leave the last good window with a line naming why;
// events become actions; a key goes to the elements, then the game, then the node with the keyboard, then the
// hand-drawn window; and a locked window's state holds nothing of the conversation.
//
// Unit test: no clock, no socket, no network; its scripts are in its own directory.
#include "app/engine/window_actions.h"
#include "app/engine/window_host.h"
#include "app/engine/window_state.h"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace ci = nexus::core::interface;
using namespace nexus::app;
namespace starlark = nexus::starlark;
using engine::WindowHost;

int failures = 0;

void check(bool passed, const std::string& message) {
    if (passed) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// The painter: refuses a tree of the kind "refuse", and answers inputs as the test sets.
class Recorder final : public engine::WindowPainter {
public:
    bool show(const std::string&, const std::string& view, std::string& error) override {
        ++shows;
        if (has(view, R"("kind":"refuse")")) {
            error = "tree(refuse) is of a kind the engine does not draw";
            return false;
        }
        shown = view;
        return true;
    }
    bool draws_on_gpu() override { return gpu; }
    bool paint(const engine::WindowPaint& f, Events& events, std::string& error) override {
        ++paints;
        facts = f.facts;
        edits = f.edits;
        comfort = f.comfort;
        last_input_s = f.last_input_s;
        if (fails) return false;
        if (f.surface != nullptr) {
            if (loses_gpu) {
                gpu = false;
                error = "the device was lost";
                return false;
            }
            drawn_into = f.surface->slot;
            return true;
        }
        f.rgba->assign(static_cast<std::size_t>(f.width_px) * f.height_px * 4u, 7);
        for (auto& e : says) events.push_back(e);
        says.clear();
        return true;
    }
    bool input(const ci::Input&, double, Events& events) override {
        ++inputs;
        if (writes) (void)edits->set_draft(10, engine::WindowDraft{"typed too late", 0, 0});
        for (auto& e : says) events.push_back(e);
        says.clear();
        return takes;
    }
    bool focused_input(const ci::Input&, double, Events&) override {
        ++focused;
        return has_keyboard;
    }
    bool draws_menus() const override { return menus; }
    bool keeps_text() const override { return keeps; }
    bool holds_press() const override { return holds; }
    void cancel(double, bool, bool) override {
        ++cancels;
        if (facts != nullptr) seen_in_cancel = facts->version("session_transcript", "10");
        engine::WindowDraft draft;
        read_in_cancel = facts != nullptr && facts->draft(10, draft);
        wrote_in_cancel = edits != nullptr && edits->set_draft(10, draft);
    }
    void forget() override {
        ++forgets;
        shown.clear();
    }
    engine::WindowOutput output() const override { return {}; }
    bool wants_frame(double) const override { return moves; }
    bool moves = false;

    std::string shown;
    Events says;
    bool gpu = false, loses_gpu = false;
    std::uint32_t drawn_into = 99;
    bool takes = false, has_keyboard = false, keeps = false, holds = false, fails = false, writes = false;
    bool menus = false;
    const engine::WindowFacts* facts = nullptr;
    engine::WindowComfort comfort;
    double last_input_s = 0.0;
    engine::WindowEdits* edits = nullptr;
    std::uint64_t seen_in_cancel = 0;
    bool read_in_cancel = false, wrote_in_cancel = false;
    int forgets = 0;
    int shows = 0, paints = 0, inputs = 0, focused = 0, cancels = 0;
};

const char* const kGame = R"STAR(
def frame(state, layer = {}):
    if layer.get("unresolved"):
        fail("the settings layer does not resolve")
    if layer.get("refused"):
        return {"theme": {}, "view": {"kind": "refuse"}}
    if state["lock"]["locked"]:
        return {"theme": {}, "view": {"kind": "panel", "key": "locked"}}
    if layer.get("no_help") and state["modal"]["open"] == "help":
        fail("no help")
    title = state["tabs"]["tabs"][0]["title"]
    if title == "crash":
        fail("the view cannot draw this")
    kind = "refuse" if title == "refuse" else "panel"
    return {"theme": {}, "view": {"kind": kind, "key": "EDIT " + title + " " + state["tabs"]["selected"]}}

def event(state, event, layer = {}):
    if event["kind"] == "broken" or event.get("chord") == "F6":
        fail("the event cannot be answered")
    if event["kind"] == "pick":
        return [{"do": "no_such_action"}, {"do": "select_tab", "id": event["id"]}, {"do": "select_tab", "id": "77"}]
    if event["kind"] == "key" and event["chord"] == layer.get("confirm", "none"):
        return [{"do": "ask_unlock"} if state["lock"]["locked"] else {"do": "card_accept"}]
    if event["kind"] == "key" and event["chord"] == "Command+T":
        return [{"do": "select_tab", "id": "1"}]
    if event["kind"] == "where" and state["tabs"]["selected"] == "1":
        return [{"do": "select_tab", "id": "2"}]
    return []

def with_error(view, error, layer = {}):
    return {"kind": "panel", "key": view["key"] + " | " + error}
)STAR";

// The key left of the space bar (app/engine/window_keys.h).
#if defined(__APPLE__)
constexpr std::uint32_t kCommand = ci::mod::super;
#else
constexpr std::uint32_t kCommand = ci::mod::alt;
#endif

struct Rig {
    fs::path root = fs::current_path() / "game";
    starlark::CapabilityHost capabilities;
    starlark::StarlarkHost game{capabilities};
    window::WindowShell shell{window::ChromeConfig{}, window::PlatformAuthKind::LinuxPamPolkit, 600.0, false};
    std::shared_ptr<Recorder> painter = std::make_shared<Recorder>();
    WindowHost host{painter};
    std::uint64_t scripts = 1;
    std::string script_error;
    double now = 1.0;
    engine::WindowComfort said;
    std::vector<std::uint8_t> rgba;

    void write(const std::string& text) {
        fs::create_directories(root / "scripts" / "views");
        std::ofstream(root / "scripts" / "views" / "window.star", std::ios::binary | std::ios::trunc) << text;
    }
    void compile() {
        const auto loaded = game.load_game_tree(root.string());
        if (loaded.ok) {
            ++scripts;
            script_error.clear();
        } else {
            script_error = loaded.error;
        }
    }
    void tab(std::uint64_t id, const std::string& title) {
        window::TabState t;
        t.tab_id = id;
        t.session_id = id * 10;
        t.title = title;
        check(shell.open_tab(t).is_ok(), "a tab opens");
    }
    std::string layer = "{}";
    WindowHost::Context context() {
        WindowHost::Context c{shell, game};
        c.layer_json = &layer;
        c.script_error = script_error;
        c.scripts = scripts;
        c.time_s = now;
        c.comfort = said;
        return c;
    }
    bool paint(std::string* why = nullptr) {
        rgba.assign(16 * 8 * 4, 0);
        std::string error;
        const bool drawn = host.paint(context(), 16, 8, 1.0f, rgba, error);
        if (why != nullptr) *why = error;
        return drawn;
    }
    bool key(std::uint32_t sym, std::uint32_t modifiers = 0, bool repeated = false) {
        ci::Input e;
        e.repeated = repeated;
        e.kind = ci::InputKind::key_down;
        e.key_sym = sym;
        e.modifiers = modifiers;
        return host.input(context(), e);
    }
    bool press() {
        ci::Input e;
        e.kind = ci::InputKind::pointer_down;
        return host.input(context(), e);
    }
};

// The system's say of moving pictures goes to the painter with each frame, and the time of the last key or press.
void comfort() {
    Rig rig;
    rig.write(kGame);
    rig.compile();
    rig.tab(1, "ada");
    rig.now = 500.0;
    check(rig.paint() && !rig.painter->comfort.reduced_motion && !rig.painter->comfort.saving_power, "nothing said");
    check(rig.painter->last_input_s == -100.0, "a new window's last key is long ago");
    rig.said = {true, true};
    rig.now = 501.0;
    ci::Input passing;
    passing.kind = ci::InputKind::pointer_move;
    (void)rig.host.input(rig.context(), passing);
    check(rig.paint() && rig.painter->comfort.reduced_motion && rig.painter->comfort.saving_power, "both said");
    check(rig.painter->last_input_s == -100.0, "a pointer passing by is no input");
    (void)rig.press();
    check(rig.paint() && rig.painter->last_input_s == 501.0, "a press is");
    rig.now = 502.0;
    (void)rig.key('a');
    check(rig.paint() && rig.painter->last_input_s == 502.0, "and a key");
    for (const auto kind : {ci::InputKind::text, ci::InputKind::paste}) {
        rig.now += 1.0;
        ci::Input words;
        words.kind = kind;
        words.text = "a";
        (void)rig.host.input(rig.context(), words);
        check(rig.paint() && rig.painter->last_input_s == rig.now, "and text, typed or pasted");
    }
}

void still_window() {
    Rig rig;
    rig.write(kGame);
    rig.compile();
    rig.tab(1, "ada");
    rig.tab(2, "bo");
    (void)rig.shell.select_tab(1, 0.0);
    check(rig.paint() && rig.rgba[0] == 7, "the window is painted over the frame");
    check(rig.painter->shown == R"({"key":"EDIT ada 1","kind":"panel"})", "from the game's tree: " + rig.painter->shown);
    const auto frames = rig.host.frame_calls();
    for (int tick = 0; tick < 100; ++tick) {
        rig.now += 1.0 / 60.0;
        check(rig.paint(), "a tick paints");
    }
    check(rig.host.frame_calls() == frames && rig.host.event_calls() == 0 && rig.painter->shows == 1,
          "a still window makes no call to the game over 100 ticks: " + std::to_string(rig.host.frame_calls() - frames));

    (void)rig.shell.select_tab(2, 0.0);
    check(rig.paint() && rig.host.frame_calls() == frames + 1 && has(rig.painter->shown, "EDIT ada 2"),
          "a change of the state calls it once: " + rig.painter->shown);

    std::string edited = kGame;
    edited.replace(edited.find("\"EDIT \""), 7, "\"NEW \"");
    rig.write(edited);
    rig.compile();
    check(rig.paint() && rig.host.frame_calls() == frames + 2 && has(rig.painter->shown, "NEW ada 2"),
          "an edited script calls it once: " + rig.painter->shown);
}

void failures_keep_the_window() {
    Rig rig;
    std::string why;
    rig.write("def broken(:\n");
    rig.compile();
    rig.tab(1, "ada");
    (void)rig.shell.select_tab(1, 0.0);
    check(!rig.paint(&why) && !why.empty() && rig.rgba[0] == 0,
          "with no good window yet, the hand-drawn picture is left, with the reason");
    rig.write(kGame);
    rig.compile();
    check(rig.paint() && has(rig.painter->shown, "EDIT ada 1"), "the mended script draws");

    // An edit that does not compile.
    rig.write("def broken(:\n");
    rig.compile();
    check(rig.paint() && has(rig.painter->shown, "EDIT ada 1 | "), "the last good window, and why: " + rig.painter->shown);
    const auto frames = rig.host.frame_calls();
    for (int tick = 0; tick < 10; ++tick) check(rig.paint(), "a failing window still paints");
    check(rig.host.frame_calls() == frames, "and a failure is not asked again until something changes");
    rig.write(kGame);
    rig.compile();
    check(rig.paint() && !has(rig.painter->shown, " | "), "the line goes when the script is mended");

    // A view that fails to run, and a tree the engine refuses, each on a state only they fail on.
    for (const char* title : {"crash", "refuse"}) {
        Rig other;
        other.write(kGame);
        other.compile();
        other.tab(1, "ada");
        other.tab(2, title);
        (void)other.shell.select_tab(1, 0.0);
        check(other.paint(), "a good window first");
        check(other.shell.tab_strip().move_tab(2, 0).is_ok(), "the tab it fails on comes first");
        check(other.paint() && has(other.painter->shown, "EDIT ada 1 | ") &&
                  has(other.painter->shown, title == std::string("crash") ? "cannot draw this" : "does not draw"),
              std::string(title) + ": the last good window, and why: " + other.painter->shown);
    }
}

// Two failures that last together, the settings layer's and the script's, are each said once however often the window
// changes meanwhile, and again when one comes back.
void failures_said_once() {
    Rig rig;
    rig.write(kGame);
    rig.compile();
    rig.tab(1, "ada");
    rig.tab(2, "bo");
    (void)rig.shell.select_tab(1, 0.0);
    check(rig.paint() && rig.host.lines_said() == 0, "a good window says nothing");
    rig.layer = R"({"unresolved":true})";
    rig.write("def broken(:");
    rig.compile();
    for (int i = 0; i < 6; ++i) {
        (void)rig.shell.select_tab(i % 2 == 0 ? 2 : 1, 0.0);
        check(rig.paint(), "the last good window through both");
    }
    check(rig.host.lines_said() == 2, "one line each: " + std::to_string(rig.host.lines_said()));
    rig.layer = "{}";
    check(rig.paint() && rig.host.lines_said() == 2, "the layer is mended, and the script's failure is not said again");
    rig.layer = R"({"unresolved":true})";
    check(rig.paint() && rig.host.lines_said() == 3, "a layer that fails anew is said again");
    rig.layer = "{}";
    rig.write(kGame);
    rig.compile();
    check(rig.paint() && rig.host.lines_said() == 3, "all mended");
    // A broken edit waits while the script in force fails on one tab alone: the edit is said once through all of it.
    rig.write("def broken(:");
    rig.compile();
    check(rig.paint() && rig.host.lines_said() == 4, "the edit");
    rig.tab(3, "crash");
    check(rig.shell.tab_strip().move_tab(3, 0).is_ok() && rig.paint() && rig.host.lines_said() == 5, "and a frame that fails");
    check(rig.shell.tab_strip().move_tab(3, 2).is_ok() && rig.paint() && rig.host.lines_said() == 5, "not the edit again");
}

void events_and_actions() {
    Rig rig;
    rig.write(kGame);
    rig.compile();
    rig.tab(1, "ada");
    rig.tab(2, "bo");
    (void)rig.shell.select_tab(1, 0.0);
    check(rig.paint(), "painted");
    rig.painter->takes = true;
    rig.painter->says = {R"({"kind":"pick","id":"2"})"};
    check(rig.press(), "an input the window takes");
    check(rig.shell.tab_strip().active_tab_id() == 2,
          "the game's action is carried out, past one the engine does not know, and before one with a wrong id");
    check(has(rig.painter->shown, "EDIT ada 2"), "and the tree follows at once: " + rig.painter->shown);

    rig.painter->says = {R"({"kind":"broken"})"};
    check(rig.press(), "an event the game fails on");
    check(rig.paint() && has(rig.painter->shown, "EDIT ada 2 | ") && has(rig.painter->shown, "cannot be answered"),
          "the last good window, and why: " + rig.painter->shown);
    rig.painter->says = {R"({"kind":"other"})"};
    check(rig.press() && rig.paint() && !has(rig.painter->shown, " | "), "the line goes with the next event that works");
    rig.painter->says = {R"({"kind":"broken"})"};
    check(rig.press() && rig.paint() && has(rig.painter->shown, " | "), "it fails again");
    rig.compile();
    check(rig.paint() && !has(rig.painter->shown, " | "), "and the line goes with the script's next edit");

    // A key: the elements, then the game's bindings, then the node with the keyboard, then the hand-drawn window.
    rig.painter->takes = false;
    const auto asked = rig.host.event_calls();
    check(rig.key('t', kCommand) && rig.shell.tab_strip().active_tab_id() == 1, "a chord the game binds");
    check(rig.painter->focused == 0, "never reaches the text field");
    check(!rig.key('q'), "a key nothing takes is the hand-drawn window's");
    check(rig.painter->focused == 1 && rig.host.event_calls() == asked + 2, "after the game and the keyboard's node");
    rig.painter->has_keyboard = true;
    check(rig.key('q'), "the node with the keyboard takes it");
    rig.painter->takes = true;
    const auto before = rig.host.event_calls();
    check(rig.key('t', kCommand) && rig.host.event_calls() == before, "a key an element takes is not the game's");

    // An element that lets a key pass may have said something first (a menu a window key closed): that is carried out
    // before the key is asked about.
    rig.painter->takes = false;
    rig.painter->says = {R"({"kind":"pick","id":"2"})"};
    check(rig.key('t', kCommand) && rig.shell.tab_strip().active_tab_id() == 1 && rig.painter->says.empty(),
          "what an element said of a key it let pass comes before the key's own action");
    check(rig.shell.select_tab(1, 0.0).is_ok() && rig.shell.set_tab_sessions(1, {10, 11}).is_ok(), "two sessions");

    // A painter whose tree has no menu leaves it to the hand-drawn window.
    check(rig.paint() && !rig.shell.menus_painted(), "a tree with no menu leaves the hand-drawn one");
    rig.painter->menus = true;
    check(rig.paint() && rig.shell.menus_painted(), "one that has it takes it over");
    // Whose it is follows the tree in force, which an input may be the first to meet.
    rig.painter->menus = false;
    (void)rig.key('q');
    check(!rig.shell.menus_painted(), "a tree without one leaves it to the hand-drawn window at once, not a frame later");
    rig.painter->menus = true;
    (void)rig.key('q');
    check(rig.shell.menus_painted(), "and one with it has it at once");

    // The painted session menu is the window's own: it keeps its input, and the prompt under it is still.
    auto done = engine::run_window_actions({rig.shell, 0.0, nullptr, nullptr}, R"([{"do":"menu_shown"}])");
    check(done.done == 1 && rig.shell.active_tab_menu() == window::TabMenuKind::SessionMenu && rig.shell.is_prompt_suppressed(),
          "the menu shows");
    rig.painter->takes = true;
    check(rig.press() && rig.shell.menus_painted(), "and the window still has the input");
    check(has(engine::window_state_json({rig.shell, nullptr, 1, 1}),
              R"("menu":{"open":"session","sessions":[{"id":"10","name":"","look":"grey","shown":true},{"id":"11")"),
          "the state has the menu's rows: " + engine::window_state_json({rig.shell, nullptr, 1, 1}));
    done = engine::run_window_actions({rig.shell, 0.0, nullptr, nullptr},
                                      R"([{"do":"menu_hidden"},{"do":"select_session","id":"11"},{"do":"select_session","id":"12"}])");
    check(done.done == 2 && done.refused.size() == 1 && rig.shell.active_tab_menu() == window::TabMenuKind::None &&
              rig.shell.tab_strip().active_tab()->session_id == 11,
          "a session of the tab's is shown, and no other");

    // The text of a key that pressed a button is dropped, though the button and its keyboard are gone by then; one
    // text, that key's: the next goes where the keyboard is.
    const auto type = [&rig](const char* text = " ", bool composing = false) {
        ci::Input e;
        e.kind = ci::InputKind::text;
        e.text = text;
        e.composing = composing;
        return rig.host.input(rig.context(), e);
    };
    rig.painter->takes = false;
    rig.painter->keeps = true;
    check(rig.key(' '), "Space on a button");
    rig.painter->has_keyboard = rig.painter->keeps = false;
    const int offered = rig.painter->inputs;
    check(type() && rig.painter->inputs == offered, "its text is dropped, and no element sees it");
    check(!type(), "text after that is the composer's");
    // Held, it repeats: the button is gone, and neither the repeats nor what they type reach the composer.
    rig.painter->has_keyboard = rig.painter->keeps = true;
    check(rig.key(' '), "Space on a button, held");
    rig.painter->has_keyboard = rig.painter->keeps = false;
    check(type(), "its text");
    for (int i = 0; i < 3; ++i) check(rig.key(' ', 0, true) && type(), "a repeat and its text go nowhere");
    ci::Input up;
    up.kind = ci::InputKind::key_up;
    up.key_sym = ' ';
    (void)rig.host.input(rig.context(), up);
    check(!rig.key(' ') && !type(), "let go and pressed again, it is the composer's space");
    rig.painter->has_keyboard = rig.painter->keeps = true;
    check(rig.key(' '), "Space on a button");
    rig.painter->has_keyboard = rig.painter->keeps = false;
    check(type("\xE3\x80\x80"), "a wide space is a space");
    // Enter types nothing, and a paste or a composition has no key before it: neither is ever lost.
    rig.painter->has_keyboard = rig.painter->keeps = true;
    check(rig.key(0xFF0D), "Enter on a button");
    rig.painter->has_keyboard = rig.painter->keeps = false;
    check(!type("a paste of words"), "a paste before Enter is let go is the composer's");
    rig.painter->has_keyboard = rig.painter->keeps = true;
    check(rig.key(' '), "Space on a button");
    rig.painter->has_keyboard = rig.painter->keeps = false;
    check(!type(" ", true), "and so is a composition's first text");
    rig.painter->has_keyboard = rig.painter->keeps = true;
    check(rig.key(' '), "Space on a button again");
    rig.painter->has_keyboard = rig.painter->keeps = false;
    check(!rig.key('q') && !type(), "another key's text is never dropped for it");
    rig.painter->has_keyboard = true;
    check(rig.key('q') && type("q"), "a text field's key and text both reach it");

    // Escape cancels a press the window holds, and no other: a drag of the page's is the page's.
    rig.painter->takes = false;
    rig.painter->has_keyboard = false;
    const int before_escape = rig.painter->cancels;
    check(!rig.key(27) && rig.painter->cancels == before_escape, "Escape with nothing held goes on, and cancels nothing");
    rig.painter->holds = true;
    check(rig.key(27) && rig.painter->cancels == before_escape + 1, "with a press held, it cancels it and goes no further");
    rig.painter->holds = false;

    // What an element says in the rounds of an input the window does not take still reaches the game.
    rig.painter->says = {R"({"kind":"pick","id":"2"})"};
    check(!rig.press() && rig.shell.tab_strip().active_tab_id() == 2, "an event of an input not taken is not lost");

    // Each event of one input meets the state the one before it left.
    rig.painter->takes = true;
    rig.painter->says = {R"({"kind":"pick","id":"1"})", R"({"kind":"where"})"};
    check(rig.press() && rig.shell.tab_strip().active_tab_id() == 2, "the second event saw the first one's tab selected");

    // A frame that failed is the hand-drawn window's, and so is its input.
    rig.painter->fails = true;
    check(!rig.paint(), "a frame fails");
    const int asked_inputs = rig.painter->inputs;
    check(!rig.press() && rig.painter->inputs == asked_inputs, "and the window takes nothing until it draws again");
    rig.painter->fails = false;
    check(rig.paint(), "drawn again");

    // A hand-drawn menu has every input.
    check(rig.shell.open_tab_menu(2, window::TabMenuKind::AccountMenu).is_ok(), "a hand-drawn menu opens");
    const int inputs = rig.painter->inputs;
    check(!rig.press() && !rig.key('q') && rig.painter->inputs == inputs && rig.painter->cancels > 0,
          "with it open, the window takes nothing");
}

// A setting nothing draws with: refused by the game's Starlark, or by the engine once drawn. The window goes on, with the
// last layer that drew, and with the state as it is now.
void bad_settings() {
    for (const char* bad : {R"({"unresolved":true})", R"({"refused":true})"}) {
        Rig rig;
        rig.write(kGame);
        rig.compile();
        rig.tab(1, "ada");
        rig.tab(2, "bo");
        (void)rig.shell.select_tab(1, 0.0);
        rig.layer = bad;
        check(rig.paint() && has(rig.painter->shown, "EDIT ada 1"), std::string("from the start, v1's own settings: ") + bad);
        rig.layer = "{}";
        check(rig.paint(), "a good layer");
        rig.layer = bad;
        (void)rig.shell.select_tab(2, 0.0);
        check(rig.paint() && has(rig.painter->shown, "EDIT ada 2"),
              std::string("the window follows the state all the same: ") + bad + rig.painter->shown);
    }
}

void locked() {
    Rig rig;
    rig.write(kGame);
    rig.compile();
    rig.tab(1, "ada");
    (void)rig.shell.select_tab(1, 0.0);
    check(rig.paint(), "painted unlocked");
    rig.shell.draft_for_session(10).text = "a secret draft";
    engine::WindowDraft draft;
    check(rig.painter->facts->draft(10, draft) && draft.text == "a secret draft", "unlocked, an element reads the draft");
    draft.text = "typed";
    draft.caret = 99;
    check(rig.painter->edits->set_draft(10, draft) && rig.shell.draft_for_session(10).text == "typed" &&
              rig.shell.draft_for_session(10).caret == 5,
          "and writes it, its caret held within it");
    // Idle past the lock's time, with no frame drawn since: the lock is asked before an element is, so the key that finds
    // it locked writes nothing.
    auto& lock = rig.shell.client_lock();
    lock = window::ClientLock(60.0, true);
    check(lock.answer(lock.prompt(), window::LockAnswer::Granted, rig.now), "unlocked, for a minute");
    check(rig.paint(), "painted");
    rig.painter->writes = rig.painter->takes = true;
    rig.now += 30.0;
    check(rig.key('a') && rig.shell.draft_for_session(10).text == "typed too late", "a key in time is an element's to write");
    rig.shell.draft_for_session(10).text = "typed";
    rig.now += 61.0;
    const int offered = rig.painter->inputs;
    check(!rig.key('a') && rig.shell.draft_for_session(10).text == "typed" && rig.painter->inputs == offered &&
              !lock.draws_content(),
          "one that comes a second late writes nothing, and the window is locked");
    rig.painter->writes = rig.painter->takes = false;

    rig.shell.client_lock() = window::ClientLock(60.0, true);
    // The first the painter hears of it is a cancel, on an input: it can read and write nothing any more.
    check(!rig.press() && rig.painter->cancels > 0 && !rig.painter->read_in_cancel && !rig.painter->wrote_in_cancel &&
              rig.shell.draft_for_session(10).text == "typed",
          "a locked window's elements read and write nothing, from the first call on");
    const std::string state = engine::window_state_json(engine::WindowStateInput{rig.shell, nullptr, 10.0f, 10.0f});
    check(has(state, R"("lock":{"locked":true,"prompting":false,"reason":"launch","detail":""})") && !has(state, "ada") && !has(state, "tabs") && !has(state, "session"),
          "a locked window's state names nothing: " + state);
    check(rig.paint() && has(rig.painter->shown, "locked") && !has(rig.painter->shown, "ada"),
          "the game draws the lock: " + rig.painter->shown);
    // Its own press and keys go to the game, which may only ask the system to unlock: nothing else it answers is done,
    // and nothing of a locked window's input reaches the hand-drawn one.
    rig.tab(2, "bo");
    rig.painter->takes = true;
    rig.painter->says = {R"({"kind":"pick","id":"2"})"};
    check(rig.press() && rig.shell.tab_strip().active_tab_id() == 1, "a locked window's game selects no tab");
    rig.painter->says.clear();
    check(rig.key('q') && rig.shell.draft_for_session(10).text == "typed", "a key goes no further");
    check(rig.shell.client_lock().state() == window::LockState::Locked, "and nothing it did asked to unlock");
    // What may be a password typed blindly is told to no script; the unlock key is the one the drawn layer has.
    const auto told = rig.host.event_calls();
    for (const std::uint32_t sym : {'q', 'Q', '7', ' ', '!'}) (void)rig.key(sym);
    check(rig.host.event_calls() == told, "a locked window tells the game no key that types");
    rig.layer = R"({"confirm":"F5"})";
    check(rig.paint() && rig.key(0xFFC2u) && rig.shell.client_lock().attempt() == 1, "a rebound unlock key asks");
    rig.layer = "{}";
    check(rig.paint(), "drawn with v1's keys again");
    // Its card's press is over at once: nothing holds it when the window opens.
    const int let_go = rig.painter->cancels;
    check(rig.press() && rig.painter->cancels > let_go, "a press on the lock is let go");
    check(!rig.key(0xFFC3u) && !rig.paint(), "a lock whose script fails on a key is the hand-drawn one's");
    rig.compile();
    check(rig.paint(), "and the game's again once it is mended");
    const engine::WindowActionContext shut{rig.shell, 1.0, nullptr, nullptr};
    auto r = engine::run_window_actions(shut, R"([{"do":"select_tab","id":"2"},{"do":"card_accept"},{"do":"hide_mode"}])");
    check(r.done == 0 && r.refused.size() == 3, "every action but the lock's own is refused");
    r = engine::run_window_actions(shut, R"([{"do":"ask_unlock"}])");
    // This shell has no way to ask (no hook of the system's): the ask is made, and answered "unavailable".
    check(r.done == 1 && rig.shell.client_lock().attempt() == 2 &&
              rig.shell.client_lock().reason() == window::LockReason::Unavailable &&
              !rig.shell.client_lock().draws_content(),
          "asking to unlock asks the system, and unlocks nothing");
    // A game that fails while locked: never the last window, which names a tab.
    std::string failing = kGame;
    failing.replace(failing.find("        return {\"theme\": {}, \"view\": {\"kind\": \"panel\", \"key\": \"locked\"}}"), 8,
                    "        fail(\"no lock\")\n        ");
    rig.write(failing);
    rig.compile();
    std::string why;
    const int forgot = rig.painter->forgets;
    check(!rig.paint(&why) && has(why, "no lock"), "the hand-drawn lock screen is left: " + why);
    check(rig.painter->forgets > forgot && rig.painter->shown.empty(), "and the painter keeps nothing of the window");
}

// The game's cards: their keys reach the game, but never what is typed for a secret; and one that was not drawn is the
// hand-drawn window's, whose input it has too.
void cards() {
    Rig rig;
    rig.write(kGame);
    rig.compile();
    rig.tab(1, "ada");
    (void)rig.shell.select_tab(1, 0.0);
    rig.layer = R"({"confirm":"Enter"})";
    std::string saved;
    rig.shell.set_secret_save_handler([&](const std::string&, const std::string&, const std::string& value) {
        saved = value;
        return window::Status::ok();
    });
    const auto open = [&] {
        check(rig.shell.open_ai_vault_prompt(0, "ada", "acct-a", "EXAMPLE_KEY", "r1", "ada: to sign in").is_ok(), "an ask");
    };
    check(rig.paint(), "painted");
    open();
    check(rig.paint() && rig.shell.painter_cards(), "the game draws the card");
    check(rig.shell.secret_dialog().set_typed("fake-value").is_ok(), "typed");
    rig.painter->has_keyboard = true;
    const auto told = rig.host.event_calls();
    const int given = rig.painter->focused;
    int keys = 0;
    for (const std::uint32_t sym : {'q', 'Q', '7', ' ', '!'}) {
        ++keys;
        check(rig.key(sym), "a typed key is the card's");
    }
    ++keys;
    check(rig.key('e', ci::mod::alt | ci::mod::super), "and one an Option or AltGr makes a character of");
    check(rig.host.event_calls() == told && rig.painter->focused == given + keys,
          "the game is told none of them, and the field has each");
    check(rig.key(13) && rig.host.event_calls() == told + 1 && saved == "fake-value" && !rig.shell.secret_dialog().is_open(),
          "Return is the game's, and sends it");

    // A frame that fails with the card open.
    check(rig.paint(), "painted");
    open();
    check(rig.paint() && rig.shell.painter_cards(), "the card again");
    rig.painter->fails = true;
    check(!rig.paint() && !rig.shell.painter_cards(), "not drawn: it is the hand-drawn window's");
    check(!rig.key(13) && rig.host.event_calls() == told + 1, "and so is Return");
    rig.shell.set_vault_card(true);
    check(!rig.paint() && !rig.shell.vault_card(), "a page of the vault that was not drawn is put away, as a picker is");
    rig.painter->fails = false;
    check(rig.paint() && rig.shell.painter_cards(), "drawn again, it is the game's again");
    // A script that fails on a card's key would leave it standing for good: the hand-drawn window has it from that key on.
    check(!rig.key(0xFFC3u) && !rig.shell.painter_cards(), "a key its script fails on");
    check(!rig.paint() && !rig.key(13), "is the hand-drawn card's, and so is the next");
    (void)rig.shell.cancel_secret_dialog(false);   // answered there
    check(rig.paint() && has(rig.painter->shown, " | "), "and the window says why once the card is gone");

    // The help sheet, which has no hand-drawn one, closes when its script fails, on a key or in drawing it: it does not
    // come and go, and the key goes no further.
    rig.compile();
    check(rig.paint(), "mended");
    rig.shell.set_help(true);
    check(rig.paint() && rig.shell.help_open(), "help is open");
    check(rig.key(0xFFC3u) && !rig.shell.help_open(), "a key its script fails on closes it");
    for (int i = 0; i < 3; ++i) {
        (void)rig.paint();
        check(!rig.shell.help_open(), "and it stays closed");
    }
    rig.compile();
    rig.layer = R"({"no_help":true})";
    check(rig.paint(), "a layer its help cannot be drawn with");
    rig.shell.set_help(true);
    (void)rig.paint();
    for (int i = 0; i < 3; ++i) check(rig.paint() && !rig.shell.help_open(), "closed, and the window goes on");
}

// A picker is a card of the game's: its keys go to the game and none past it; it goes with its tab, for a secret, and when
// its script fails; and none opens where the game draws no cards.
void pickers() {
    Rig rig;
    rig.write(kGame);
    rig.compile();
    rig.tab(1, "ada");
    rig.tab(2, "bo");
    (void)rig.shell.select_tab(1, 0.0);
    const auto run = [&](const char* actions) { return engine::run_window_actions({rig.shell, 0.0, nullptr, nullptr}, actions); };
    const auto state = [&] { return engine::window_state_json({rig.shell, nullptr, 10, 10}); };
    constexpr const char* kOpen = R"([{"do":"picker_open","kind":"model"}])";
    check(run(kOpen).refused.size() == 1 && rig.shell.picker() == nullptr, "before the game has drawn, none opens");
    check(rig.paint() && has(state(), R"("picker":{})"), "none is open");
    check(run(kOpen).done == 1 && rig.shell.picker() != nullptr && rig.shell.is_prompt_suppressed(), "one opens, the prompt under it still");
    check(run(R"([{"do":"picker_point","value":"deep"}])").done == 1 && has(state(), R"("picker":{"kind":"model","value":"deep"})"),
          "its row is lit: " + state());
    rig.painter->has_keyboard = false;
    const auto told = rig.host.event_calls();
    check(rig.key('q') && rig.host.event_calls() == told + 1 && rig.shell.draft_for_session(10).text.empty(),
          "a key is told to the game, and goes no further");
    check(rig.press(), "nor does a press");
    check(run(R"([{"do":"picker_open","kind":"effort"}])").done == 1 && rig.shell.picker()->value.empty(), "another in its place, its own row lit");
    check(run(R"([{"do":"picker_close"}])").done == 1 && rig.shell.picker() == nullptr, "closed");
    check(run(R"([{"do":"picker_point","value":"deep"}])").refused.size() == 1, "with none open no row is lit");
    check(run(R"([{"do":"picker_open"},{"do":"load_session","id":"7"},{"do":"set_account","name":"a"},{"do":"enter_command","text":"/model x"}])").refused.size() == 4,
          "an open with no kind, and acts with no window to act on, are refused");

    check(run(kOpen).done == 1 && rig.shell.select_tab(2, 0.0).is_ok() && rig.shell.picker() == nullptr, "it is its tab's");
    check(rig.paint() && rig.shell.select_tab(1, 0.0).is_ok() && rig.shell.picker() == nullptr, "and does not come back with it");
    check(run(kOpen).done == 1, "open again");
    check(rig.shell.open_ai_vault_prompt(0, "ada", "acct-a", "EXAMPLE_KEY", "r1", "ada: to sign in").is_ok() && rig.paint(), "a value is asked for");
    (void)rig.shell.cancel_secret_dialog(false);
    check(rig.shell.picker() == nullptr, "the picker went");
    check(rig.paint() && run(kOpen).done == 1 && rig.paint(), "open again");
    rig.painter->fails = true;
    check(!rig.paint() && rig.shell.picker() == nullptr, "a frame that fails closes it");
    rig.painter->fails = false;
    check(rig.paint() && rig.shell.picker() == nullptr, "and it does not come back with the next that draws");
    check(run(kOpen).done == 1 && rig.paint(), "open again");
    check(rig.key(0xFFC3u) && rig.shell.picker() == nullptr, "a key its script fails on closes it, and goes no further");
    rig.compile();
    check(rig.paint() && run(kOpen).done == 1, "mended, open again");
    rig.shell.client_lock() = window::ClientLock(60.0, true);
    check(!has(state(), "picker") && rig.shell.picker() == nullptr, "a locked window's state has none");
    check(run(kOpen).refused.size() == 1, "nor does one open");
}

// The clock moves by itself: the game is asked once when its second changes, and not between; the date and the camera
// housing reach it as they are.
void clock_and_notch() {
    Rig rig;
    rig.write(kGame);
    rig.compile();
    rig.tab(1, "ada");
    (void)rig.shell.select_tab(1, 0.0);
    engine::WindowCalendar at{4, 24, 12, 2026, 22, 45, 7};
    const auto paint = [&] {
        auto c = rig.context();
        c.calendar = at;
        std::string error;
        rig.rgba.assign(16 * 8 * 4, 0);
        return rig.host.paint(c, 16, 8, 1.0f, rig.rgba, error);
    };
    check(paint(), "painted");
    const auto frames = rig.host.frame_calls();
    for (int tick = 0; tick < 60; ++tick) check(paint(), "a tick in the same second");
    check(rig.host.frame_calls() == frames, "a second is one call");
    at.second = 8;
    check(paint() && paint() && rig.host.frame_calls() == frames + 1, "and the next second is one more");

    engine::WindowStateInput in{rig.shell, nullptr, 10.0f, 10.0f};
    std::string state = engine::window_state_json(in);
    check(has(state, R"("clock":{})") && !has(state, "notch"), "with no date and no housing it says neither: " + state);
    in.calendar = at;
    in.notch = engine::WindowNotch{400.0f, 0.0f, 600.0f, 32.5f};
    state = engine::window_state_json(in);
    check(has(state, R"("clock":{"weekday":4,"day":24,"month":12,"year":2026,"hour":22,"minute":45,"second":8})") &&
              has(state, R"("notch":{"left":400.000,"top":0.000,"right":600.000,"bottom":32.500})"),
          "the date and the housing: " + state);
    rig.shell.client_lock() = window::ClientLock(60.0, true);
    rig.shell.text_steps() = 3;
    check(!has(engine::window_state_json(in), "clock"), "a locked window has no header, and no clock to draw");
    check(has(engine::window_state_json(in), R"("text":{"steps":3})"), "but its card is at the person's text scale");
    const auto now = engine::local_calendar(1766620000);
    check(now && now->year == 2025 && now->month == 12 && now->minute < 60, "a time is a date in the person's zone");
}

// The Disconnected card holds its tab, a failing script or not: a stop goes on, and what is typed does not.
void lost() {
    Rig rig;
    rig.write(kGame);
    rig.compile();
    rig.tab(1, "ada");
    (void)rig.shell.select_tab(1, 0.0);
    check(rig.paint(), "painted");
    rig.shell.set_link_refusal("update the server");
    check(rig.shell.disconnected_holds() && rig.paint(), "held");
    ci::Input text;
    text.kind = ci::InputKind::text;
    text.text = "typed";
    check(rig.host.input(rig.context(), text), "text goes nowhere");
    std::string failing = kGame;
    failing.replace(failing.find("    if event[\"kind\"] == \"pick\":"), 0, "    fail(\"no event\")\n");
    rig.write(failing);
    rig.compile();
    check(rig.paint(), "a script whose events fail");
    check(rig.key(13) && rig.key('q') && rig.key('v', kCommand) && rig.host.input(rig.context(), text), "holds the tab all the same");
    check(!rig.key(27, kCommand) && !rig.key(27), "and lets a stop and Escape by");
    rig.shell.set_link_refusal({});
    check(rig.paint() && !rig.shell.disconnected_holds(), "heard again");
}

void actions() {
    window::WindowShell shell{window::ChromeConfig{}, window::PlatformAuthKind::LinuxPamPolkit, 600.0, false};
    for (std::uint64_t id = 1; id <= 4; ++id) {
        window::TabState t;
        t.tab_id = id;
        t.title = "t" + std::to_string(id);
        t.group = id == 1 ? window::TabGroup::Dashboard : window::TabGroup::Ai;
        check(shell.open_tab(t).is_ok(), "a tab opens");
    }
    const engine::WindowActionContext context{shell, 0.0, nullptr, nullptr};
    const auto order = [&] {
        std::string out;
        for (const auto& t : shell.tab_strip().tabs()) out += std::to_string(t.tab_id);
        return out;
    };
    check(order() == "1234", "the tabs in order: " + order());
    auto r = engine::run_window_actions(context, R"([{"do":"move_tab","id":"2","to":3,"strip":["1","2","3","4"]}])");
    check(r.done == 1 && order() == "1342", "a tab moves to the end of its strip: " + order());
    r = engine::run_window_actions(context, R"([{"do":"move_tab","id":"2","to":0,"strip":["1","3","4","2"]}])");
    check(r.done == 0 && r.refused.size() == 1 && order() == "1342", "never out of its group: " + order());
    // Every tab placed, each in a group: kept as given, and the strip's own order within each kind with it.
    const auto layout = [&] {
        std::string out;
        for (const auto& place : shell.tab_places()) out += place.key + "=" + place.group + " ";
        return out;
    };
    for (const char* bad : {R"([{"do":"arrange_tabs"}])", R"([{"do":"arrange_tabs","tabs":[["1","a"],["2","a"],["3","a"]]}])",
                            R"([{"do":"arrange_tabs","tabs":[["1","a"],["2","a"],["3","a"],["3","a"]]}])",
                            R"([{"do":"arrange_tabs","tabs":[["1","a"],["2","a"],["3","a"],["4",7]]}])",
                            R"([{"do":"arrange_tabs","tabs":[["1","a"],["2","a"],["3","a"],["9","a"]]}])"}) {
        r = engine::run_window_actions(context, bad);
        check(r.refused.size() == 1 && layout().empty() && order() == "1342", std::string("refused: ") + bad);
    }
    r = engine::run_window_actions(context, R"([{"do":"arrange_tabs","tabs":[["2","chat"],["1",""],["4",""],["3","ais"]]}])");
    check(r.done == 1 && layout() == "ai:t2=chat dashboard:t1= ai:t4= ai:t3=ais " && order() == "1243",
          "arranged: " + layout() + order());
    const auto state = engine::window_state_json(engine::WindowStateInput{shell});
    check(has(state, R"("layout":[["2","chat"],["1",""],["4",""],["3","ais"]])"), "and in the state: " + state);
    shell.tab_places().clear();

    for (const char* bad : {R"([{"do":"move_tab","id":"2","to":-1,"strip":["1"]}])", R"([{"do":"move_tab","id":"2"}])",
                            R"([{"do":"move_tab","id":"2","to":9,"strip":["3"]}])", R"([{"do":"select_tab","id":3}])",
                            R"([{"do":"select_tab","id":"3x"}])", R"([{"do":7}])", R"([7])", R"([{}])"}) {
        r = engine::run_window_actions(context, bad);
        check(r.asked == 1 && r.done == 0 && r.refused.size() == 1, std::string("refused: ") + bad);
    }
    // The dashboard: chosen again it goes home, reload asks once more, and only while one shows.
    check(shell.select_tab(2, 0.0).is_ok(), "an AI's tab shows");
    r = engine::run_window_actions(context, R"([{"do":"reload_dashboard"},{"do":"select_tab","id":"1"}])");
    check(r.done == 1 && r.refused.size() == 1 && shell.dashboard_page().home == 0 && shell.dashboard_page().reload == 0,
          "no reload with no dashboard showing, and choosing one is not going home");
    r = engine::run_window_actions(context, R"([{"do":"reload_dashboard"},{"do":"select_tab","id":"1"}])");
    check(r.done == 2 && shell.dashboard_page().home == 1 && shell.dashboard_page().reload == 1, "both are asked");

    // The text scale: whole steps, and in the state once chosen.
    const auto text = [&] {
        const std::string state = engine::window_state_json(engine::WindowStateInput{shell});
        return has(state, R"("text":{})") ? std::string("none") : has(state, R"("text":{"steps":-2})") ? "-2" : state;
    };
    check(text() == "none", "no scale before one is chosen: " + text());
    check(engine::run_window_actions(context, R"([{"do":"zoom","steps":-2}])").done == 1 && text() == "-2", "a scale is chosen: " + text());
    for (const char* bad : {R"([{"do":"zoom"}])", R"([{"do":"zoom","steps":1.5}])", R"([{"do":"zoom","steps":1000000}])"}) {
        check(engine::run_window_actions(context, bad).refused.size() == 1 && text() == "-2", std::string("refused: ") + bad);
    }

    // A link: only a web address, only with something to open it, and never while the window is locked.
    std::vector<std::string> opened;
    const engine::OpenUrl open = [&](const std::string& url) {
        opened.push_back(url);
        return true;
    };
    engine::WindowActionContext browsing{shell, 0.0, nullptr, nullptr, nullptr, &open};
    check(engine::run_window_actions(browsing, R"([{"do":"open_link","url":"https://a.test/x"}])").done == 1 &&
              opened == std::vector<std::string>{"https://a.test/x"},
          "a web address is opened");
    for (const char* bad : {"file:///etc/passwd", "javascript:1", "-g https://a.test/", "https://", "https://a.test/ b",
                            "nexus-test:open", "https://a.test/<x>", "", "//a.test/"}) {
        r = engine::run_window_actions(browsing, std::string(R"([{"do":"open_link","url":")") + bad + "\"}]");
        check(r.done == 0 && r.refused.size() == 1 && opened.size() == 1, std::string("never opened: ") + bad);
    }
    check(engine::run_window_actions(context, R"([{"do":"open_link","url":"https://a.test/x"}])").refused.size() == 1,
          "a window with no browser says so");
    shell.client_lock() = window::ClientLock(60.0, true);
    check(engine::run_window_actions(browsing, R"([{"do":"open_link","url":"https://a.test/x"}])").done == 0 && opened.size() == 1,
          "nor while the window is locked");
    shell.client_lock() = window::ClientLock(60.0, false);

    check(engine::run_window_actions(context, "null").asked == 0 && engine::run_window_actions(context, "[]").refused.empty(),
          "no actions are none");
    check(engine::run_window_actions(context, "{}").refused.size() == 1 &&
              engine::run_window_actions(context, "[").refused.size() == 1,
          "what is no list is refused");
}

// Where a frame goes: into the surface with a GPU, into pixels without one or once it is lost; and a still window's
// frame is said to be the one on the screen (every way it may change: window_still_walk.cpp).
void targets() {
    Rig rig;
    rig.write(kGame);
    rig.compile();
    rig.tab(1, "one");
    using Drawn = WindowHost::Target::Drawn;
    engine::FrameSurface surface;
    surface.slot = 2;
    const auto paint = [&](bool may_skip) {
        WindowHost::Target target;
        target.surface = &surface;
        target.may_skip = may_skip;
        rig.rgba.assign(16 * 8 * 4, 0);
        std::string error;
        check(rig.host.paint(rig.context(), 16, 8, 1.0f, rig.rgba, error, &target), "a frame is drawn: " + error);
        return target.drawn;
    };
    check(paint(false) == Drawn::Pixels && rig.rgba[0] == 7, "with no GPU the frame is pixels");
    check(paint(true) == Drawn::Unchanged && rig.painter->paints == 1, "a still window is not drawn again");
    check(paint(false) == Drawn::Pixels && rig.painter->paints == 2, "unless core cannot be told so");
    rig.painter->moves = true;
    check(paint(true) == Drawn::Pixels, "an animation's frame is drawn");
    rig.painter->moves = false;
    check(paint(true) == Drawn::Pixels, "and the one after its end, its last step");
    check(paint(true) == Drawn::Unchanged, "and then no more");
    rig.said.reduced_motion = true;
    check(paint(true) == Drawn::Pixels && paint(true) == Drawn::Unchanged, "a system setting that changes is drawn, once");
    rig.shell.prompt_was_cut(10, 40000, 32768);
    check(paint(true) == Drawn::Pixels, "how much of a paste was cut is said");
    const auto drafts = rig.shell.composer_revision();
    check(paint(true) == Drawn::Unchanged && paint(true) == Drawn::Unchanged && rig.shell.composer_revision() == drafts,
          "and while it stands nothing is drawn or written again");
    rig.painter->gpu = true;
    (void)rig.press();
    check(paint(true) == Drawn::Surface && rig.painter->drawn_into == 2 && rig.rgba[0] == 0,
          "with a GPU it is drawn into the surface, and the pixels are left alone");
    check(paint(true) == Drawn::Unchanged, "and is still then");
    rig.painter->loses_gpu = true;
    (void)rig.press();
    check(paint(true) == Drawn::Pixels && rig.rgba[0] == 7, "a lost GPU's frame is drawn as pixels in the same call");

    // Time passing over a still window draws nothing, and is asked about all the same: the frame at which the idle lock
    // falls due is drawn (as the engine asks for it before each one, engine.cpp render_surface_rgba).
    auto& lock = rig.shell.client_lock();
    lock = window::ClientLock(60.0, true);
    check(lock.answer(lock.prompt(), window::LockAnswer::Granted, rig.now), "unlocked, for a minute");
    const auto tick = [&](double seconds) {
        rig.now += seconds;
        rig.shell.tick_lock(rig.now);
        return paint(true);
    };
    (void)tick(0.0);
    const int drawn = rig.painter->paints;
    for (int i = 0; i < 59; ++i) check(tick(1.0) == Drawn::Unchanged, "a second of a still window draws nothing");
    check(rig.painter->paints == drawn && tick(2.0) != Drawn::Unchanged && !lock.draws_content() && has(rig.painter->shown, "locked"),
          "the window locks by itself, and shows it in that frame");
}

}  // namespace

int main() {
    comfort();
    still_window();
    failures_keep_the_window();
    bad_settings();
    failures_said_once();
    events_and_actions();
    locked();
    targets();
    clock_and_notch();
    cards();
    pickers();
    lost();
    actions();
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "window host: all checks passed\n";
    return 0;
}
