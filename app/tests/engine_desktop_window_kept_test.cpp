// What the window keeps for the person, and what it tells him, in the real window engine:
//   1. hide mode turned off is still off in the next window, and a file that is not v1's hides (v1.0.80 src/tab_order.h);
//   2. a command with too much after it is not sent: the line that says so stands under that conversation and no other,
//      the draft stays, and the next key takes the line away (v1.0.80 src/view.h problem, src/frame_host.cpp route).
//      What a key's own command says stands, and so does what is said with no press (engine_desktop_attachment_test).
// Real ServerSync, WindowSync and WindowShell and the game's own scripts; nothing waits on time.
#include "desktop_test_harness.h"

#include "app/engine/window_painter.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

#if defined(__APPLE__)
constexpr std::uint32_t kCommand = ci::mod::super;
#else
constexpr std::uint32_t kCommand = ci::mod::alt;
#endif
constexpr std::uint32_t kEnter = 13;
constexpr std::uint32_t kCommandKey = 0xFFE9u;   // Alt, Command on this keyboard, by itself

// Keeps the view the game made, draws the hand-drawn picture and takes no input.
class Page final : public engine::WindowPainter {
public:
    std::string view;
    bool show(const std::string&, const std::string& of_view, std::string&) override {
        view = of_view;
        return true;
    }
    bool paint(const engine::WindowPaint& frame, Events&, std::string&) override {
        *frame.rgba = std::vector<std::uint8_t>(frame.legacy.rgba,
                                                frame.legacy.rgba + std::size_t{frame.width_px} * frame.height_px * 4u);
        return true;
    }
    bool input(const ci::Input&, double, Events&) override { return false; }
    bool focused_input(const ci::Input&, double, Events&) override { return false; }
    bool holds_press() const override { return false; }
    void cancel(double, bool, bool) override {}
    void forget() override {}
    engine::WindowOutput output() const override { return {}; }
    bool wants_frame(double) const override { return false; }
};

void press(Desktop& desktop, std::uint32_t sym, std::uint32_t modifiers = 0) {
    ci::Input key;
    key.kind = ci::InputKind::key_down;
    key.key_sym = sym;
    key.modifiers = modifiers;
    desktop.window().route_input(key);
}

void type(Desktop& desktop, const char* text) {
    ci::Input typed;
    typed.kind = ci::InputKind::text;
    typed.text = text;
    desktop.window().route_input(typed);
}

void run(const char* repo_root) {
    Scratch state("nexus-window-kept");
    write_roster_fixtures(state.path, R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},)"
        R"({"name":"beta","accounts":["fixture"]}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b9a2";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    const auto page = std::make_shared<Page>();
    config.window_painter = page;
    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

    const fs::path file = state.path / "hide-mode.txt";
    {
        Desktop desktop(server, config);
        desktop.select(desktop.tab("alpha"));
        require(desktop.shell().hide_mode(), "nothing saved: hidden");
        desktop.render_once();
        press(desktop, 'h', kCommand);
        require(!desktop.shell().hide_mode(), "Command-H shows it all");
    }
    {
        Desktop desktop(server, config);
        require(!desktop.shell().hide_mode(), "and the next window still does");
        desktop.select(desktop.tab("alpha"));
        desktop.render_once();
        press(desktop, 'h', kCommand);
        require(desktop.shell().hide_mode(), "hidden again");
    }
    {
        Desktop desktop(server, config);
        require(desktop.shell().hide_mode(), "and kept so");
    }
    write_fixture(file, "nexus hide mode 1\nshow\n");
    { require(!Desktop(server, config).shell().hide_mode(), "v1's own form is read"); }
    write_fixture(file, "nexus hide mode 2\nshow\n");
    { require(Desktop(server, config).shell().hide_mode(), "another form hides, as nothing saved does"); }

    Desktop desktop(server, config);
    const auto says = [&](const char* words) {
        desktop.render_once();
        return page->view.find(words) != std::string::npos;
    };
    constexpr char kLine[] = "/restart takes nothing after it.";
    desktop.select(desktop.tab("alpha"));
    require(!says(kLine), "nothing is wrong yet");
    type(desktop, "/restart now");
    press(desktop, kEnter);
    const auto alpha = desktop.tab("alpha").session_id;
    require(says(kLine), "the line says what is wrong with the command");
    require(desktop.shell().draft_for_session(alpha).text == "/restart now", "and the draft stays");
    desktop.select(desktop.tab("beta"));
    require(!says(kLine), "under another conversation it is not");
    desktop.select(desktop.tab("alpha"));
    require(says(kLine), "and it waits under its own");
    press(desktop, kCommandKey);
    require(says(kLine), "Command alone is no act");
    press(desktop, 's');
    require(!says(kLine), "the next key takes it away");
    desktop.shell().draft_for_session(alpha).text.clear();
    type(desktop, "/merge all");
    press(desktop, kEnter);
    require(says("Use /merge on its own"), "the next one has its place");
    desktop.shell().draft_for_session(alpha).text.clear();
    type(desktop, "hello");
    press(desktop, kEnter, kCommand);
    require(!says("Use /merge on its own"), "and so does a prompt that goes");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        run(argv[1]);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "desktop window kept: %s\n", e.what());
        return 1;
    }
    return 0;
}
