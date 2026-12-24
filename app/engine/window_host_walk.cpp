// A seeded walk over the real window host (window_host.h), for app/engine/models/EngineWindowHostTrace.tla: the window
// locks and unlocks, its state changes to one the game draws or one it cannot, the scripts are edited and broken, and it
// paints; after every step, what the painter holds, whether the frame was drawn, whose an open card is, and how often the game was called.
//
//   app_engine_window_host_walk <seed> <steps> <out.tla> [--faulty-<name>]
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

class Holder final : public engine::WindowPainter {
public:
    bool show(const std::string&, const std::string& view, std::string& error) override {
        if (view.find("\"refused\"") != std::string::npos) {
            error = "refused";
            return false;
        }
        shown = view;
        return true;
    }
    bool paint(const engine::WindowPaint& f, Events&, std::string& error) override {
        if (fails) {
            error = "made to fail";
            return false;
        }
        f.rgba->assign(static_cast<std::size_t>(f.width_px) * f.height_px * 4u, 1);
        return true;
    }
    bool input(const nexus::core::interface::Input&, double, Events&) override { return false; }
    bool focused_input(const nexus::core::interface::Input&, double, Events&) override { return false; }
    bool holds_press() const override { return false; }
    void cancel(double, bool, bool) override {}
    void forget() override { shown.clear(); }
    engine::WindowOutput output() const override { return {}; }
    bool wants_frame(double) const override { return false; }
    std::string shown;
    bool fails = false;
};

std::string script(int live) {
    // The view's key is "<script> <tab> <line>"; script 2 fails while locked. The tab that cannot be drawn is one
    // the view fails on, or one whose tree the engine refuses, by the seed: one state to the model.
    const std::string n = std::to_string(live);
    // A layer nothing draws with fails the call, or has its tree refused, by the script.
    return "def frame(state, layer = {}):\n"
           "    if layer.get(\"bad\"):\n" +
           std::string(live == 2 ? "        fail(\"no such setting\")\n"
                                 : "        return {\"theme\": {}, \"view\": {\"key\": \"refused\"}}\n") +
           "    if state[\"lock\"][\"locked\"]:\n" +
           std::string(live == 2 ? "        fail(\"no lock\")\n" : "") +
           "        return {\"theme\": {}, \"view\": {\"key\": \"lock\"}}\n"
           "    title = state[\"tabs\"][\"tabs\"][0][\"title\"]\n"
           "    if title == \"fails\":\n"
           "        fail(\"cannot draw this\")\n"
           "    return {\"theme\": {}, \"view\": {\"key\": \"refused\" if title == \"refused\" else \"" +
           n + " \" + title + \" 0\"}}\n"
           "def with_error(view, error, layer = {}):\n"
           "    return {\"key\": view[\"key\"][:-1] + \"1\"}\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) return 2;
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    std::mt19937_64 rng(seed);
    const int steps = std::atoi(argv[2]);
    const bool faulty = argc > 4 && std::strncmp(argv[4], "--faulty", 8) == 0;

    const fs::path root = fs::current_path() / "host_walk_game";
    fs::create_directories(root / "scripts" / "views");
    starlark::CapabilityHost capabilities;
    starlark::StarlarkHost game{capabilities};
    window::WindowShell shell{window::ChromeConfig{}, window::PlatformAuthKind::LinuxPamPolkit, 600.0, false};
    auto painter = std::make_shared<Holder>();
    engine::WindowHost host{painter};
    std::uint64_t scripts = 0;
    std::string script_error;
    const auto write = [&](const std::string& text) {
        std::ofstream(root / "scripts" / "views" / "window.star", std::ios::binary | std::ios::trunc) << text;
        const auto loaded = game.load_game_tree(root.string());
        script_error = loaded.ok ? std::string() : loaded.error;
        if (loaded.ok) ++scripts;
        return loaded.ok;
    };
    for (std::uint64_t id = 1; id <= 2; ++id) {
        window::TabState t;
        t.tab_id = id;
        t.title = id == 1 ? "a" : seed % 2 == 0 ? "fails" : "refused";
        if (!shell.open_tab(t).is_ok()) return 3;
    }
    if (!shell.select_tab(1, 0.0).is_ok() || !write(script(1))) return 3;

    std::ofstream out(argv[3], std::ios::binary | std::ios::trunc);
    out << "---- MODULE EngineWindowHostTraceData ----\nEXTENDS Integers, Sequences\nTrace == <<\n";
    int records = 0;
    std::string layer = "{}";
    for (int i = 0; i < steps; ++i) {
        std::string op;
        std::uint64_t calls = 0;
        bool drawn = false;
        // Every other step on average paints, so that a change is met both alone and with others.
        switch (rng() % 18u) {
        case 0: op = "lock"; shell.client_lock() = window::ClientLock(60.0, true); break;
        case 1:
        case 2: op = "unlock"; shell.client_lock() = window::ClientLock(600.0, false); break;
        case 3: op = "tab_a"; (void)shell.tab_strip().move_tab(1, 0); break;
        case 4: op = "tab_bad"; (void)shell.tab_strip().move_tab(2, 0); break;
        case 5: op = "edit_1"; if (!write(script(1))) return 4; break;
        case 6: op = "edit_2"; if (!write(script(2))) return 4; break;
        case 7: op = "break"; if (write("def broken(:\n")) return 4; break;
        case 8: op = "setting_good"; layer = "{}"; break;
        case 9: op = "setting_bad"; layer = "{\"bad\":true}"; break;
        default: {
            painter->fails = rng() % 5u == 0;
            op = painter->fails ? "paint_fails" : "paint";
            engine::WindowHost::Context context{shell, game};
            context.scripts = scripts;
            context.script_error = script_error;
            context.time_s = i;
            context.layer_json = &layer;
            std::vector<std::uint8_t> rgba(4 * 4 * 4);
            std::string error;
            const auto before = host.frame_calls();
            drawn = host.paint(context, 4, 4, 1.0f, rgba, error);
            calls = host.frame_calls() - before;
        }
        }
        // {"key":"<script> <tab> <line>"}, {"key":"lock"}, or nothing yet.
        std::string kind = "none", tab = "none";
        int live = 0;
        bool line = false;
        const auto& s = painter->shown;
        const auto end = s.rfind('"');
        const std::string key = s.empty() ? s : s.substr(s.rfind('"', end - 1) + 1, end - s.rfind('"', end - 1) - 1);
        if (key == "lock") {
            kind = "lock";
        } else if (!key.empty()) {
            kind = "view";
            live = key.front() - '0';
            tab = key.substr(2, key.size() - 4);
            line = key.back() == '1';
        }
        if (faulty && records == 0) calls += 1;
        out << (records++ > 0 ? ",\n" : "") << "    [op |-> \"" << op << "\", calls |-> " << calls << ", drawn |-> "
            << (drawn ? "TRUE" : "FALSE") << ", cards |-> " << (shell.painter_cards() ? "TRUE" : "FALSE") << ", kind |-> \"" << kind << "\", tab |-> \"" << tab << "\", live |-> " << live
            << ", line |-> " << (line ? "TRUE" : "FALSE") << "]";
    }
    out << "\n>>\n====\n";
    std::printf("app_engine_window_host_walk seed=%s records %d\n", argv[1], records);
    return 0;
}
