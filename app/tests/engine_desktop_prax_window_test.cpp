// The window child draws its header with the Prax window (roadmap row 4.3, part 2): a desktop window engine given the
// Prax painter, over the real ServerSync and WindowSync, draws the AI tabs' strip with Prax's kit from the game's entry
// (scripts/views/window.star), at scale 1 and 2; a click on a tab there selects it; a drag that began below the header
// and ends in it stays the hand-drawn window's; Left and Right step between tabs once a click gave the strip the
// keyboard; and nothing is painted or taken over a modal or the lock screen.
//
// The frame clock is held at one instant (frame_time_override), so the selected pill is drawn at the moment of its
// choosing: selected_fill #86c5ff at 0.5 * (1 + 2.5 * 0.19) over black, (99, 145, 188). The hand-drawn strip has no
// flash and draws it at 0.5, (67, 99, 128).
#include "desktop_test_harness.h"

#include "app/window_prax/prax_painter.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

std::size_t count_near(const std::vector<std::uint8_t>& rgba, std::uint32_t width, std::uint32_t rows, int r, int g,
                       int b, int tolerance) {
    std::size_t n = 0;
    for (std::size_t i = 0; i + 3 < rgba.size() && i / 4 / width < rows; i += 4) {
        if (std::abs(rgba[i] - r) <= tolerance && std::abs(rgba[i + 1] - g) <= tolerance &&
            std::abs(rgba[i + 2] - b) <= tolerance) {
            ++n;
        }
    }
    return n;
}

void test_prax_header(const char* repo_root) {
    Scratch state("nexus-prax-window");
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
    config.frame_time_override = [](std::uint64_t) { return engine::AnimationClock::Clock::time_point{}; };
    config.window_painter = window_prax::make_prax_painter();

    engine::UnifiedServerEngine server(config);
    const auto opening = server.open();
    if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

    Desktop desktop(server, config);
    const auto alpha = desktop.tab("alpha");
    const auto beta = desktop.tab("beta");
    desktop.select(alpha);

    constexpr std::uint32_t kW = 640, kH = 360;
    std::vector<std::uint8_t> rgba;
    require(desktop.window()
                .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1000, kW, kH, rgba,
                                     1.0f, nullptr, true)
                .ok(),
            "render a frame");
    const auto& strip = desktop.shell().rendered_tab_strip();
    require(strip.visible, "the window shows its tabs");
    const auto band = static_cast<std::uint32_t>(strip.divider_y + strip.divider_height);
    require(count_near(rgba, kW, band, 99, 145, 188, 8) > 50, "the header's selected pill is Prax's, as it flashes");
    require(count_near(rgba, kW, band, 67, 99, 128, 4) < 20, "the hand-drawn pill is not what is shown");

    // A click in the strip: across its middle, left to right, until the window's selected tab is beta.
    namespace ci = nexus::core::interface;
    const float y = static_cast<float>(band) / 2.0f;
    bool chose_beta = false;
    float beta_x = 0.0f;
    for (float x = 4.0f; x < static_cast<float>(kW) && !chose_beta; x += 12.0f) {
        beta_x = x;
        ci::Input down;
        down.kind = ci::InputKind::pointer_down;
        down.x = x;
        down.y = y;
        desktop.window().route_input(down);
        ci::Input up = down;
        up.kind = ci::InputKind::pointer_up;
        desktop.window().route_input(up);
        chose_beta = desktop.shell().tab_strip().active_tab_id() == beta.tab_id;
    }
    require(chose_beta, "a click on beta's tab in the Prax strip selects it in the window");

    // At scale 2 the band is the same header, in twice the pixels.
    std::vector<std::uint8_t> retina;
    require(desktop.window()
                .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1001, kW * 2, kH * 2,
                                     retina, 2.0f, nullptr, true)
                .ok(),
            "render a frame at scale 2");
    require(count_near(retina, kW * 2, band * 2, 99, 145, 188, 8) > 200, "at scale 2 the header is Prax's");

    // A press below the header that ends in it (a transcript drag) is the hand-drawn window's: no tab changes.
    {
        ci::Input press;
        press.kind = ci::InputKind::pointer_down;
        press.x = 200.0f;
        press.y = static_cast<float>(band) + 60.0f;
        desktop.window().route_input(press);
        ci::Input move = press;
        move.kind = ci::InputKind::pointer_move;
        move.y = y;
        desktop.window().route_input(move);
        ci::Input release = move;
        release.kind = ci::InputKind::pointer_up;
        for (float x = 4.0f; x < static_cast<float>(kW); x += 24.0f) {
            release.x = x;
            move.x = x;
            desktop.window().route_input(move);
        }
        release.x = 40.0f;
        desktop.window().route_input(release);
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id,
                "a drag that began below the header and ends in it selects no tab");
    }

    // Below the header the click is the hand-drawn window's, as before.
    ci::Input below;
    below.kind = ci::InputKind::pointer_down;
    below.x = 20.0f;
    below.y = static_cast<float>(band) + 40.0f;
    desktop.window().route_input(below);
    require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "a click below the header changes no tab");
    ci::Input lift = below;
    lift.kind = ci::InputKind::pointer_up;
    desktop.window().route_input(lift);

    // The strip's keys (v1.0.80 src/view.cpp, the strip): a click gives beta's tab the keyboard; Left steps to alpha,
    // and Left on the first tab steps round to the last (window.star strip_key); another key takes the keyboard back.
    {
        const auto frame_at = [&](std::uint64_t seq) {
            require(desktop.window()
                        .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", seq, kW, kH,
                                             rgba, 1.0f, nullptr, true)
                        .ok(),
                    "render a frame");
        };
        const auto key = [&](std::uint32_t sym) {
            ci::Input down;
            down.kind = ci::InputKind::key_down;
            down.key_sym = sym;
            desktop.window().route_input(down);
            ci::Input up = down;
            up.kind = ci::InputKind::key_up;
            desktop.window().route_input(up);
        };
        frame_at(1010);
        ci::Input click;
        click.kind = ci::InputKind::pointer_down;
        click.x = beta_x;
        click.y = y;
        desktop.window().route_input(click);
        click.kind = ci::InputKind::pointer_up;
        desktop.window().route_input(click);
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "a click on the selected tab keeps it");
        frame_at(1011);
        key(0xFF51u);   // Left, as X11 names it (AppKit's 0xF702 is the same key to the window)
        require(desktop.shell().tab_strip().active_tab_id() == alpha.tab_id, "Left on beta's tab selects alpha");
        frame_at(1012);
        key(0xF702u);
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id,
                "Left on the first tab steps round to the last, as the game says");
        frame_at(1013);
        key('q');
        key(0xFF51u);
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id,
                "after another key the strip no longer has the keyboard: Left selects no tab");
    }

    // Over a modal (the secret dialog) the Prax window paints nothing and takes no click.
    const auto sweep = [&] {
        for (float x = 4.0f; x < static_cast<float>(kW); x += 12.0f) {
            ci::Input down;
            down.kind = ci::InputKind::pointer_down;
            down.x = x;
            down.y = y;
            desktop.window().route_input(down);
            ci::Input up = down;
            up.kind = ci::InputKind::pointer_up;
            desktop.window().route_input(up);
        }
    };
    require(desktop.shell().open_secret_prompt(beta.tab_id, "beta", "fixture", "EXAMPLE_KEY").is_ok(),
            "open the secret dialog");
    require(desktop.window()
                .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1002, kW, kH, rgba,
                                     1.0f, nullptr, true)
                .ok(),
            "render with the dialog open");
    require(count_near(rgba, kW, band, 99, 145, 188, 8) == 0, "over a modal the header is not Prax's");
    (void)desktop.shell().cancel_secret_dialog();

    // Over the lock screen the same.
    // Locked as a window is at launch, with an authenticator that never grants (as
    // app/tests/engine_desktop_client_lock_test.cpp locks one).
    desktop.shell().client_lock() = window::ClientLock(60.0, true);
    desktop.shell().set_authenticator(window::make_platform_authenticator(
        window::PlatformAuthKind::LinuxPamPolkit, [](std::uint64_t attempt, window::LockAuthenticator::Callback cb) {
            cb(attempt, window::LockAnswer::Cancelled, "cancelled");
        }));
    require(!desktop.shell().client_lock().draws_content(), "the window is locked");
    require(desktop.window()
                .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1003, kW, kH, rgba,
                                     1.0f, nullptr, true)
                .ok(),
            "render the locked window");
    require(!desktop.shell().client_lock().draws_content(), "the window stays locked through the frame");
    require(count_near(rgba, kW, band, 99, 145, 188, 8) == 0, "over the lock screen no tab names are painted");
    sweep();
    require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "a locked window's header takes no click");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_prax_header(argv[1]);
        std::cout << "desktop Prax window header passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
