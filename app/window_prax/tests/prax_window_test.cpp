// The Prax window draws the tab strip the game describes from the window's state, headless, and a change to the game's
// Starlark or to the settings layer is drawn on the next frame with no restart; a script that fails to compile leaves
// the last good view drawn, with the error shown. As the window engine's painter it draws the header band over a frame
// and takes a click on a tab (roadmap row 4.3, parts 1 and 2; docs/ui-customization.md).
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

    std::string call(const char* fn, const std::string& args) {
        const auto result = host.call("scripts/views/window_tabs.star", fn, args);
        check(result.ok, std::string("window_tabs.star ") + fn + ": " + result.error);
        return result.result_json;
    }
};

// One frame of the game's view of `state` over the settings `layer`, with the script error `error` if there is one.
bool draw(Game& game, PraxWindow& window, const std::string& state, const std::string& layer,
          const std::string& error_json, Pixels& pixels) {
    std::string error;
    const std::string theme = game.call("kit_theme", "[" + layer + "]");
    check(window.set_theme(theme, error), "the game's kit theme is taken: " + error);
    const std::string view = game.call("tab_view", "[" + state + "," + layer + "," + error_json + "]");
    if (!window.frame(view, 1.0, 640.0f, 200.0f, error)) {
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

}  // namespace

int main() {
    constexpr float kRatio = 2.0f;

    // The window's own state, as the engine gives it (app/engine/window_band.cpp): its tabs in the strip's order.
    const std::string state =
        R"({"tabs":[{"id":"2","kind":"ai","ai":"ada","title":"ada"},{"id":"3","kind":"ai","ai":"bo","title":"bo"}],)"
        R"("selected":"3"})";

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

    // 1. The tab strip as the game describes it: v1's strip, one tab per AI, the selected one filled.
    Pixels pixels;
    if (!draw(game, window, state, "{}", "\"\"", pixels)) return 1;
    const auto strip = window.box("ai_tabs");
    const auto ada = window.box("tab:2");
    const auto bo = window.box("tab:3");
    const auto ada_label = window.box("tab:2:label");
    const auto bo_label = window.box("tab:3:label");
    check(strip && ada && bo && ada_label && bo_label, "the strip, both tabs and their labels are laid out");
    if (!(strip && ada && bo && ada_label && bo_label)) return 1;
    // The strip is placed at tab_style.height plus strip_border_height, as v1 places it (src/view.cpp strip); the
    // kit draws its rule under that. Its height follows the setting (part 2 below).
    const float strip_h = strip->h;
    check(strip_h >= 53.0f, "the strip is at least tab_style.height plus the strip's border: " + std::to_string(strip_h));
    check(ada->x < bo->x, "the tabs keep the roster's order");
    check(ada_label->text == "Ada" && bo_label->text == "Bo", "a tab's text is the AI's name, capitalised as v1's");
    check(ada_label->w > 0.0f && bo_label->w > 0.0f, "the labels were shaped with a font");
    check(pixels.width_px == 1280 && pixels.height_px == 400, "the frame is its size times the pixel ratio");
    // The selected tab: tab_style.selected_fill #86c5ff at selected_opacity 0.5 over the strip's black.
    const Rgb selected_fill{67, 99, 128};
    check(count_near(pixels, *bo, kRatio, selected_fill, 14) * 4 > area(*bo, kRatio),
          "the selected tab is filled with selected_fill at selected_opacity");
    check(count_near(pixels, *ada, kRatio, selected_fill, 14) == 0, "an unselected tab is not filled");
    // Ink: the selected title white (selected_ink), the other #999999 (ink), so nothing white in it.
    check(count_near(pixels, *bo_label, kRatio, Rgb{255, 255, 255}, 30) > 0, "the selected title is drawn white");
    check(count_near(pixels, *ada_label, kRatio, Rgb{0x99, 0x99, 0x99}, 30) > 0, "the other title is drawn #999999");
    check(count_near(pixels, *ada_label, kRatio, Rgb{255, 255, 255}, 30) == 0, "the other title is not white");

    // 2. A setting changed in the layer (config, no code): drawn on the next frame.
    const std::string green = R"({"tab_style":{"selected_fill":"#00ff00","selected_opacity":1.0,"height":60}})";
    if (!draw(game, window, state, green, "\"\"", pixels)) return 1;
    const auto taller = window.box("ai_tabs");
    check(taller && taller->h == strip_h + 8.0f, "a layer's tab_style.height (52 to 60) is drawn on the next frame");
    const auto bo_green = window.box("tab:3");
    check(bo_green && count_near(pixels, *bo_green, kRatio, Rgb{0, 255, 0}, 8) * 4 > area(*bo_green, kRatio),
          "a layer's tab_style.selected_fill is drawn on the next frame");

    // 3. The game's Starlark edited while it runs: the next frame shows it, with no restart.
    const fs::path tabs_file = game_dir / "scripts" / "views" / "window_tabs.star";
    std::string source = read_file(tabs_file);
    const std::string title = "        return name[:1].upper() + name[1:]\n";
    const auto at = source.find(title);
    check(at != std::string::npos, "window_tabs.star has tab_title's return");
    if (at == std::string::npos) return 1;
    source.replace(at, title.size(), "        return name.upper()\n");
    write_file(tabs_file, source);
    bool changed = false;
    const auto edited = game.host.reload_game_tree_if_changed(game.root, &changed);
    check(edited.ok && changed, "the edited script is compiled in: " + edited.error);
    if (!draw(game, window, state, "{}", "\"\"", pixels)) return 1;
    const auto edited_label = window.box("tab:3:label");
    check(edited_label && edited_label->text == "BO", "the edited tab_title is drawn on the next frame");

    // 4. A broken edit: the last good view stays, with the error shown in the words the game gives.
    write_file(tabs_file, source + "\ndef broken(:\n");
    const auto broken = game.host.reload_game_tree_if_changed(game.root, &changed);
    check(!broken.ok && !changed && !broken.error.empty(), "a script that does not compile is refused");
    if (!draw(game, window, state, "{}", json_string(broken.error), pixels)) return 1;
    const auto kept = window.box("tab:3:label");
    const auto banner = window.box("script_error");
    check(kept && kept->text == "BO", "the last good view is still drawn");
    check(banner && banner->text.rfind("script error: ", 0) == 0 &&
              banner->text.size() > std::string("script error: ").size() &&
              banner->text.find(" - showing the last good version") != std::string::npos,
          "the error is shown over the last good view");
    check(banner && banner->w > 0.0f, "the error line is laid out");

    // 5. As the window engine's painter: the header band drawn over a frame, the rest of the frame left as it was, and
    // a click on a tab chooses it.
    {
        auto painter = nexus::app::window_prax::make_prax_painter();
        constexpr std::uint32_t kW = 1280, kH = 400, kBand = 110;   // 640 x 200 logical, a 55 px header, at 2x
        std::vector<std::uint8_t> frame(static_cast<std::size_t>(kW) * kH * 4u);
        for (std::size_t i = 0; i < frame.size(); i += 4) {
            frame[i] = 255;
            frame[i + 1] = 0;
            frame[i + 2] = 255;
            frame[i + 3] = 255;
        }
        nexus::app::engine::WindowPaint paint;
        paint.call_view = [&game](const std::string& module, const std::string& fn, const std::string& args,
                                  std::string& out) {
            const auto result = game.host.call(module, fn, args);
            out = result.ok ? result.result_json : result.error;
            return result.ok;
        };
        paint.state_json = state;
        paint.layer_json = "{}";
        paint.time_s = 1.0;
        paint.width_px = kW;
        paint.height_px = kH;
        paint.band_px = kBand;
        paint.scale = kRatio;
        paint.rgba = frame.data();
        std::string paint_error;
        check(painter->paint(paint, paint_error), "the painter draws the band: " + paint_error);
        Pixels painted{kW, kH, frame};
        const NodeBox band_box{"band", 0.0f, 0.0f, 640.0f, 55.0f, {}};
        const NodeBox below_box{"below", 0.0f, 55.0f, 640.0f, 145.0f, {}};
        check(count_near(painted, band_box, kRatio, Rgb{255, 0, 255}, 0) == 0, "the band is all the painter's");
        check(count_near(painted, below_box, kRatio, Rgb{255, 0, 255}, 0) == area(below_box, kRatio),
              "the frame below the band is left as it was");
        check(count_near(painted, band_box, kRatio, selected_fill, 14) > 0, "the band holds the selected tab's fill");

        // Where the first tab is, as the same game lays it out now.
        if (!draw(game, window, state, "{}", "\"\"", pixels)) return 1;
        const auto first = window.box("tab:2");
        check(first.has_value(), "the first tab is laid out");
        if (!first) return 1;
        const float cx = first->x + first->w / 2.0f;
        const float cy = first->y + first->h / 2.0f;
        std::optional<std::string> chosen;
        std::optional<std::string> on_down;
        using Kind = nexus::app::engine::WindowPointer::Kind;
        check(painter->pointer({Kind::Down, cx, cy}, 1.1, on_down), "the painter takes a press in the band");
        check(painter->pointer({Kind::Up, cx, cy}, 1.2, chosen), "and its release");
        const auto got = chosen ? chosen : on_down;
        check(got && *got == "2", "a click on the first tab chooses it: " + got.value_or("(none)"));
        std::optional<std::string> none;
        check(!painter->pointer({Kind::Down, 10.0f, 150.0f}, 1.3, none) && !none,
              "a press below the band is not the painter's");
    }

    // 6. A theme the kit cannot take is refused, and the one in force stays.
    std::string error;
    check(!window.set_theme(R"({"palette":{"notASlot":"#ffffff"}})", error) && !error.empty(),
          "an unknown palette slot is refused with a reason");
    check(!window.set_theme(R"({"palette":{"bg0":"blue"}})", error), "a colour that is not #rrggbb[aa] is refused");
    check(!window.frame("[]", 2.0, 640.0f, 200.0f, error), "a kit tree that is not an object is refused");

    if (failures != 0) {
        std::cerr << failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "prax_window_test: all checks passed\n";
    return 0;
}
