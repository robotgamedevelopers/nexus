#include "desktop_test_harness.h"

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

constexpr char kTurn1Prompt[] = "Alpha, begin turn one before usage limit and server restart.";
constexpr char kTurn1Partial[] = "Turn one pre-limit ";

constexpr char kWakePartial[] = "Post-reopen auto-reset ";
constexpr char kWakeTail[] = "wake resumed cleanly.";
constexpr char kWakeAnswer[] = "Post-reopen auto-reset wake resumed cleanly.";

constexpr char kTurn2Prompt[] = "Human follow-up after post-reopen credits reset.";
constexpr char kTurn2Partial[] = "Follow-up after ";
constexpr char kTurn2Tail[] = "reopen reset succeeded.";
constexpr char kTurn2Answer[] = "Follow-up after reopen reset succeeded.";

void test_desktop_credits_reset_reopen(const char* repo_root) {
    Scratch state("nexus-credits-reset-reopen");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config/accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"}]})");

    bus::ManualClock clock;
    const std::uint64_t resets_at_sec = (clock.now_ms() / 1000ULL) + kResetOffsetSec;

    unsigned turn1_sends = 0;
    unsigned wake_sends = 0;
    unsigned turn2_sends = 0;

    engine::EngineConfig base_config;
    base_config.state_dir = state.path.string();
    base_config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    base_config.game_dir = repo_root;
    base_config.day1_bridge_nova_clis = false;
    base_config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b808";
    base_config.clock_override = &clock;
    base_config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::string alpha_sid;

    // 1. Server #1: submit Turn 1 and hit UsageLimit with resetsAt = T0/1000 + 300.
    {
        PerSessionMockHost host1([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            if (seat == "alpha" && line.find(kTurn1Prompt) != std::string_view::npos) {
                ++turn1_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"crr-t1"}}})",
                    make_text_delta(kTurn1Partial),
                };
            }
            return {};
        });
        engine::EngineConfig cfg = base_config;
        cfg.driver_process_host_override = &host1;

        engine::UnifiedServerEngine server(cfg);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server #1: " + opening.what);
        Desktop desktop(server, cfg);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha primary session provisioned");

        desktop.type_and_submit(alpha, kTurn1Prompt);
        require(turn1_sends == 1u && host1.spawned_specs().size() == 1u,
                "turn 1 launched alpha once on server #1");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && is_visible_stream_prefix(st1->streaming_text(), kTurn1Partial),
                "turn 1 streamed partial text");

        host1.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","message":"5h usage limit reached","resetsAt":)") +
                std::to_string(resets_at_sec) + R"(}})");
        host1.enqueue_stdout("alpha", R"({"type":"result","subtype":"error_during_execution","is_error":true})");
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
                "UsageLimit persisted credits_out, resetsAt, driver_down, and active banner on server #1");
        desktop.verify_render_clean();
    }

    // 2. Server #2 (reopened at T0 + 100s, BEFORE resetsAt): must NOT prematurely wake,
    //    preserves credits_out + resetsAt + active banner; then crossing resetsAt auto-lifts & wakes!
    clock.advance(100'000ULL);
    std::vector<window::TranscriptEntry> settled_entries;
    {
        PerSessionMockHost host2([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
            // What a limit cut comes back as itself (app/drivers/limit_moves.cpp), here where v1 said to go on.
            const bool goes_on = line.find("Continue the unfinished request below") != std::string_view::npos;
            if (seat != "alpha") return {};
            if (!goes_on && line.find(kTurn2Prompt) != std::string_view::npos) {
                ++turn2_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"crr-t2"}}})",
                    make_text_delta(kTurn2Partial),
                };
            }
            if (goes_on) {
                ++wake_sends;
                return {
                    R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"crr-wake"}}})",
                    make_text_delta(kWakePartial),
                };
            }
            return {};
        });
        engine::EngineConfig cfg = base_config;
        cfg.driver_process_host_override = &host2;

        engine::UnifiedServerEngine server(cfg);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server #2: " + opening.what);
        Desktop desktop(server, cfg);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "server #2 preserved alpha session identity");
        desktop.select(alpha);

        // Before resetsAt (T0 + 100s): no premature spawn or wake; persisted hold + banner intact.
        (void)server.tick_bus();
        desktop.pump();
        const auto* held_drv = server.drivers().session(alpha_sid);
        const auto* held_st = desktop.shell().session_status_for(alpha_id);
        const auto held_banner = desktop.shell().session_status_banner_for(alpha_id);
        require(host2.spawned_specs().empty() && wake_sends == 0u &&
                    held_drv && held_drv->credits.out() &&
                    held_drv->credits.reset_at() == resets_at_sec && held_drv->driver_down &&
                    held_st && held_st->credits_out && held_st->driver_down &&
                    held_banner.has_value() && held_banner->active && !held_banner->summary.empty(),
                "reopened server before resetsAt preserved credits_out, resetsAt, and banner with zero premature wake");
        desktop.verify_render_clean();

        // Drive recovery through the engine on both sides of the persisted deadline.
        clock.set(resets_at_sec * 1000ULL - 1);
        (void)server.tick_bus();
        const auto* before_reset = server.drivers().session(alpha_sid);
        require(host2.spawned_specs().empty() && wake_sends == 0u &&
                    before_reset && before_reset->credits.out(),
                "reopened session stayed held until the last millisecond");
        clock.advance(1);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* v = desktop.transcript(alpha_id);
                    return wake_sends == 1u && host2.spawned_specs().size() == 1u &&
                           v && is_visible_stream_prefix(v->streaming_text(), kWakePartial);
                }),
                "post-reopen auto-reset spawned fresh driver and streamed recovery wake");
        desktop.verify_render_clean();

        enqueue_completion(host2, "alpha", kWakeTail, kWakeAnswer);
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
                "post-reopen recovery wake settled cleanly and cleared credits_out + driver_down");
        const auto cleared_banner = desktop.shell().session_status_banner_for(alpha_id);
        require(!cleared_banner.has_value() || !cleared_banner->active,
                "active error banner cleared after post-reopen recovery wake");

        // Human follow-up Turn 2 on the same reopened server.
        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return turn2_sends == 1u && v &&
                           is_visible_stream_prefix(v->streaming_text(), kTurn2Partial);
                }),
                "human follow-up turn 2 streamed cleanly after post-reopen recovery");
        enqueue_completion(host2, "alpha", kTurn2Tail, kTurn2Answer);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return v && v->streaming_text().empty() && !v->committed_entries().empty() &&
                           v->committed_entries().back().kind == window::TranscriptEntryKind::Ai &&
                           v->committed_entries().back().closed &&
                           v->committed_entries().back().text == kTurn2Answer;
                }),
                "human follow-up turn 2 settled cleanly");
        require(host2.spawned_specs().size() == 1u,
                "follow-up turn 2 reused the post-reopen driver process");
        desktop.verify_render_clean();

        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr, "alpha transcript present before final reopen");
        settled_entries = view->committed_entries();
    }

    // 4. Final server #3 + desktop reopen -> verbatim history, zero replay, zero lingering wake.
    clock.advance(120'000ULL);
    {
        PerSessionMockHost host3([&](const std::string&, std::string_view) -> std::vector<std::string> {
            return {};
        });
        engine::EngineConfig cfg = base_config;
        cfg.driver_process_host_override = &host3;

        engine::UnifiedServerEngine server(cfg);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server #3: " + opening.what);
        Desktop desktop(server, cfg);
        (void)server.tick_bus();
        desktop.pump();
        desktop.verify_render_clean();

        require(desktop.tab("alpha").session_id == alpha_id,
                "final reopen preserved alpha session identity");
        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr && view->streaming_text().empty() &&
                    view->committed_entries().size() == settled_entries.size(),
                "final reopen preserved exact entry count");
        for (std::size_t i = 0; i < settled_entries.size(); ++i) {
            require(view->committed_entries()[i].kind == settled_entries[i].kind &&
                        view->committed_entries()[i].closed == settled_entries[i].closed &&
                        view->committed_entries()[i].text == settled_entries[i].text,
                    "final reopen transcript entry matched verbatim");
        }
        require(host3.spawned_specs().empty() &&
                    turn1_sends == 1u && wake_sends == 1u && turn2_sends == 1u,
                "final reopen caused zero driver launches or duplicate sends");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_credits_reset_reopen_test <repo-root>");
        }
        test_desktop_credits_reset_reopen(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_credits_reset_reopen_test: PASS\n";
    return 0;
}
