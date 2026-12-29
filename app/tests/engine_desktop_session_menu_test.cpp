// The session menu under an AI's tab in the whole desktop window (roadmap row 4.7; v1.0.80 src/view.cpp
// commandSessionMenu, routeSessionMenu, followSessionMenu): real ServerSync, WindowSync, WindowShell and Prax painter, a
// held frame clock. The keys open it, step it, pick and leave; a pick shows that session with its own draft; nothing typed
// reaches the prompt under it; the tab keys carry it; the close key asks about the session lit in it; an open menu that
// nothing touches calls no Starlark; and the lock leaves no menu behind.
#include "desktop_test_harness.h"

#include "app/window_prax/prax_painter.h"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;
namespace ci = nexus::core::interface;

#if defined(__APPLE__)
constexpr std::uint32_t kCommand = ci::mod::super;
#else
constexpr std::uint32_t kCommand = ci::mod::alt;
#endif
constexpr std::uint32_t kUp = 0xFF52, kDown = 0xFF54, kLeft = 0xFF51, kRight = 0xFF53, kEnter = 0xFF0D, kEscape = 0xFF1B;

double g_now = 0.0;

void test_session_menu(const char* repo_root) {
    Scratch state("nexus-session-menu");
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},)"
        R"({"name":"beta","accounts":["fixture"]}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b843";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.frame_time_override = [](std::uint64_t) {
        return engine::AnimationClock::Clock::time_point{} +
               std::chrono::duration_cast<engine::AnimationClock::Clock::duration>(std::chrono::duration<double>(g_now));
    };
    config.window_painter = window_prax::make_prax_painter();
    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

    Desktop desktop(server, config);
    auto& shell = desktop.shell();
    const auto alpha = desktop.tab("alpha");
    const auto beta = desktop.tab("beta");
    desktop.select(alpha);
    const std::uint64_t first = alpha.session_id, second = first + 1000, third = first + 2000;
    const auto sessions = [&] {
        require(shell.set_tab_sessions(alpha.tab_id, {third, second, first}).is_ok(), "alpha has three sessions");
        require(shell.set_tab_sessions(beta.tab_id, {beta.session_id + 1000, beta.session_id}).is_ok(), "beta has two");
    };
    sessions();
    desktop.render_once();
    const auto key = [&](std::uint32_t sym, std::uint32_t held = 0) {
        ci::Input down;
        down.kind = ci::InputKind::key_down;
        down.key_sym = sym;
        down.modifiers = held;
        desktop.window().route_input(down);
        ci::Input up = down;
        up.kind = ci::InputKind::key_up;
        desktop.window().route_input(up);
    };
    const auto type = [&](const char* text) {
        ci::Input e;
        e.kind = ci::InputKind::text;
        e.text = text;
        desktop.window().route_input(e);
    };
    const auto open = [&] { return shell.active_tab_menu() == window::TabMenuKind::SessionMenu; };
    const auto shown = [&] { return shell.tab_strip().active_tab()->session_id; };

    type("for the first");
    require(shell.draft_for_session(first).text == "for the first", "the prompt takes text");
    key(kUp, kCommand);
    require(open() && shell.is_prompt_suppressed(), "Command-Up opens the menu, and the prompt under it is still");
    require(shown() == first, "the session shown does not change while the light moves");
    type("x");
    key('x');
    require(shell.draft_for_session(first).text == "for the first" && open(), "nothing typed reaches the prompt");

    const auto* window_host = desktop.window().window_host();
    desktop.render_once();
    const auto frames = window_host->frame_calls(), events = window_host->event_calls();
    for (int tick = 0; tick < 100; ++tick) {
        g_now += 1.0 / 60.0;
        desktop.render_once();
    }
    require(window_host->frame_calls() == frames && window_host->event_calls() == events,
            "an open menu that nothing touches calls no Starlark over 100 ticks");

    key(kEnter);
    require(!open() && shown() == second && !shell.is_prompt_suppressed(), "Enter shows the session one above, the prompt back");
    require(shell.draft_for_session(second).text.empty(), "with its own draft");
    key(kDown, kCommand);
    key(kEnter, kCommand);
    require(shown() == first && shell.draft_for_session(first).text == "for the first", "and back, the draft kept");
    key(kDown, kCommand);
    key(kEscape);
    require(!open() && shown() == first, "Escape changes nothing");

    // The tab keys select their tab as they do, and the menu comes along.
    const auto place = [&](std::uint64_t id) {
        const auto& tabs = shell.tab_strip().tabs();
        for (std::size_t i = 0; i < tabs.size(); ++i) {
            if (tabs[i].tab_id == id) return i;
        }
        return tabs.size();
    };
    require(place(beta.tab_id) == place(alpha.tab_id) + 1, "beta's tab is after alpha's");
    key(kDown, kCommand);
    key(kRight, kCommand);
    require(shell.tab_strip().active_tab_id() == beta.tab_id, "Command-Right selects beta");
    desktop.render_once();
    require(open(), "with its menu open");
    key(kLeft, kCommand);
    desktop.render_once();
    require(shell.tab_strip().active_tab_id() == alpha.tab_id && open(), "and back to alpha, with alpha's");
    key(kEscape);
    key(kRight, kCommand);
    desktop.render_once();
    require(shell.tab_strip().active_tab_id() == beta.tab_id && !open(), "with none open, a tab key opens none");
    key(kLeft, kCommand);

    // The close key asks about the session lit in the menu, not the one the tab shows.
    std::vector<std::uint64_t> asked;
    shell.set_session_archive_handlers(
        [&](std::uint64_t, std::uint64_t id) -> std::optional<window::SessionArchiveTarget> {
            asked.push_back(id);
            return std::nullopt;
        },
        [](std::uint64_t, std::uint64_t) { return false; });
    key(kUp, kCommand);
    key('w', kCommand);
    require(!open() && asked == std::vector<std::uint64_t>{second}, "the close key is about the lit session");
    key('w', kCommand);
    require(asked.size() == 2 && asked.back() == 0, "and with no menu, about the one shown");
    shell.archive_lit_session(second);   // left by a key that asked for no archive after all
    key('w', kCommand);
    require(asked.size() == 3 && asked.back() == 0, "a lit session is for the input that named it alone");

    // Locked with the menu open: unlocked again, no menu is left, nor a prompt that believes in one.
    key(kUp, kCommand);
    require(open(), "open again");
    shell.set_authenticator(window::make_platform_authenticator(
        window::PlatformAuthKind::LinuxPamPolkit, [](std::uint64_t attempt, window::LockAuthenticator::Callback cb) {
            cb(attempt, window::LockAnswer::Cancelled, "cancelled");
        }));
    shell.client_lock() = window::ClientLock(60.0, true);
    require(!shell.client_lock().draws_content(), "the window is locked");
    desktop.render_once();
    shell.client_lock() = window::ClientLock(600.0, false);
    for (int i = 0; i < 4; ++i) desktop.render_once();
    require(!open() && !shell.is_prompt_suppressed(), "unlocked, no menu is left behind");

    // The same, with no frame between the unlock and the first letter: it is the prompt's.
    key(kUp, kCommand);
    require(open(), "open again");
    shell.client_lock() = window::ClientLock(60.0, true);
    desktop.render_once();
    shell.client_lock() = window::ClientLock(600.0, false);
    const auto had = shell.draft_for_session(shown()).text;
    key('z');
    type("z");
    require(!open() && shell.draft_for_session(shown()).text == had + "z", "a letter typed before any frame reaches the prompt");

    // A window locked since its first frame: its first input after the unlock meets the painter's menu, and so does the next.
    shell.client_lock() = window::ClientLock(60.0, true);
    for (int i = 0; i < 2; ++i) desktop.render_once();
    shell.set_menus_painted(false);
    shell.client_lock() = window::ClientLock(600.0, false);
    const auto from = shown();
    key(kUp, kCommand);
    require(open(), "the key opens the menu");
    key(kEnter);
    require(!open() && shown() != from, "and Enter picks in that same menu, no frame between them");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        test_session_menu(argc > 1 ? argv[1] : ".");
        std::cout << "desktop session menu passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
