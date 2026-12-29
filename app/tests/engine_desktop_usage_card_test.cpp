// A usage card that its lookup writes again (show_usage, update_usage), in the window child: the real server, link and Prax
// window. The card changes where it stands: in sight, far back in a long conversation, in a window opened before and one
// opened after, in one that holds only the newest entries and asks for the older ones later, and after a restart. A frame
// drawn after the change is the frame a window opened after it draws. The frame clock is held; no sleep, no socket.
#include "desktop_test_harness.h"

#include "app/engine/window_facts_reader.h"
#include "app/window_prax/prax_painter.h"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr std::uint32_t kW = 1000, kH = 780;
constexpr int kLong = 400;

struct Fixture {
    Scratch state{"nexus-usage-card"};
    PerSessionMockHost host{[](const std::string&, std::string_view) { return std::vector<std::string>{}; }};
    bus::ManualClock clock;
    engine::EngineConfig config;
    std::unique_ptr<engine::UnifiedServerEngine> server;
    std::string sid;

    explicit Fixture(const char* repo_root) {
        write_roster_fixtures(state.path,
            R"({"version":2,"ais":[{"name":"beta","accounts":["fixture"]},{"name":"alpha","accounts":["fixture"],"admin":true}]})");
        config.state_dir = state.path.string();
        config.game_dir = repo_root;
        config.day1_bridge_nova_clis = false;
        config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b84a";
        config.clock_override = &clock;
        config.driver_process_host_override = &host;
        config.local_roster_window = true;
        config.frame_time_override = [](std::uint64_t) {
            return engine::AnimationClock::Clock::time_point{} + std::chrono::seconds(20);
        };
        config.window_painter = window_prax::make_prax_painter();
        start();
    }
    // A window that was never open: it starts on the first tab, beta's.
    engine::EngineConfig window() {
        auto own = config;
        own.roster_selection_path = (state.path / ("selection-" + std::to_string(++windows))).string();
        return own;
    }
    int windows = 0;
    void start() {
        server.reset();
        server = std::make_unique<engine::UnifiedServerEngine>(config);
        const auto opened = server->open();
        require(opened.ok(), ("the server opens: " + opened.what).c_str());
    }
    drivers::DriverSessionManager& drivers() { return server->drivers(); }
    void used(int percent) {
        const std::string left = std::to_string(1.0 - percent / 100.0);
        require(drivers().apply_antigravity_quota_json(
                    sid, R"({"models":[{"modelId":"","remainingFraction":)" + left + R"(,"windowDurationMins":10080}]})",
                    clock.now_ms()).is_ok(), "a reading");
    }
    std::uint64_t show() {
        std::uint64_t card = 0;
        require(drivers().show_usage(sid, card).is_ok() && card != 0, "a card is drawn at once");
        return card;
    }
    void write_again(std::uint64_t card) {
        require(drivers().update_usage(sid, card, drivers().session(sid)->shown_account()).is_ok(), "it is written again");
    }
    void say(int from, int to) {
        for (int i = from; i < to; ++i) {
            require(drivers().append_answer(sid, "Line " + std::to_string(i) + " of a long conversation.").is_ok(), "a line");
        }
    }
};

struct Window {
    Fixture& on;
    Desktop desktop;
    window::TabState alpha;
    engine::WindowFactsReader facts;
    std::vector<std::uint8_t> rgba;

    explicit Window(Fixture& f, const char* first = "alpha")
        : on(f), desktop(*f.server, f.window()), alpha(desktop.tab("alpha")) {
        desktop.select(desktop.tab(first));     // the one shown asks for its older entries
        on.sid = std::to_string(alpha.session_id);
    }
    void draw() {
        for (int round = 0; round < 6; ++round) {
            on.server->pump_sync();
            require(desktop.window().render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard", "", 1000,
                                                         kW, kH, rgba, 1.0f, nullptr, true).ok(), "render a frame");
        }
    }
    // The conversation as what draws it reads it: how many of its entries say `text`, and how many there are.
    std::pair<int, std::size_t> says(const std::string& text) {
        facts.set_source(desktop.window_sync(), desktop.shell());
        const auto held = facts.transcript(alpha.session_id);
        if (!held || held->entries == nullptr) return {0, 0};
        int n = 0;
        for (const auto& e : *held->entries) n += e.text == text ? 1 : 0;
        return {n, held->entries->size()};
    }
    void shows(int now, int before, const char* when) {
        const auto card = [](int percent) { return "**Usage**\nWeekly " + std::to_string(percent) + "% used"; };
        const auto good = [&] { return says(card(now)).first == 1 && says(card(before)).first == 0; };
        if (desktop.pump_until(good)) return;
        throw std::runtime_error(std::string(when) + ": " + std::to_string(says(card(now)).first) + " cards with the new figures, " +
                                 std::to_string(says(card(before)).first) + " with the old, of " +
                                 std::to_string(says("").second) + " entries");
    }
};

// In sight: the drawn card changes, and the frame is the one a window opened now draws, the figures as long as before or not.
void in_sight(const char* root) {
    Fixture f(root);
    std::vector<std::uint8_t> before, after;
    for (const auto& [old_percent, new_percent] : {std::pair{40, 75}, std::pair{75, 100}}) {
        {
            Window w(f);
            f.used(old_percent);
            const auto card = f.show();
            f.say(0, 2);
            w.shows(old_percent, new_percent, "a card in sight, at once");
            w.draw();
            before = w.rgba;
            f.used(new_percent);
            f.write_again(card);
            w.shows(new_percent, old_percent, "a card in sight");
            w.draw();
            after = w.rgba;
            require(after != before, "the drawn card changes");
        }
        Window opened(f);
        opened.draw();
        require(opened.rgba == after, "a window opened after draws the same");
        require(f.drivers().clear_session_context(f.sid).is_ok(), "the conversation is cleared");
    }
}

// Far back in a long conversation: in a window that held it all along, one opened after the card and before its new figures,
// one opened after them, and after a restart.
void far_back(const char* root) {
    Fixture f(root);
    std::uint64_t card = 0;
    {
        Window w(f);
        f.used(40);
        f.say(0, 20);
        card = f.show();
        w.shows(40, 75, "the card, at once");
        for (int i = 20; i < kLong; i += 20) {      // it all comes to the window as it is said
            f.say(i, i + 20);
            w.desktop.pump(1);
        }
        require(w.desktop.pump_until([&] { return w.says("").second >= static_cast<std::size_t>(kLong); }), "the window has them all");
        const auto many = w.says("").second;
        f.used(75);
        f.write_again(card);
        w.shows(75, 40, "far back, in the window that was there");
        require(w.says("").second == many, "no entry more");
        w.draw();
    }
    {
        Window later(f);
        later.shows(75, 40, "far back, in a window opened later");
    }
    {
        Window tail(f, "beta");
        f.used(81);
        f.write_again(card);
        tail.desktop.pump();
        require(tail.desktop.window().window_sync()->history_first(tail.alpha.session_id) > 100, "it holds the newest alone");
        tail.desktop.select(tail.alpha);
        tail.shows(81, 75, "changed while the window held the newest entries alone");
        require(tail.says("Line 0 of a long conversation.").first == 1 &&
                    tail.says("Line " + std::to_string(kLong - 1) + " of a long conversation.").first == 1,
                "with every entry around it");
    }
    f.start();
    Window restarted(f);
    restarted.shows(81, 75, "after a restart");
    f.used(90);
    f.write_again(card);        // the lookup went with the server that ran it
    restarted.desktop.pump();
    restarted.shows(81, 90, "and its last figures stay");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        in_sight(argv[1]);
        far_back(argv[1]);
        std::cout << "a usage card is written again where it stands\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
