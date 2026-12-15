#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: hits rate_limit_event with resetsAt while Turn 2 is queued.";
constexpr char kTurn1Partial[] = "Turn 1 partial before rate limit ";

constexpr char kTurn2Prompt[] = "Turn 2: queued behind Turn 1 waiting for resetsAt auto-wake.";
constexpr char kTurn2Partial[] = "Queued Turn 2 drained after reset ";
constexpr char kTurn2Suffix[] = "cleanly.";
constexpr char kTurn2Full[] = "Queued Turn 2 drained after reset cleanly.";

constexpr char kWakePartial[] = "Auto-wake after credits reset ";
constexpr char kWakeSuffix[] = "acknowledged.";
constexpr char kWakeFull[] = "Auto-wake after credits reset acknowledged.";

std::size_t count_pending_outbox_rows(store::Store& st) {
    auto tx = st.begin();
    require(tx != nullptr, "begin on store succeeded");
    std::size_t count = 0;
    for (const auto& rec : tx->list(sync::kKindPromptOutbox)) {
        if (rec.key.rfind("__meta/", 0) != 0) ++count;
    }
    return count;
}

void test_credits_reset_auto_wake_with_queued_prompt_and_reopen(const char* repo_root) {
    Scratch state("nexus-crreset");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"}]})");

    unsigned turn1_sends = 0;
    unsigned wake_sends = 0;
    unsigned turn2_sends = 0;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cr-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (line.find("Credits have reset") != std::string_view::npos) {
            ++wake_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cr-wake"}}})",
                make_text_delta(kWakePartial),
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++turn2_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"cr-t2"}}})",
                make_text_delta(kTurn2Partial),
            };
        }
        return {};
    });

    constexpr std::uint64_t kStartSec = 1'700'000'000ULL;
    constexpr std::uint64_t kResetSec = kStartSec + 300ULL;
    bus::ManualClock clock(kStartSec * 1000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b830";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::vector<std::string> settled_texts;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha has a valid primary session");
        desktop.select(alpha);
        desktop.verify_render_clean();

        // Phase 1: Submit Turn 1, queue Turn 2 while Turn 1 is open, inject Claude rate_limit_event (rejected, resetsAt = now + 300).
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(turn1_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "turn 1 displayed streaming prefix");
        desktop.verify_render_clean();

        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    return drv && drv->open_turn == 1 && drv->queue.size() == 1u;
                }),
                "human Turn 2 queued behind open Turn 1");
        require(turn1_sends == 1u && wake_sends == 0u && turn2_sends == 0u,
                "queued Turn 2 did not dispatch while Turn 1 open");
        desktop.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","resetsAt":)") +
                std::to_string(kResetSec) + R"(,"message":"Usage limit reached until reset"}})");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->credits.out() && drv->driver_down &&
                           drv->credits.reset_at() == kResetSec && drv->queue.size() == 1u &&
                           status && status->credits_out && status->driver_down && status->has_terminal_error &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "rate_limit_event surfaced credits_out, driver_down, resetsAt, active banner, and held queued Turn 2");
        desktop.verify_render_clean();

        // Phase 2: Advance ManualClock +150s (halfway to resetsAt) -> MUST stay held with zero premature wake/drain.
        clock.advance(150'000ULL);
        const auto woke_early = server.drivers().check_reset_auto_wakes(clock.now_ms());
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        const auto* mid_drv = server.drivers().session(alpha_sid);
        const auto* mid_status = desktop.shell().session_status_for(alpha_id);
        require(woke_early.empty() && mid_drv && mid_drv->open_turn == 0 &&
                    mid_drv->credits.out() && mid_drv->driver_down && mid_drv->queue.size() == 1u &&
                    mid_status && mid_status->credits_out && mid_status->driver_down &&
                    turn1_sends == 1u && wake_sends == 0u && turn2_sends == 0u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "+150s kept credits_out held with zero premature wake or queue drain");
        desktop.verify_render_clean();

        // Phase 3: Advance ManualClock past resetsAt (+155s more = +305s total) -> check_reset_auto_wakes lifts hold,
        // dispatches wake turn, and on wake settlement queued Turn 2 drains automatically in strict FIFO order!
        clock.advance(155'000ULL);
        const auto woke = server.drivers().check_reset_auto_wakes(clock.now_ms());
        require(woke.size() == 1u && woke[0] == alpha_sid,
                "check_reset_auto_wakes lifted credits hold past resetsAt");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return wake_sends == 1u && turn2_sends == 0u &&
                           drv && drv->open_turn == 2 && drv->queue.size() == 1u &&
                           !drv->driver_down &&
                           status && !status->driver_down && !status->has_terminal_error &&
                           view && is_visible_stream_prefix(view->streaming_text(), kWakePartial);
                }, 64),
                "auto-wake turn opened cleanly while preserving queued Turn 2");
        desktop.verify_render_clean();

        // Settle auto-wake turn -> queued human Turn 2 drains automatically in strict FIFO order!
        enqueue_completion(host, "alpha", kWakeSuffix, kWakeFull);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return turn2_sends == 1u && drv && drv->open_turn == 3 && drv->queue.empty() &&
                           !drv->credits.out() && !drv->driver_down &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse &&
                           view && is_visible_stream_prefix(view->streaming_text(), kTurn2Partial);
                }, 64),
                "queued human Turn 2 drained automatically after auto-wake settled");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kTurn2Suffix, kTurn2Full);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 4 && drv->queue.empty() &&
                           !drv->credits.out() && !drv->driver_down &&
                           status && !status->credits_out && !status->driver_down && !status->has_terminal_error &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "queued Turn 2 settled cleanly with empty queue and healthy status");

        const auto* view = desktop.transcript(alpha_id);
        require(view != nullptr, "settled transcript present");
        for (const auto& e : view->committed_entries()) settled_texts.push_back(e.text);
        auto has = [&](std::string_view needle) {
            for (const auto& s : settled_texts) if (s == needle) return true;
            return false;
        };
        require(has(kTurn1Prompt) && has(kWakeFull) && has(kTurn2Prompt) && has(kTurn2Full) &&
                    turn1_sends == 1u && wake_sends == 1u && turn2_sends == 1u &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "all settled entries present with zero duplicate sends");
        desktop.verify_render_clean();
    }

    // Phase 4: Full server + desktop reopen preserves all settled entries verbatim with zero replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopen kept alpha session identity");
        desktop.select(alpha);
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }

        const auto* view = desktop.transcript(alpha_id);
        const auto* status = desktop.shell().session_status_for(alpha_id);
        require(view && view->streaming_text().empty() &&
                    view->committed_entries().size() == settled_texts.size() &&
                    desktop.shell().cursor_for_session(alpha_id).state().look != sync::CursorLook::Pulse &&
                    (!status || (!status->credits_out && !status->has_terminal_error)),
                "reopen preserved settled entries and cleared credits/error flags");
        for (std::size_t i = 0; i < settled_texts.size(); ++i) {
            require(view->committed_entries()[i].text == settled_texts[i],
                    "reopen preserved settled entry verbatim");
        }
        require(turn1_sends == 1u && wake_sends == 1u && turn2_sends == 1u &&
                    host.spawned_specs().size() == spawns_before_reopen &&
                    count_pending_outbox_rows(server.store()) == 0u,
                "reopen had zero spawns and zero replay");
        desktop.verify_render_clean();
    }

    std::cout << "desktop credits reset + queued prompt: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_credits_reset_auto_wake_with_queued_prompt_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
