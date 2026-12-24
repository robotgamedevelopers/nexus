// The knight rider bar drawn (elements/scanner.cpp) as the game describes it (scripts/views/window_scanner.star), headless,
// at held times: stopped, broken and unknown; 1, 9 and 40 agents; the nudge; a live edit of its colour, its words and its
// layout; a script that breaks; and trees the engine must refuse. The lamps' light itself is app/window's
// (app_window_scanner_glow_test, app_window_scanner_strip_test).
//
// Unit test: no clock, no socket, no network; it works in its own directory.
#include "prax_window.h"
#include "starlark.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

namespace fs = std::filesystem;
using nexus::app::window_prax::Pixels;
using nexus::app::window_prax::PraxWindow;

namespace {

int failures = 0;
void check(bool passed, const std::string& message) {
    if (passed) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
}

constexpr float kRatio = 2.0f, kWidth = 900.0f, kHeight = 80.0f;

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

struct Rgb {
    int r = 0, g = 0, b = 0;
};
bool near(Rgb a, Rgb b, int most = 3) {
    return std::abs(a.r - b.r) <= most && std::abs(a.g - b.g) <= most && std::abs(a.b - b.b) <= most;
}

class Rig {
public:
    explicit Rig(const fs::path& game) {
        const auto loaded = host.load_game_tree(game.string());
        check(loaded.ok, "the game compiles: " + loaded.error);
        std::string error;
        const auto theme = host.call("scripts/views/window_tabs.star", "kit_theme", "[{}]");
        check(theme.ok && window.set_theme(theme.result_json, error), "the kit theme: " + theme.error + error);
    }

    // The bar as the game makes it, or an empty string.
    std::string node(const std::string& cursor, const std::string& layer = "{}") {
        const auto made = host.call("scripts/views/window_scanner.star", "scanner",
                                    "[{\"cursor\":" + cursor + "}," + layer + "," + std::to_string(int(kWidth)) + "]");
        check(made.ok, "scanner(): " + made.error);
        return made.ok ? made.result_json : std::string();
    }
    std::string tree(const std::string& node) { return R"({"kind":"panel","key":"window","padding":20,"children":[)" + node + "]}"; }

    bool draw(const std::string& cursor, double time, const std::string& layer = "{}") {
        std::string error;
        const bool ok = window.frame(tree(node(cursor, layer)), time, kWidth + 40, kHeight, error) && window.render(pixels, error);
        check(ok, "a frame: " + error);
        return ok;
    }

    Rgb at(float x, float y) const {
        const auto px = static_cast<std::size_t>(x * kRatio), py = static_cast<std::size_t>(y * kRatio);
        const auto* p = &pixels.rgba[(py * pixels.width_px + px) * 4];
        return {p[0], p[1], p[2]};
    }
    // The middle of lamp `i`, the strip spread out.
    Rgb lamp(int i) const { return at(20 + 17.304752f / 2 + float(i) * (17.304752f + 4.2f), 20 + 14); }

    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost host{capabilities};
    PraxWindow window{kRatio};
    Pixels pixels;
};

std::string cursor(const std::string& look, int agents, int nudges = 0, const std::string& others = "") {
    return R"({"session":"7","look":")" + look + R"(","agents":)" + std::to_string(agents) + R"(,"nudges":)" +
           std::to_string(nudges) + R"(,"others":[)" + others + "]}";
}

// A lamp wholly lit: at least the scanner's blue, its middle burnt toward white, on a display with no headroom.
bool lit(Rgb c) { return c.r > 0x86 + 20 && c.g > 0xc5 + 10 && c.b >= 0xff - 3; }
const Rgb kGrey{0x27, 0x27, 0x28};

void looks(const fs::path& game) {
    Rig r(game);
    // Stopped: one cell in the prompt's grey, steady.
    r.draw(cursor("grey", 1), 4);
    r.draw(cursor("grey", 1), 5);
    check(near(r.lamp(0), kGrey), "a stopped AI is a cell in the prompt's grey");
    check(near(r.lamp(1), r.at(400, 40)), "and one cell alone");
    check(!r.window.wants_frame(5), "nothing moves while it is stopped");
    const auto box = r.window.box("scanner");
    check(box && std::fabs(box->h - 28) < 0.51f, "the bar is as tall as the prompt's caret");
    // Broken: red, OKLCH 0.62 0.21 27.
    r.draw(cursor("red", 1), 6);
    const Rgb red = r.lamp(0);
    check(red.r > 200 && red.g < 90 && red.b < 90, "a broken AI is red");
    // Unknown: the same cell, hollow.
    r.draw(cursor("outline", 1), 7);
    check(near(r.lamp(0), r.at(400, 40)), "an unknown AI's cell is hollow");
    check(near(r.at(20.6f, 34), kGrey, 8), "with an outline in the prompt's grey");
    check(!r.window.wants_frame(7), "and steady");
    // No cursor: nothing at all.
    r.draw(cursor("none", 1), 8);
    check(!r.window.box("scanner"), "a window with no server has no cursor");
}

void work(const fs::path& game) {
    Rig r(game);
    r.draw(cursor("pulse", 1), 10);
    r.draw(cursor("pulse", 1), 10.75);      // half a sweep: the pulse at its brightest
    check(lit(r.lamp(0)), "one agent's lamp burns at the pulse's top");
    check(r.window.wants_frame(10.75), "frames go on while an AI works");
    r.draw(cursor("pulse", 1), 11.5);
    check(r.lamp(0).b < 140, "and dims at its bottom");

    Rig nine(game);
    nine.draw(cursor("pulse", 9), 20);
    check(lit(nine.lamp(0)) && nine.lamp(8).b < 100, "nine agents: the head starts on the left");
    nine.draw(cursor("pulse", 9), 20.75);
    check(lit(nine.lamp(8)), "and is on the right half a sweep later");
    check(nine.lamp(7).b > nine.lamp(4).b && nine.lamp(4).b >= nine.lamp(1).b, "with the lamps behind it cooling");
    check(!nine.window.box("scanner:badge"), "nine fit: no badge");

    Rig forty(game);
    forty.draw(cursor("pulse", 40), 30);
    const auto badge = forty.window.box("scanner:badge");
    check(badge && badge->text.size() == 3 && badge->text[0] == '+', "forty do not fit: a badge counts the rest");
    if (badge) {
        const int over = std::atoi(badge->text.c_str() + 1);
        check(over > 0 && over < 40 && badge->x + badge->w + 14.98f <= 20 + kWidth * 0.66666667f + 1,
              "inside two thirds of the row, the badge with it: " + badge->text);
    }
}

void nudge(const fs::path& game) {
    Rig r(game);
    r.draw(cursor("pulse", 5), 40);
    r.draw(cursor("pulse", 5), 41);
    r.draw(cursor("pulse", 5, 1), 41.01);
    for (int i = 0; i < 5; ++i) check(lit(r.lamp(i)), "the nudge lights every lamp");
    r.draw(cursor("pulse", 5, 1), 41.33);
    for (int i = 0; i < 5; ++i) check(r.lamp(i).b < 100, "then the bar is dark");
    r.draw(cursor("pulse", 5, 1), 41.366);
    check(lit(r.lamp(0)) && r.lamp(4).b < 100, "and sweeps from the left again");
    // Another session shown: its own strip, and no nudge of the one before it.
    const std::string bo = R"({"session":"8","look":"grey","agents":1,"nudges":3,"others":[{"session":"7","look":"pulse","agents":5}]})";
    r.draw(bo, 41.4);
    check(near(r.lamp(0), kGrey), "another session's cell is its own, and its count of nudges no nudge");
}

// The strips are the window's: with no bar in the tree (a dashboard, the lock screen), an AI's sweep goes on.
void away(const fs::path& game) {
    Rig r(game);
    r.draw(cursor("pulse", 9), 20);
    std::string error;
    for (const double t : {20.2, 20.3, 20.4}) {
        check(r.window.frame(r.tree(R"({"kind":"spacer","key":"nothing"})"), t, kWidth + 40, kHeight, error), "no bar: " + error);
    }
    check(!r.window.box("scanner"), "the bar left the window");
    r.draw(cursor("pulse", 9), 20.75);
    check(lit(r.lamp(8)) && r.lamp(0).b < 200, "back, its head is where it would be had it never been left");
}

// The system's say (v1.0.80 src/view.cpp idleAnimation): Reduce Motion stills it, and saving power does only with the
// person's own time for it, counted from their last key or press.
void comfort(const fs::path& game) {
    Rig r(game);
    const auto busy = cursor("pulse", 9);
    const auto moves = [&](double time, const std::string& layer = "{}") {
        r.draw(busy, time, layer);
        return r.window.wants_frame(time);
    };
    check(moves(70), "an AI at work moves its bar");
    r.window.set_comfort({true, false}, 70);
    check(!moves(70.1), "not under Reduce Motion");
    r.window.set_comfort({false, true}, 0);
    check(moves(70.2), "on battery it goes on, by the shipped setting");
    const std::string ten = R"({"transcript_style":{"battery_animation_idle_seconds":10}})";
    r.window.set_comfort({false, true}, 65);
    check(moves(74.9, ten), "with ten seconds set, it moves until ten after the last key");
    check(!moves(75.1, ten), "and then stands");
    r.window.set_comfort({false, true}, 75.2);
    check(moves(75.3, ten), "the next key starts it again");
    r.window.set_comfort({false, false}, 0);
    check(moves(75.4, ten), "and on mains it always moves");
}

void live(const fs::path& game) {
    Rig r(game);
    const std::string layer = R"({"transcript_style":{"scanner_ink":"#ff0000","scanner_gap":30},"prompt_style":{"fill":"#00ff00"}})";
    r.draw(cursor("grey", 1), 50, layer);
    check(near(r.lamp(0), Rgb{0, 255, 0}), "the layer's grey is the cell's");
    r.draw(cursor("pulse", 2), 51, layer);
    r.draw(cursor("pulse", 2), 51.75, layer);
    const Rgb second = r.at(20 + 17.3f + 30 + 8.6f, 34);
    check(second.r == 255 && second.g == second.b && second.g > 150, "the layer's ink and gap are the bar's");

    // The script, edited while the window stands: the badge's word.
    const fs::path script = game / "scripts" / "views" / "window_scanner.star";
    const std::string text = read_file(script);
    const std::string was = "BADGE_PREFIX = \"+\"";
    const auto at = text.find(was);
    check(at != std::string::npos, "the badge's word is in the script");
    std::string edited = text;
    edited.replace(at, was.size(), "BADGE_PREFIX = \"and \"");
    std::ofstream(script, std::ios::binary | std::ios::trunc) << edited;
    check(r.host.load_game_tree(game.string()).ok, "the edit compiles");
    r.draw(cursor("pulse", 40), 52);
    r.draw(cursor("pulse", 40), 52.5);     // the count has held
    const auto badge = r.window.box("scanner:badge");
    check(badge && badge->text.rfind("and ", 0) == 0, "the edited word is on the next frame");
    std::ofstream(script, std::ios::binary | std::ios::trunc) << "def scanner(:\n";
    check(!r.host.load_game_tree(game.string()).ok, "a broken edit is refused");
    r.draw(cursor("pulse", 40), 53);
    std::ofstream(script, std::ios::binary | std::ios::trunc) << text;
}

void refusals(const fs::path& game) {
    Rig r(game);
    r.draw(cursor("grey", 1), 60);
    const std::string good = r.node(cursor("grey", 1));
    const auto with = [&](const std::string& was, const std::string& now) {
        std::string bad = good;
        const auto at = bad.find(was);
        check(at != std::string::npos, "the node holds " + was);
        if (at != std::string::npos) bad.replace(at, was.size(), now);
        return bad;
    };
    const std::string cases[][2] = {
        {with("\"look\":\"grey\"", "\"look\":\"blue\""), "is not one the kit has"},
        {with("\"agents\":1", "\"agents\":-1"), "agents"},
        {with("\"agents\":1", "\"agents\":1e300"), "agents"},
        {with("\"session\":\"7\"", "\"session\":\"\""), "has no session"},
        {with("\"others\":[]", "\"others\":[3]"), "others[0]"},
        {with("\"curve\":[[0,0]", "\"curve\":[[0,7]"), "curve"},
        {with("\"curve\":[[0,0]", "\"curve\":[[0.1,0]"), "curve"},
        {with("\"decay\":0.35", "\"decay\":60"), "decay"},
        {with("\"seconds\":1.5", "\"seconds\":0.1"), "seconds"},
        {with("\"room\":900", "\"room\":\"wide\""), "room"},
    };
    for (const auto& [bad, why] : cases) {
        std::string error;
        check(!r.window.frame(r.tree(bad), 61, kWidth + 40, kHeight, error) && error.find(why) != std::string::npos,
              "refused for " + why + " (said: " + error + ")");
    }
    std::string error;
    check(r.window.refresh(62, error) && r.window.render(r.pixels, error) && near(r.lamp(0), kGrey),
          "a refused tree leaves the last good bar");
    // Every agent there could be, in a sliver of a row: one lamp and the badge, no more.
    check(r.window.frame(r.tree(r.node(cursor("pulse", 1000000), R"({"ui_style":{"scanner_share_percent":1}})")), 63, kWidth + 40,
                         kHeight, error) && r.window.render(r.pixels, error), "a million agents: " + error);
    const auto badge = r.window.box("scanner:badge");
    check(badge && badge->text == "+999999", "are one lamp and a number");
}

}  // namespace

int main() {
    const fs::path game = fs::current_path() / "game";
    fs::remove_all(game);
    fs::create_directories(game / "scripts" / "views");
    for (const char* name : {"theme.star", "window_tabs.star", "window_scanner.star"}) {
        fs::copy_file(fs::path(NEXUS_REPO_ROOT) / "scripts" / "views" / name, game / "scripts" / "views" / name);
    }
    looks(game);
    work(game);
    nudge(game);
    away(game);
    comfort(game);
    live(game);
    refusals(game);
    if (failures != 0) return 1;
    std::cout << "the knight rider bar: all passed\n";
    return 0;
}
