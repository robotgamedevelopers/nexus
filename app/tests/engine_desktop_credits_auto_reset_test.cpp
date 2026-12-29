#include "desktop_test_harness.h"
#include "app/engine/window_state.h"
#include "app/sync/session_info.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::enqueue_completion;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_fixture;
using nexus::app::test::write_roster_fixtures;

constexpr std::uint64_t kResetOffsetSec = 300ULL;

constexpr char kTurn1Prompt[] = "Alpha, begin turn one before timed usage limit.";
constexpr char kTurn1Partial[] = "Turn one before ";

constexpr char kWakePartial[] = "Auto-reset wake ";
constexpr char kWakeTail[] = "resumed cleanly.";
constexpr char kWakeAnswer[] = "Auto-reset wake resumed cleanly.";

constexpr char kTurn2Prompt[] = "Human follow-up after automatic credits reset.";
constexpr char kTurn2Partial[] = "Follow-up after ";
constexpr char kTurn2Tail[] = "reset succeeded.";
constexpr char kTurn2Answer[] = "Follow-up after reset succeeded.";

void test_desktop_credits_auto_reset(const char* repo_root) {
    Scratch state("nexus-credits-auto-reset");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config/accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","email":"ada@example.com","label":"Work","provider":"claude","billing":"subscription"}]})");
    nexus::app::test::store_claude_fixture_tokens(state.path / "nexus-config");

    unsigned turn1_sends = 0;
    unsigned wake_sends = 0;
    unsigned turn2_sends = 0;
    std::vector<std::string> dispatch_order;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        // What a limit cut comes back as itself (app/drivers/limit_moves.cpp), here where v1 said to go on.
        const bool goes_on = line.find("Continue the unfinished request below") != std::string_view::npos;
        if (seat != "alpha") return {};
        if (!goes_on && line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            dispatch_order.emplace_back("turn1");
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"car-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (!goes_on && line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            dispatch_order.emplace_back("turn2");
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"car-t2"}}})",
                make_text_delta(kTurn2Partial),
            };
        }
        if (goes_on) {
            ++wake_sends;
            dispatch_order.emplace_back("wake");
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"car-wake"}}})",
                make_text_delta(kWakePartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    const std::uint64_t resets_at_sec = (clock.now_ms() / 1000ULL) + kResetOffsetSec;

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b807";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::vector<window::TranscriptEntry> settled_entries;
    std::size_t spawns_before_reopen = 0;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha primary session provisioned");

        // 1. Submit Turn 1 and inject UsageLimit with resetsAt = T0/1000 + 300.
        desktop.type_and_submit(alpha, kTurn1Prompt);
        require(turn1_sends == 1u && host.spawned_specs().size() == 1u,
                "turn 1 launched alpha once");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && is_visible_stream_prefix(st1->streaming_text(), kTurn1Partial),
                "turn 1 streamed partial text");

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","message":"5h usage limit reached","resetsAt":)") +
                std::to_string(resets_at_sec) + R"(}})");
        host.enqueue_stdout("alpha", R"({"type":"result","subtype":"error_during_execution","is_error":true})");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->credits.out() &&
                           drv->credits.reset_at() == resets_at_sec && drv->driver_down &&
                           st && st->credits_out && st->driver_down && st->has_terminal_error &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "UsageLimit surfaced credits_out, resetsAt, driver_down, and visible banner");
        // The window holds the credits as facts (v1 Credits: out, resetAt, account; row t-sp-window-data).
        require(desktop.pump_until([&] {
                    const auto c = sync::read_replicated_session_credits(*desktop.window_sync(), alpha_id);
                    const auto* drv = server.drivers().session(alpha_sid);
                    return c && c->out && c->reset_at == resets_at_sec && drv &&
                           c->account == drv->credits.out_account();
                }),
                "the window holds out of credits, when they come back and on which account");
        // And its bubble has them: the account by its email, and the time in this machine's clock.
        const auto page = [&] {
            return engine::window_state_json(engine::WindowStateInput{desktop.shell(), desktop.window_sync(), 1000, 780});
        };
        require(page().find("\"email\":\"ada@example.com\",\"label\":\"Work\",\"resets\":{\"weekday\"") != std::string::npos,
                ("the page's credits name the account's email and when they come back: " + page()).c_str());
        desktop.verify_render_clean();

        // Exercise the server poll at the last millisecond of the hold.
        clock.set(resets_at_sec * 1000ULL - 1);
        (void)server.tick_bus();
        desktop.pump();
        const auto* mid_drv = server.drivers().session(alpha_sid);
        const auto* mid_st = desktop.shell().session_status_for(alpha_id);
        require(wake_sends == 0u && turn1_sends == 1u &&
                    mid_drv && mid_drv->credits.out() && mid_drv->driver_down &&
                    mid_st && mid_st->credits_out && mid_st->driver_down,
                "credits stayed held before resetsAt with zero premature wake");
        desktop.verify_render_clean();

        clock.advance(1);
        // Its driver starts with the account's renewed login, which is looked at first.
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return wake_sends != 0u;
                }) && wake_sends == 1u, ("engine dispatched one wake at the reset deadline: " + [&] {
                    const auto* d = server.drivers().session(alpha_sid);
                    return "down " + std::to_string(d->driver_down) + " out " + std::to_string(d->credits.out()) + " queue " + std::to_string(d->queue.size()) +
                           " turn " + std::to_string(d->open_turn) + " held " + std::to_string(d->sign_in_held) + " pending " + std::to_string(d->wake_pending) +
                           " alive " + std::to_string(d->driver_alive) + " err " + d->last_error_message + " spawns " + std::to_string(host.spawned_specs().size()) +
                           " reset " + std::to_string(d->credits.reset_at()) + " woke " + std::to_string(d->credits.last_woke_reset_at()) + " until " + std::to_string(d->credits.wait_until()) + " now " + std::to_string(clock.now_ms()) +
                           " direct " + [&] { bool w = false; const auto s = server.drivers().check_session_credit_reset(alpha_sid, clock.now_ms(), w); return std::to_string(w) + s.message(); }();
                }()).c_str());
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* v = desktop.transcript(alpha_id);
                    return wake_sends == 1u && v &&
                           is_visible_stream_prefix(v->streaming_text(), kWakePartial);
                }),
                "automatic credits-reset wake streamed cleanly");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kWakeTail, kWakeAnswer);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    const auto* v = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && !drv->credits.out() && !drv->driver_down &&
                           st && !st->credits_out && !st->driver_down && !st->has_terminal_error &&
                           v && v->streaming_text().empty() && !v->committed_entries().empty() &&
                           v->committed_entries().back().kind == window::TranscriptEntryKind::Ai &&
                           v->committed_entries().back().closed &&
                           v->committed_entries().back().text == kWakeAnswer;
                }),
                "automatic wake settled cleanly and cleared credits_out + driver_down + terminal error");
        require(desktop.pump_until([&] {
                    const auto c = sync::read_replicated_session_credits(*desktop.window_sync(), alpha_id);
                    return c && !c->out && c->reset_at == 0 && c->account.empty();
                }),
                "the window holds credits back, with no reset time or account left over");
        const auto cleared_banner = desktop.shell().session_status_banner_for(alpha_id);
        require(!cleared_banner.has_value() || !cleared_banner->active,
                "active error banner cleared after automatic credits reset");

        // Subsequent reset-wake scans must NOT re-fire once cleared.
        clock.advance(60'000ULL);
        (void)server.tick_bus();
        require(wake_sends == 1u,
                "subsequent reset scans did not re-fire wake");

        // 4. Submit human follow-up Turn 2 -> streams & settles cleanly.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return turn2_sends == 1u && v &&
                           is_visible_stream_prefix(v->streaming_text(), kTurn2Partial);
                }),
                "human follow-up turn 2 streamed cleanly after auto-reset");
        enqueue_completion(host, "alpha", kTurn2Tail, kTurn2Answer);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return v && v->streaming_text().empty() && !v->committed_entries().empty() &&
                           v->committed_entries().back().kind == window::TranscriptEntryKind::Ai &&
                           v->committed_entries().back().closed &&
                           v->committed_entries().back().text == kTurn2Answer;
                }),
                "human follow-up turn 2 settled cleanly");
        require(dispatch_order.size() == 3u &&
                    dispatch_order[0] == "turn1" &&
                    dispatch_order[1] == "wake" &&
                    dispatch_order[2] == "turn2",
                "exact dispatch order preserved: turn1 -> auto-wake -> turn2");
        desktop.verify_render_clean();

        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr, "alpha transcript present after follow-up turn");
        settled_entries = view->committed_entries();
        spawns_before_reopen = host.spawned_specs().size();
    }

    // 5. Full server + desktop reopen -> settled transcript preserved verbatim, zero replay or duplicate wake.
    clock.advance(120'000ULL);
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        (void)server.tick_bus();
        desktop.pump();
        desktop.verify_render_clean();

        require(desktop.tab("alpha").session_id == alpha_id,
                "reopened roster retained alpha session identity");
        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr && view->streaming_text().empty() &&
                    view->committed_entries().size() == settled_entries.size(),
                "reopened transcript preserved exact entry count");
        for (std::size_t i = 0; i < settled_entries.size(); ++i) {
            require(view->committed_entries()[i].kind == settled_entries[i].kind &&
                        view->committed_entries()[i].closed == settled_entries[i].closed &&
                        view->committed_entries()[i].text == settled_entries[i].text,
                    "reopened transcript entry matched verbatim");
        }
        require(turn1_sends == 1u && wake_sends == 1u && turn2_sends == 1u &&
                    host.spawned_specs().size() == spawns_before_reopen,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_credits_auto_reset_test <repo-root>");
        }
        test_desktop_credits_auto_reset(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_credits_auto_reset_test: PASS\n";
    return 0;
}
