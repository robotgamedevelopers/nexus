// The session menu (elements/drop_menu.cpp) as the game describes it (scripts/views/window_menus.star, through
// window.star), drawn by Prax and given real input, with v1.0.80's cases (tests/window/test_session_menu.cpp): where it
// drops, one shape with its tab, its rows, lights and mark; a click, a slide, a drag of the tab, the keys, the tab keys and
// the window keys that go past it; and a colour, a layout and a word changed while nexus runs.
//
// Unit test: a held clock, no window, its own copy of the scripts.
#include "prax_window.h"
#include "starlark.h"

#include "json_lite.h"

#include "core/interface/interface.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace ci = nexus::core::interface;
namespace jl = nexus::starlark::detail;
using nexus::app::window_prax::NodeBox;
using nexus::app::window_prax::Pixels;
using nexus::app::window_prax::PraxWindow;

int failures = 0;

void check(bool passed, const std::string& message) {
    if (passed) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
}

#if defined(__APPLE__)
constexpr std::uint32_t kCommand = ci::mod::super, kCommandKey = 0xFFEB;
#else
constexpr std::uint32_t kCommand = ci::mod::alt, kCommandKey = 0xFFE9;
#endif
constexpr std::uint32_t kUp = 0xFF52, kDown = 0xFF54, kRight = 0xFF53, kEnter = 0xFF0D, kEscape = 0xFF1B;

const char* const kThree = R"([{"id":"6","name":"sixth","look":"pulse","shown":false},)"
                           R"({"id":"4","name":"","look":"red","shown":false},)"
                           R"({"id":"1","name":"first","look":"grey","shown":true}])";
const char* const kTwo = R"([{"id":"9","name":"ninth","look":"grey","shown":true},)"
                         R"({"id":"8","name":"eighth","look":"grey","shown":false}])";

struct Rig {
    fs::path root;
    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost game{capabilities};
    PraxWindow window{1.0f};
    std::string selected = "2", sessions = kThree, open, layer = "{}", link = R"({"ready":true})";
    float width = 640, height = 300;
    double now = 100;

    explicit Rig(const char* name) : root(fs::current_path() / name) {
        fs::remove_all(root);
        fs::create_directories(root);
        fs::copy(fs::path(NEXUS_REPO_ROOT) / "scripts", root / "scripts", fs::copy_options::recursive);
        const auto loaded = game.load_game_tree(root.string());
        check(loaded.ok, "the game compiles: " + loaded.error);
        show();
        run();
    }

    std::string state() const {
        return R"({"window":{"width":640,"height":300,"platform":")" +
#if defined(__APPLE__)
               std::string("macos") +
#else
               std::string("linux") +
#endif
               R"("},"lock":{"locked":false},"link":)" + link + R"(,"session":{"id":"1","ai":"ada"},)"
               R"("prompt":{"empty":true,"focused":true},"find":{"open":false},"terminal":{},)"
               R"("modal":{"open":"","covers":false},"tabs":{"tabs":[{"id":"2","kind":"ai","ai":"ada","title":"ada"},)"
               R"({"id":"3","kind":"ai","ai":"bo","title":"bo"},{"id":"5","kind":"terminal","ai":"","title":"sh"}],)"
               R"("selected":")" +
               selected + R"("},"menu":{"open":")" + open + R"(","sessions":)" + sessions + "}}";
    }
    // The game's next tree for the state as it is.
    void show() {
        const auto made = game.call("scripts/views/window.star", "frame", "[" + state() + "," + layer + "]");
        jl::JsonValue frame;
        std::string error;
        if (!made.ok || !jl::parse_json(made.result_json, frame, error)) {
            check(false, "the game's frame: " + made.error + error);
            return;
        }
        check(window.set_theme(jl::json_dump(frame.as_object()->at("theme")), error) &&
                  window.set_tree(jl::json_dump(frame.as_object()->at("view")), error),
              "the tree is taken: " + error);
    }
    void run() {
        now += 1.0 / 60.0;
        std::string error;
        check(window.run(now, width, height, error), "a frame: " + error);
    }
    bool send(ci::Input e) {
        const bool taken = window.offer(e);
        if (!taken) window.push(e);
        run();
        return taken;
    }
    bool pointer(ci::InputKind kind, float x, float y) {
        ci::Input e;
        e.kind = kind;
        e.x = x;
        e.y = y;
        return send(e);
    }
    bool key(std::uint32_t sym, std::uint32_t held = 0, bool repeated = false) {
        ci::Input e;
        e.kind = ci::InputKind::key_down;
        e.key_sym = sym;
        e.modifiers = held;
        e.repeated = repeated;
        return send(e);
    }
    void click(float x, float y) {
        (void)pointer(ci::InputKind::pointer_down, x, y);
        (void)pointer(ci::InputKind::pointer_up, x, y);
    }
    NodeBox box(const std::string& key) {
        const auto b = window.box(key);
        check(b.has_value(), "there is a node " + key);
        return b.value_or(NodeBox{});
    }
    bool menu() const { return window.box("session_menu").has_value(); }
    void click_tab() {
        const auto t = box("tab:" + selected);
        click(t.x + t.w / 2, t.y + t.h / 2);
    }
    std::string said() {
        std::string out;
        for (const auto& e : window.take_events()) out += e;
        return out;
    }
    std::array<int, 3> pixel(float x, float y) {
        Pixels p;
        std::string error;
        check(window.render(p, error), "drawn: " + error);
        const std::size_t at = (static_cast<std::size_t>(y) * p.width_px + static_cast<std::size_t>(x)) * 4u;
        if (at + 2 >= p.rgba.size()) return {-1, -1, -1};
        return {p.rgba[at], p.rgba[at + 1], p.rgba[at + 2]};
    }
};

bool near(const std::array<int, 3>& got, int r, int g, int b, int tolerance = 2) {
    return std::abs(got[0] - r) <= tolerance && std::abs(got[1] - g) <= tolerance && std::abs(got[2] - b) <= tolerance;
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// One click on the selected tab opens the menu under it, and it stays, still.
void a_click_opens_it() {
    Rig rig("menu-click");
    check(!rig.menu(), "closed, it draws nothing");
    const auto tab = rig.box("tab:2");
    const auto title = rig.box("tab:2:label");
    rig.click_tab();
    const std::string said = rig.said();
    check(has(said, R"({"kind":"menu_opened","menu":"session_menu","tab":"2","by":"click"})") && !has(said, "tab_c"),
          "a click on the selected tab opens the menu, and is the menu's alone: " + said);
    const auto menu = rig.box("session_menu");
    check(std::fabs(menu.x - tab.x) < 0.5f && std::fabs(menu.y - (tab.y + tab.h + 4)) < 0.5f && menu.h == 3 * 44,
          "under the tab's highlight by the gap, on its left edge, a row a session");
    const auto first = rig.box("session_menu:row:6:label");
    check(first.text == "sixth" && rig.box("session_menu:row:4:label").text == "new session" &&
              rig.box("session_menu:row:1").text == "first ✓",
          "the names in order, the words for an unnamed one, and the mark on the shown one");
    const auto light = rig.box("session_menu:row:6:light");
    check(std::fabs(light.x - title.x) < 0.5f && light.w == 14 && light.h == 14 && std::fabs(first.x - (light.x + 28)) < 0.5f,
          "the lights start where the tab's title does, half an em across, the names half an em after");
    const auto at = [&](const std::string& row) {
        const auto l = rig.box("session_menu:row:" + row + ":light");
        return rig.pixel(l.x + l.w / 2, l.y + l.h / 2);
    };
    check(near(at("6"), 0x86, 0xc5, 0xff), "at work, the scanner's blue");
    const auto red = at("4");
    check(red[0] > red[1] + 100 && red[0] > red[2] + 100, "down, the cursor's red");
    check(near(at("1"), 0x99, 0x99, 0x99), "stopped, grey");
    // One shape with the tab: the gap between them and the tab's own room are the menu's fill, and the title is over it.
    check(near(rig.pixel(tab.x + tab.w / 2, tab.y + tab.h + 2), 0x2a, 0x2a, 0x2a), "the gap is bridged");
    check(near(rig.pixel(tab.x + tab.w - 5, tab.y + tab.h / 2), 0x2a, 0x2a, 0x2a), "the tab is the shape's fill");
    bool white = false;
    for (float x = title.x; x < title.x + title.w && !white; x += 1) white = near(rig.pixel(x, title.y + title.h / 2), 255, 255, 255, 8);
    check(white, "with its title over it");
    check(!near(rig.pixel(menu.x + menu.w - 1, menu.y + menu.h - 1), 0x2a, 0x2a, 0x2a, 4), "its corners are round");
    for (int i = 0; i < 30; ++i) rig.run();
    const auto still = rig.box("session_menu");
    check(still.x == menu.x && still.w == menu.w && rig.said().empty(), "it stays, and says nothing");

    // The pointer lights a row; a click there picks it.
    const auto row = rig.box("session_menu:row:4");
    check(rig.pointer(ci::InputKind::pointer_move, row.x + row.w - 4, row.y + row.h / 2) && has(rig.said(), "menu_moved"),
          "a row under the pointer is lit, with its event");
    // #86c5ff at half over #2a2a2a.
    check(near(rig.pixel(row.x + row.w - 4, row.y + row.h / 2), 0x58, 0x78, 0x95, 3), "in the hover fill");
    rig.click(row.x + row.w - 4, row.y + row.h / 2);
    const std::string picked = rig.said();
    check(has(picked, R"("by":"pick")") && has(picked, R"({"kind":"menu_picked","menu":"session_menu","row":"4"})") && !rig.menu(),
          "a click on a row picks it: " + picked);

    rig.click_tab();
    rig.click(600, 280);
    check(!rig.menu() && has(rig.said(), R"("by":"outside")"), "a click off the menu closes it");
    rig.click_tab();
    rig.click_tab();
    check(!rig.menu(), "and so does a second click on the tab");
}

// The server is lost: the Disconnected card stands over the tab, so an open menu goes and none opens.
void none_without_a_server() {
    Rig rig("menu-lost");
    check(rig.key(kDown, kCommand) && rig.menu(), "open");
    rig.link = R"({"ready":false,"holds":true})";
    rig.show();
    rig.run();
    check(!rig.menu(), "it closes when the server is lost");
    (void)rig.said();
    check(!rig.key(kEnter) && !has(rig.said(), "menu_picked"), "and has no key");
    (void)rig.key(kDown, kCommand);
    check(!rig.menu(), "nor does one open under the card");
}

void when_none_opens() {
    Rig rig("menu-none");
    rig.sessions = R"([{"id":"1","name":"only","look":"grey","shown":true}])";
    rig.show();
    rig.click_tab();
    check(!rig.menu(), "one session has nothing else to show: a click opens none");
    check(rig.key(kDown, kCommand) && rig.menu(), "but the keys do");
    (void)rig.key(kEscape);
    rig.sessions = kThree;
    rig.open = "account";
    rig.show();
    (void)rig.said();
    rig.click_tab();
    check(!rig.menu() && !rig.key(kDown, kCommand) && !rig.menu(), "none over another menu");
    rig.open = "";
    rig.show();
    const auto bo = rig.box("tab:3");
    rig.click(bo.x + bo.w / 2, bo.y + bo.h / 2);
    check(!rig.menu() && has(rig.said(), R"("kind":"tab_chosen","strip":"tabs:ais","id":"3")"), "a press on another tab selects it alone");
    ci::Input right;
    right.kind = ci::InputKind::pointer_down;
    right.button = 1;
    const auto tab = rig.box("tab:2");
    right.x = tab.x + 10;
    right.y = tab.y + 10;
    check(!rig.window.offer(right), "nor does another button");
}

void it_fits() {
    Rig rig("menu-fits");
    rig.width = 420;
    rig.sessions = R"([{"id":"2","name":"a long first line that the person wrote to start this session off","look":"grey","shown":false},)"
                   R"({"id":"1","name":"first","look":"grey","shown":true}])";
    rig.show();
    rig.run();
    rig.click_tab();
    const auto menu = rig.box("session_menu");
    const auto label = rig.box("session_menu:row:2:label");
    check(menu.x + menu.w <= 416.5f, "a narrow window holds the menu");
    check(label.text.size() > 3 && label.text.compare(label.text.size() - 3, 3, "…") == 0 && label.x + label.w <= menu.x + menu.w,
          "and a long name is cut: " + label.text);
}

void sideways_is_the_tabs_drag() {
    Rig rig("menu-drag");
    const auto from = rig.box("tab:2"), to = rig.box("tab:3");
    const float x = from.x + 4, y = from.y + from.h / 2;
    (void)rig.pointer(ci::InputKind::pointer_down, x, y);
    check(rig.menu(), "the press opens the menu");
    check(rig.pointer(ci::InputKind::pointer_move, x + 20, y + 2) && !rig.menu(), "a drag sideways closes it");
    check(rig.window.take_press_to_kit(), "and hands the press to the strip");
    std::string said = rig.said();
    check(has(said, R"("by":"move")"), "saying so: " + said);
    for (float at = x + 24; at < to.x + to.w - 2; at += 6) (void)rig.pointer(ci::InputKind::pointer_move, at, y);
    (void)rig.pointer(ci::InputKind::pointer_up, to.x + to.w - 2, y);
    said = rig.said();
    check(has(said, "tab_moved") && !has(said, "tab_clicked"), "the tab moves: " + said);

    // Down onto the menu, and then across: the press is the menu's until the lift.
    (void)rig.pointer(ci::InputKind::pointer_down, x, y);
    const auto row = rig.box("session_menu:row:6");
    (void)rig.pointer(ci::InputKind::pointer_move, x, row.y + 10);
    (void)rig.pointer(ci::InputKind::pointer_move, row.x + row.w - 4, row.y + 10);
    check(rig.menu(), "a slide down and across keeps the menu");
    (void)rig.pointer(ci::InputKind::pointer_up, row.x + row.w - 4, row.y + 10);
    check(has(rig.said(), R"("menu_picked","menu":"session_menu","row":"6")"), "and picks the row it lifts on");
}

void the_keys() {
    Rig rig("menu-keys");
    // The lit row, by its hover fill.
    const auto lit = [&]() -> std::string {
        for (const char* row : {"6", "4", "1"}) {
            const auto b = rig.window.box(std::string("session_menu:row:") + row);
            if (b && near(rig.pixel(b->x + b->w - 4, b->y + b->h / 2), 0x58, 0x78, 0x95, 3)) return row;
        }
        return "";
    };
    check(rig.key(kUp, kCommand) && has(rig.said(), R"("by":"keys")") && lit() == "4", "Command-Up opens it one above the shown");
    check(rig.key(kUp) && lit() == "6" && rig.key(kUp) && lit() == "1", "Up goes on, round the end");
    check(rig.key(kDown, kCommand, true) && lit() == "6", "a held Command-Down keeps stepping");
    (void)rig.said();
    ci::Input typed;
    typed.kind = ci::InputKind::text;
    typed.text = "x";
    check(rig.key('x') && rig.window.offer(typed) && rig.key(kRight) && lit() == "6" && rig.said().empty(),
          "typing and every other key are taken and do nothing");
    (void)rig.pointer(ci::InputKind::pointer_move, 600, 280);
    check(lit() == "6", "the pointer off the rows leaves the keys' light");
    check(rig.key(kEnter, kCommand) && has(rig.said(), R"("row":"6")") && !rig.menu(), "Command-Enter picks the lit row");
    (void)rig.key(kDown, kCommand);
    (void)rig.said();
    check(rig.key(kEscape) && has(rig.said(), R"("by":"escape")") && !rig.menu(), "Escape closes it");
    check(!rig.key(kEscape) && !rig.key(kDown), "closed, it takes neither");
    check(!rig.key(kDown, kCommand, true) && !rig.menu(), "nor opens on a held key's repeat");

    // The window's keys that pass it.
    (void)rig.key(kUp, kCommand);
    (void)rig.said();
    check(!rig.key('w', kCommand), "the close key goes on to the window");
    const std::string said = rig.said();
    check(!rig.menu() && has(said, R"("by":"pass","chord":"Command+W","row":"4")"), "past a closed menu, naming the lit row: " + said);
    (void)rig.key(kUp, kCommand);
    check(rig.key('t', kCommand) && rig.menu(), "a window key that is not listed is the menu's");

    rig.layer = R"({"ui_flags":{"session_menu_wrap_sessions":false,"session_menu_repeats":false}})";
    rig.show();
    (void)rig.key(kUp);
    check(lit() == "6" && rig.key(kUp) && lit() == "6", "with the wrap off the light stops at the end, live");
    check(rig.key(kDown, 0, true) && lit() == "6", "and with repeats off a held key does nothing");
}

void tab_keys_carry_it() {
    Rig rig("menu-carry");
    (void)rig.key(kDown, kCommand);
    (void)rig.said();
    // The window selects the tab, as the rules say; the game's next tree has the new tab's sessions.
    check(!rig.key(kRight, kCommand), "a tab key goes on to the window");
    rig.selected = "3";
    rig.sessions = kTwo;
    rig.open = "";
    rig.show();
    rig.run();
    const auto bo = rig.box("tab:3");
    check(rig.menu() && std::fabs(rig.box("session_menu").x - bo.x) < 0.5f && rig.window.box("session_menu:row:9"),
          "the menu opens under the tab it selects");
    check(has(rig.said(), R"("tab":"3","by":"tab")"), "saying which");
    (void)rig.key(kRight, kCommand);
    rig.selected = "5";
    rig.sessions = "[]";
    rig.show();
    rig.run();
    check(!rig.menu(), "none on a terminal");
    (void)rig.key(kRight, kCommand);
    rig.selected = "2";
    rig.sessions = kThree;
    rig.show();
    rig.run();
    check(rig.menu(), "and again on the next AI, with Command still held");
    // Command let go, on the event that says so alone: the menu stays, and is carried no more.
    ci::Input release;
    release.kind = ci::InputKind::key_up;
    release.key_sym = kCommandKey;
    release.modifiers = kCommand;
    (void)rig.send(release);
    check(rig.menu(), "Command let go leaves the menu");
    (void)rig.key(kEscape, kCommand);
    (void)rig.key(kRight, kCommand);
    rig.selected = "3";
    rig.sessions = kTwo;
    rig.show();
    rig.run();
    check(!rig.menu(), "Command let go ends it");
}

void what_the_window_believes() {
    Rig rig("menu-believes");
    // Locked with the menu open: its node goes with all the rest, and unlocked again the state still has it open.
    std::string error;
    check(rig.window.set_tree(R"({"kind":"panel","key":"window","children":[]})", error), "a tree with no menu: " + error);
    rig.run();
    rig.open = "session";
    rig.show();
    rig.run();
    check(has(rig.said(), R"("by":"gone")"), "a window that believes a closed menu open is told");
    for (int i = 0; i < 5; ++i) rig.run();
    check(rig.said().empty(), "once, though the state has not changed yet");
    rig.open = "";
    rig.show();
    rig.run();
    check(rig.said().empty() && !rig.menu(), "and nothing more is said");
    // The game failed on the event that said it closed: the next tree that still has it open is answered.
    (void)rig.key(kDown, kCommand);
    rig.open = "session";
    rig.show();
    (void)rig.key(kEscape);
    check(has(rig.said(), R"("by":"escape")"), "Escape closes it");
    for (int i = 0; i < 5; ++i) rig.run();
    check(rig.said().empty(), "with no new tree nothing is said again");
    rig.show();
    rig.run();
    check(has(rig.said(), R"("by":"gone")") && !rig.menu(), "a new tree that still has it open is told again");
    rig.open = "";
    rig.show();
    rig.run();
    (void)rig.key(kDown, kCommand);
    rig.sessions = "[]";
    (void)rig.said();
    rig.show();
    rig.run();
    check(!rig.menu() && has(rig.said(), R"("by":"gone")"), "a menu whose sessions are gone goes");
}

// The owner's goal: a colour, a layout and a word changed while the window runs, each on the next frame.
void live_edits() {
    Rig rig("menu-live");
    (void)rig.key(kDown, kCommand);
    rig.open = "session";
    rig.layer = R"({"account_menu":{"fill":"#104020","row_height":60,"join":false}})";
    rig.show();
    rig.run();
    const auto menu = rig.box("session_menu");
    const auto tab = rig.box("tab:2");
    check(menu.h == 180, "account_menu.row_height moves the open menu's rows");
    check(near(rig.pixel(menu.x + menu.w - 20, menu.y + 90), 0x10, 0x40, 0x20), "account_menu.fill colours it");
    check(!near(rig.pixel(tab.x + tab.w / 2, tab.y + tab.h + 2), 0x10, 0x40, 0x20) && !rig.window.box("session_menu:shape"),
          "join false draws it as its own box");
    (void)rig.key(kEscape);

    const auto edit = [&](const char* file, const std::string& from, const std::string& to) {
        const fs::path path = rig.root / "scripts" / "views" / file;
        std::ifstream in(path, std::ios::binary);
        std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        in.close();
        const auto at = text.find(from);
        check(at != std::string::npos, std::string(file) + " holds: " + from);
        if (at == std::string::npos) return;
        text.replace(at, from.size(), to);
        std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
    };
    edit("session_labels.star", "return \"new session\"", "return \"untitled\"");
    edit("window_menus.star", "LIGHT_EM = 0.5", "LIGHT_EM = 1.0");
    bool changed = false;
    const auto loaded = rig.game.reload_game_tree_if_changed(rig.root.string(), &changed);
    check(loaded.ok && changed, "the edits compile: " + loaded.error);
    rig.open = "";
    rig.show();
    (void)rig.key(kDown, kCommand);
    check(rig.box("session_menu:row:4:label").text == "untitled", "the word for an unnamed session is the edited one");
    check(rig.box("session_menu:row:4:light").w == 28, "and the light its new size");
}

void refusals() {
    Rig rig("menu-refused");
    const auto refused = [&](const std::string& fields, const std::string& why) {
        std::string error;
        const bool taken = rig.window.set_tree(
            R"({"kind":"panel","key":"w","children":[{"kind":"drop_menu","key":"m","em":28,"fill":"#000000","hover_fill":"#000000")" +
                fields + "}]}",
            error);
        check(!taken && has(error, why), "refused: " + fields + ": " + error);
    };
    refused(R"(,"rows":{})", "is not a list");
    refused(R"(,"rows":[{"label":"x"}])", "has no id");
    refused(R"(,"rows":[{"id":"1","light":"blue"}])", "colour");
    refused(R"(,"keys":[])", "is not an object");
    refused(R"(,"keys":{"next":"ArrowDown"})", "is not a list of chords");
    refused(R"(,"row_height":-4)", "range");
    refused(R"(,"hover_opacity":2)", "range");
    for (const char* bad : {"oklch(", "oklch(1 0)", "oklch(1 0 0) ", "oklch(nan 0 0)"}) {
        refused(std::string(R"(,"mark_ink":")") + bad + "\"", "colour");
    }
    rig.run();
    check(rig.window.box("tab:2").has_value(), "and the last good window stays");
}

}  // namespace

int main() {
    a_click_opens_it();
    when_none_opens();
    none_without_a_server();
    it_fits();
    sideways_is_the_tabs_drag();
    the_keys();
    tab_keys_carry_it();
    what_the_window_believes();
    live_edits();
    refusals();
    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "session menu: all checks passed\n";
    return 0;
}
