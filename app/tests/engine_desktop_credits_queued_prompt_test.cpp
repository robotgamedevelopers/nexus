#include "desktop_test_harness.h"

#include <cstdint>
#include <iostream>
#include <memory>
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

constexpr char kAccountName[] = "acct-alpha";

constexpr char kTurn1Prompt[] = "Alpha, begin turn one before usage limit.";
constexpr char kTurn1Partial[] = "Turn one before ";

constexpr char kWakePartial[] = "Credits restored ";
constexpr char kWakeTail[] = "and resuming.";
constexpr char kWakeAnswer[] = "Credits restored and resuming.";

constexpr char kTurn2Prompt[] = "Queued turn two waiting for credits.";
constexpr char kTurn2Partial[] = "Queued turn two ";
constexpr char kTurn2Tail[] = "drained first.";
constexpr char kTurn2Answer[] = "Queued turn two drained first.";

constexpr char kTurn3Prompt[] = "Explicit recovery turn three after credits cleared.";
constexpr char kTurn3Partial[] = "Recovery turn three ";
constexpr char kTurn3Tail[] = "settled second.";
constexpr char kTurn3Answer[] = "Recovery turn three settled second.";

void test_desktop_credits_queued_prompt(const char* repo_root) {
    Scratch state("nexus-credits-queued");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config/accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"}]})");

    unsigned turn1_sends = 0;
    unsigned wake_sends = 0;
    unsigned turn2_sends = 0;
    unsigned turn3_sends = 0;
    std::vector<std::string> dispatch_order;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        // What a limit cut comes back as itself (app/drivers/limit_moves.cpp), here where v1 said to go on.
        const bool goes_on = line.find("Continue the unfinished request below") != std::string_view::npos;
        if (seat != "alpha") return {};
        if (!goes_on && line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            dispatch_order.emplace_back("turn1");
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cq-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (!goes_on && line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            dispatch_order.emplace_back("turn2");
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cq-t2"}}})",
                make_text_delta(kTurn2Partial),
            };
        }
        if (!goes_on && line.find(kTurn3Prompt) != std::string_view::npos) {
            ++turn3_sends;
            dispatch_order.emplace_back("turn3");
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cq-t3"}}})",
                make_text_delta(kTurn3Partial),
            };
        }
        if (goes_on) {
            ++wake_sends;
            dispatch_order.emplace_back("wake");
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cq-wake"}}})",
                make_text_delta(kWakePartial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.set(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b806";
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
        auto desktop = std::make_unique<Desktop>(server, config);

        const auto alpha = desktop->tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha primary session provisioned");

        // 1. Submit Turn 1 and queue Turn 2 while Turn 1 is STILL OPEN.
        desktop->type_and_submit(alpha, kTurn1Prompt);
        require(turn1_sends == 1u && host.spawned_specs().size() == 1u,
                "turn 1 launched alpha once");
        const auto* st1 = wait_for_stream(*desktop, alpha_id);
        require(st1 && is_visible_stream_prefix(st1->streaming_text(), kTurn1Partial),
                "turn 1 streamed partial text");

        desktop->type_and_submit(alpha, kTurn2Prompt);
        require(desktop->pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 && drv->queue.size() == 1u;
                }),
                "turn 2 queued behind open turn 1 (queue.size() == 1)");
        require(turn1_sends == 1u && turn2_sends == 0u,
                "queued turn 2 did not dispatch while turn 1 open");
        desktop->verify_render_clean();

        // 2. Inject UsageLimit error on Turn 1 -> credits_out + driver_down + banner, zero auto-drain.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","message":"5h usage limit reached","resetsAt":1900000000}})");
        host.enqueue_stdout("alpha", R"({"type":"result","subtype":"error_during_execution","is_error":true})");
        require(desktop->pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop->shell().session_status_for(alpha_id);
                    const auto banner = desktop->shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->credits.out() && drv->driver_down &&
                           st && st->credits_out && st->driver_down && st->has_terminal_error &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "UsageLimit surfaced credits_out, driver_down, has_terminal_error, and visible banner");

        // Repeated ticks + window disconnect/reconnect must NOT auto-drain Turn 2 or silently replay Turn 1.
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop->pump(2);
        }
        desktop.reset();
        server.pump_sync();
        (void)server.tick_bus();
        desktop = std::make_unique<Desktop>(server, config);
        const auto alpha_rc = desktop->tab("alpha");
        require(alpha_rc.session_id == alpha_id, "reconnect preserved alpha session identity");
        desktop->select(alpha_rc);
        desktop->pump();
        desktop->verify_render_clean();

        const auto* held_drv = server.drivers().session(alpha_sid);
        const auto* held_st = desktop->shell().session_status_for(alpha_id);
        require(held_drv && held_drv->open_turn == 0 && held_drv->credits.out() &&
                    held_drv->driver_down && held_drv->queue.size() == 2u &&
                    held_st && held_st->credits_out && held_st->driver_down &&
                    held_st->has_terminal_error &&
                    turn1_sends == 1u && wake_sends == 0u && turn2_sends == 0u && turn3_sends == 0u,
                "queued turn 2 stayed held without auto-drain or silent replay across ticks and reconnect");

        // 3. Clear account credits (dispatches credits-restored wake) + submit explicit recovery Turn 3.
        //    Once the wake completes, queued Turn 2 drains first, followed by recovery Turn 3 in FIFO order.
        const auto woke = server.drivers().clear_account_credits(kAccountName, clock.now_ms());
        require(woke == std::vector<std::string>{alpha_sid}, "credit restoration woke alpha once");
        require(desktop->pump_until([&] {
                    const auto* v = desktop->transcript(alpha_id);
                    return wake_sends == 1u && v &&
                           is_visible_stream_prefix(v->streaming_text(), kWakePartial);
                }),
                "clear_account_credits dispatched credits-restored wake turn");
        desktop->type_and_submit(alpha_rc, kTurn3Prompt);
        enqueue_completion(host, "alpha", kWakeTail, kWakeAnswer);

        require(desktop->pump_until([&] {
                    (void)server.tick_bus();
                    const auto* v = desktop->transcript(alpha_id);
                    return turn2_sends == 1u && v &&
                           is_visible_stream_prefix(v->streaming_text(), kTurn2Partial);
                }),
                "queued turn 2 dispatched first in FIFO order after wake settled");
        desktop->verify_render_clean();
        enqueue_completion(host, "alpha", kTurn2Tail, kTurn2Answer);

        require(desktop->pump_until([&] {
                    (void)server.tick_bus();
                    const auto* v = desktop->transcript(alpha_id);
                    return turn3_sends == 1u && v &&
                           is_visible_stream_prefix(v->streaming_text(), kTurn3Partial);
                }),
                "explicit recovery turn 3 dispatched second in FIFO order after turn 2 settled");
        desktop->verify_render_clean();
        enqueue_completion(host, "alpha", kTurn3Tail, kTurn3Answer);

        require(desktop->pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop->shell().session_status_for(alpha_id);
                    const auto* v = desktop->transcript(alpha_id);
                    return drv && drv->open_turn == 0 && !drv->credits.out() &&
                           !drv->driver_down && drv->queue.empty() &&
                           st && !st->credits_out && !st->driver_down && !st->has_terminal_error &&
                           v && v->streaming_text().empty() && !v->committed_entries().empty() &&
                           v->committed_entries().back().kind == window::TranscriptEntryKind::Ai &&
                           v->committed_entries().back().closed &&
                           v->committed_entries().back().text == kTurn3Answer;
                }),
                "recovery turn 3 settled cleanly and cleared credits_out + driver_down + terminal error");
        const auto cleared_banner = desktop->shell().session_status_banner_for(alpha_id);
        require(!cleared_banner.has_value() || !cleared_banner->active,
                "active error banner cleared after recovery");
        require(dispatch_order.size() == 4u &&
                    dispatch_order[0] == "turn1" &&
                    dispatch_order[1] == "wake" &&
                    dispatch_order[2] == "turn2" &&
                    dispatch_order[3] == "turn3",
                "exact FIFO dispatch order preserved: turn1 -> wake -> turn2 -> turn3");
        desktop->verify_render_clean();

        const auto* view = desktop->transcript(alpha_id);
        require(view != nullptr, "alpha transcript present after FIFO recovery");
        settled_entries = view->committed_entries();
        spawns_before_reopen = host.spawned_specs().size();
    }

    // 4. Full server + desktop reopen -> all settled entries preserved verbatim with zero replay.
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
        require(turn1_sends == 1u && wake_sends == 1u && turn2_sends == 1u && turn3_sends == 1u &&
                    host.spawned_specs().size() == spawns_before_reopen,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_credits_queued_prompt_test <repo-root>");
        }
        test_desktop_credits_queued_prompt(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_credits_queued_prompt_test: PASS\n";
    return 0;
}
