#include "desktop_test_harness.h"

#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
using namespace nexus::app::test;

constexpr char kTurn1Prompt[] = "Turn 1: hits rate_limit_event with resetsAt so alpha enters credits_out.";
constexpr char kTurn1Partial[] = "Turn 1 partial before rate limit ";

constexpr char kWakeReply[] = "Alpha automated wake settled after credits reset.";

constexpr char kPeerSubject[] = "peer-during-credits-out";
constexpr char kPeerBody[] = "beta-peer-message-arrived-while-alpha-credits-out";
constexpr char kPeerPartial[] = "Alpha answered held peer message ";
constexpr char kPeerSuffix[] = "after credits reset.";
constexpr char kPeerFull[] = "Alpha answered held peer message after credits reset.";

void test_peer_bus_while_target_credits_out_and_reopen(const char* repo_root) {
    Scratch state("nexus-pco");
    write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["acct-alpha"],"admin":true},{"name":"beta","accounts":["acct-beta"],"admin":true}]})");
    write_fixture(
        state.path / "nexus-config" / "accounts.json",
        R"({"version":3,"owner":"pat","accounts":[{"name":"acct-alpha","provider":"claude","billing":"subscription"},{"name":"acct-beta","provider":"claude","billing":"subscription"}]})");

    unsigned alpha_t1_sends = 0;
    unsigned alpha_wake_sends = 0;
    unsigned alpha_peer_sends = 0;
    unsigned beta_sends = 0;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        // What a limit cut comes back as itself (app/drivers/limit_moves.cpp), here where v1 said to go on.
        const bool goes_on = line.find("Continue the unfinished request below") != std::string_view::npos;
        if (seat == "beta") {
            ++beta_sends;
            return {};
        }
        if (seat != "alpha") return {};
        if (!goes_on && line.find(kTurn1Prompt) != std::string_view::npos) {
            ++alpha_t1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"pco-t1"}}})",
                make_text_delta(kTurn1Partial),
            };
        }
        if (goes_on) {
            ++alpha_wake_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"pco-wake"}}})",
                make_text_delta(kWakeReply),
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                    kWakeReply + R"("})",
            };
        }
        if (!goes_on && line.find(kPeerBody) != std::string_view::npos) {
            ++alpha_peer_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"pco-peer"}}})",
                make_text_delta(kPeerPartial),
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b833";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::vector<std::string> alpha_settled;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");
        desktop.select(alpha);
        desktop.verify_render_clean();

        // Phase 1: Turn 1 on alpha hits Claude rate_limit_event (rejected, resetsAt = now + 300).
        desktop.type_and_submit(alpha, kTurn1Prompt);
        const auto* t1_stream = wait_for_stream(desktop, alpha_id);
        require(alpha_t1_sends == 1u && t1_stream &&
                    is_visible_stream_prefix(t1_stream->streaming_text(), kTurn1Partial),
                "alpha Turn 1 displayed streaming prefix");
        desktop.verify_render_clean();

        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":)") +
                std::to_string(kResetSec) + R"(,"message":"Usage limit reached until reset"}})");
        host.enqueue_stdout("alpha", R"({"type":"result","subtype":"error_during_execution","is_error":true})");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto banner = desktop.shell().session_status_banner_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->credits.out() && drv->driver_down &&
                           drv->credits.reset_at() == kResetSec &&
                           status && status->credits_out && status->driver_down && status->has_terminal_error &&
                           banner.has_value() && banner->active && !banner->summary.empty();
                }),
                "rate_limit_event placed alpha in credits_out + driver_down with active banner");
        const std::size_t spawns_while_held = host.spawned_specs().size();
        desktop.verify_render_clean();

        // Phase 2: While alpha is credits_out, send peer bus message beta -> alpha, advance clock +150s, tick 6x.
        // MUST NOT prematurely spawn, wake, or deliver while credit-held!
        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = kPeerSubject;
        sreq.body = kPeerBody;
        require(server.bus().send(sreq).status.ok, "peer bus send beta -> alpha accepted while alpha credit-held");

        clock.advance(150'000ULL);
        for (unsigned i = 0; i < 6; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }
        const auto* held_drv = server.drivers().session(alpha_sid);
        const auto* held_status = desktop.shell().session_status_for(alpha_id);
        require(alpha_peer_sends == 0u && alpha_wake_sends == 0u &&
                    alpha_t1_sends == 1u && beta_sends == 0u &&
                    host.spawned_specs().size() == spawns_while_held &&
                    held_drv && held_drv->open_turn == 0 && held_drv->credits.out() && held_drv->driver_down &&
                    held_status && held_status->credits_out && held_status->driver_down,
                "peer bus message did not prematurely spawn or deliver while alpha was credits_out");
        desktop.verify_render_clean();

        // Let the normal engine poll discover the expired hold.
        clock.advance(155'000ULL);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    const auto* view = desktop.transcript(alpha_id);
                    return alpha_wake_sends == 1u && alpha_peer_sends == 1u &&
                           drv && drv->open_turn == 3 && !drv->credits.out() && !drv->driver_down &&
                           status && !status->credits_out && !status->driver_down && !status->has_terminal_error &&
                           view && is_visible_stream_prefix(view->streaming_text(), kPeerPartial);
                }, 64),
                "auto-wake settled and pending peer bus message delivered cleanly to alpha");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kPeerSuffix, kPeerFull);
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* status = desktop.shell().session_status_for(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 4 &&
                           !drv->credits.out() && !drv->driver_down &&
                           status && !status->credits_out && !status->driver_down && !status->has_terminal_error &&
                           desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey &&
                           view && view->streaming_text().empty();
                }),
                "peer bus Turn 3 settled cleanly on alpha");

        const auto* av = desktop.transcript(alpha_id);
        const auto* bv = desktop.transcript(beta_id);
        require(av != nullptr, "alpha transcript present");
        for (const auto& e : av->committed_entries()) alpha_settled.push_back(e.text);
        auto has_substr = [&](std::string_view needle) {
            for (const auto& s : alpha_settled) if (s.find(needle) != std::string::npos) return true;
            return false;
        };
        require(has_substr(kTurn1Prompt) && has_substr(kWakeReply) &&
                    has_substr(kPeerBody) && has_substr(kPeerFull) &&
                    (!bv || (bv->committed_entries().empty() && bv->streaming_text().empty())) &&
                    alpha_t1_sends == 1u && alpha_wake_sends == 1u && alpha_peer_sends == 1u && beta_sends == 0u,
                "alpha transcript contains Turn 1, auto-wake, and delivered peer Turn 3 with zero bleed onto beta");
        desktop.verify_render_clean();
    }

    // Phase 4: Full server + desktop reopen preserves verbatim with zero spawns and zero replay.
    {
        const std::size_t spawns_before_reopen = host.spawned_specs().size();
        engine::UnifiedServerEngine server(config);
        const auto reopening = server.open();
        if (!reopening.ok()) throw std::runtime_error("reopen server: " + reopening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        require(alpha.session_id == alpha_id && beta.session_id == beta_id,
                "reopen kept alpha and beta session identities");
        desktop.select(alpha);
        for (unsigned i = 0; i < 4; ++i) {
            (void)server.tick_bus();
            desktop.pump(2);
        }

        const auto* av = desktop.transcript(alpha_id);
        const auto* bv = desktop.transcript(beta_id);
        const auto* status = desktop.shell().session_status_for(alpha_id);
        require(av && av->streaming_text().empty() &&
                    av->committed_entries().size() == alpha_settled.size() &&
                    (!bv || (bv->committed_entries().empty() && bv->streaming_text().empty())) &&
                    desktop.shell().cursor_for_session(alpha_id).state().look != sync::CursorLook::Pulse &&
                    (!status || (!status->credits_out && !status->has_terminal_error)),
                "reopen preserved settled history and cleared credits/error flags");
        for (std::size_t i = 0; i < alpha_settled.size(); ++i) {
            require(av->committed_entries()[i].text == alpha_settled[i],
                    "reopen preserved alpha entry verbatim");
        }
        require(alpha_t1_sends == 1u && alpha_wake_sends == 1u && alpha_peer_sends == 1u && beta_sends == 0u &&
                    host.spawned_specs().size() == spawns_before_reopen,
                "reopen had zero spawns and zero replay");
        desktop.verify_render_clean();
    }

    std::cout << "desktop peer while credits out: 4/4 phases passed\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "expected the Nexus source root\n";
            return 2;
        }
        test_peer_bus_while_target_credits_out_and_reopen(argv[1]);
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "FAIL: " << ex.what() << "\n";
        return 1;
    }
}
