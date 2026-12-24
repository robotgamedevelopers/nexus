// The window child draws the whole window with Prax (roadmap row 4.3): a desktop window engine given the Prax painter, over
// the real ServerSync and WindowSync, draws the tree of the game's entry (scripts/views/window.star), the AI tabs' strip
// with Prax's kit and the hand-drawn page under it, at scale 1 and 2; a still window calls no Starlark over 100 ticks; a
// word, a colour and a layout edited in Starlark, and a setting, are drawn on the next frame, and a broken edit or
// setting leaves the last good window; a click on a tab there selects it, and on the selected tab opens its
// session menu, drawn by Prax with it; a drag that began below the header and ends in it stays the hand-drawn
// window's; a hand-drawn popup keeps the header Prax's but takes its input (read live); focus lost and Escape cancel a press or drag; clicks go through
// the lock (activity, idle refusal); Left and Right step between tabs once a click gave the strip the keyboard; and
// nothing is painted or taken under a dialog's scrim or the lock screen.
//
// The frame clock is held at one instant (frame_time_override), so the selected pill is drawn at the moment of its
// choosing: selected_fill #86c5ff at 0.5 * (1 + 2.5 * 0.19) over black, (99, 145, 188). The hand-drawn strip has no
// flash and draws it at 0.5, (67, 99, 128).
#include "desktop_test_harness.h"

#include "app/engine/ui_layer_store.h"
#include "app/window_prax/prax_painter.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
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

// The window's clock, for paint and input alike (frame_time_override): held, and moved on by the test.
double g_now = 0.0;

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
    config.frame_time_override = [](std::uint64_t) {
        return engine::AnimationClock::Clock::time_point{} +
               std::chrono::duration_cast<engine::AnimationClock::Clock::duration>(std::chrono::duration<double>(g_now));
    };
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

    // Nothing changes: no call to the game, however many frames are drawn (roadmap row 4.3: "a still window makes zero
    // Starlark calls").
    {
        const auto* host = desktop.window().window_host();
        require(host != nullptr, "the window has its host");
        const auto frames = host->frame_calls(), events = host->event_calls();
        for (std::uint64_t tick = 0; tick < 100; ++tick) {
            g_now += 1.0 / 60.0;
            require(desktop.window()
                        .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "",
                                             2000 + tick, kW, kH, rgba, 1.0f, nullptr, true)
                        .ok(),
                    "render a still frame");
        }
        require(host->frame_calls() == frames && host->event_calls() == events,
                "a still window calls no Starlark over 100 ticks");
        g_now = 0.0;
    }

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

    const auto render_at = [&](std::uint64_t seq) {
        require(desktop.window()
                    .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", seq, kW, kH, rgba,
                                         1.0f, nullptr, true)
                    .ok(),
                "render a frame");
    };
    // A click, after a frame as the window draws one between any two of the person's clicks (fresh = false: none).
    const auto click_at = [&](float x, bool fresh = true) {
        if (fresh) render_at(1004);
        ci::Input down;
        down.kind = ci::InputKind::pointer_down;
        down.x = x;
        down.y = y;
        desktop.window().route_input(down);
        ci::Input up = down;
        up.kind = ci::InputKind::pointer_up;
        desktop.window().route_input(up);
    };
    // Where alpha's tab is: left of beta's, found by a click that selects it; then beta again.
    float alpha_x = 0.0f;
    for (float x = 4.0f; x < beta_x && alpha_x == 0.0f; x += 6.0f) {
        click_at(x);
        if (desktop.shell().tab_strip().active_tab_id() == alpha.tab_id) alpha_x = x;
    }
    require(alpha_x > 0.0f, "a click left of beta's tab selects alpha");
    click_at(beta_x);
    require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "and a click on beta's selects beta again");

    // A click on the selected tab opens its session menu (v1.0.80 src/view.cpp routeSessionMenu, anchored on the active
    // tab; app/window_prax/elements/drop_menu.cpp). engine_desktop_session_menu_test has the rest of it.
    render_at(1004);
    require(desktop.shell().set_tab_sessions(beta.tab_id, {beta.session_id, beta.session_id + 1000}).is_ok(),
            "beta's tab holds two sessions");
    click_at(beta_x);
    require(desktop.shell().active_tab_menu() == window::TabMenuKind::SessionMenu,
            "a click on the selected tab in the Prax strip opens its session menu");
    // With the menu open its tab is one shape with it, in its fill, and a click in the header is the menu's: it closes,
    // and no tab is selected.
    render_at(1005);
    require(count_near(rgba, kW, band, 99, 145, 188, 8) == 0 && count_near(rgba, kW, band, 0x2a, 0x2a, 0x2a, 2) > 500,
            "with the session menu open its tab is one shape with it");
    require(desktop.shell().tab_header_input_clear(), "and the window still has its input");
    click_at(alpha_x);
    require(desktop.shell().active_tab_menu() == window::TabMenuKind::None, "a click in the header closes the menu");
    require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "and selects no tab");

    // A popup of the tree's own (the renderer's menu flag) is read live: the header takes no input while it is open.
    desktop.shell().renderer().set_active_menu_open(true);
    require(!desktop.shell().tab_header_input_clear(), "an open popup takes the header's input, read live");
    desktop.shell().renderer().set_active_menu_open(false);
    require(desktop.shell().tab_header_input_clear(), "and gives it back when it closes");

    // The archive question's scrim covers the header: the frame's header is the hand-drawn one, and a click there is
    // the question's (it dismisses it), never a tab's.
    desktop.shell().set_session_archive_handlers(
        [&](std::uint64_t, std::uint64_t) -> std::optional<window::SessionArchiveTarget> {
            return window::SessionArchiveTarget{beta.session_id, "Fix CI", true};
        },
        [](std::uint64_t, std::uint64_t) { return false; });
    window::KeyEvent close{window::KeyCode::CharW};
    close.super_or_cmd = true;
    (void)desktop.shell().key_press(close, g_now);
    require(desktop.shell().archive_question_open(), "the archive question is open");
    render_at(1006);
    require(count_near(rgba, kW, band, 99, 145, 188, 8) == 0, "under the question's scrim the header is not Prax's");
    click_at(alpha_x);
    require(!desktop.shell().archive_question_open(), "a click in the header dismisses the question");
    require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "and selects no tab");

    // The window losing the focus during a press in the band cancels it: its release chooses nothing.
    render_at(1007);
    {
        ci::Input down;
        down.kind = ci::InputKind::pointer_down;
        down.x = alpha_x;
        down.y = y;
        desktop.window().route_input(down);
        ci::Input blur;
        blur.kind = ci::InputKind::focus;
        blur.focused = false;
        desktop.window().route_input(blur);
        ci::Input up = down;
        up.kind = ci::InputKind::pointer_up;
        desktop.window().route_input(up);
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id,
                "a press cancelled by the focus going chooses no tab on its release");
    }

    // Escape during a drag in the band cancels the drag: no tab moves.
    {
        const auto order_before = desktop.shell().tab_strip().tabs().front().tab_id;
        ci::Input down;
        down.kind = ci::InputKind::pointer_down;
        down.x = alpha_x + 2.0f;
        down.y = y;
        desktop.window().route_input(down);
        ci::Input move = down;
        move.kind = ci::InputKind::pointer_move;
        for (float x = alpha_x; x < beta_x + 40.0f; x += 6.0f) {
            move.x = x;
            desktop.window().route_input(move);
        }
        ci::Input escape;
        escape.kind = ci::InputKind::key_down;
        escape.key_sym = 0xFF1Bu;
        desktop.window().route_input(escape);
        ci::Input up = move;
        up.kind = ci::InputKind::pointer_up;
        desktop.window().route_input(up);
        require(desktop.shell().tab_strip().tabs().front().tab_id == order_before, "Escape during a drag moves no tab");
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "nor selects one");
    }

    // The band's clicks go through the lock as a click does: each is the window's activity (the idle time starts
    // again), and once the window has been idle past the lock's time a click is refused and selects nothing.
    {
        desktop.shell().set_authenticator(window::make_platform_authenticator(
            window::PlatformAuthKind::LinuxPamPolkit, [](std::uint64_t attempt, window::LockAuthenticator::Callback cb) {
                cb(attempt, window::LockAnswer::Cancelled, "cancelled");
            }));
        auto& lock = desktop.shell().client_lock();
        lock = window::ClientLock(60.0, true);
        g_now = 1000.0;
        require(lock.answer(lock.prompt(), window::LockAnswer::Granted, g_now), "unlocked at 1000 s");
        g_now = 1040.0;
        render_at(1008);
        click_at(alpha_x);
        require(desktop.shell().tab_strip().active_tab_id() == alpha.tab_id, "a click at 1040 s selects alpha");
        g_now = 1090.0;   // 90 s after the unlock, 50 s after the click
        render_at(1009);
        click_at(beta_x);
        require(lock.draws_content() && desktop.shell().tab_strip().active_tab_id() == beta.tab_id,
                "the click was the window's activity: at 1090 s it is still unlocked, and beta is selected");
        g_now = 1200.0;   // 110 s idle: past the lock's 60; no frame since, so the band is still drawn
        click_at(alpha_x, false);
        require(!lock.draws_content(), "idle past its time, the window locks on the next click");
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "and the refused click selects no tab");
        desktop.shell().client_lock() = window::ClientLock(600.0, false);
        g_now = 0.0;
    }

    // The strip's keys (v1.0.80 src/view.cpp, the strip): a click gives beta's tab the keyboard; Left steps back, and
    // Left on the first tab steps round to the last (window.star strip_key); another key takes the keyboard back.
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
        // One session again, so a click on the selected tab gives it the keyboard and opens no menu.
        require(desktop.shell().set_tab_sessions(beta.tab_id, {beta.session_id}).is_ok(), "beta's tab holds one session");
        frame_at(1010);
        ci::Input click;
        click.kind = ci::InputKind::pointer_down;
        click.x = beta_x;
        click.y = y;
        desktop.window().route_input(click);
        click.kind = ci::InputKind::pointer_up;
        desktop.window().route_input(click);
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "a click on the selected tab keeps it");
        // Left steps back through the window's order, one tab a press (with a frame between, as the window draws),
        // and Left on the first tab steps round to the last.
        std::vector<std::uint64_t> order;
        for (const auto& tab : desktop.shell().tab_strip().tabs()) order.push_back(tab.tab_id);
        const auto at = static_cast<std::size_t>(std::find(order.begin(), order.end(), beta.tab_id) - order.begin());
        require(at > 0 && at < order.size(), "beta's tab is after the first");
        for (std::size_t i = at; i-- > 0;) {
            frame_at(1011);
            key(i % 2 == 0 ? 0xFF51u : 0xF702u);   // Left, as X11 and AppKit name it
            require(desktop.shell().tab_strip().active_tab_id() == order[i],
                    ("Left steps to the tab before, at " + std::to_string(i)).c_str());
        }
        frame_at(1012);
        key(0xFF51u);
        require(desktop.shell().tab_strip().active_tab_id() == order.back(),
                "Left on the first tab steps round to the last, as the game says");
        // Back to beta for what follows.
        for (std::size_t i = order.size() - 1; i > at; --i) {
            frame_at(1012);
            key(0xFF51u);
        }
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "Left steps back to beta");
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
                .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1202, kW, kH, rgba,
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
                .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1203, kW, kH, rgba,
                                     1.0f, nullptr, true)
                .ok(),
            "render the locked window");
    require(!desktop.shell().client_lock().draws_content(), "the window stays locked through the frame");
    require(count_near(rgba, kW, band, 99, 145, 188, 8) == 0, "over the lock screen no tab names are painted");
    sweep();
    require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "a locked window's header takes no click");
}

// The owner's goal: the whole window is changed in Starlark or config, live. Each edit is drawn on the next frame of the
// same running window; one that breaks leaves the last good window, with a line that says so.
void test_live_edits(const char* repo_root) {
    namespace fs = std::filesystem;
    Scratch state("nexus-prax-live");
    Scratch game("nexus-prax-live-game");
    fs::copy(fs::path(repo_root) / "scripts", game.path / "scripts", fs::copy_options::recursive);
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    PerSessionMockHost host([](const std::string&, std::string_view) { return std::vector<std::string>{}; });
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = game.path.string();
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b844";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;
    config.frame_time_override = [](std::uint64_t) {
        return engine::AnimationClock::Clock::time_point{} +
               std::chrono::duration_cast<engine::AnimationClock::Clock::duration>(std::chrono::duration<double>(g_now));
    };
    config.window_painter = window_prax::make_prax_painter();
    g_now = 0.0;
    engine::UnifiedServerEngine server(config);
    require(server.open().ok(), "a fresh server");
    Desktop desktop(server, config);
    desktop.select(desktop.tab("alpha"));
    g_now = 20.0;   // the pill's flash is spent, and its pulse's sine is zero: at rest, (67, 99, 128)

    constexpr std::uint32_t kW = 640, kH = 360;
    std::vector<std::uint8_t> rgba;
    const auto draw = [&] {
        for (int round = 0; round < 4; ++round) {
            server.pump_sync();
            require(desktop.window()
                        .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1000, kW, kH,
                                             rgba, 1.0f, nullptr, true)
                        .ok(),
                    "render a frame");
        }
    };
    const auto file = game.path / "scripts" / "views" / "window_tabs.star";
    std::string source;
    {
        std::ifstream in(file, std::ios::binary);
        source.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    int step = 0;
    const auto save = [&](const std::string& text) {
        const auto was = fs::last_write_time(file);
        std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
        // Moved on, so that the edit is seen on a file system with coarse times.
        fs::last_write_time(file, was + std::chrono::seconds(2 * ++step));
        draw();
    };
    const auto edited = [&](const std::string& from, const std::string& to) {
        const auto at = source.find(from);
        require(at != std::string::npos, ("window_tabs.star has: " + from).c_str());
        source.replace(at, from.size(), to);
        save(source);
        require(desktop.window().starlark_last_error().empty(), desktop.window().starlark_last_error().c_str());
    };
    // How much of the header (its first 55 rows) is a colour.
    const auto header = [&](int r, int g, int b) { return count_near(rgba, kW, 55, r, g, b, 6); };
    // The first row of the divider's colour, down the window's right edge, where no tab is.
    const auto divider_row = [&]() -> std::uint32_t {
        for (std::uint32_t y = 0; y < kH; ++y) {
            const auto* p = rgba.data() + (static_cast<std::size_t>(y) * kW + kW - 4) * 4u;
            if (p[0] == 0x68 && p[1] == 0x68 && p[2] == 0x68) return y;
        }
        return kH;
    };

    draw();
    const std::size_t pill = header(67, 99, 128);
    require(pill > 500, "the selected pill at rest");
    require(divider_row() == 54, "the header is v1's 55 high");

    // A word: a longer title makes a wider pill.
    edited("        return name[:1].upper() + name[1:]\n",
           "        return name[:1].upper() + name[1:] + (\" the first\" if name == \"alpha\" else \"\")\n");
    require(header(67, 99, 128) > pill + pill / 2, "a word edited in Starlark is drawn on the next frame");

    // A layout: the header's row taller.
    edited("    row_height = tabs[\"height\"] + theme[\"strip_border_height\"]\n",
           "    row_height = tabs[\"height\"] + theme[\"strip_border_height\"] + 20\n");
    require(divider_row() == 74, "a layout edited in Starlark is drawn on the next frame");

    // A colour, in Starlark, and then the same one as a setting, which wins.
    edited("                \"color\": tabs[\"selected_fill\"],\n", "                \"color\": \"#ff0000\",\n");
    require(header(67, 99, 128) == 0 && header(128, 0, 0) > pill, "a colour edited in Starlark is drawn on the next frame");
    edited("                \"color\": \"#ff0000\",\n", "                \"color\": tabs[\"selected_fill\"],\n");
    const auto layer = [&](const std::string& settings) {
        std::string error;
        require(engine::ui_layer_store::save(server.store(), "{\"settings\":" + settings + "}", "[]", error), error.c_str());
        draw();
    };
    layer(R"({"tab_style":{"selected_fill":"#00ff00"}})");
    require(header(0, 128, 0) > pill, "a colour set in the settings layer is drawn on the next frame");
    layer(R"({"tab_style":{"tab_height":500,"height":52}})");
    require(header(0, 128, 0) > pill, "a setting that does not resolve leaves the last good ones, not the defaults");
    layer("{}");
    require(header(67, 99, 128) > pill, "and v1's come back with them gone");

    // A broken edit: the last good window, and a line under its header in the theme's danger colour.
    const auto good = rgba;
    save(source + "\ndef broken(:\n");
    require(!desktop.window().starlark_last_error().empty(), "the broken edit is refused");
    require(std::equal(good.begin(), good.begin() + 74 * kW * 4, rgba.begin()), "the header is the last good one");
    require(!std::equal(good.begin(), good.end(), rgba.begin()), "with a line that says so under it");
    save(source);
    require(std::equal(good.begin(), good.begin() + 74 * kW * 4, rgba.begin()) &&
                desktop.window().starlark_last_error().empty(),
            "mended, the line is gone");
    g_now = 0.0;
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_prax_header(argv[1]);
        test_live_edits(argv[1]);
        std::cout << "desktop Prax window passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
