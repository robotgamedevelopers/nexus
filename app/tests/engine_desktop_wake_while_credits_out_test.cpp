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

constexpr char kTurn1Prompt[] = "Alpha, begin turn one before credits limit and scheduled wake.";
constexpr char kTurn1Partial[] = "Turn one pre-limit ";

constexpr char kSchedWakeSubject[] = "deferred-bus-wake";
constexpr char kSchedWakeBody[] = "scheduled-wake-due-while-credits-out";
constexpr char kSchedWakePartial[] = "Deferred scheduled wake ";
constexpr char kSchedWakeTail[] = "delivered cleanly.";
constexpr char kSchedWakeAnswer[] = "Deferred scheduled wake delivered cleanly.";

constexpr char kAutoWakePartial[] = "Credits reset auto-wake ";
constexpr char kAutoWakeTail[] = "lifted hold.";
constexpr char kAutoWakeAnswer[] = "Credits reset auto-wake lifted hold.";

void test_desktop_wake_while_credits_out(const char* repo_root) {
    Scratch state("nexus-wake-credits-out");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config/accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"}]})");

    bus::ManualClock clock;
    const std::uint64_t resets_at_sec = (clock.now_ms() / 1000ULL) + kResetOffsetSec;

    unsigned turn1_sends = 0;
    unsigned auto_wake_sends = 0;
    unsigned scheduled_wake_sends = 0;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"wco-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find(kSchedWakeBody) != std::string_view::npos) {
            ++scheduled_wake_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"wco-sched"}}})",
                make_text_delta(kSchedWakePartial),
            };
        }
        if (line.find(R"("type":"user")") != std::string_view::npos) {
            ++auto_wake_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"wco-auto"}}})",
                make_text_delta(kAutoWakePartial),
            };
        }
        return {};
    });

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b809";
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

        // 1. Schedule a one-shot bus wake targeting alpha in +120s.
        bus::ScheduleRequest req;
        req.from_session = alpha_id;
        req.author_ai = "alpha";
        req.to = "alpha";
        req.subject = kSchedWakeSubject;
        req.body = kSchedWakeBody;
        req.in = "120s";
        require(server.bus().schedule(req).status.ok,
                "server.bus().schedule(+120s -> alpha) succeeded");

        // 2. Submit Turn 1 and inject UsageLimit (resetsAt = T0/1000 + 300).
        desktop.type_and_submit(alpha, kTurn1Prompt);
        require(turn1_sends == 1u && host.spawned_specs().size() == 1u,
                "turn 1 launched alpha once");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && is_visible_stream_prefix(st1->streaming_text(), kTurn1Partial),
                "turn 1 streamed partial text");

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","message":"5h usage limit reached","resetsAt":)") +
                std::to_string(resets_at_sec) + R"(}})");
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
                "UsageLimit surfaced credits_out, driver_down, and active banner");
        desktop.verify_render_clean();

        // 3. Advance clock +150s (PAST 120s scheduled wake deadline, BEFORE 300s resetsAt).
        //    Alpha must remain held with zero premature spawn or wake delivery.
        clock.advance(150'000ULL);
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.drivers().check_reset_auto_wakes(clock.now_ms());
            (void)server.tick_bus();
            desktop.pump(2);
        }
        const auto* held_drv = server.drivers().session(alpha_sid);
        const auto* held_st = desktop.shell().session_status_for(alpha_id);
        require(held_drv && held_drv->open_turn == 0 && held_drv->credits.out() &&
                    held_drv->driver_down &&
                    held_st && held_st->credits_out && held_st->driver_down &&
                    turn1_sends == 1u && scheduled_wake_sends == 0u && auto_wake_sends == 0u &&
                    host.spawned_specs().size() == 1u,
                "scheduled wake due before resetsAt did NOT prematurely spawn or deliver while credits_out");
        desktop.verify_render_clean();

        // 4. Advance clock past resetsAt (+155s more = +305s total) -> check_reset_auto_wakes
        //    lifts credits_out/driver_down; complete whichever wake opens first, then the other.
        clock.advance(155'000ULL);
        const auto woke = server.drivers().check_reset_auto_wakes(clock.now_ms());
        require(woke.size() == 1u && woke[0] == alpha_sid,
                "check_reset_auto_wakes fired once clock crossed resetsAt");

        // Pump and complete both the auto-reset wake and the deferred scheduled wake cleanly.
        bool auto_completed = false;
        bool sched_completed = false;
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* v = desktop.transcript(alpha_id);
                    if (!auto_completed && auto_wake_sends == 1u && v &&
                        is_visible_stream_prefix(v->streaming_text(), kAutoWakePartial)) {
                        desktop.verify_render_clean();
                        enqueue_completion(host, "alpha", kAutoWakeTail, kAutoWakeAnswer);
                        auto_completed = true;
                    }
                    if (!sched_completed && scheduled_wake_sends == 1u && v &&
                        is_visible_stream_prefix(v->streaming_text(), kSchedWakePartial)) {
                        desktop.verify_render_clean();
                        enqueue_completion(host, "alpha", kSchedWakeTail, kSchedWakeAnswer);
                        sched_completed = true;
                    }
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* st = desktop.shell().session_status_for(alpha_id);
                    return sched_completed && drv && drv->open_turn == 0 &&
                           !drv->credits.out() && !drv->driver_down && drv->queue.empty() &&
                           st && !st->credits_out && !st->driver_down && !st->has_terminal_error &&
                           v && v->streaming_text().empty();
                }, 64),
                "post-reset auto-wake and deferred scheduled wake settled cleanly");

        require(scheduled_wake_sends == 1u,
                "deferred scheduled wake delivered exactly once after credits reset");
        const auto cleared_banner = desktop.shell().session_status_banner_for(alpha_id);
        require(!cleared_banner.has_value() || !cleared_banner->active,
                "active error banner cleared after credits reset and wake completion");
        desktop.verify_render_clean();

        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr, "alpha transcript present after wake settlement");
        bool saw_sched_answer = false;
        for (const auto& entry : view->committed_entries()) {
            if (entry.kind == window::TranscriptEntryKind::Ai && entry.closed &&
                entry.text == kSchedWakeAnswer) {
                saw_sched_answer = true;
            }
        }
        require(saw_sched_answer, "settled transcript contains deferred scheduled wake answer");
        settled_entries = view->committed_entries();
        spawns_before_reopen = host.spawned_specs().size();
    }

    // 5. Full server + desktop reopen -> verbatim history, zero replay or duplicate wake.
    clock.advance(120'000ULL);
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        require(server.drivers().check_reset_auto_wakes(clock.now_ms()).empty(),
                "reopened server had no lingering reset auto-wake");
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
        require(turn1_sends == 1u && scheduled_wake_sends == 1u &&
                    host.spawned_specs().size() == spawns_before_reopen,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_wake_while_credits_out_test <repo-root>");
        }
        test_desktop_wake_while_credits_out(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_wake_while_credits_out_test: PASS\n";
    return 0;
}
