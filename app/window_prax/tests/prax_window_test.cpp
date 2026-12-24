// The Prax window draws the tab strip the game describes from the window's state, headless, and a change to the game's
// Starlark or to the settings layer is drawn on the next frame with no restart; a script that fails to compile or to
// run leaves the last good view drawn, with the error shown; the engine refuses a tree or theme it cannot draw as the
// game wrote it; as the window engine's painter it draws the header band over a frame, takes a click on a tab, and keeps
// the last good layer and view (roadmap row 4.3, parts 1 and 2; docs/ui-customization.md).
//
// Unit test: no clock, no socket, no network; it works in its own directory (a copy of the two scripts it drives).
#include "prax_painter.h"
#include "prax_window.h"
#include "starlark.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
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
    const std::string view = game.must("tab_view", "[" + state + "," + layer + "]");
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

}  // namespace

int main() {
    constexpr float kRatio = 2.0f;

    // The window's own state, as the engine gives it (app/engine/window_band.cpp in part 2): its tabs in the strip's
    // order and the selected one. Facts that are synced, the game reads itself (sync_facts).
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
    for (const char* name : {"theme.star", "window_tabs.star"}) {
        fs::copy_file(repo / "scripts" / "views" / name, game_dir / "scripts" / "views" / name);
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
    const auto strip = window.box("ai_tabs");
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
    const auto none_strip = window.box("ai_tabs");
    check(none_strip && count_near(pixels, *none_strip, kRatio, accent, 6) == 0,
          "with no tab of the tree selected, no tab is drawn chosen");
    check(!window.chosen_tab().has_value(), "and the kit reports no choice of its own");

    // 2. A setting changed in the layer (config, no code): drawn on the next frame.
    const std::string green =
        R"({"tab_style":{"selected_fill":"#00ff00","selected_opacity":1.0,"height":60},)"
        R"("transcript_style":{"idle_animations":false}})";
    if (!draw(game, window, state, green, 11.0, pixels)) return 1;
    const auto bo_green = window.box("tab:3");
    check(bo_green && count_near(pixels, *bo_green, kRatio, Rgb{0, 255, 0}, 8) * 4 > area(*bo_green, kRatio),
          "a layer's tab_style.selected_fill is drawn on the next frame");
    const auto taller = window.box("ai_tabs");
    check(taller && taller->h == 62.0f, "a layer's tab_style.height (52 to 60) is drawn on the next frame");
    // The person's palette overrides come last, over the strip's own fill (v1: windowTheme).
    const auto palette_first = game.must("kit_theme", R"([{"ui_palette":{"bg1":"#123456"}}])");
    check(palette_first.find("\"bg1\":\"#123456\"") != std::string::npos,
          "a person's ui_palette slot wins over the surface settings: " + palette_first);
    // A layer that does not resolve fails the call: the window keeps drawing with the last good one.
    const auto bad_layer = game.call("kit_theme", R"([{"tab_style":{"tab_height":500,"height":52}}])");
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
    const std::string expected = R"(["Ada", "Bo", "Dashboard"])";
    const auto expected_at = source.find(expected);
    check(expected_at != std::string::npos, "window_tabs.star's own test names v1's titles");
    if (expected_at == std::string::npos) return 1;
    source.replace(expected_at, expected.size(), R"(["ADA", "BO", "Dashboard"])");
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
        game.call("tab_view", R"([{"tabs":[{"id":"4","kind":"ai","ai":"cy","title":"crash"}],"selected":"4"},{}])");
    check(!failed.ok && !failed.error.empty(), "the view fails when it runs");
    const std::string runtime = game.must("with_error", "[" + last_good + "," + json_string(failed.error) + ",{}]");
    check(window.frame(runtime, 14.0, 640.0f, 200.0f, error), "the last good view with the runtime error is drawn");
    const auto runtime_banner = window.box("script_error");
    check(runtime_banner && runtime_banner->text.rfind("script error: ", 0) == 0 && window.box("tab:3:label"),
          "a view that fails to run leaves the last good view, with its error");

    // 6. As the window engine's painter (part 2), through the game's entry (window.star): the band the game names
    // drawn over a frame and nothing else of it; a click on a tab chooses it; a drag moves it; a press that began
    // outside the band, and its release in it, are not the painter's; a broken layer or view leaves the last good one.
    {
        // The game as it stands after the edits above, plus its entry module.
        fs::copy_file(repo / "scripts" / "views" / "window.star", game_dir / "scripts" / "views" / "window.star");
        const auto entry = game.host.reload_game_tree_if_changed(game.root, &changed);
        check(entry.ok, "the game's entry compiles: " + entry.error);
        auto painter = nexus::app::window_prax::make_prax_painter();
        constexpr std::uint32_t kW = 1280, kH = 400;   // 640 x 200 logical at 2x
        std::vector<std::uint8_t> frame(static_cast<std::size_t>(kW) * kH * 4u);
        const auto fill_magenta = [&frame] {
            for (std::size_t i = 0; i < frame.size(); i += 4) {
                frame[i] = 255;
                frame[i + 1] = 0;
                frame[i + 2] = 255;
                frame[i + 3] = 255;
            }
        };
        fill_magenta();
        nexus::app::engine::WindowPaint paint;
        paint.call_view = [&game](const std::string& module, const std::string& fn, const std::string& args,
                                  std::string& out) {
            const auto result = game.host.call(module, fn, args);
            out = result.ok ? result.result_json : result.error;
            return result.ok;
        };
        paint.view_module = "scripts/views/window.star";
        paint.state_json = state;
        paint.layer_json = "{}";
        paint.time_s = 8.0;
        paint.width_px = kW;
        paint.height_px = kH;
        paint.scale = kRatio;
        paint.rgba = frame.data();
        std::string paint_error;
        check(painter->paint(paint, paint_error), "the painter draws the band: " + paint_error);
        // The band is the game's header box: the strip (54) in a row, at the top.
        Pixels painted{kW, kH, frame};
        const NodeBox band_box{"band", 0.0f, 0.0f, 640.0f, 54.0f, {}};
        const NodeBox below_box{"below", 0.0f, 55.0f, 640.0f, 145.0f, {}};
        check(count_near(painted, band_box, kRatio, Rgb{255, 0, 255}, 0) == 0, "the band is all the painter's");
        check(count_near(painted, below_box, kRatio, Rgb{255, 0, 255}, 0) == area(below_box, kRatio),
              "the frame below the game's band is left as it was");
        // The pill as it flashes when first drawn: selected_fill at 0.5 * (1 + 2.5 * 0.19) at t = 8 s.
        check(count_near(painted, band_box, kRatio, Rgb{99, 145, 188}, 8) > 0, "the band holds the selected pill");

        // Where the tabs are, as the same game lays them out now.
        if (!draw(game, window, state, "{}", 8.0, pixels)) return 1;
        const auto first = window.box("tab:2");
        const auto second = window.box("tab:3");
        check(first && second, "both tabs are laid out");
        if (!first || !second) return 1;
        const float cx = first->x + first->w / 2.0f;
        const float cy = first->y + first->h / 2.0f;
        using Kind = nexus::app::engine::WindowPointer::Kind;
        nexus::app::engine::WindowPointerResult down, up, none;
        check(painter->pointer({Kind::Down, cx, cy}, 8.1, down), "the painter takes a press in the band");
        check(painter->pointer({Kind::Up, cx, cy}, 8.2, up), "and its release");
        const auto got = up.chosen_tab ? up.chosen_tab : down.chosen_tab;
        check(got && *got == "2", "a click on the first tab chooses it: " + got.value_or("(none)"));

        // A press that begins below the band is not the painter's, nor is its release in the band (a transcript drag
        // that ends in the header stays the hand-drawn window's).
        check(!painter->pointer({Kind::Down, 10.0f, 150.0f}, 8.3, none), "a press below the band is not the painter's");
        check(!painter->pointer({Kind::Move, cx, cy}, 8.31, none), "nor its move into the band");
        check(!painter->pointer({Kind::Up, cx, cy}, 8.32, none) && !none.chosen_tab,
              "nor its release in the band, which chooses no tab");

        // A hover over the band is the painter's; when the pointer leaves the band the hover leaves too.
        check(painter->pointer({Kind::Move, cx, cy}, 8.4, none), "a hover over the band is the painter's");
        check(!painter->pointer({Kind::Move, cx, 150.0f}, 8.41, none), "a move out of the band is not");

        // A drag of the first tab past the second, in the reorderable strip: the move goes to the engine.
        const float sx = second->x + second->w - 2.0f;
        nexus::app::engine::WindowPointerResult drag;
        std::optional<std::pair<std::string, std::size_t>> moved;
        check(painter->pointer({Kind::Down, cx, cy}, 9.0, drag), "a press on the first tab");
        for (int step = 1; step <= 12; ++step) {
            const float x = cx + (sx - cx) * static_cast<float>(step) / 12.0f;
            if (painter->pointer({Kind::Move, x, cy}, 9.0 + step * 0.01, drag) && drag.moved_tab) moved = drag.moved_tab;
        }
        if (painter->pointer({Kind::Up, sx, cy}, 9.2, drag) && drag.moved_tab) moved = drag.moved_tab;
        // Two tabs swapped read the same either way (the first to second place, or the second to first): the order
        // the move makes is what counts.
        std::vector<std::string> order{"2", "3"};
        if (moved && moved->second < order.size()) {
            const auto at = std::find(order.begin(), order.end(), moved->first);
            if (at != order.end()) {
                order.erase(at);
                order.insert(order.begin() + static_cast<std::ptrdiff_t>(moved->second), moved->first);
            }
        }
        check(moved && order == std::vector<std::string>{"3", "2"},
              "dragging the first tab past the second swaps them: " +
                  (moved ? moved->first + "@" + std::to_string(moved->second) : std::string("(none)")));

        // Dropped: no input is taken until it draws again.
        painter->drop(9.3);
        check(!painter->pointer({Kind::Down, cx, cy}, 9.4, none), "a dropped band takes no press");

        // A layer that does not resolve: the painter draws with the last good layer, not the defaults.
        fill_magenta();
        paint.layer_json = R"({"tab_style":{"selected_fill":"#00ff00","selected_opacity":1.0},)"
                           R"("transcript_style":{"idle_animations":false}})";
        check(painter->paint(paint, paint_error), "a good green layer is drawn: " + paint_error);
        fill_magenta();
        paint.layer_json = R"({"tab_style":{"tab_height":500,"height":52}})";
        check(painter->paint(paint, paint_error), "a broken layer still draws: " + paint_error);
        Pixels kept_green{kW, kH, frame};
        check(count_near(kept_green, band_box, kRatio, Rgb{0, 255, 0}, 8) > 0,
              "with a broken layer the last good (green) layer is drawn");

        // A view that fails to run: the last good view stays, with the error line under the header.
        fill_magenta();
        paint.layer_json = "{}";
        paint.state_json = R"({"tabs":[{"id":"4","kind":"ai","ai":"cy","title":"crash"}],"selected":"4"})";
        check(painter->paint(paint, paint_error), "a failing view still draws: " + paint_error);
        Pixels kept_view{kW, kH, frame};
        check(count_near(kept_view, band_box, kRatio, Rgb{255, 0, 255}, 0) == 0, "the last good view fills the band");

        // v1's strip has no dot for work or unread messages: a working tab draws none (the hand-drawn pip's blue).
        fill_magenta();
        paint.state_json = R"({"tabs":[{"id":"2","kind":"ai","ai":"ada","title":"ada"},)"
                           R"({"id":"3","kind":"ai","ai":"bo","title":"bo"}],"selected":"3"})";
        check(painter->paint(paint, paint_error), "the two tabs are drawn: " + paint_error);
        Pixels no_pip{kW, kH, frame};
        check(count_near(no_pip, band_box, kRatio, Rgb{0x5c, 0xb4, 0xef}, 10) == 0, "no tab draws a pip");
        check(!window.box("tab:2:pip"), "and the tree has none");

        // A click on the selected tab chooses nothing new but is reported (the shell opens its session menu there);
        // a press on it that is dragged off is not a click; a click on another tab is a choice, not this.
        nexus::app::engine::WindowPointerResult sel_down, sel_up;
        const float bx = second->x + second->w / 2.0f;
        check(painter->pointer({Kind::Down, bx, cy}, 12.0, sel_down) && painter->pointer({Kind::Up, bx, cy}, 12.1, sel_up),
              "a click on the selected tab is the painter's");
        check(!sel_up.chosen_tab && sel_up.clicked_selected && *sel_up.clicked_selected == "3",
              "a click on the selected tab is reported as such: " + sel_up.clicked_selected.value_or("(none)"));
        nexus::app::engine::WindowPointerResult off;
        check(painter->pointer({Kind::Down, bx, cy}, 12.2, off), "a press on the selected tab");
        (void)painter->pointer({Kind::Move, bx, 150.0f}, 12.3, off);
        (void)painter->pointer({Kind::Up, bx, 150.0f}, 12.4, off);
        check(!off.clicked_selected, "a press dragged off the selected tab is no click on it");
        nexus::app::engine::WindowPointerResult other_down, other_up;
        check(painter->pointer({Kind::Down, cx, cy}, 12.5, other_down) &&
                  painter->pointer({Kind::Up, cx, cy}, 12.6, other_up),
              "a click on the other tab");
        check(!other_up.clicked_selected && !other_down.clicked_selected, "is not a click on the selected tab");
        check((other_up.chosen_tab ? *other_up.chosen_tab : other_down.chosen_tab.value_or("")) == "2",
              "and chooses it, once");

        // cancel: a held press goes (a drag back), no click is reported, and the band stays drawn and takes the next.
        fill_magenta();
        check(painter->paint(paint, paint_error), "drawn again: " + paint_error);
        nexus::app::engine::WindowPointerResult held;
        check(painter->pointer({Kind::Down, bx, cy}, 13.0, held), "a press");
        check(painter->cancel(13.1, false), "cancel says a press was held");
        check(!painter->pointer({Kind::Up, bx, cy}, 13.2, held) && !held.clicked_selected,
              "its release is not the painter's and clicks nothing");
        check(!painter->cancel(13.3, false), "with no press held, cancel says so");
        check(painter->pointer({Kind::Down, bx, cy}, 13.4, held) && painter->pointer({Kind::Up, bx, cy}, 13.5, held),
              "after a cancel the band still takes a press");

        // The band is the box of the game's node wherever the game puts it, here below a line of its own: the pixels
        // above it are the frame's, and a press there is not the painter's.
        write_file(game_dir / "scripts" / "views" / "window_low_entry.star",
                   "load(\"scripts/views/window.star\", \"with_error\", frame_of_window = \"frame\")\n"
                   "def frame(state, layer = {}):\n"
                   "    out = frame_of_window(state, layer)\n"
                   "    view = dict(out[\"view\"])\n"
                   "    view[\"children\"] = [{\"kind\": \"column\", \"key\": \"stack\", \"children\": [\n"
                   "        {\"kind\": \"label\", \"key\": \"above\", \"text\": \"above\", \"role\": \"body\"}] +\n"
                   "        out[\"view\"][\"children\"]}]\n"
                   "    return {\"theme\": out[\"theme\"], \"view\": view, \"band\": out[\"band\"]}\n");
        const auto low = game.host.reload_game_tree_if_changed(game.root, &changed);
        check(low.ok, "the low band's entry compiles: " + low.error);
        fill_magenta();
        paint.view_module = "scripts/views/window_low_entry.star";
        check(painter->paint(paint, paint_error), "the low band is drawn: " + paint_error);
        Pixels low_frame{kW, kH, frame};
        const NodeBox top_line{"top", 0.0f, 0.0f, 640.0f, 8.0f, {}};
        check(count_near(low_frame, top_line, kRatio, Rgb{255, 0, 255}, 0) == area(top_line, kRatio),
              "above the game's band the frame is left as it was");
        check(count_near(low_frame, band_box, kRatio, Rgb{99, 145, 188}, 8) > 0, "the band below it holds the pill");
        nexus::app::engine::WindowPointerResult top;
        check(!painter->pointer({Kind::Down, 10.0f, 2.0f}, 14.0, top), "a press above the band is not the painter's");
        (void)painter->pointer({Kind::Up, 10.0f, 2.0f}, 14.1, top);
        paint.view_module = "scripts/views/window.star";

        // The strip's keys (v1.0.80 src/view.cpp, the strip): a click gives a tab the keyboard; Left and Right then
        // step between tabs, on the press only; at the strip's end the game says where the key goes (window.star
        // strip_key, tab_navigation_wrap); blur, or a press elsewhere, takes the keyboard from the strip.
        using KeyKind = nexus::app::engine::WindowKey::Kind;
        const auto paint_selected = [&](const std::string& selected, const std::string& layer) {
            fill_magenta();
            paint.state_json = R"({"tabs":[{"id":"2","kind":"ai","ai":"ada","title":"ada"},)"
                               R"({"id":"3","kind":"ai","ai":"bo","title":"bo"}],"selected":")" + selected + R"("})";
            paint.layer_json = layer;
            return painter->paint(paint, paint_error);
        };
        const auto press = [&](KeyKind kind, bool repeated, double at, nexus::app::engine::WindowPointerResult& out) {
            nexus::app::engine::WindowKey key;
            key.kind = kind;
            key.repeated = repeated;
            return painter->key(key, at, out);
        };
        nexus::app::engine::WindowPointerResult keyed;
        check(paint_selected("2", "{}"), "the two tabs are drawn, the first selected: " + paint_error);
        check(!press(KeyKind::Right, false, 10.0, keyed) && !keyed.chosen_tab,
              "before a click no tab has the keyboard, and Right is not the strip's");
        check(painter->pointer({Kind::Down, cx, cy}, 10.1, keyed) && painter->pointer({Kind::Up, cx, cy}, 10.2, keyed),
              "a click on the selected tab");
        check(!keyed.chosen_tab, "a click on the selected tab chooses nothing new, and is reported once");
        check(press(KeyKind::Right, false, 10.3, keyed) && keyed.chosen_tab && *keyed.chosen_tab == "3",
              "Right on the first tab, with the keyboard, chooses the second: " + keyed.chosen_tab.value_or("(none)"));
        check(paint_selected("3", "{}"), "the second selected: " + paint_error);
        check(press(KeyKind::Right, true, 10.4, keyed) && !keyed.chosen_tab,
              "a held Right's repeat is taken and changes nothing (one press, one change)");
        check(press(KeyKind::Right, false, 10.5, keyed) && keyed.chosen_tab && *keyed.chosen_tab == "2",
              "Right on the last tab steps round to the first, as the game says: " + keyed.chosen_tab.value_or("(none)"));
        check(paint_selected("2", "{}"), "the first selected again: " + paint_error);
        check(press(KeyKind::Left, false, 10.6, keyed) && keyed.chosen_tab && *keyed.chosen_tab == "3",
              "Left on the first tab steps round to the last: " + keyed.chosen_tab.value_or("(none)"));
        check(paint_selected("3", R"({"tab_navigation_wrap":false})"), "a layer that stops at the ends: " + paint_error);
        check(press(KeyKind::Right, false, 10.7, keyed) && !keyed.chosen_tab,
              "with tab_navigation_wrap false, Right on the last tab stays (a live layer edit, no restart)");
        check(paint_selected("3", "{}"), "the last selected again: " + paint_error);

        // Three tabs: a step round an end takes the keyboard with it, so the next key steps from the tab it reached.
        const auto paint_three = [&](const std::string& selected) {
            fill_magenta();
            paint.state_json = R"({"tabs":[{"id":"2","kind":"ai","ai":"ada","title":"ada"},)"
                               R"({"id":"3","kind":"ai","ai":"bo","title":"bo"},)"
                               R"({"id":"4","kind":"ai","ai":"cy","title":"cy"}],"selected":")" + selected + R"("})";
            return painter->paint(paint, paint_error);
        };
        check(paint_three("4"), "three tabs, the last selected: " + paint_error);
        check(press(KeyKind::Right, false, 10.8, keyed) && keyed.chosen_tab.value_or("") == "2",
              "Right on the last of three steps round to the first: " + keyed.chosen_tab.value_or("(none)"));
        check(paint_three("2"), "the first selected: " + paint_error);
        check(press(KeyKind::Right, false, 10.81, keyed) && keyed.chosen_tab.value_or("") == "3",
              "Right again steps from the first to the second: " + keyed.chosen_tab.value_or("(none)"));
        check(paint_three("2"), "the first selected again: " + paint_error);
        check(press(KeyKind::Left, false, 10.82, keyed) && keyed.chosen_tab.value_or("") == "4",
              "Left on the first steps round to the last: " + keyed.chosen_tab.value_or("(none)"));
        check(paint_three("4"), "the last selected: " + paint_error);
        check(press(KeyKind::Left, false, 10.83, keyed) && keyed.chosen_tab.value_or("") == "3",
              "Left again steps from the last to the second: " + keyed.chosen_tab.value_or("(none)"));

        // The game's frame fails when it runs: the last good band is drawn, and the caller hears why.
        const auto good_call = paint.call_view;
        paint.call_view = [&good_call](const std::string& module, const std::string& fn, const std::string& args,
                                       std::string& out) {
            if (fn != "frame") return good_call(module, fn, args, out);
            out = "frame broke";
            return false;
        };
        paint_error.clear();
        check(painter->paint(paint, paint_error) && paint_error.find("frame broke") != std::string::npos,
              "a frame that fails draws the last good band and gives its reason: " + paint_error);
        paint.call_view = good_call;
        paint_error.clear();
        check(paint_selected("3", "{}") && paint_error.empty(), "and a good one gives none: " + paint_error);

        // The tab that had the keyboard is gone from the tree, and the keyboard with it: a click gives it again.
        check(painter->pointer({Kind::Down, cx, cy}, 10.9, keyed) && painter->pointer({Kind::Up, cx, cy}, 10.95, keyed),
              "a click gives a tab the keyboard");
        check(paint_selected("3", "{}"), "the last of two selected: " + paint_error);
        check(!press(KeyKind::Other, false, 11.0, keyed), "any other key is not the strip's");
        check(press(KeyKind::Left, false, 11.1, keyed) && keyed.chosen_tab.value_or("") == "2",
              "and leaves the strip the keyboard, as v1's does");
        painter->blur();
        check(!press(KeyKind::Left, false, 11.15, keyed) && !keyed.chosen_tab,
              "blur takes it: Left goes on to the window");
        check(painter->pointer({Kind::Down, cx, cy}, 11.2, keyed) && painter->pointer({Kind::Up, cx, cy}, 11.3, keyed),
              "a click gives a tab the keyboard again");
        check(paint_selected(keyed.chosen_tab.value_or("3"), "{}"), "drawn: " + paint_error);
        check(!painter->pointer({Kind::Down, 10.0f, 150.0f}, 11.4, keyed) &&
                  !painter->pointer({Kind::Up, 10.0f, 150.0f}, 11.5, keyed),
              "a press below the band is not the painter's");
        check(!press(KeyKind::Right, false, 11.6, keyed), "and it took the keyboard from the strip");
        check(painter->pointer({Kind::Down, cx, cy}, 11.7, keyed) && painter->pointer({Kind::Up, cx, cy}, 11.8, keyed),
              "a click gives a tab the keyboard once more");
        painter->drop(11.9);
        check(!press(KeyKind::Right, false, 12.0, keyed), "a dropped band (a lock, a modal) takes no key");
    }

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
            "two strips", "two strips with one key");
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

    // 8. A strip the tree no longer declares is let go.
    const std::string two_strips =
        R"({"kind":"panel","children":[{"kind":"tab_strip","key":"a","tabs":[{"id":"x"}]},)"
        R"({"kind":"tab_strip","key":"b","tabs":[{"id":"y"}]}]})";
    check(window.frame(two_strips, 16.0, 640.0f, 200.0f, error) && window.strip_count() == 2,
          "two strips are held while two are declared");
    check(window.frame(R"({"kind":"panel","children":[{"kind":"tab_strip","key":"a","tabs":[{"id":"x"}]}]})", 17.0,
                       640.0f, 200.0f, error) && window.strip_count() == 1,
          "a strip no longer declared is let go: " + std::to_string(window.strip_count()));

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "prax_window_test: all checks passed\n";
    return 0;
}
