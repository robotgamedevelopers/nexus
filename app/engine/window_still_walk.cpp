// A seeded walk over the real window host (window_host.h), for app/engine/models/EngineWindowStillTrace.tla: what a frame
// is made of changes, one thing at a time or several, an animation starts and stops, a picture is drawn for something
// else, and frames are asked for; after each, whether the frame was drawn or said to be the one on the screen.
//
//   app_engine_window_still_walk <seed> <steps> <out.tla> [--faulty-<name>]
#include "app/engine/window_host.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace nexus::app;
namespace starlark = nexus::starlark;

class Moving final : public engine::WindowPainter {
public:
    bool show(const std::string&, const std::string&, std::string&) override { return true; }
    bool paint(const engine::WindowPaint& f, Events&, std::string&) override {
        f.rgba->assign(static_cast<std::size_t>(f.width_px) * f.height_px * 4u, 1);
        return true;
    }
    bool input(const nexus::core::interface::Input&, double, Events&) override { return true; }
    bool focused_input(const nexus::core::interface::Input&, double, Events&) override { return false; }
    bool holds_press() const override { return false; }
    void cancel(double, bool, bool) override {}
    void forget() override {}
    engine::WindowOutput output() const override { return {}; }
    bool wants_frame(double) const override { return animating; }
    bool animating = false;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    std::mt19937_64 rng(std::strtoull(argv[1], nullptr, 10));
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4 && std::strncmp(argv[4], "--faulty", 8) == 0;

    const fs::path root = fs::current_path() / "still_walk_game";
    fs::create_directories(root / "scripts" / "views");
    std::ofstream(root / "scripts" / "views" / "window.star", std::ios::binary | std::ios::trunc)
        << "def frame(state, layer = {}):\n    return {\"theme\": {}, \"view\": {\"key\": str(layer[\"n\"])}}\n"
           "def event(state, event, layer = {}):\n    return []\n"
           "def with_error(view, error, layer = {}):\n    return view\n";
    starlark::CapabilityHost capabilities;
    starlark::StarlarkHost game{capabilities};
    if (!game.load_game_tree(root.string()).ok) return 3;
    window::WindowShell shell{window::ChromeConfig{}, window::PlatformAuthKind::LinuxPamPolkit, 600.0, false};
    window::TabState tab;
    tab.tab_id = 1;
    tab.title = "a";
    if (!shell.open_tab(tab).is_ok()) return 3;
    auto painter = std::make_shared<Moving>();
    engine::WindowHost host{painter};

    // Each change is to a value there has not been, so that none is a change back to what is on the screen.
    std::uint32_t width = 4, legacy = 0;
    int layer_number = 0;
    std::string layer = "{\"n\":0}";
    const auto context = [&](double at) {
        engine::WindowHost::Context c{shell, game};
        c.scripts = 1;
        c.time_s = at;
        c.layer_json = &layer;
        return c;
    };
    const auto draw = [&](double at, engine::WindowHost::Target* target) {
        std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * 4u * 4u);
        std::memcpy(rgba.data(), &legacy, sizeof legacy);
        std::string error;
        return host.paint(context(at), width, 4, 1.0f, rgba, error, target);
    };

    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE EngineWindowStillTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    for (int i = 0; i < steps; ++i) {
        std::string op, drawn = "none";
        switch (rng() % 16u) {
        case 0: op = "size"; ++width; break;
        case 1: op = "legacy"; ++legacy; break;
        case 2: op = "tree"; layer = "{\"n\":" + std::to_string(++layer_number) + "}"; break;
        case 3: {
            op = "input";
            nexus::core::interface::Input move;
            move.kind = nexus::core::interface::InputKind::pointer_move;
            (void)host.input(context(i), move);
            break;
        }
        case 4: op = "animate"; painter->animating = true; break;
        case 5:
        case 6: op = "settle"; painter->animating = false; break;
        case 7:
            op = "aside";
            if (!draw(i, nullptr)) return 4;
            break;
        default: {
            engine::WindowHost::Target target;
            target.may_skip = rng() % 5u != 0;
            op = target.may_skip ? "frame" : "frame_must";
            if (!draw(i, &target)) return 4;
            drawn = target.drawn == engine::WindowHost::Target::Drawn::Unchanged ? "unchanged" : "drawn";
        }
        }
        if (faulty && op == "frame") drawn = drawn == "drawn" ? "unchanged" : "drawn";
        out << (i > 0 ? ",\n" : "") << "    [op |-> \"" << op << "\", drawn |-> \"" << drawn << "\"]";
    }
    out << "\n>>\n====\n";
    std::printf("app_engine_window_still_walk seed=%s records %d\n", argv[1], steps);
    return 0;
}
