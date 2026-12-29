// The window child draws the whole window with Prax (roadmap row 4.3): a desktop window engine given the Prax painter, over
// the real ServerSync and WindowSync, draws the tree of the game's entry (scripts/views/window.star), the AI tabs' strip
// with Prax's kit and the hand-drawn page under it, at scale 1 and 2; a still window calls no Starlark over 100 ticks; a
// word, a colour and a layout edited in Starlark, and a setting, are drawn on the next frame, and a broken edit or
// setting leaves the last good window; a click on a tab there selects it, and on the selected tab opens its
// session menu, drawn by Prax with it; a drag that began below the header and ends in it stays the hand-drawn window's; a
// hand-drawn popup keeps the header Prax's but takes its input (read live); focus lost and Escape cancel a press or drag;
// clicks go through the lock (activity, idle refusal); a drag moves a tab within its group; Left and Right step from a
// dashboard's clicked tab, and are the prompt's on an AI's; and
// nothing is painted or taken under a dialog's scrim or the lock screen.
//
// The frame clock is held at one instant (frame_time_override), so the selected pill is drawn at the moment of its
// choosing: selected_fill #86c5ff at 0.5 * (1 + 2.5 * 0.19) over black, (99, 145, 188). The hand-drawn strip has no
// flash and draws it at 0.5, (67, 99, 128).
#include "desktop_test_harness.h"

#include "app/engine/ui_layer_store.h"
#include "app/engine/window_facts_reader.h"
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
// What the system says of moving pictures, and how often it was asked.
engine::WindowComfort g_comfort;
int g_asked = 0;

void test_prax_header(const char* repo_root) {
    Scratch state("nexus-prax-window");
    write_roster_fixtures(state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},)"
        R"({"name":"beta","accounts":["fixture"]},{"name":"gamma","accounts":["fixture"]}]})");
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
    desktop.open_board();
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

    // A camera housing over the window's top: the strip and its pill stand clear of it, and come back when it goes.
    {
        const auto draw = [&](std::uint64_t frame) {
            require(desktop.window()
                        .render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", frame, kW, kH,
                                             rgba, 1.0f, nullptr, true)
                        .ok(),
                    "render a frame under a camera housing");
        };
        draw(2199);
        const std::vector<std::uint8_t> clear = rgba;
        desktop.window().set_window_notch(220.0f, 0.0f, 420.0f, 32.0f);
        draw(2200);
        require(count_near(rgba, kW, 32, 99, 145, 188, 8) == 0,
                "the window is too narrow for tabs beside the housing: nothing is drawn as high as it is");
        require(count_near(rgba, kW, band + 32, 99, 145, 188, 8) > 50, "the header stands under it");
        desktop.window().set_window_notch(0.0f, 0.0f, 0.0f, 0.0f);
        draw(2201);
        require(rgba == clear, "with none the header is where it was");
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

    const auto order_now = [&] {
        std::vector<std::uint64_t> order;
        for (const auto& tab : desktop.shell().tab_strip().tabs()) order.push_back(tab.tab_id);
        return order;
    };
    // Escape during a drag in the band cancels the drag: no tab moves.
    {
        const auto order_before = order_now();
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
        require(desktop.shell().tab_strip().tabs().size() == order_before.size() && order_now() == order_before,
                "Escape during a drag moves no tab");
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "nor selects one");
    }

    // A drag moves a tab within its group, in the window's order; one that would take it out of its group (alpha, an
    // AI, ahead of the dashboard) moves nothing and selects nothing.
    {
        const auto drag = [&](float from, float to) {
            render_at(1007);
            ci::Input e;
            e.kind = ci::InputKind::pointer_down;
            e.x = from;
            e.y = y;
            desktop.window().route_input(e);
            e.kind = ci::InputKind::pointer_move;
            const float step = to > from ? 4.0f : -4.0f;
            for (float x = from; step > 0.0f ? x < to : x > to; x += step) {
                e.x = x;
                desktop.window().route_input(e);
            }
            e.x = to;
            desktop.window().route_input(e);
            e.kind = ci::InputKind::pointer_up;
            desktop.window().route_input(e);
        };
        const auto before = order_now();
        const auto index_of = [](const std::vector<std::uint64_t>& order, std::uint64_t id) {
            return std::find(order.begin(), order.end(), id) - order.begin();
        };
        require(index_of(before, alpha.tab_id) == 1 && index_of(before, beta.tab_id) == 2, "Dashboard, alpha, beta");
        drag(alpha_x, 1.0f);
        require(order_now() == before, "alpha is not moved ahead of the dashboard");
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "and the refused drag selects nothing");
        drag(beta_x + 6.0f, alpha_x - 2.0f);
        auto swapped = before;
        std::swap(swapped[1], swapped[2]);
        require(order_now() == swapped, "beta dragged onto alpha's place goes ahead of it");
        require(desktop.shell().tab_strip().move_tab(beta.tab_id, 2).is_ok() && order_now() == before, "and back");
        require(desktop.shell().select_tab(beta.tab_id, g_now).is_ok(), "beta is selected");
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
        // A pointer passing over the header is no act of the person's: the idle time runs on through it.
        lock = window::ClientLock(60.0, true);
        g_now = 2000.0;
        require(lock.answer(lock.prompt(), window::LockAnswer::Granted, g_now), "unlocked at 2000 s");
        render_at(1009);
        g_now = 2040.0;
        ci::Input hover;
        hover.kind = ci::InputKind::pointer_move;
        hover.x = alpha_x;
        hover.y = y;
        desktop.window().route_input(hover);
        require(lock.draws_content(), "a hover at 2040 s: still unlocked");
        g_now = 2070.0;
        click_at(alpha_x, false);
        require(!lock.draws_content() && desktop.shell().tab_strip().active_tab_id() == beta.tab_id,
                "at 2070 s, 70 s after the unlock, the window locks: the hover kept nothing awake");
        // No input at all: the frame drawn at the lock's time is the lock's, with nothing of the header in it.
        lock = window::ClientLock(60.0, true);
        g_now = 3000.0;
        require(lock.answer(lock.prompt(), window::LockAnswer::Granted, g_now), "unlocked at 3000 s");
        g_now = 3059.0;
        render_at(1010);
        require(lock.draws_content(), "at 3059 s it is unlocked still");
        // The selected tab's blue, at whatever light its pulse has: nothing else up there has a hue.
        const auto pill = [&] {
            std::size_t n = 0;
            for (std::size_t i = 0; i + 3 < rgba.size() && i / 4 / kW < band; i += 4) n += rgba[i + 2] > rgba[i] + 30 ? 1 : 0;
            return n;
        };
        require(pill() > 1000, "and shows its selected tab");
        g_now = 3060.0;
        render_at(1011);
        require(!lock.draws_content() && lock.reason() == window::LockReason::Idle, "idle for its 60 s, it locks on the frame");
        require(pill() == 0, "and that frame shows no tab");
        desktop.shell().client_lock() = window::ClientLock(600.0, false);
        g_now = 0.0;
    }

    // The strip's keys (v1.0.80 src/view.cpp, the strip, and tests/window/test_input.cpp plainArrowsOnTheFocusedTabWrap):
    // a click on the dashboard's tab gives it the keyboard; Right steps to the first AI, and Left, on the first tab,
    // round to the last (window.star strip_key). On an AI's tab the arrows are its prompt's, whatever was clicked.
    {
        const auto active = [&] { return desktop.shell().tab_strip().active_tab_id(); };
        const auto key = [&](std::uint32_t sym) {
            render_at(1010);
            ci::Input down;
            down.kind = ci::InputKind::key_down;
            down.key_sym = sym;
            desktop.window().route_input(down);
            ci::Input up = down;
            up.kind = ci::InputKind::key_up;
            desktop.window().route_input(up);
        };
        // One session again, so a click on the selected tab opens no menu.
        require(desktop.shell().set_tab_sessions(beta.tab_id, {beta.session_id}).is_ok(), "beta's tab holds one session");
        const auto order = order_now();
        const auto dashboard = order.front();
        float dashboard_x = 0.0f;
        for (float x = 4.0f; x < alpha_x && dashboard_x == 0.0f; x += 6.0f) {
            click_at(x);
            if (active() == dashboard) dashboard_x = x;
        }
        require(dashboard_x > 0.0f, "a click left of alpha's tab selects the dashboard");

        key(0xFF53u);   // Right, as X11 names it
        require(active() == alpha.tab_id, "Right on the dashboard's focused tab selects the first AI");
        key(0xFF53u);
        require(active() == alpha.tab_id, "on alpha's tab the arrows are its prompt's");
        click_at(beta_x);
        click_at(beta_x);
        key(0xFF51u);
        require(active() == beta.tab_id, "even just after a click on that tab");

        click_at(dashboard_x);
        key(0xF702u);   // Left, as AppKit names it
        require(active() == order.back(), "Left on the first tab steps round to the last, as the game says");
        click_at(dashboard_x);
        key('q');
        require(active() == dashboard, "another key moves no tab");
        key(0xFF53u);
        require(active() == alpha.tab_id, "and leaves the dashboard's tab the keyboard");
        click_at(beta_x);
        require(active() == beta.tab_id, "beta again for what follows");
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
    config.window_comfort = [] {
        ++g_asked;
        return g_comfort;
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
        require(engine::ui_layer_store::save(server.store(), "{\"version\":1,\"settings\":" + settings + "}", "[]", error), error.c_str());
        draw();
    };
    layer(R"({"tab_style":{"selected_fill":"#00ff00"}})");
    require(header(0, 128, 0) > pill, "a colour set in the settings layer is drawn on the next frame");
    layer(R"({"tab_style":{"tab_height":500,"height":52}})");
    require(header(0, 128, 0) > pill, "a setting that does not resolve leaves the last good ones, not the defaults");
    layer(R"({"ui_style":{"body_size":5000}})");
    require(header(0, 128, 0) > pill, "nor does one the engine refuses: a text size out of its range");
    layer("{}");
    require(header(67, 99, 128) > pill, "and v1's come back with them gone");

    // What an element reads itself: the window's own replica, and nothing of it once the window is locked.
    {
        std::vector<sync::SyncedTranscriptEntry> said(1);
        said[0].entry_seq = 1;
        said[0].turn_id = 1;
        said[0].text = "hello";
        const auto put = [&] {
            const auto bytes = sync::encode_synced_transcript(4242, 1, said);
            const auto status = server.store().transact([&](store::Transaction& tx) {
                return tx.put(sync::kKindSessionTranscript, "4242", bytes);
            });
            require(status.is_ok(), "a transcript is stored");
            draw();
        };
        put();
        engine::WindowFactsReader facts;
        facts.set_source(desktop.window_sync(), desktop.shell());
        const auto held = facts.transcript(4242);
        require(held && held->entries->size() == 1 && held->entries->front().text == "hello" && held->open_turn_id == 1,
                "an element reads a session's transcript");
        said[0].text = "hello again";
        put();
        const auto grown = facts.transcript(4242);
        require(grown && grown->revision != held->revision && grown->entries->front().text == "hello again",
                "and what it grew to, at a new revision");
        // A long one comes to a new window with its newest entries first, and the older ones after them, with no word more
        // said in it.
        {
            sync::SessionProjectionInput in;
            in.session_id = 4243;
            in.driver_alive = true;
            for (int i = 0; i < 40; ++i) {
                sync::SyncedTranscriptEntry entry;
                entry.turn_id = 1;
                entry.sealed = true;
                entry.text = "line " + std::to_string(i);
                in.transcript_entries.push_back(std::move(entry));
            }
            sync::TranscriptLog log;
            require(sync::publish_session_projection(server.store(), in, nullptr, &log).is_ok(), "a long transcript is stored");
            sync::MemoryChannelPair pair;
            sync::ServerSync serving(server.store(), pair.server_side());
            require(serving.start().is_ok(), "a server's end");
            sync::WindowOptions options;
            options.history_on_request = true;
            sync::WindowSync arriving(pair.window_side(), options);
            const auto pump = [&](int rounds) {
                while (rounds-- > 0) require(arriving.tick().is_ok() && serving.tick().is_ok() && arriving.tick().is_ok(), "the link");
            };
            pump(4);
            engine::WindowFactsReader reader;
            reader.set_source(&arriving, desktop.shell());
            const auto newest = reader.transcript(4243);
            require(newest && newest->entries->size() == sync::kHistoryTailEntries && newest->entries->back().text == "line 39",
                    "its newest entries are there first");
            const auto revision = newest->revision;
            arriving.want_history(4243);
            pump(12);
            const auto whole = reader.transcript(4243);
            require(whole && whole->entries->size() == 40 && whole->entries->front().text == "line 0" &&
                        whole->revision != revision,
                    "and the older ones are read once they came");
            // However many pages it comes in, and whatever is said meanwhile, each entry is decoded once.
            for (int i = 40; i < 3000; ++i) {
                sync::SyncedTranscriptEntry entry;
                entry.turn_id = 1;
                entry.sealed = true;
                entry.text = "line " + std::to_string(i) + std::string(400, 'x');
                if (i % 100 == 0) entry.kind = sync::SyncedTranscriptKind::Person;
                in.transcript_entries.push_back(std::move(entry));
            }
            in.session_id = 4244;
            require(sync::publish_session_projection(server.store(), in, nullptr, &log).is_ok(), "a longer one is stored");
            // To a window that comes after it was said: the one above heard each as it was.
            sync::MemoryChannelPair later;
            sync::ServerSync serving_later(server.store(), later.server_side());
            require(serving_later.start().is_ok(), "a server's end for it");
            sync::WindowSync latest(later.window_side(), options);
            const auto pump_later = [&](int rounds) {
                while (rounds-- > 0) require(latest.tick().is_ok() && serving_later.tick().is_ok() && latest.tick().is_ok(), "its link");
            };
            pump_later(4);
            reader.set_source(&latest, desktop.shell());
            require(reader.transcript(4244).has_value(), "its newest are there");
            latest.want_history(4244);
            // The shell's own copy, in a window of its own, looks as often.
            window::WindowShell shell{window::ChromeConfig{}, window::PlatformAuthKind::LinuxPamPolkit, 600.0, false};
            window::TabState its;
            its.tab_id = 2;
            its.session_id = 4244;
            its.title = "alpha";
            require(shell.open_tab(its).is_ok(), "its tab");
            const auto hear = [&] { shell.sync_from_engine(latest, sync::LinkPhase::Connected, 0, 0.0, {}); };
            hear();
            // The person reads above the end: the pages that come are the conversation, nothing new in it.
            shell.transcript_for_session(4244).set_scroll_y(0.0f);
            require(!shell.transcript_for_session(4244).has_unread_tail(), "nothing is new");
            bool up_reaches_older = false, commanded = false;
            const auto before = reader.entries_decoded(4244);
            std::size_t at_first = reader.transcript(4244)->entries->size(), pages = 0;
            for (int i = 0; i < 400 && reader.transcript(4244)->entries->size() < 3000; ++i) {
                pump_later(1);
                hear();
                // Up in the prompt reaches what has come, before all of it has.
                if (latest.history_first(4244) > 1 && latest.history_first(4244) < 2000)
                    up_reaches_older = up_reaches_older || shell.prompt_history(4244).size() > 9;
                // A command given meanwhile is newer than whatever comes in front.
                if (up_reaches_older && !commanded) {
                    shell.remember_slash_submission(4244, shell.prompt_history_position(4244), "/now");
                    commanded = true;
                }
                if (const auto now = reader.transcript(4244)->entries->size(); now != at_first) {
                    at_first = now;
                    ++pages;
                }
            }
            require(reader.transcript(4244)->entries->size() == 3000 && pages > 5, "it came in pages");
            require(reader.entries_decoded(4244) - before < 3000, "and each entry was decoded once");
            hear();
            const auto& own = shell.transcript_for_session(4244).committed_entries();
            require(own.size() == 3000 && own.front().text == "line 0" && own[1500].text.rfind("line 1500", 0) == 0, "the shell has it all, in order");
            require(shell.prompt_history(4244).size() == 30 && up_reaches_older, "and the person's own prompts, as they came");
            require(shell.prompt_history(4244).front() == "/now", "the command after all of them");
            require(!shell.transcript_for_session(4244).has_unread_tail(), "and nothing is marked new for it");
            // Each page once, and all of it once more when the last is there.
            require(shell.entries_decoded(4244) >= 3000 && shell.entries_decoded(4244) <= 6000, "with no whole read at each page");
            in.transcript_entries.push_back(in.transcript_entries.back());
            in.transcript_entries.back().text = "one more";
            require(sync::publish_session_projection(server.store(), in, nullptr, &log).is_ok(), "one more is said");
            const auto said_before = reader.entries_decoded(4244);
            pump_later(4);
            const auto after = reader.transcript(4244);
            require(after && after->entries->size() == 3001 && after->entries->back().text == "one more" &&
                        after->entries->front().text.rfind("line 0", 0) == 0, "it is there");
            require(reader.entries_decoded(4244) - said_before == 1, "and it alone was decoded");
            require(reader.entries_compared(4244) == 0, "and none of the others looked at");
            const auto shell_before = shell.entries_decoded(4244);
            hear();
            require(own.size() == 3001 && own.back().text == "one more" && shell.entries_decoded(4244) - shell_before == 1, "nor by the shell");
            // One changed in the middle is seen, and what stands around it stands.
            in.transcript_entries[1200].text = "said otherwise";
            require(sync::publish_session_projection(server.store(), in, nullptr, &log).is_ok(), "one is changed");
            pump_later(4);
            hear();
            require((*reader.transcript(4244)->entries)[1200].text == "said otherwise" && own[1200].text == "said otherwise" &&
                        own.size() == 3001 && own[1199].text.rfind("line 1199", 0) == 0, "both have it as it is now");
            // Another prompt after the command, and then the newest page alone again with the older ones after it, as when the
            // link was lost: the command stands where it was given.
            in.transcript_entries.push_back(in.transcript_entries.back());
            in.transcript_entries.back().kind = sync::SyncedTranscriptKind::Person;
            in.transcript_entries.back().text = "after the command";
            require(sync::publish_session_projection(server.store(), in, nullptr, &log).is_ok(), "a prompt is said");
            pump_later(4);
            hear();
            const auto in_order = [&] {
                const auto all = shell.prompt_history(4244);
                return all.size() == 31 && all[0] == "after the command" && all[1] == "/now";
            };
            require(in_order(), "the command before the prompt after it");
            require(latest.send_hello(/*force_resync=*/true).is_ok(), "all of it again");
            pump_later(4);
            hear();
            latest.want_history(4244);
            for (int i = 0; i < 400 && latest.history_first(4244) != 1; ++i) {
                pump_later(1);
                hear();
            }
            pump_later(2);
            hear();
            require(latest.history_first(4244) == 1 && own.size() == 3002, "it is all there again");
            require(in_order(), "and the command is where it was");
            // One is changed while another that has just come cannot be read: once that one can, the change is seen too.
            in.transcript_entries[1300].text = "said otherwise too";
            in.transcript_entries.push_back(in.transcript_entries.back());
            require(sync::publish_session_projection(server.store(), in, nullptr, &log).is_ok(), "one changed and one more");
            const auto entry_key = sync::transcript_entry_key(4244, 3003);
            const auto good_entry = server.store().get(sync::kKindSessionTranscriptEntry, entry_key);
            require(good_entry.has_value(), "the new one");
            const auto put_entry = [&](const store::Bytes& bytes) {
                require(server.store().transact([&](store::Transaction& tx) {
                    return tx.put(std::string(sync::kKindSessionTranscriptEntry), entry_key, bytes);
                }).is_ok(), "the new one is written");
                pump_later(4);
                hear();
            };
            put_entry(store::Bytes{0});
            require(own.size() == 3002 && own[1300].text.rfind("line 1300", 0) == 0, "what cannot be read changes nothing");
            put_entry(good_entry->value);
            require(own.size() == 3003 && own[1300].text == "said otherwise too", "and then both are there");
        }
        require(facts.version(engine::ui_layer_store::kLayerKind, engine::ui_layer_store::kLayerKey) != 0,
                "and a record's version");
        desktop.shell().client_lock() = window::ClientLock(60.0, true);
        facts.set_source(desktop.window_sync(), desktop.shell());
        bool read = false;
        require(!facts.transcript(4242) && facts.version(sync::kKindSessionTranscript, "4242") == 0 &&
                    !facts.record(sync::kKindSessionTranscript, "4242", [&](const std::uint8_t*, std::size_t) { read = true; }) &&
                    !read,
                "locked, it reads nothing");
        desktop.shell().client_lock() = window::ClientLock(600.0, false);
        draw();
    }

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

    // Reduce Motion, from the system to the pixels: the selected tab breathes, stands, and breathes again. The system is
    // asked once a second, not at each frame.
    const auto header_at = [&](double now) {
        g_now = now;
        draw();
        return std::vector<std::uint8_t>(rgba.begin(), rgba.begin() + 55 * kW * 4);
    };
    const auto asked = g_asked;
    require(header_at(100.25) != header_at(100.75), "the selected tab breathes");
    require(g_asked == asked + 1, "and one second asks the system once");
    g_comfort.reduced_motion = true;
    const auto still = header_at(102.0);
    require(still == header_at(102.5) && still == header_at(103.7), "under Reduce Motion the header stands still");
    require(!desktop.window().window_host()->wants_frame(g_now), "and asks for no frame");
    g_comfort.reduced_motion = false;
    require(header_at(105.25) != header_at(105.75), "it is heard while the window runs");

    // On battery, with ten seconds set: the tab breathes until ten seconds after the last key, and again at the next.
    layer(R"({"transcript_style":{"battery_animation_idle_seconds":10}})");     // the tab's, the prompt's and the cards'
    g_comfort.saving_power = true;
    const auto key_at = [&](double now) {
        g_now = now;
        nexus::core::interface::Input key;
        key.kind = nexus::core::interface::InputKind::key_down;
        key.key_sym = 0xFFE1u;      // Shift alone: it does nothing else
        desktop.window().route_input(key);
    };
    key_at(110.0);
    require(header_at(112.25) != header_at(112.75), "it breathes for a while after a key");
    const auto rested = header_at(121.25);
    require(rested == header_at(121.75) && !desktop.window().window_host()->wants_frame(g_now), "and then stands still");
    key_at(130.0);
    require(header_at(131.25) != header_at(131.75), "until the next key");
    g_comfort.saving_power = false;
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
