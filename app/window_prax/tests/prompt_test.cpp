// The prompt's box (elements/prompt.*) as scripts/views/window_prompt.star describes it, typed into in the real Prax
// window over a draft the test holds. The cases are v1.0.80's (tests/window/test_input.cpp promptQuoteRendersAsAQuote,
// promptQuoteDeletesWhole, promptArrowsStepOverAQuote, the prompt's Markdown, its growth, its copy), the owner's goal (a
// colour, a size and a word of the layer's changed and seen on the next frame), an input method's composition, a paste of
// more than it holds, and main's #2378: quotes deleted at random, many keys to a frame, which once ended the window.
//
//   app_window_prax_prompt_test [<seed> <frames>]     with a seed, the random run alone, that long
//
// Unit test: no clock, no socket, no network, no files but the game's scripts, read.
#include "json_lite.h"
#include "app/engine/window_clip.h"
#include "prax_window.h"
#include "prompt_quotes.h"
#include "quote_text.h"
#include "scanner_glow.h"
#include "starlark.h"

#include "core/interface/interface.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::window_prax;
namespace ci = nexus::core::interface;
namespace jl = nexus::starlark::detail;
using ci::InputKind;

int failures = 0;
void check(bool passed, const std::string& what) {
    if (passed) return;
    std::cerr << "FAIL: " << what << '\n';
    ++failures;
}

// The window's drafts, as WindowShell keeps them.
struct Drafts final : engine::WindowFacts, engine::WindowEdits {
    std::map<std::uint64_t, engine::WindowDraft> held;
    std::string copied, handed;
    bool hand_over(const std::string&, engine::WindowClip clip) override {
        handed = std::move(clip.text);
        return true;
    }
    bool draft(std::uint64_t id, engine::WindowDraft& out) const override {
        const auto found = held.find(id);
        if (found == held.end()) return false;
        out = found->second;
        return true;
    }
    bool set_draft(std::uint64_t id, const engine::WindowDraft& draft) override {
        held[id] = draft;
        return true;
    }
    bool copy_text(std::string_view text) override {
        copied.assign(text);
        return true;
    }
};

constexpr std::uint32_t kBackspace = 8, kEnter = 13;
#if defined(__APPLE__)
constexpr std::uint32_t kLeft = 0xf702, kRight = 0xf703, kUp = 0xf700, kDown = 0xf701, kHome = 0xf729, kEnd = 0xf72b, kDelete = 0xf728;
constexpr auto kCommand = ci::mod::super;
#elif defined(_WIN32)
constexpr std::uint32_t kLeft = 0x25, kRight = 0x27, kUp = 0x26, kDown = 0x28, kHome = 0x24, kEnd = 0x23, kDelete = 0x2e;
constexpr auto kCommand = ci::mod::alt;
#else
constexpr std::uint32_t kLeft = 0xff51, kRight = 0xff53, kUp = 0xff52, kDown = 0xff54, kHome = 0xff50, kEnd = 0xff57, kDelete = 0xffff;
constexpr auto kCommand = ci::mod::alt;
#endif

struct Rig {
    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost game{capabilities};
    PraxWindow window{1.0f};
    Drafts drafts;
    std::string session = "7", layer = "{}", extra;
    double time = 1000.0;

    Rig() {
        const auto loaded = game.load_game_tree(NEXUS_REPO_ROOT);
        if (!loaded.ok) {
            std::cerr << "the scripts do not load: " << loaded.error << '\n';
            std::exit(1);
        }
        window.set_facts(&drafts);
        window.set_edits(&drafts);
        look();
    }
    // Asks the game for the window again, as a change of its state or of the layer does.
    void look() {
        std::string error;
        const std::string state = "{\"window\":{\"width\":1000,\"height\":780,\"platform\":\"linux\"},\"lock\":{\"locked\":false},"
                                  "\"link\":{\"ready\":true},\"modal\":{\"open\":\"\",\"covers\":false},\"tabs\":{\"tabs\":[{"
                                  "\"id\":\"1\",\"kind\":\"ai\",\"ai\":\"ada\",\"title\":\"ada\"}],\"selected\":\"1\"},\"session\":{\"id\":\"" + session + "\"}" + extra + "}";
        const auto made = game.call("scripts/views/window.star", "frame", "[" + state + "," + layer + "]");
        jl::JsonValue frame;
        const bool read = made.ok && jl::parse_json(made.result_json, frame, error);
        check(read, "the game answers: " + made.error + error);
        if (!read) return;
        check(window.set_theme(jl::json_dump(frame.as_object()->at("theme")), error), "the theme: " + error);
        check(window.set_tree(jl::json_dump(frame.as_object()->at("view")), error), "the tree: " + error);
        frames(3);
    }
    void frames(int n = 1) {
        std::string error;
        for (int i = 0; i < n; ++i) {
            time += 1.0 / 60;
            check(window.run(time, 1000, 780, error), "a frame: " + error);
        }
    }
    void push(const ci::Input& input) {
        if (!window.offer(input)) window.push(input);
    }
    static ci::Input key_input(std::uint32_t key, std::uint32_t modifiers) {
        ci::Input input;
        input.kind = InputKind::key_down;
        input.key_sym = key;
        input.modifiers = modifiers;
        return input;
    }
    static ci::Input text_input(const std::string& text, bool composing = false) {
        ci::Input input;
        input.kind = InputKind::text;
        input.text = text;
        input.composing = composing;
        return input;
    }
    void key(std::uint32_t k, std::uint32_t modifiers = 0) {
        push(key_input(k, modifiers));
        frames();
    }
    void type(const std::string& text) {
        push(text_input(text));
        frames();
    }
    void quote(const std::string& text) {   // a double-click on a paragraph
        auto& d = drafts.held[7];
        d.text += window::quoteForPrompt(text, d.text);
        d.caret = d.anchor = d.text.size();
        frames(2);
    }
    void put(const std::string& text) {
        drafts.held[7] = {text, text.size(), text.size()};
        frames(2);
    }
    const engine::WindowDraft& draft() { return drafts.held[7]; }
    NodeBox box(const std::string& name = "prompt") {
        const auto found = window.box(name);
        check(found.has_value(), "the window drew " + name);
        return found.value_or(NodeBox{});
    }
    bool near(float a, float b) { return std::abs(a - b) < 0.6f; }
};

void it_is_the_box_v1_drew() {
    Rig r;
    const auto one = r.box();
    check(r.near(one.w, 980) && r.near(one.x, 10) && r.near(one.h, 81.2f), "98% of the window, one line tall");
    check(r.near(780 - 28 - (one.y + one.h), 0), "its foot is the window's, less the footer's room");
    const auto caret = r.box("prompt.caret");
    check(r.near(caret.x, one.x + 23.4f) && r.near(caret.h, 28) && r.near(caret.w, 28 * 0.618034f), "a lamp on the left edge");
    // The test's face is not v1's: its line box may put the lamp a pixel off.
    check(std::abs(one.y + one.h - (caret.y + caret.h) - 24.6f) < 1.0f,
          "the caret's room below: " + std::to_string(one.y + one.h - (caret.y + caret.h)));
    // It grows a line at a time from its foot, up to eight, and comes back when the draft goes.
    float before = one.h;
    for (int lines = 2; lines <= 10; ++lines) {
        r.key(kEnter, ci::mod::shift);
        r.type("x");
        r.frames();
        const auto now = r.box();
        check(r.near(now.h, before + (lines <= 8 ? 39.76f : 0)), "line " + std::to_string(lines) + ": " + std::to_string(now.h));
        check(r.near(now.y + now.h, one.y + one.h), "its foot stays");
        before = now.h;
    }
    r.put("");
    check(r.near(r.box().h, one.h), "one line again");
}

void typing_edits_the_draft() {
    Rig r;
    r.type("hello");
    check(r.draft().text == "hello" && r.draft().caret == 5, "typed");
    r.key(kLeft);
    r.type("X");
    check(r.draft().text == "hellXo" && r.draft().caret == 5, "in its middle");
    const auto thin = r.box("prompt.caret");
    check(thin.w < 4, "a thin caret inside the text");
    r.key(kEnd);
    r.key(kEnter, ci::mod::shift);
    r.type("two");
    check(r.draft().text == "hellXo\ntwo", "Shift-Enter breaks the line");
    // Another hand clears it (a send), and the next key types into an empty prompt.
    r.put("");
    r.type("a");
    check(r.draft().text == "a" && r.box().text == "a", "after a send");
    // Another session's draft, and back: the caret at its end.
    r.drafts.held[8] = {"other", 0, 0};
    r.session = "8";
    r.look();
    r.type("!");
    check(r.drafts.held[8].text == "other!", "the shown session's draft, its caret at the end: " + r.drafts.held[8].text);
    r.session = "7";
    r.look();
    r.type("b");
    check(r.draft().text == "ab", "and back");
    // While a menu has the keys no caret shows, and it comes back after.
    r.extra = ",\"modal\":{\"open\":\"secret\",\"covers\":false}";
    r.look();
    check(!r.window.box("prompt.caret").has_value(), "a card takes the caret");
    r.extra.clear();
    r.look();
    check(r.window.box("prompt.caret").has_value(), "and gives it back");
}

void an_input_method_composes() {
    Rig r;
    r.type("ab");
    auto marked = Rig::text_input("\xE3\x81\x8B", true);
    marked.key_code = marked.key_sym = 3;
    r.push(marked);
    r.frames();
    check(r.draft().text == "ab", "marked text is not the draft's yet");
    r.type("\xE6\xBC\xA2");
    check(r.draft().text == "ab\xE6\xBC\xA2" && r.draft().caret == 5, "committed: " + r.draft().text);
}

void a_long_paste_is_cut() {
    Rig r;
    std::string text(32 * 1024 - 1, 'x');
    r.type(text + "\xC3\xA9 and more");
    check(r.draft().text == text, "32 KiB, cut before a character: " + std::to_string(r.draft().text.size()));
    bool said = false;
    for (const auto& event : r.window.take_events()) said = said || event.find("\"prompt_cut\",\"given\":32778,\"kept\":32767") != event.npos;
    check(said, "and the game is told how much");
    r.type("y");
    r.type("z");
    check(r.draft().text == text + "y", "one byte fits, the next does not");
}

void a_line_break_does_not_cut_the_draft() {
    Rig r;
    const std::string full = std::string(32 * 1024 - 1, 'x') + "Z";
    r.type(full);
    r.key(kLeft);
    r.key(kEnter, ci::mod::shift);
    check(r.draft().text == full, "a full prompt takes no line break, and keeps its end: " + std::to_string(r.draft().text.size()));
    r.key(kBackspace);
    check(r.draft().text == std::string(32 * 1024 - 2, 'x') + "Z", "the caret where it was");
}

void a_paste_is_cut_and_not_the_draft() {
    Rig r;
    r.type("hello");
    r.key(kHome);
    ci::Input paste;
    paste.kind = InputKind::paste;
    r.type(std::string(30000, 'y'));
    paste.text = ">" + std::string(4000, 'x');
    r.push(paste);
    r.frames(2);
    const std::string& text = r.draft().text;
    check(text.size() == 32768 && text.substr(32763) == "hello" && text[32762] == 'x', "the paste gives way to what was typed: " + std::to_string(text.size()));
    // A selection makes room for what replaces it.
    r.key('a', ci::mod::super);     // the host has turned a PC's Alt into it (window_edit_keys.h)
    paste.text = "> short";
    r.push(paste);
    r.frames(2);
    check(r.draft().text == "> short", "a paste over a selection");
}

// v1.0.80 src/frame_host.cpp :3272 and src/view.cpp pasteAsQuote: what a paste is, by its length and its words.
void a_paste_is_a_file_a_quote_or_a_link() {
    Rig r;
    const auto paste = [&](const std::string& text) {
        ci::Input input;
        input.kind = InputKind::paste;
        input.text = text;
        r.push(input);
        r.frames(3);
        return r.draft().text;
    };
    const auto clear = [&] {
        r.key('a', ci::mod::super);
        r.key(kBackspace);
        check(r.draft().text.empty(), "cleared");
    };
    check(paste("Blue moon\n") == "> Blue moon\n\n" && r.draft().caret == 13, "words are a quote, the caret under it");
    r.type("yes");
    check(r.draft().text == "> Blue moon\n\nyes", "and typing goes on there: " + r.draft().text);
    clear();
    check(paste("hello") == "> hello\n\n", "a quote");
    r.key('a', ci::mod::super);
    r.type("h");
    check(r.draft().text == "h" && r.draft().caret == 1, "typed over, by the letter it begins with: " + r.draft().text);
    clear();
    r.type("ab");
    r.key(kLeft);
    check(paste("moon") == "a\n\n> moon\n\nb", "at the caret, a blank line over it: " + r.draft().text);
    clear();
    check(paste("> already") == "> already", "what is a quote stays as it is");
    clear();
    check(paste("  https://example.com/a\n") == "https://example.com/a", "a link alone, without the space around it: " + r.draft().text);
    clear();
    check(paste("see https://example.com/a") == "> see https://example.com/a\n\n", "a link among words is words");
    clear();
    const std::string below = ">" + std::string(4094, 'a');
    check(paste(below) == below && r.drafts.handed.empty(), "4,095 bytes are text");
    clear();
    r.window.take_events();
    r.type("look: ");
    check(paste(std::string(4096, 'a')) == "look: " && r.drafts.handed.size() == 4096, "4,096 are a file, and the draft stays");
    bool said = false;
    for (const auto& event : r.window.take_events()) said = said || event.find("\"prompt_pasted\"") != event.npos;
    check(said, "which the game hears of");
    clear();
    r.layer = R"({"ui_flags":{"paste_as_quote":false,"paste_link_plain":false}})";
    r.look();
    check(paste("Blue moon") == "Blue moon", "the settings turn it off, live: " + r.draft().text);
    clear();
    check(paste(" https://example.com/a ") == " https://example.com/a ", "the link's too");
    // A link with no room for it is cut like any text, and takes none of the person's words.
    r.layer = "{}";
    r.look();
    clear();
    r.put(std::string(32 * 1024 - 9, 'y') + "\nthe end");      // a line of its own, whose start Home goes to
    r.key(kHome);
    const std::string full = paste("https://example.com/abcdef\n");
    check(full.size() == 32 * 1024 && full.substr(full.size() - 7) == "the end",
          "the words at the end stay: " + std::to_string(full.size()) + " bytes, " + full.substr(0, 12) + "..." + full.substr(full.size() - 12));
    // One too long for what is left is cut, as any text.
    r.layer = "{}";
    r.look();
    clear();
    r.type(std::string(32 * 1024 - 10, 'y'));
    r.window.take_events();
    (void)paste("Blue moon over there");
    check(r.draft().text.size() == 32 * 1024, "a quote is cut to the room left");
}

// v1.0.80: Up and Down move in a draft of several lines (Stella's rows, in the prompt that is drawn).
void up_and_down_move_in_the_draft() {
    Rig r;
    r.type("abc");
    r.key(kEnter, ci::mod::shift);
    r.type("def");
    check(r.draft().text == "abc\ndef", "two lines: " + r.draft().text);
    r.key(kUp);
    r.type("X");
    check(r.draft().text == "abcX\ndef", "up: " + r.draft().text);
    r.key(kHome);
    r.key(kDown);
    r.type("Y");
    check(r.draft().text == "abcX\nYdef", "down: " + r.draft().text);
}

void the_selection_and_the_caret() {
    Rig r;
    ci::Input press;
    press.kind = InputKind::pointer_down;
    press.x = 500;
    press.y = 300;
    const auto click = [&] {
        press.kind = InputKind::pointer_down;
        r.push(press);
        press.kind = InputKind::pointer_up;
        r.push(press);
        r.frames(3);
    };
    r.type("abc");
    r.key('a', ci::mod::super);     // the host has turned a PC's Alt into it (window_edit_keys.h)
    check(r.draft().anchor != r.draft().caret, "all selected");
    click();
    r.type("x");
    check(r.draft().text == "abcx" || r.draft().text == "xabc", "a press elsewhere lets the selection go: " + r.draft().text);
    // A menu takes the prompt away, and gives it back with its caret where it was.
    r.put("one two");
    r.key(kHome);
    r.key(kRight);
    r.extra = ",\"menu\":{\"open\":\"account\"}";
    r.look();
    check(!r.window.box("prompt").has_value(), "the menu has the page");
    r.extra.clear();
    r.look();
    r.type("!");
    check(r.draft().text == "o!ne two", "the caret is where it was: " + r.draft().text);
    // Another session's caret is at its draft's end, and the window is told so.
    r.drafts.held[8] = {"xyz", 0, 0};
    r.session = "8";
    r.look();
    check(r.drafts.held[8].caret == 3 && r.drafts.held[8].anchor == 3, "the window has the caret that is drawn: " + std::to_string(r.drafts.held[8].caret));
}

// v1.0.80's tests/window/test_input.cpp commandShiftArrowsSelectPromptEdges, and the keys bound otherwise by the layer.
void the_selection_goes_on_to_an_end() {
    Rig r;
    r.type("first");
    r.key(kEnter, ci::mod::shift);
    r.type("second");
    for (int i = 0; i < 4; ++i) r.key(kLeft);
    r.key(kLeft, kCommand | ci::mod::shift);
    check(r.draft().anchor == 8 && r.draft().caret == 0, "to the start: " + std::to_string(r.draft().anchor) + " " +
          std::to_string(r.draft().caret));
    r.key(kRight, kCommand | ci::mod::shift);
    check(r.draft().anchor == 8 && r.draft().caret == 12, "and to the end, from the same place: " +
          std::to_string(r.draft().anchor) + " " + std::to_string(r.draft().caret));
    r.type("!");
    check(r.draft().text == "first\nse!", "what is typed replaces it: " + r.draft().text);
    r.layer = R"({"prompt_selection_shortcuts":{"Control+J":"start"}})";
    r.look();
    r.key('j', ci::mod::control);
    check(r.draft().anchor == 9 && r.draft().caret == 0, "the layer's key does it");
}

// v1.0.80 gave its prompt no history to undo from: Command-Z leaves the draft as it is.
void there_is_no_undo() {
    Rig r;
    r.type("abc");
    r.key('z', ci::mod::super);
    r.key('z', ci::mod::super | ci::mod::shift);
    check(r.draft().text == "abc", "Command-Z changes nothing: " + r.draft().text);
}

// The keys the text has no use for are the window's: a session closed, a new one, a page up.
void the_windows_keys_pass() {
    Rig r;
    r.type("abc");
    for (const std::uint32_t key : {std::uint32_t('w'), std::uint32_t('n'), std::uint32_t('t')})
        check(!r.window.keyboard(Rig::key_input(key, ci::mod::super)), std::string("Command-") + static_cast<char>(key));
    check(r.window.keyboard(Rig::key_input('w', 0)) && r.window.keyboard(Rig::key_input('a', ci::mod::super)) &&
          r.window.keyboard(Rig::key_input(kEnter, ci::mod::shift)), "a letter, select all and a line break are the text's");
}

// The pointer picks as in any text: a drag over a word, and a double click on it.
void the_pointer_selects() {
    Rig r;
    const auto pointer = [&](InputKind kind, float x, float y, std::uint32_t clicks) {
        ci::Input input;
        input.kind = kind;
        input.x = x;
        input.y = y;
        input.clicks = clicks;
        r.push(input);
        r.frames();
    };
    r.type("red ");
    const auto from = r.box("prompt.caret");
    r.type("blue");
    const auto to = r.box("prompt.caret");
    const float y = from.y + from.h / 2;
    pointer(InputKind::pointer_down, from.x + 0.5f, y, 1);
    pointer(InputKind::pointer_move, to.x + 2, y, 0);
    pointer(InputKind::pointer_up, to.x + 2, y, 1);
    r.type("X");
    check(r.draft().text == "red X", "a drag over a word: " + r.draft().text);
    r.put("red blue");
    r.time += 2;
    r.frames();
    const float x = (from.x + to.x) / 2;
    for (std::uint32_t n = 1; n <= 2; ++n) {
        pointer(InputKind::pointer_down, x, y, n);
        pointer(InputKind::pointer_up, x, y, n);
    }
    r.type("X");
    check(r.draft().text == "red X", "a double click takes the word: " + r.draft().text);
}

void a_quote_is_one_unit() {
    Rig r;
    r.quote("First paragraph of words.");
    check(r.draft().text == "> First paragraph of words.\n\n", "the draft holds its Markdown");
    check(r.box().text == "First paragraph of words.\n", "and shows it rendered");
    const auto bar = r.box("prompt.quote1");
    check(r.near(bar.x, r.box().x + 23.4f) && r.near(bar.w, 3), "a bar on the prompt's left edge");
    r.type("ok");
    const std::string whole = "> First paragraph of words.\n\nok";
    check(r.draft().text == whole, "typing goes on under it");
    r.key(kHome);
    r.key(kLeft);
    check(r.draft().caret == 0, "the caret steps over it as over one character: " + std::to_string(r.draft().caret));
    r.key(kRight);
    check(r.draft().caret == 29, "and back");
    r.key(kLeft, ci::mod::shift);
    r.push(Rig::key_input('c', kCommand));
    check(r.drafts.copied == "> First paragraph of words.\n\n", "a copy of it is its Markdown");
    r.key(kRight);
    r.key(kBackspace);
    check(r.draft().text == "ok" && r.draft().caret == 0, "Backspace takes it whole: " + r.draft().text);
    r.frames();
    check(!r.window.box("prompt.quote1").has_value() && r.box().text == "ok", "and its bar goes");
}

void markdown_takes_its_faces() {
    Rig r;
    r.type("a **bold** b");
    const float hidden = r.box("prompt.caret").x;
    Rig plain;
    plain.type("a bold b");
    check(hidden > plain.box("prompt.caret").x - 2 && hidden < plain.box("prompt.caret").x + 20,
          "its markers take no room: " + std::to_string(hidden) + " " + std::to_string(plain.box("prompt.caret").x));
    check(r.draft().text == "a **bold** b", "and stay in the draft");
    // Into the span: its markers are in sight, and the box draws them.
    for (int i = 0; i < 4; ++i) r.key(kLeft);
    const float inside = r.box("prompt.caret").x;
    for (int i = 0; i < 4; ++i) plain.key(kLeft);
    check(inside > plain.box("prompt.caret").x + 10, "in the span its markers are in sight, and push the caret right: " +
          std::to_string(inside) + " " + std::to_string(plain.box("prompt.caret").x));
    r.key(kEnd);
    check(r.near(r.box("prompt.caret").x, hidden), "out again, hidden again");
}

// The caret's light is the working light's of the same session, half a cycle off: it goes by the time since the AI began,
// not by the window's own. The caret is white with no whiter core, so its colour says its light.
void the_caret_goes_by_the_lights_clock() {
    constexpr double kDim = 0.09, kFloor = 0.12, kCycle = 1.5;
    const auto cursor = [](const char* look) {
        return std::string(",\"cursor\":{\"session\":\"7\",\"look\":\"") + look + "\",\"agents\":1,\"nudges\":0,\"others\":[]}";
    };
    Rig r;
    r.layer = R"({"prompt_style":{"caret_ink":"#ffffff"},"ui_style":{"scanner_core":0,"scanner_dim_gain":0.09}})";
    r.extra = cursor("grey");
    r.look();
    r.frames(40);
    const double began = r.time + 1.0 / 60;   // the first frame that has it at work
    r.extra = cursor("pulse");
    r.look();
    const window::MotionCurve curve{{0, 0}, {0.5, 1}, {1, 0}};
    const window::PipPulse pulse{&curve, kCycle, kFloor, window::Motion::Ease};
    double apart = 0;
    for (const int frames : {7, 20, 20, 20, 90}) {
        r.frames(frames);
        Pixels pixels;
        std::string error;
        check(r.window.render(pixels, error), "drawn: " + error);
        const auto caret = r.box("prompt.caret");
        const auto x = static_cast<std::size_t>(caret.x + caret.w / 2), y = static_cast<std::size_t>(caret.y + caret.h / 2);
        const double coded = pixels.rgba[4 * (y * pixels.width_px + x)] / 255.0;
        const double linear = coded <= 0.04045 ? coded / 12.92 : std::pow((coded + 0.055) / 1.055, 2.4);
        const double light = std::sqrt(std::max(0.0, (linear - kDim) / (1 - kDim)));
        const double want = pulse.opposite(r.time - began);
        check(std::abs(light - want) < 0.03, "the caret's light " + std::to_string(light) + ", half a cycle from the working light's " +
                                                 std::to_string(want));
        apart = std::max(apart, std::abs(want - pulse.opposite(r.time)));
    }
    check(apart > 0.2, "the window's own clock would have shown another: " + std::to_string(apart));
}

void the_margins_place_the_caret() {
    Rig r;
    r.type("words here");
    const auto at = r.box();
    ci::Input press;
    press.kind = InputKind::pointer_down;
    press.x = at.x + 4;
    press.y = at.y + at.h / 2;
    r.push(press);
    press.kind = InputKind::pointer_up;
    r.push(press);
    r.frames(2);
    check(r.draft().caret == 0, "a press in the left padding is at the text's start: " + std::to_string(r.draft().caret));
    press.kind = InputKind::pointer_down;
    press.x = at.x + at.w / 2;
    press.y = at.y + at.h - 2;
    r.push(press);
    press.kind = InputKind::pointer_up;
    r.push(press);
    r.frames(2);
    check(r.draft().caret == 10, "one under it is at its end: " + std::to_string(r.draft().caret));
}

void the_layer_changes_it() {
    Rig r;
    r.type("x");
    r.layer = R"({"prompt_style":{"fill":"#ff0000","height":120},"ui_style":{"footer_padding":10}})";
    r.look();
    const auto box = r.box();
    check(r.near(box.h, 120) && r.near(780 - 10 - (box.y + box.h), 0), "its height and its room, on the next frame");
    Pixels pixels;
    std::string error;
    check(r.window.render(pixels, error), "drawn: " + error);
    const auto x = static_cast<std::size_t>(box.x + box.w / 2), y = static_cast<std::size_t>(box.y + 10);
    const auto* p = pixels.rgba.data() + (y * pixels.width_px + x) * 4;
    check(p[0] == 255 && p[1] == 0 && p[2] == 0, "its fill is the layer's");
    // A look the engine refuses leaves the last one drawn.
    check(!r.window.set_tree(R"({"kind":"panel","children":[{"kind":"prompt","key":"prompt","session":"x"}]})", error),
          "a session that is no id is refused");
    r.frames();
    check(r.near(r.box().h, 120), "and the last window stays");
}

// v1.0.80's tests/window/test_input.cpp promptQuoteFuzz (#2378): quotes taken out of the prompt in every way a person can,
// many keys to a frame, so that an edit leaves the text shorter than the last layout's leaves. After every frame what
// shows is the draft's, and the caret is in it. The run is the seed's alone.
void quotes_deleted_at_random(std::uint32_t seed, int frames) {
    Rig r;
    std::minstd_rand random(seed + 1);
    const auto pick = [&](std::uint32_t n) { return static_cast<std::uint32_t>(random() >> 8) % n; };
    const std::uint32_t modifiers[] = {0, 0, 0, ci::mod::shift, ci::mod::super, ci::mod::alt, ci::mod::super | ci::mod::shift};
    const char* const pastes[] = {"> one quote\n\n", "words *cursive* and **bold** `code`",
        ("> a quote long enough to wrap over several lines of the prompt, for the keys that move by a line\n> "
        "and a second line of it with more words, which wrap too when the window is narrow\n\nunder it")};
    std::size_t most_quotes = 0, shrank = 0;
    for (int i = 0; i < frames; ++i) {
        std::string said = "seed " + std::to_string(seed) + " frame " + std::to_string(i) + ":";
        const std::size_t before = r.draft().text.size();
        const std::uint32_t events = 1 + pick(5);
        for (std::uint32_t n = 0; n < events; ++n) {
            const auto m = modifiers[pick(7)];
            const std::uint32_t what = pick(24);
            said += " " + std::to_string(what) + "/" + std::to_string(m);
            const auto key = [&](std::uint32_t k, std::uint32_t with) { r.push(Rig::key_input(k, with)); };
            switch (what) {
            case 0: case 1: case 2: case 3: key(kBackspace, m); break;
            case 4: case 5: key(kDelete, m); break;
            case 6: key(kLeft, m); break;
            case 7: key(kRight, m); break;
            case 8: case 9: key(kUp, m & ci::mod::shift); break;
            case 10: case 11: key(kDown, m & ci::mod::shift); break;
            case 12: key(kHome, m); break;
            case 13: key(kEnd, m); break;
            case 14: key('a', ci::mod::super); break;
            case 15: key('x', kCommand); break;
            case 16: key('z', m | ci::mod::super); break;
            case 17: key(kEnter, ci::mod::shift); break;
            case 18: case 19: r.push(Rig::text_input(pastes[pick(3)])); break;
            case 20: case 21: {
                auto& d = r.drafts.held[7];
                d.text += window::quoteForPrompt(pick(2) ? "First paragraph of words." : "Second reply line.", d.text);
                d.caret = d.anchor = d.text.size();
                break;
            }
            case 22: r.push(Rig::text_input(std::string(1, "*a_ b`"[pick(6)]))); break;
            default:
                if (pick(3) == 0) r.drafts.held[7] = {};     // sent, or another session's
                break;
            }
        }
        if (failures != 0) return;
        r.frames();
        if (pick(3) == 0) r.frames();
        // The words of the next frame settle what an edit of a quote left for it.
        r.frames();
        const auto shown = window::showPrompt(r.draft().text);
        most_quotes = std::max(most_quotes, shown.quotes.size());
        shrank += r.draft().text.size() < before ? 1 : 0;
        const auto box = r.window.box("prompt");
        check(box && box->text == shown.text, said + ": what shows is the draft's");
        check(r.draft().caret <= r.draft().text.size() && r.draft().anchor <= r.draft().text.size(), said + ": the caret is in it");
        if (failures != 0) return;
    }
    check(most_quotes >= 2 && shrank > static_cast<std::size_t>(frames) / 20, "the run had quotes, and deleted them");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3) {
        quotes_deleted_at_random(static_cast<std::uint32_t>(std::atoi(argv[1])), std::atoi(argv[2]));
    } else {
        it_is_the_box_v1_drew();
        typing_edits_the_draft();
        an_input_method_composes();
        a_long_paste_is_cut();
        a_line_break_does_not_cut_the_draft();
    a_paste_is_cut_and_not_the_draft();
        a_paste_is_a_file_a_quote_or_a_link();
        up_and_down_move_in_the_draft();
        the_selection_and_the_caret();
        the_selection_goes_on_to_an_end();
        there_is_no_undo();
        the_windows_keys_pass();
        the_caret_goes_by_the_lights_clock();
        the_pointer_selects();
        a_quote_is_one_unit();
        markdown_takes_its_faces();
        the_margins_place_the_caret();
        the_layer_changes_it();
        for (std::uint32_t seed = 1; seed <= 8; ++seed) quotes_deleted_at_random(seed, 150);
    }
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "the prompt's box: all cases passed\n";
    return 0;
}
