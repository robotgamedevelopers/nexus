// The Prax window draws the tab strip the game describes from the window's state, headless, and a change to the game's
// Starlark or to the settings layer is drawn on the next frame with no restart; a script that fails to compile or to
// run leaves the last good view drawn, with the error shown; the engine refuses a tree or theme it cannot draw as the
// game wrote it; as the window engine's painter it draws the whole window, the hand-drawn picture under the header, and says
// what the person did as events (roadmap row 4.3; docs/ui-customization.md).
//
// Unit test: no clock, no socket, no network; it works in its own directory (a copy of the two scripts it drives).
#include "input_events.h"
#include "prax_painter.h"
#include "prax_window.h"
#include "starlark.h"

#include "json_lite.h"

#include "core/interface/interface.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifndef NEXUS_REPO_ROOT
#error "NEXUS_REPO_ROOT names the repository whose scripts/views the test copies"
#endif

namespace fs = std::filesystem;
using nexus::app::window_prax::NodeBox;
using nexus::app::window_prax::Pixels;
using nexus::app::window_prax::PraxWindow;

namespace {

int failures = 0;

void check(bool passed, const std::string& message) {
    if (passed) return;
    std::cerr << "FAIL: " << message << '\n';
    ++failures;
}

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    return text.str();
}

void write_file(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

struct Rgb {
    int r;
    int g;
    int b;
};

// How many pixels of `box` (logical px, at `ratio`) are within `tolerance` of `want` on every channel.
std::size_t count_near(const Pixels& p, const NodeBox& box, float ratio, Rgb want, int tolerance) {
    std::size_t n = 0;
    const auto x0 = static_cast<std::uint32_t>(std::max(0.0f, box.x * ratio));
    const auto y0 = static_cast<std::uint32_t>(std::max(0.0f, box.y * ratio));
    const auto x1 = std::min(p.width_px, static_cast<std::uint32_t>((box.x + box.w) * ratio));
    const auto y1 = std::min(p.height_px, static_cast<std::uint32_t>((box.y + box.h) * ratio));
    for (std::uint32_t y = y0; y < y1; ++y) {
        for (std::uint32_t x = x0; x < x1; ++x) {
            const std::uint8_t* px = &p.rgba[(static_cast<std::size_t>(y) * p.width_px + x) * 4u];
            if (std::abs(px[0] - want.r) <= tolerance && std::abs(px[1] - want.g) <= tolerance &&
                std::abs(px[2] - want.b) <= tolerance) {
                ++n;
            }
        }
    }
    return n;
}

std::size_t area(const NodeBox& box, float ratio) {
    return static_cast<std::size_t>(box.w * ratio) * static_cast<std::size_t>(box.h * ratio);
}

struct Game {
    nexus::starlark::CapabilityHost capabilities;
    nexus::starlark::StarlarkHost host{capabilities};
    std::string root;

    nexus::starlark::CallResult call(const char* fn, const std::string& args) {
        return host.call("scripts/views/window_tabs.star", fn, args);
    }
    std::string must(const char* fn, const std::string& args) {
        const auto result = call(fn, args);
        check(result.ok, std::string("window_tabs.star ") + fn + ": " + result.error);
        return result.result_json;
    }
};

// One frame of the game's view of `state` over the settings `layer`, at `time` seconds.
bool draw(Game& game, PraxWindow& window, const std::string& state, const std::string& layer, double time,
          Pixels& pixels, std::string* view_out = nullptr) {
    std::string error;
    check(window.set_theme(game.must("kit_theme", "[" + layer + "]"), error), "the game's kit theme is taken: " + error);
    const std::string view = game.must("tab_view", R"([{"tabs":)" + state + "}," + layer + "]");
    if (view_out != nullptr) *view_out = view;
    if (!window.frame(view, time, 640.0f, 200.0f, error)) {
        check(false, "frame: " + error);
        return false;
    }
    if (!window.render(pixels, error)) {
        check(false, "render: " + error);
        return false;
    }
    return true;
}

std::string json_string(const std::string& s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        if (c == '\n') {
            out += "\\n";
            continue;
        }
        out.push_back(c);
    }
    return out + "\"";
}

// A tree the engine must refuse, and why it says it did.
void refused(PraxWindow& window, const std::string& tree, const std::string& why_has, const std::string& what) {
    std::string error;
    check(!window.frame(tree, 9.0, 640.0f, 200.0f, error) && error.find(why_has) != std::string::npos,
          "the engine refuses " + what + " (said: " + error + ")");
}

// The whole header (window_tabs.star view, elements/tab_row.h): a strip a group; the clock at the end, which gives a
// wide selected tab its room; the selected tab scrolled into sight once and not again; a row split round a camera
// housing; the control under the selected title; the focus on the selected tab alone; and no hover left behind by a
// pointer that did not choose the tab.
void header_row(const fs::path& repo) {
    namespace ci = nexus::core::interface;
    Game game;
    const auto loaded = game.host.load_game_tree(repo.string());
    check(loaded.ok, "the shipped game compiles: " + loaded.error);
    auto window = std::make_unique<PraxWindow>(1.0f);
    std::string error;
    float width = 1000.0f;
    double now = 100.0;
    const auto show = [&](const std::string& state, const std::string& layer) {
        const auto made = game.host.call("scripts/views/window.star", "frame", "[" + state + "," + layer + "]");
        check(made.ok, "the game's frame: " + made.error);
        // {"theme":..., "view":...}: taken apart by the engine's own reader in production (window_host.cpp).
        nexus::starlark::detail::JsonValue frame;
        if (!made.ok || !nexus::starlark::detail::parse_json(made.result_json, frame, error)) return;
        const auto& parts = *frame.as_object();
        now += 1.0;
        check(window->set_theme(nexus::starlark::detail::json_dump(parts.at("theme")), error) &&
                  window->frame(nexus::starlark::detail::json_dump(parts.at("view")), now, width, 300.0f, error),
              "the header is drawn: " + error);
    };
    const auto state = [&](const std::string& tabs, const std::string& selected, const std::string& more = {},
                           const std::string& of_window = {}) {
        return R"({"window":{"width":)" + std::to_string(width) + R"(,"height":300,"platform":"linux")" + of_window +
               R"(},"lock":{"locked":false},"link":{"ready":true},"modal":{"open":"","covers":false},)"
               R"("clock":{"weekday":4,"day":24,"month":12,"year":2026,"hour":22,"minute":45,"second":7},)"
               R"("tabs":{"tabs":[)" + tabs + R"(],"selected":")" + selected + "\"}" + more + "}";
    };
    const auto ai = [](const std::string& id, const std::string& name, const std::string& more = {}) {
        return R"({"id":")" + id + R"(","kind":"ai","ai":")" + name + R"(","title":")" + name + "\"" + more + "}";
    };
    const std::string three = R"({"id":"1","kind":"dashboard","ai":"","title":"sprint"},)" + ai("2", "ada") + "," +
                              ai("3", "bo") + R"(,{"id":"9","kind":"terminal","ai":"","title":"zsh"})";
    const auto at = [&](const std::string& key) {
        const auto box = window->box(key);
        check(box.has_value(), key + " is laid out");
        return box.value_or(NodeBox{});
    };
    const auto near = [](float a, float b) { return std::abs(a - b) <= 0.6f; };

    show(state(three, "2"), "{}");
    check(window->count("tab_strip") == 3 && at("tabs:dashboards").x < at("tabs:ais").x &&
              at("tabs:ais").x < at("tabs:terminals").x,
          "a strip for each group, in the groups' order");
    check(near(at("tab:1").x, 22.4f), "the first tab stands at tab_style.leading: " + std::to_string(at("tab:1").x));
    check(near(at("tab:2").x - (at("tab:1").x + at("tab:1").w), 8.0f) && near(at("tab:9").x - (at("tab:3").x + at("tab:3").w), 8.0f),
          "and the rest tab_style.gap apart, across the strips too");
    const auto clock = at("header_row:trailing");
    check(clock.text == "Thu 24 Dec 10:45 PM", "the clock says the date and the time: " + clock.text);
    check(near(clock.x + clock.w, 1000.0f - 22.4f) && near(clock.y + clock.h / 2.0f, 26.5f),
          "at the row's end, in its middle: " + std::to_string(clock.x + clock.w) + ", " + std::to_string(clock.y + clock.h / 2));
    const auto lane = at("header_row:lane");
    check(near(lane.x + lane.w, clock.x - 16.0f), "the tabs have the room before it");
    Pixels pixels;
    check(window->render(pixels, error) && count_near(pixels, clock, 1.0f, Rgb{0xf3, 0xf3, 0xf3}, 24) > 20,
          "it is drawn in ui_colors.clock_ink");

    // Words, colour and size, live: the layer's own.
    show(state(three, "2"), R"({"clock":{"format":"{hour24}:{minute}:{second}"},"ui_style":{"clock_size":14},)"
                            R"("ui_colors":{"clock_ink":"#00ff00"},"tab_groups":[{"id":"terminals","types":["terminal"]}]})");
    const auto small = at("header_row:trailing");
    check(small.text == "22:45:07" && small.w < clock.w && window->render(pixels, error) &&
              count_near(pixels, small, 1.0f, Rgb{0, 255, 0}, 40) > 5,
          "a layer's format, size and ink are on the next frame: " + small.text);
    check(near(at("tab:9").x, 22.4f) && at("tab:1").x > at("tab:9").x, "and its order of the groups");
    show(state(three, "2"), R"({"clock":{"visible":false}})");
    check(!window->box("header_row:trailing") && near(at("header_row:lane").w, 1000.0f), "no clock leaves the tabs the row");

    // More tabs than the row holds: the selected one is in sight at the first layout, whole; one selected later is
    // scrolled to; the person's own scrolling is then left alone.
    std::string many;
    for (int i = 1; i <= 20; ++i) many += (i == 1 ? "" : ",") + ai(std::to_string(i), "assistant " + std::to_string(i));
    const auto in_sight = [&](const std::string& id) {
        const auto tab = at("tab:" + id), row = at("header_row:lane");
        return tab.x >= row.x - 0.6f && tab.x + tab.w <= row.x + row.w + 0.6f;
    };
    window = std::make_unique<PraxWindow>(1.0f);
    show(state(many, "20"), "{}");
    check(in_sight("20") && !in_sight("1"), "the last tab is in sight at once");
    show(state(many, "1"), "{}");
    check(in_sight("1"), "and the first, once selected");
    show(state(many, "10"), "{}");
    check(in_sight("10"), "and one between");
    const auto held = at("tab:10").x;
    {
        ci::Input wheel;
        wheel.kind = ci::InputKind::scroll;
        wheel.x = 200.0f;
        wheel.y = 20.0f;
        wheel.dx = 160.0f;
        (void)window->offer(wheel);
        window->push(wheel);
        check(window->refresh(now, error), "the wheel over the tabs: " + error);
        const auto moved = at("tab:10").x;
        show(state(many, "10"), "{}");
        check(!near(moved, held) && near(at("tab:10").x, moved),
              "the row scrolls and is not pulled back: " + std::to_string(held) + ", " + std::to_string(moved) + ", " +
                  std::to_string(at("tab:10").x));
    }
    // With widths only the layout knows it is scrolled to as well.
    show(state(many, "20"), R"({"tab_style":{"reserve_width":false}})");
    check(in_sight("20"), "a tab of its own width is in sight");

    // A narrow window: the selected tab has its whole width, and the clock what is left, cut.
    width = 460.0f;
    const std::string wide = ai("1", "a rather long name") + "," + ai("2", "bo");
    show(state(wide, "1"), "{}");
    const auto pill = at("tab:1");
    const auto cut = window->box("header_row:trailing");
    check(in_sight("1") && cut && cut->x + cut->w <= 460.6f && cut->w > 20.0f && cut->w < clock.w,
          "the clock yields to the selected tab: " + std::to_string(pill.w) + ", " + std::to_string(cut ? cut->w : -1.0f));
    width = 1000.0f;

    // A camera housing over the row: the tabs left of it, the clock right of it, and the row as tall as it.
    show(state(three, "2", {}, R"(,"notch":{"left":400,"top":0,"right":600,"bottom":70})"), "{}");
    check(near(at("header_row:lane").w, 388.0f) && near(at("header_row").h, 70.0f) &&
              at("header_row:trailing").x > 612.0f && near(at("header_line").y, 70.0f),
          "the row is split round the housing");
    show(state(three, "2", {}, R"(,"notch":{"left":200,"top":0,"right":600,"bottom":70})"), "{}");
    check(near(at("header_row").y, 70.0f) && near(at("header_row:lane").x, 0.0f), "or stands under it, with no room beside");

    // The account's control, where the accounts are no card.
    const std::string named = ai("2", "ada", R"(,"account":{"label":"the work account","auto":false})") + "," + ai("3", "bo");
    show(state(named, "2"), R"({"centered_account_menu":false})");
    const auto control = at("tab:2:caption");
    check(control.text == "Account · the work account" && control.y > at("tab:2:label").y &&
              control.x + control.w <= at("tab:2").x + at("tab:2").w + 0.6f && !window->box("tab:3:caption"),
          "the control stands under the selected title, inside its tab: " + control.text);
    const auto input = [&](ci::InputKind kind, float x, float y, std::uint32_t sym = 0) {
        ci::Input e;
        e.kind = kind;
        e.x = x;
        e.y = y;
        e.key_sym = sym;
        const bool taken = window->offer(e);
        if (!taken) window->push(e);
        check(window->refresh(now, error), "an input: " + error);
    };
    using Kind = ci::InputKind;
    (void)window->take_events();
    input(Kind::pointer_down, control.x + 5.0f, control.y + control.h / 2.0f);
    input(Kind::pointer_up, control.x + 5.0f, control.y + control.h / 2.0f);
    std::string said;
    for (const auto& e : window->take_events()) said += e;
    check(said == R"({"kind":"tab_caption","strip":"tabs:ais","id":"2"})", "a click on it is its own and not the tab's: " + said);

    // The pointer rests on a tab a key then leaves alone: no hover is drawn until it moves.
    show(state(three, "3"), "{}");
    const auto rest = at("tab:1");
    const auto lit = [&] {
        check(window->render(pixels, error), "rendered: " + error);
        return count_near(pixels, rest, 1.0f, Rgb{0x30, 0x30, 0x30}, 2) * 2 > area(rest, 1.0f);
    };
    input(Kind::pointer_move, rest.x + 3.0f, rest.y + 5.0f);
    now += 2.0;
    check(window->refresh(now, error) && lit(), "a hovered tab is lit in ui_colors.control_hover");
    input(Kind::key_down, 0.0f, 0.0f, '2');
    show(state(three, "2"), "{}");
    check(!lit(), "not once a key chose another tab");
    input(Kind::pointer_move, rest.x + 4.0f, rest.y + 5.0f);
    now += 2.0;
    check(window->refresh(now, error) && lit(), "and again when the pointer moves");

    // Steps by the arrows: out of the dashboard's strip by the window, and on within the AIs' by the strip itself. The
    // pointer, still on the dashboard's tab, lights nothing on the way (v1: keyboardTabSelection, until it moves).
    show(state(three, "1"), "{}");
    input(Kind::pointer_down, rest.x + 4.0f, rest.y + 5.0f);
    input(Kind::pointer_up, rest.x + 4.0f, rest.y + 5.0f);
    (void)window->take_events();
    input(Kind::key_down, 0.0f, 0.0f, 0xFF53);
    said.clear();
    for (const auto& e : window->take_events()) said += e;
    check(said == R"({"kind":"strip_end","strip":"tabs:dashboards","key":"right"})", "Right leaves the strip: " + said);
    show(state(three, "2"), "{}");
    check(!lit(), "the tab left is dark");
    input(Kind::key_down, 0.0f, 0.0f, 0xFF53);
    show(state(three, "3"), "{}");
    check(!lit(), "and stays dark at the next step");
}

// The selected tab breathes, and stands still under the system's reduced motion, and on battery once the person has been
// away for the setting's time (v1: src/view.cpp idleAnimation).
void motion(Game& game) {
    PraxWindow window(2.0f);
    const std::string state = R"({"tabs":[{"id":"2","kind":"ai","ai":"ada","title":"ada"}],"selected":"2"})";
    const std::string layer = R"({"tab_style":{"selected_fill":"#ffffff","selected_opacity":0.5},"transcript_style":)"
                              R"({"highlight_energy":1,"highlight_seconds":4,"battery_animation_idle_seconds":10}})";
    // A pixel of the fill, left of the title, at `time`.
    const auto fill_at = [&](double time) {
        Pixels p;
        if (!draw(game, window, state, layer, time, p)) return -1;
        const auto box = window.box("tab:2");
        check(box.has_value(), "the tab is laid out");
        if (!box) return -1;
        const auto x = static_cast<std::size_t>((box->x + 4) * 2), y = static_cast<std::size_t>((box->y + box->h / 2) * 2);
        return static_cast<int>(p.rgba[(y * p.width_px + x) * 4u]);
    };
    (void)fill_at(0.0);
    const int high = fill_at(5.0), low = fill_at(7.0);   // a quarter and three quarters of a breath
    check(high > low + 8, "the selected tab breathes: " + std::to_string(high) + ", " + std::to_string(low));
    check(window.wants_frame(7.0), "and wants frames for it");

    nexus::app::engine::WindowComfort system;
    system.reduced_motion = true;
    window.set_comfort(system, 11.0);
    const int still = fill_at(9.0);
    check(still == fill_at(11.0) && still < high && still > low, "still under reduced motion, at its own opacity: " + std::to_string(still));
    check(!window.wants_frame(11.0), "and no frame is wanted");

    system = {};
    system.saving_power = true;
    window.set_comfort(system, 11.0);
    check(fill_at(13.0) != still && window.wants_frame(13.0), "on battery it breathes for a while after a key");
    check(fill_at(21.5) == still && !window.wants_frame(21.5), "and stands still ten seconds after the last one");
    system.saving_power = false;
    window.set_comfort(system, 11.0);
    check(fill_at(25.0) != still, "on the mains it goes on");
}

}  // namespace

int main() {
    // A press carries its place in a double click to Prax (v1's tabs open their menu on a first click alone); a core that
    // counts none sends 0, and each of its presses is a first one. Moves and releases have none.
    {
        namespace ci = nexus::core::interface;
        ci::Input press;
        press.kind = ci::InputKind::pointer_down;
        PrAppEvent told{};
        for (const auto& [sent, clicks] : {std::pair{0u, 1u}, std::pair{1u, 1u}, std::pair{2u, 2u}, std::pair{3u, 3u}, std::pair{300u, 255u}}) {
            press.clicks = sent;
            check(nexus::app::window_prax::prax_event(press, told) && told.pointer.clicks == clicks,
                  "a press of count " + std::to_string(sent) + " is Prax's count " + std::to_string(clicks));
        }
        press.kind = ci::InputKind::pointer_up;
        press.clicks = 2;
        check(nexus::app::window_prax::prax_event(press, told) && told.pointer.clicks == 0, "a release has no count");
    }

    constexpr float kRatio = 2.0f;

    // The window's own state, as the engine gives it (app/engine/window_sections/tabs.cpp): its tabs in the strip's order
    // and the selected one.
    const std::string tabs =
        R"("tabs":[{"id":"2","kind":"ai","ai":"ada","title":"ada"},{"id":"3","kind":"ai","ai":"bo","title":"bo"}])";
    const std::string state = "{" + tabs + R"(,"selected":"3"})";
    const std::string state_first = "{" + tabs + R"(,"selected":"2"})";
    const std::string state_none = "{" + tabs + R"(,"selected":"99"})";

    // The game, copied into this test's own directory so that it can be edited as a person would edit it.
    const fs::path game_dir = fs::current_path() / "game";
    fs::remove_all(game_dir);
    fs::create_directories(game_dir / "scripts" / "views");
    const fs::path repo = NEXUS_REPO_ROOT;
    for (const auto& entry : fs::directory_iterator(repo / "scripts" / "views")) {
        if (entry.path().extension() == ".star") {
            fs::copy_file(entry.path(), game_dir / "scripts" / "views" / entry.path().filename());
        }
    }
    Game game;
    game.root = game_dir.string();
    const auto loaded = game.host.load_game_tree(game.root);
    check(loaded.ok, "the game compiles: " + loaded.error);

    PraxWindow window(kRatio);
    check(window.ready(), "Prax gives a font system, shaper, tree, UI context, kit and CPU renderer");
    if (!window.ready()) return 1;
    std::string error;
    check(!window.frame(R"({"kind":"panel"})", 0.5, 640.0f, 200.0f, error) && !error.empty(),
          "no frame is drawn before the game's theme");

    // 1. The tab strip as the game describes it: v1's strip, one tab per AI, the selected one filled.
    Pixels pixels;
    if (!draw(game, window, state, "{}", 1.0, pixels)) return 1;
    const auto strip = window.box("tabs:ais");
    auto ada = window.box("tab:2");
    auto bo = window.box("tab:3");
    const auto ada_label = window.box("tab:2:label");
    const auto bo_label = window.box("tab:3:label");
    check(strip && ada && bo && ada_label && bo_label, "the strip, both tabs and their labels are laid out");
    if (!(strip && ada && bo && ada_label && bo_label)) return 1;
    // v1 places the strip at tab_style.height plus strip_border_height, 52 + 1 (src/view.cpp strip), and the kit draws
    // its 1 px rule under that box, which is content-box sized (Prax kit_choice.cpp StripBox): 54 laid out, as in v1,
    // which makes the same kit call at the same pin.
    check(strip->h == 54.0f, "the strip is v1's 52 + 1 placed, plus the kit's 1 px rule: " + std::to_string(strip->h));
    check(ada->x < bo->x, "the tabs keep the state's order");
    check(ada_label->text == "Ada" && bo_label->text == "Bo", "a tab's text is the AI's name, capitalised as v1's");
    check(ada_label->w > 0.0f && bo_label->w > 0.0f, "the labels were shaped with a font");
    check(pixels.width_px == 1280 && pixels.height_px == 400, "the frame is its size times the pixel ratio");
    // At the moment of choosing, the selected pill flashes above its resting fill (v1: highlight, flash_seconds).
    const Rgb resting{67, 99, 128};   // tab_style.selected_fill #86c5ff at selected_opacity 0.5 over the strip's black
    check(count_near(pixels, *bo, kRatio, resting, 10) * 4 < area(*bo, kRatio),
          "at the moment of choosing the pill is brighter than its resting fill");

    // At rest (flash spent, the pulse's sine at zero: t = 8 s on a 4 s period), it is the resting fill.
    if (!draw(game, window, state, "{}", 8.0, pixels)) return 1;
    bo = window.box("tab:3");
    ada = window.box("tab:2");
    check(bo && count_near(pixels, *bo, kRatio, resting, 14) * 4 > area(*bo, kRatio),
          "at rest the selected tab is filled with selected_fill at selected_opacity");
    check(ada && count_near(pixels, *ada, kRatio, resting, 14) == 0, "an unselected tab is not filled");
    const auto bo_label_rest = window.box("tab:3:label");
    const auto ada_label_rest = window.box("tab:2:label");
    check(bo_label_rest && count_near(pixels, *bo_label_rest, kRatio, Rgb{255, 255, 255}, 30) > 0,
          "the selected title is drawn white");
    check(ada_label_rest && count_near(pixels, *ada_label_rest, kRatio, Rgb{0x99, 0x99, 0x99}, 30) > 0,
          "the other title is drawn #999999");
    check(ada_label_rest && count_near(pixels, *ada_label_rest, kRatio, Rgb{255, 255, 255}, 30) == 0,
          "the other title is not white");

    // reserve_width: a tab is as wide as its title in either weight, so selecting another moves nothing.
    const float bo_w = bo ? bo->w : 0.0f;
    const float ada_x = ada ? ada->x : 0.0f;
    if (!draw(game, window, state_first, "{}", 9.0, pixels)) return 1;
    const auto bo_after = window.box("tab:3");
    const auto ada_after = window.box("tab:2");
    check(bo_after && bo_after->w == bo_w && ada_after && ada_after->x == ada_x,
          "tabs keep their widths and places when the selection moves (reserve_width)");

    // The kit's selection follows the tree: a tree that selects no tab it holds leaves no tab chosen, and no accent
    // rule is drawn (Prax keeps its own choice otherwise).
    if (!draw(game, window, state_none, "{}", 10.0, pixels)) return 1;
    const Rgb accent{0x86, 0xc5, 0xff};
    const auto none_strip = window.box("tabs:ais");
    check(none_strip && count_near(pixels, *none_strip, kRatio, accent, 6) == 0,
          "with no tab of the tree selected, no tab is drawn chosen");
    check(window.take_events().empty(), "and the kit reports no choice of its own");

    // 2. A setting changed in the layer (config, no code): drawn on the next frame.
    const std::string green =
        R"({"tab_style":{"selected_fill":"#00ff00","selected_opacity":1.0,"height":60},)"
        R"("transcript_style":{"idle_animations":false}})";
    if (!draw(game, window, state, green, 11.0, pixels)) return 1;
    const auto bo_green = window.box("tab:3");
    check(bo_green && count_near(pixels, *bo_green, kRatio, Rgb{0, 255, 0}, 8) * 4 > area(*bo_green, kRatio),
          "a layer's tab_style.selected_fill is drawn on the next frame");
    const auto taller = window.box("tabs:ais");
    check(taller && taller->h == 62.0f, "a layer's tab_style.height (52 to 60) is drawn on the next frame");
    // The person's palette overrides come last, over the strip's own fill (v1: windowTheme).
    const auto palette_first = game.must("kit_theme", R"([{"ui_palette":{"bg1":"#123456"}}])");
    check(palette_first.find("\"bg1\":\"#123456\"") != std::string::npos,
          "a person's ui_palette slot wins over the surface settings: " + palette_first);
    // A layer that cannot be put together fails the call: the window keeps drawing with the last good one. One with a value
    // out of its range never comes here (window_settings.star check_layer, app/engine/window_layer.h).
    const auto bad_layer = game.call("kit_theme", R"([{"tab_style":5}])");
    check(!bad_layer.ok && bad_layer.error.find("does not resolve") != std::string::npos,
          "a broken settings layer is refused, not replaced by the defaults: " + bad_layer.error);

    // 3. The game's Starlark edited while it runs: the next frame shows it, with no restart.
    const fs::path tabs_file = game_dir / "scripts" / "views" / "window_tabs.star";
    std::string source = read_file(tabs_file);
    const std::string title = "        return name[:1].upper() + name[1:]\n";
    const std::string upper = "        return name.upper()\n";
    const auto at = source.find(title);
    check(at != std::string::npos, "window_tabs.star has tab_title's return");
    if (at == std::string::npos) return 1;
    source.replace(at, title.size(), upper);
    // The script's own test (run as it compiles) is edited with it, as its author would.
    const std::string expected = R"(["Ada", "Bo"])";
    const auto expected_at = source.find(expected);
    check(expected_at != std::string::npos, "window_tabs.star's own test names v1's titles");
    if (expected_at == std::string::npos) return 1;
    source.replace(expected_at, expected.size(), R"(["ADA", "BO"])");
    write_file(tabs_file, source);
    bool changed = false;
    const auto edited = game.host.reload_game_tree_if_changed(game.root, &changed);
    check(edited.ok && changed, "the edited script is compiled in: " + edited.error);
    std::string last_good;
    if (!draw(game, window, state, "{}", 12.0, pixels, &last_good)) return 1;
    const auto edited_label = window.box("tab:3:label");
    check(edited_label && edited_label->text == "BO", "the edited tab_title is drawn on the next frame");

    // 4. A broken edit: the last good view stays, with the error shown in the words the game gives.
    write_file(tabs_file, source + "\ndef broken(:\n");
    const auto broken = game.host.reload_game_tree_if_changed(game.root, &changed);
    check(!broken.ok && !changed && !broken.error.empty(), "a script that does not compile is refused");
    const std::string shown = game.must("with_error", "[" + last_good + "," + json_string(broken.error) + ",{}]");
    check(window.frame(shown, 13.0, 640.0f, 200.0f, error), "the last good view with the error is drawn: " + error);
    const auto kept = window.box("tab:3:label");
    const auto banner = window.box("script_error");
    check(kept && kept->text == "BO", "the last good view is still drawn");
    check(banner && banner->text.rfind("script error: ", 0) == 0 &&
              banner->text.size() > std::string("script error: ").size() &&
              banner->text.find(" - showing the last good version") != std::string::npos,
          "the error is shown over the last good view");
    check(banner && banner->w > 0.0f, "the error line is laid out");

    // 5. An edit that compiles (its own test passes) and fails when the view runs on a tab the test does not hold:
    // the call fails, and the last good view is drawn with its error.
    const auto upper_at = source.find(upper);
    check(upper_at != std::string::npos, "the edited return is there");
    if (upper_at == std::string::npos) return 1;
    source.replace(upper_at, upper.size(),
                   "        return name.upper() + (1 if tab.get(\"title\") == \"crash\" else \"\")\n");
    write_file(tabs_file, source);
    const auto runs = game.host.reload_game_tree_if_changed(game.root, &changed);
    check(runs.ok && changed, "the edit that fails only when it runs compiles: " + runs.error);
    const auto failed =
        game.call("tab_view", R"([{"tabs":{"tabs":[{"id":"4","kind":"ai","ai":"cy","title":"crash"}],"selected":"4"}},{}])");
    check(!failed.ok && !failed.error.empty(), "the view fails when it runs");
    const std::string runtime = game.must("with_error", "[" + last_good + "," + json_string(failed.error) + ",{}]");
    check(window.frame(runtime, 14.0, 640.0f, 200.0f, error), "the last good view with the runtime error is drawn");
    const auto runtime_banner = window.box("script_error");
    check(runtime_banner && runtime_banner->text.rfind("script error: ", 0) == 0 && window.box("tab:3:label"),
          "a view that fails to run leaves the last good view, with its error");

    // 6. As the window engine's painter: the whole window, with the hand-drawn picture under the header, pixel for
    // pixel; a click on a tab chooses it; a drag moves it; a press that began on the hand-drawn picture, and its
    // release over the header, are not the window's; a refused tree leaves the last one.
    {
        namespace ci = nexus::core::interface;
        using nexus::app::engine::WindowPainter;
        auto painter = nexus::app::window_prax::make_prax_painter();
        constexpr std::uint32_t kW = 1280, kH = 400;   // 640 x 200 logical at 2x
        // The hand-drawn picture: every pixel says where it is.
        std::vector<std::uint8_t> hand(static_cast<std::size_t>(kW) * kH * 4u);
        for (std::uint32_t y = 0; y < kH; ++y) {
            for (std::uint32_t x = 0; x < kW; ++x) {
                auto* p = hand.data() + (static_cast<std::size_t>(y) * kW + x) * 4u;
                p[0] = static_cast<std::uint8_t>(x % 251);
                p[1] = static_cast<std::uint8_t>(y % 241);
                p[2] = 200;
                p[3] = 255;
            }
        }
        std::vector<std::uint8_t> frame;
        WindowPainter::Events events;
        std::string paint_error;
        // The strip's keys are a dashboard's tab's alone (window_tabs.star); the key checks below ask for them.
        bool keys = false;
        const auto window_of = [&](const std::string& of_state, const std::string& extra) {
            // window.star's frame: the header, and the hand-drawn page under it.
            std::string header = game.must("header", R"([{"tabs":)" + of_state + "},{}]");
            const auto at = header.find("false", header.find("\"keys\""));
            check(at != std::string::npos, "an AI's tab leaves the arrows to its prompt");
            if (keys && at != std::string::npos) header.replace(at, 5, "true");
            return R"({"kind":"panel","key":"window","background":"app","overflow":"clip","width_percent":100,)"
                   R"("height_percent":100,"children":[)" +
                   header + R"(,{"kind":"legacy","key":"page","flex":"fill","min_height":0})" + extra + "]}";
        };
        const auto show = [&](const std::string& of_state, const std::string& extra = {}) {
            return painter->show(game.must("kit_theme", "[{}]"), window_of(of_state, extra), paint_error);
        };
        const auto paint = [&](double at) {
            nexus::app::engine::WindowPaint p;
            p.legacy = {hand.data(), kW, kH};
            p.time_s = at;
            p.width_px = kW;
            p.height_px = kH;
            p.scale = kRatio;
            p.rgba = &frame;
            return painter->paint(p, events, paint_error);
        };
        check(!paint(7.9) && !paint_error.empty(), "nothing is painted before the game's first tree");
        check(show(state), "the game's window is taken: " + paint_error);
        check(paint(8.0), "and painted: " + paint_error);
        check(frame.size() == hand.size(), "the frame is the whole window's");
        const NodeBox header_box{"header", 0.0f, 0.0f, 640.0f, 55.0f, {}};
        Pixels painted{kW, kH, frame};
        // v1's header is 55 high: the row (52 + 1) and the line under it (2) (src/view.cpp strips, view.headerHeight).
        std::size_t moved_px = 0, header_px = 0;
        for (std::uint32_t y = 0; y < kH; ++y) {
            for (std::uint32_t x = 0; x < kW; ++x) {
                const std::size_t i = (static_cast<std::size_t>(y) * kW + x) * 4u;
                const bool same = std::equal(frame.begin() + static_cast<std::ptrdiff_t>(i),
                                             frame.begin() + static_cast<std::ptrdiff_t>(i) + 4,
                                             hand.begin() + static_cast<std::ptrdiff_t>(i));
                if (y >= 110 && !same) ++moved_px;
                if (y < 110 && same) ++header_px;
            }
        }
        check(moved_px == 0, "under the header the hand-drawn picture is shown pixel for pixel, " +
                                 std::to_string(moved_px) + " differ");
        check(header_px == 0, "and none of it shows through the header: " + std::to_string(header_px));
        check(count_near(painted, NodeBox{"line", 0.0f, 53.0f, 640.0f, 1.0f, {}}, kRatio, Rgb{0x37, 0x37, 0x37}, 1) == 1280 * 2,
              "the line under the tabs begins with the strip's rule, across the whole window");
        check(count_near(painted, NodeBox{"line", 0.0f, 54.0f, 640.0f, 1.0f, {}}, kRatio, Rgb{0x68, 0x68, 0x68}, 1) == 1280 * 2,
              "and ends in the divider's colour");
        // The pill as it flashes when first drawn: selected_fill at 0.5 * (1 + 2.5 * 0.19) at t = 8 s.
        check(count_near(painted, header_box, kRatio, Rgb{99, 145, 188}, 8) > 0, "the header holds the selected pill");

        // Where the tabs are, as the same game lays them out now.
        if (!draw(game, window, state, "{}", 8.0, pixels)) return 1;
        const auto first = window.box("tab:2");
        const auto second = window.box("tab:3");
        check(first && second, "both tabs are laid out");
        if (!first || !second) return 1;
        const float cx = first->x + first->w / 2.0f, cy = first->y + first->h / 2.0f;
        const float bx = second->x + second->w / 2.0f;
        const auto send = [&](ci::InputKind kind, float x, float y, double at) {
            ci::Input e;
            e.kind = kind;
            e.x = x;
            e.y = y;
            events.clear();
            return painter->input(e, at, events);
        };
        const auto said = [&](const std::string& text) {
            return std::count_if(events.begin(), events.end(),
                                 [&](const std::string& e) { return e.find(text) != std::string::npos; });
        };
        const auto all = [&] {
            std::string out;
            for (const auto& e : events) out += e;
            return out.empty() ? std::string("(none)") : out;
        };
        using Kind = ci::InputKind;
        check(send(Kind::pointer_down, cx, cy, 8.1), "the window takes a press on a tab");
        WindowPainter::Events of_press = events;
        check(send(Kind::pointer_up, cx, cy, 8.2), "and its release");
        events.insert(events.begin(), of_press.begin(), of_press.end());
        check(said(R"("kind":"tab_chosen","strip":"tabs:ais","id":"2")") == 1 && events.size() == 1,
              "a click on the first tab chooses it, said once: " + all());

        check(!send(Kind::pointer_down, 10.0f, 150.0f, 8.3), "a press on the hand-drawn picture is not the window's");
        check(!send(Kind::pointer_move, cx, cy, 8.31), "nor its move over the header");
        check(!send(Kind::pointer_up, cx, cy, 8.32) && events.empty(), "nor its release there, which says nothing");

        check(send(Kind::pointer_move, cx, cy, 8.4), "a hover over the header is the window's");
        check(!send(Kind::pointer_move, cx, 150.0f, 8.41), "a move out of it is not");

        // A drag of the first tab past the second, in the reorderable strip.
        const float sx = second->x + second->w - 2.0f;
        std::string moved;
        const auto note = [&] {
            for (const auto& e : events) {
                if (e.find("tab_moved") != std::string::npos) moved = e;
            }
        };
        check(send(Kind::pointer_down, cx, cy, 9.0), "a press on the first tab");
        for (int step = 1; step <= 12; ++step) {
            (void)send(Kind::pointer_move, cx + (sx - cx) * static_cast<float>(step) / 12.0f, cy, 9.0 + step * 0.01);
            note();
        }
        (void)send(Kind::pointer_up, sx, cy, 9.2);
        note();
        // Two tabs swapped read the same either way: the first to the second place, or the second to the first.
        check(moved.find(R"("id":"2","to":1,"order":["2","3"])") != std::string::npos ||
                  moved.find(R"("id":"3","to":0,"order":["2","3"])") != std::string::npos,
              "dragging the first tab past the second swaps them: " + moved);

        // A click on the selected tab is said as such; dragged off, or on another tab, it is not.
        (void)send(Kind::pointer_down, bx, cy, 12.0);
        (void)send(Kind::pointer_up, bx, cy, 12.1);
        check(said(R"("kind":"tab_clicked","strip":"tabs:ais","id":"3")") == 1 && events.size() == 1,
              "a click on the selected tab is said as such: " + all());
        (void)send(Kind::pointer_down, bx, cy, 12.2);
        (void)send(Kind::pointer_move, bx, 150.0f, 12.3);
        (void)send(Kind::pointer_up, bx, 150.0f, 12.4);
        check(events.empty(), "a press dragged off the selected tab is no click on it: " + all());

        // Another button is no press of a tab: no click, no choice, and a left press goes on through it.
        const auto button = [&](ci::InputKind kind, float x, std::uint32_t which, double at) {
            ci::Input e;
            e.kind = kind;
            e.x = x;
            e.y = cy;
            e.button = which;
            return painter->input(e, at, events);
        };
        events.clear();
        (void)button(Kind::pointer_down, bx, 1, 12.5);
        (void)button(Kind::pointer_up, bx, 1, 12.6);
        (void)button(Kind::pointer_down, cx, 2, 12.7);
        (void)button(Kind::pointer_up, cx, 2, 12.8);
        check(events.empty(), "a right or a middle click on a tab says nothing: " + all());
        check(!painter->holds_press(), "nor holds a press");

        // cancel: a held press goes, no click is said, and the next press is taken.
        check(send(Kind::pointer_down, bx, cy, 13.0), "a press");
        check(painter->holds_press(), "is held");
        painter->cancel(13.1, false, false);
        (void)send(Kind::pointer_up, bx, cy, 13.2);
        check(events.empty(), "its release clicks nothing: " + all());
        check(!painter->holds_press(), "and nothing is held");
        check(!send(Kind::pointer_down, 10.0f, 150.0f, 13.3) && !painter->holds_press(),
              "a press of the page's is not one the window holds");
        (void)send(Kind::pointer_up, 10.0f, 150.0f, 13.35);

        // The strip's keys (v1.0.80 src/view.cpp strip): a click gives a tab the keyboard; Left and Right then step
        // between tabs, on the press only; at the strip's end the strip says so; any other key goes on and leaves it
        // the keyboard, and a press on the hand-drawn picture takes it.
        const auto press = [&](std::uint32_t sym, bool repeated, double at) {
            ci::Input e;
            e.kind = Kind::key_down;
            e.key_sym = sym;
            e.repeated = repeated;
            events.clear();
            return painter->input(e, at, events) || painter->focused_input(e, at, events);
        };
        constexpr std::uint32_t kLeft = 0xFF51, kRight = 0xFF53;
        check(send(Kind::pointer_down, bx, cy, 13.4) && send(Kind::pointer_up, bx, cy, 13.45), "a click on an AI's tab");
        check(!press(kLeft, false, 13.5) && events.empty(), "leaves the arrows to its prompt: " + all());
        painter->cancel(13.6, false, true);
        keys = true;
        check(show(state_first) && paint(14.0), "the first tab is selected: " + paint_error);
        check(!press(kRight, false, 14.1), "before a click no tab has the keyboard");
        (void)send(Kind::pointer_down, cx, cy, 14.2);
        (void)send(Kind::pointer_up, cx, cy, 14.3);
        check(press(kRight, false, 14.4) && said(R"("kind":"tab_chosen","strip":"tabs:ais","id":"3")") == 1,
              "Right on the first tab chooses the second: " + all());
        check(show(state) && paint(14.5), "the second selected: " + paint_error);
        check(press(kRight, true, 14.6) && events.empty(), "a held Right's repeat is taken and changes nothing: " + all());
        check(press(kRight, false, 14.7) && said(R"("kind":"strip_end","strip":"tabs:ais","key":"right")") == 1,
              "Right on the last tab is the strip's end: " + all());
        check(press(kLeft, false, 14.8) && said(R"("kind":"tab_chosen","strip":"tabs:ais","id":"2")") == 1,
              "Left on the last chooses the first: " + all());
        check(!press('q', false, 15.0), "any other key is not the strip's");
        check(paint(15.05), "drawn, the choice not taken: " + paint_error);
        check(press(kLeft, false, 15.1) && said("tab_chosen") == 1, "and leaves it the keyboard, as v1's does");
        // The selection moved by the window takes the keyboard along: the next key steps from there.
        check(show(state_first) && paint(15.15), "the first tab selected by the window: " + paint_error);
        check(press(kLeft, false, 15.17) && said(R"("kind":"strip_end","strip":"tabs:ais","key":"left")") == 1,
              "Left is the first tab's, at the strip's other end: " + all());
        check(show(state) && paint(15.18), "the second again: " + paint_error);
        (void)send(Kind::pointer_down, cx, cy, 15.2);
        (void)send(Kind::pointer_up, cx, cy, 15.3);
        (void)send(Kind::pointer_down, 10.0f, 150.0f, 15.4);
        (void)send(Kind::pointer_up, 10.0f, 150.0f, 15.5);
        check(!press(kRight, false, 15.6), "a press on the hand-drawn picture takes the keyboard from the strip");
        keys = false;

        // A layer is over everything drawn before it, and has the pointer there; elsewhere the page has it still.
        check(show(state, R"(,{"kind":"layer","key":"over","align":"start","children":[)"
                          R"({"kind":"button","key":"close","text":"Close","margin_top":100,"margin_left":20}]})") &&
                  paint(16.0),
              "a layer with a button is drawn: " + paint_error);
        Pixels over{kW, kH, frame};
        const NodeBox button_box{"close", 24.0f, 104.0f, 10.0f, 10.0f, {}};
        std::size_t covered = 0;
        for (std::uint32_t y = 208; y < 228; ++y) {
            for (std::uint32_t x = 48; x < 68; ++x) {
                const std::size_t i = (static_cast<std::size_t>(y) * kW + x) * 4u;
                if (over.rgba[i] != hand[i] || over.rgba[i + 1] != hand[i + 1]) ++covered;
            }
        }
        check(covered > area(button_box, kRatio) / 2, "over the hand-drawn picture");
        (void)send(Kind::pointer_down, 30.0f, 108.0f, 16.1);
        of_press = events;
        (void)send(Kind::pointer_up, 30.0f, 108.0f, 16.2);
        events.insert(events.begin(), of_press.begin(), of_press.end());
        check(said(R"("kind":"pressed","key":"close")") == 1, "a click on it says it was pressed: " + all());
        check(!press('q', false, 16.25), "typing after a click on a button is not the button's: it goes to the page");
        ci::Input space;
        space.kind = Kind::key_down;
        space.key_sym = ' ';
        for (const auto held : {ci::mod::shift, ci::mod::control, ci::mod::alt, ci::mod::super}) {
            space.modifiers = held;
            events.clear();
            check(!painter->input(space, 16.255, events) && !painter->focused_input(space, 16.255, events) && events.empty(),
                  "nor is Space with a modifier, which presses no button in v1.0.80 either: it goes to the page");
        }
        space.modifiers = ci::mod::caps_lock;
        check(!painter->input(space, 16.257, events) && painter->focused_input(space, 16.257, events) &&
                  said(R"("kind":"pressed","key":"close")") == 1, "Caps Lock is no modifier here: " + all());
        check(press(' ', false, 16.26) && painter->keeps_text(), "Space is, and types nothing (the host drops its text)");
        ci::Input typed;
        typed.kind = Kind::text;
        typed.text = "q";
        check(!painter->input(typed, 16.28, events) && !painter->focused_input(typed, 16.28, events),
              "text no key of the button's typed is not the button's");
        check(!send(Kind::pointer_down, 400.0f, 150.0f, 16.3), "a press beside it is the page's");
        (void)send(Kind::pointer_up, 400.0f, 150.0f, 16.4);

        // A refused tree or theme: both stay as they were.
        check(paint(17.0), "drawn as it stands: " + paint_error);
        const Pixels before_refusal{kW, kH, frame};
        check(!painter->show(R"({"variant":"dark"})", R"({"kind":"panel","children":[{"kind":"sparkle"}]})", paint_error),
              "a tree with an unknown kind is refused");
        check(!painter->show(R"({"variant":"plaid"})", R"({"kind":"panel"})", paint_error), "and an unknown theme");
        check(paint(17.0), "the window goes on: " + paint_error);
        const Pixels still{kW, kH, frame};
        check(still.rgba == before_refusal.rgba, "with the tree and the theme it had before they were refused");
        check(show(state) && paint(17.1), "and takes the next good one: " + paint_error);

        // A tab dropped on another group's strip, where that group accepts it: said once, by the strip it is on, with
        // nothing chosen; where it does not, nothing is said.
        const std::string three = R"({"tabs":[{"id":"1","kind":"dashboard","title":"d"},{"id":"2","kind":"ai","ai":"ada"},)"
                                  R"({"id":"3","kind":"ai","ai":"bo"}],"selected":"2"})";
        for (const bool accepted : {true, false}) {
            const std::string layer = std::string(R"({"tab_groups":[{"id":"boards","types":["dashboard"],"accepts_from":[)") +
                                      (accepted ? "\"ais\"" : "") + R"(]},{"id":"ais","types":["ai"]}]})";
            const std::string header = game.must("header", R"([{"tabs":)" + three + "}," + layer + "]");
            const std::string whole = R"({"kind":"panel","key":"window","width_percent":100,"height_percent":100,"children":[)" + header + "]}";
            const double at = accepted ? 18.0 : 19.0;
            check(painter->show(game.must("kit_theme", "[{}]"), whole, paint_error) && paint(at), "two groups: " + paint_error);
            if (!window.set_tree(whole, error) || !window.run(at, 640.0f, 200.0f, error)) return 1;
            const auto board = window.box("tab:1"), ada = window.box("tab:2");
            check(board && ada && board->x < ada->x, "a strip each");
            if (!board || !ada) return 1;
            const float ax = ada->x + ada->w / 2.0f, tx = board->x + 3.0f;
            std::string heard;
            const auto hear = [&] {
                for (const auto& e : events) heard += e;
            };
            (void)send(Kind::pointer_down, ax, cy, at + 0.1);
            for (int step = 1; step <= 12; ++step) {
                (void)send(Kind::pointer_move, ax + (tx - ax) * static_cast<float>(step) / 12.0f, cy, at + 0.1 + step * 0.01);
                hear();
            }
            (void)send(Kind::pointer_up, tx, cy, at + 0.3);
            hear();
            events.clear();
            check(paint(at + 0.4), "drawn after the drop: " + paint_error);
            hear();
            const std::string want = accepted ? R"({"kind":"tab_received","strip":"tabs:boards","id":"2","to":0})" : "";
            check(heard == want, "dropped on the other strip: " + heard);
        }

        // A window with no tab: its one line in its own middle, whatever it says.
        PraxWindow alone(1.0f);
        check(alone.set_theme(game.must("kit_theme", "[{}]"), error), "its theme: " + error);
        for (const bool ready : {false, true}) {
            const auto made = game.host.call("scripts/views/window_empty.star", "view",
                                             std::string(R"([{"tabs":{"tabs":[]},"link":{"ready":)") + (ready ? "true" : "false") + "}},{}]");
            check(made.ok, "the page of no tab: " + made.error);
            const std::string whole = R"({"kind":"panel","key":"window","width_percent":100,"height_percent":100,"children":)" + made.result_json + "}";
            if (!alone.set_tree(whole, error) || !alone.run(20.0, 640.0f, 200.0f, error)) {
                check(false, "it is laid out: " + error);
                return 1;
            }
            const auto line = alone.box("no_tabs_line");
            check(line && std::abs(line->x + line->w / 2.0f - 320.0f) < 1.0f && std::abs(line->y + line->h / 2.0f - 100.0f) < 1.0f &&
                      line->w <= 640.0f, "in the middle: " + (line ? std::to_string(line->x) + ", " + std::to_string(line->y) : "none"));
        }

        // The tab under a layer's button is not pressed through it.
        check(show(state, R"(,{"kind":"layer","key":"over","align":"start","children":[)"
                          R"({"kind":"panel","key":"cover","fill":"#202020","width":640,"height":55}]})") &&
                  paint(17.2),
              "a layer over the header: " + paint_error);
        (void)send(Kind::pointer_down, bx, cy, 17.3);
        (void)send(Kind::pointer_up, bx, cy, 17.4);
        check(events.empty(), "a tab under it is not clicked: " + all());

        painter->forget();
        check(!paint(17.5), "forgotten, there is nothing to draw");
        check(show(state) && paint(17.6), "until the game's next tree: " + paint_error);
        check(painter->wants_frame(17.0), "the selected tab's pulse wants frames");
    }

    const std::string two_tabs = game.must("tab_view", R"([{"tabs":)" + state + "},{}]");

    // 7. The engine trusts nothing in the game's tree or theme.
    refused(window, R"({"kind":"panel","children":[{"kind":"sparkle"}]})", "kind", "a kind it does not draw");
    refused(window, R"({"kind":"panel","background":"plaid"})", "background", "an unknown background");
    refused(window, R"({"kind":"panel","children":[{"kind":"label","role":"shout"}]})", "role", "an unknown role");
    refused(window, R"({"kind":"panel","children":[{"kind":"tab_strip","key":"s","tabs":[{"id":"a","align":"up"}]}]})",
            "align", "an unknown align");
    refused(window, R"({"kind":"panel","children":[{"kind":"tab_strip","key":"s","tabs":[{"id":"a"},{"id":"a"}]}]})",
            "twice", "a repeated tab id");
    refused(window, R"({"kind":"panel","children":[{"kind":"tab_strip","key":"s","tabs":[{"label":{}}]}]})", "no id",
            "a tab with no id");
    refused(window, R"({"kind":"panel","children":[{"kind":"tab_strip","key":"s","height":1e30}]})", "range",
            "a size out of its range");
    refused(window, R"({"kind":"panel","children":[{"kind":"tab_strip","key":"s","height":"tall"}]})", "number",
            "a size that is not a number");
    refused(window, R"({"kind":"row"})", "root", "a root that is not a panel");
    refused(window,
            R"({"kind":"panel","children":[{"kind":"tab_strip","key":"s","tabs":[]},{"kind":"tab_strip","key":"s"}]})",
            "have the key", "two strips with one key");
    check(!window.frame("[]", 15.0, 640.0f, 200.0f, error), "a tree that is not an object is refused");
    check(window.box("tab:3:label").has_value(), "after a refused tree the last good one is still the one drawn");
    check(!window.set_theme(R"({"variant":"dark","palette":{"notASlot":"#ffffff"}})", error) && !error.empty(),
          "an unknown palette slot is refused with a reason");
    check(!window.set_theme(R"({"variant":"dark","palette":{"bg0":"blue"}})", error),
          "a colour that is not #rrggbb[aa] is refused");
    check(!window.set_theme(R"({"palette":{}})", error) && error.find("variant") != std::string::npos,
          "a theme with no variant is refused");
    check(!window.set_theme(R"({"variant":"dark","types":{"body":{"size":-3}}})", error),
          "a text size out of its range is refused");

    // Two nodes of different kinds may share a key; two of one kind may not, and a long key costs what it is long once.
    {
        check(window.frame(R"({"kind":"panel","children":[{"kind":"label","key":"a","text":"x"},{"kind":"button",)"
                           R"("key":"a","text":"y"}]})", 15.1, 640.0f, 200.0f, error), "kinds keep their keys apart: " + error);
        refused(window, R"({"kind":"panel","children":[{"kind":"spacer","key":"a"},{"kind":"spacer","key":"a"}]})",
                "have the key 'a'", "a key twice in one kind");
        // 2 MB of key over 2,000 nodes with none: were each to carry its path's keys, 4 GB.
        std::string wide = R"({"kind":"panel","key":")" + std::string(2u << 20, 'k') + R"(","children":[)";
        for (int i = 0; i < 2000; ++i) wide += i == 0 ? R"({"kind":"spacer"})" : R"(,{"kind":"spacer"})";
        check(window.frame(wide + "]}", 15.2, 640.0f, 200.0f, error), "a long key over many nodes: " + error);
        check(window.count("spacer") == 2000, "each node is there");
    }

    // An image reads its bytes itself: a picture is drawn, and bytes that are none are said once. A scroll box takes the
    // wheel, and clips what it holds.
    {
        struct Blobs final : nexus::app::engine::WindowFacts {
            std::map<std::string, std::vector<std::uint8_t>> held;
            bool blob(std::string_view id, const BytesFn& read) const override {
                const auto found = held.find(std::string(id));
                if (found == held.end()) return false;
                read(found->second.data(), found->second.size());
                return true;
            }
        } blobs;
        // A 4 x 4 bitmap, all #10c020: 54 bytes of header, and rows of 12 bytes, blue first.
        std::vector<std::uint8_t> bmp(54 + 48, 0);
        const std::uint8_t head[] = {'B', 'M', 102, 0, 0, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0,
                                     4, 0, 0, 0, 4, 0, 0, 0, 1, 0, 24, 0, 0, 0, 0, 0, 48};
        std::copy(std::begin(head), std::end(head), bmp.begin());
        for (std::size_t i = 54; i < bmp.size(); i += 3) {
            bmp[i] = 0x20;
            bmp[i + 1] = 0xc0;
            bmp[i + 2] = 0x10;
        }
        const std::string tree =
            R"({"kind":"panel","width_percent":100,"height_percent":100,"children":[{"kind":"scroll","key":"list",)"
            R"("height":100,"children":[{"kind":"image","key":"good","blob":"good","fit":"fill","width":40,"height":80,)"
            R"("flex":"fixed","self":"start"},{"kind":"image","key":"bad","blob":"bad","width":40,"height":300,)"
            R"("flex":"fixed"}]}]})";
        window.set_facts(&blobs);
        (void)window.take_events();
        check(window.frame(tree, 15.3, 640.0f, 200.0f, error), "images in a scroll box: " + error);
        check(window.take_events().empty(), "bytes that have not come are no failure");
        blobs.held = {{"good", bmp}, {"bad", {1, 2, 3}}};
        check(window.refresh(15.4, error) && window.refresh(15.5, error) && window.render(pixels, error), "drawn: " + error);
        const auto said = window.take_events();
        check(said.size() == 1 && said[0] == R"({"kind":"image_failed","key":"bad","blob":"bad"})",
              "bytes that are no picture are said once");
        check(count_near(pixels, NodeBox{"good", 0, 0, 40, 80, {}}, kRatio, Rgb{0x10, 0xc0, 0x20}, 1) == 80 * 160,
              "a picture fills its box");
        nexus::core::interface::Input wheel;
        wheel.kind = nexus::core::interface::InputKind::scroll;
        wheel.x = 20.0f;
        wheel.y = 50.0f;
        wheel.dy = -30.0f;   // the content goes up
        window.push(wheel);
        for (int i = 0; i < 60; ++i) (void)window.refresh(15.6 + i / 60.0, error);
        const auto good = window.box("good");
        check(good && good->y == -30.0f, "the wheel moves what the scroll box holds: " +
                                             (good ? std::to_string(good->y) : std::string("(none)")));
        // Where the system says nothing of scroll bars they have room of their own, as v1.0.80's window has on Linux; the
        // host with no system at all, which the reference pictures come from, lays them over the content.
        const auto drawn = [&](std::optional<bool> overlay, bool offscreen, double at) {
            nexus::app::engine::WindowComfort system;
            system.overlay_scrollbars = overlay;
            system.offscreen = offscreen;
            window.set_comfort(system, at);
            Pixels out;
            check(window.frame(tree, at, 640.0f, 200.0f, error) && window.refresh(at + 0.1, error) && window.render(out, error), "with its bars: " + error);
            return out.rgba;
        };
        const auto unsaid = drawn(std::nullopt, false, 17.0);
        check(unsaid == drawn(false, false, 18.0), "nothing said: bars that take room, always there");
        check(unsaid != drawn(std::nullopt, true, 19.0), "not as with no system at all");
        window.set_comfort({}, 20.0);
        window.set_facts(nullptr);
    }
    check(window.frame(two_tabs, 15.9, 640.0f, 200.0f, error), "back to the strip: " + error);
    header_row(repo);
    motion(game);

    // 8. A strip the tree no longer declares is let go.
    const std::string two_strips =
        R"({"kind":"panel","children":[{"kind":"tab_strip","key":"a","tabs":[{"id":"x"}]},)"
        R"({"kind":"tab_strip","key":"b","tabs":[{"id":"y"}]}]})";
    check(window.frame(two_strips, 16.0, 640.0f, 200.0f, error) && window.count("tab_strip") == 2,
          "two strips are held while two are declared");
    check(window.frame(R"({"kind":"panel","children":[{"kind":"tab_strip","key":"a","tabs":[{"id":"x"}]}]})", 17.0,
                       640.0f, 200.0f, error) && window.count("tab_strip") == 1,
          "a strip no longer declared is let go: " + std::to_string(window.count("tab_strip")));

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "prax_window_test: all checks passed\n";
    return 0;
}
