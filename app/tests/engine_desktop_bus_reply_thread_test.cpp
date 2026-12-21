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
using nexus::app::test::write_roster_fixtures;

constexpr char kAlphaHuman1[] = "Alpha, coordinate with beta.";
constexpr char kAlphaHuman1Partial[] = "Alpha coordinating ";
constexpr char kAlphaHuman1Tail[] = "now.";
constexpr char kAlphaHuman1Answer[] = "Alpha coordinating now.";

constexpr char kPeer1Subject[] = "sync-thread";
constexpr char kPeer1Body[] = "alpha-to-beta-question-m1";
constexpr char kBetaPeerPartial[] = "Beta checked ";
constexpr char kBetaPeerTail[] = "and ready.";
constexpr char kBetaPeerAnswer[] = "Beta checked and ready.";

constexpr char kPeer2Subject[] = "Re: sync-thread";
constexpr char kPeer2Body[] = "beta-to-alpha-reply-m2";
constexpr char kAlphaPeerPartial[] = "Alpha received ";
constexpr char kAlphaPeerTail[] = "beta reply.";
constexpr char kAlphaPeerAnswer[] = "Alpha received beta reply.";

constexpr char kAlphaHuman3[] = "Alpha, summarize final status.";
constexpr char kAlphaHuman3Partial[] = "Final status ";
constexpr char kAlphaHuman3Tail[] = "all green.";
constexpr char kAlphaHuman3Answer[] = "Final status all green.";

void require_beta_settled(const Desktop& desktop, std::uint64_t beta_id, const char* context) {
    const auto* view = desktop.transcript(beta_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].text.find(kPeer1Body) != std::string::npos &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kBetaPeerAnswer,
            context);
}

void require_alpha_full_thread(const Desktop& desktop, std::uint64_t alpha_id, const char* context) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 6 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == kAlphaHuman1 &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kAlphaHuman1Answer &&
                entries[2].text.find(kPeer2Body) != std::string::npos &&
                entries[3].kind == window::TranscriptEntryKind::Ai &&
                entries[3].closed && entries[3].text == kAlphaPeerAnswer &&
                entries[4].kind == window::TranscriptEntryKind::Person &&
                entries[4].text == kAlphaHuman3 &&
                entries[5].kind == window::TranscriptEntryKind::Ai &&
                entries[5].closed && entries[5].text == kAlphaHuman3Answer,
            context);
}

void test_desktop_bus_reply_thread(const char* repo_root) {
    Scratch state("nexus-bus-reply");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned alpha_human_sends = 0;
    unsigned alpha_peer_sends = 0;
    unsigned beta_peer_sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kAlphaHuman1) != std::string_view::npos) {
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rt-a1"}}})",
                make_text_delta(kAlphaHuman1Partial),
            };
        }
        if (seat == "beta" && line.find(kPeer1Body) != std::string_view::npos) {
            ++beta_peer_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rt-b1"}}})",
                make_text_delta(kBetaPeerPartial),
            };
        }
        if (seat == "alpha" && line.find(kPeer2Body) != std::string_view::npos) {
            ++alpha_peer_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rt-a2"}}})",
                make_text_delta(kAlphaPeerPartial),
            };
        }
        if (seat == "alpha" && line.find(kAlphaHuman3) != std::string_view::npos) {
            ++alpha_human_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"rt-a3"}}})",
                make_text_delta(kAlphaHuman3Partial),
            };
        }
        return {};
    });

    bus::ManualClock clock;
    clock.advance(1'700'000'000'000ULL);

    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.roster_selection_path = (state.path / "desktop-selection.bin").string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7fd";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();

        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "alpha and beta have distinct primary sessions");

        // 1. User views alpha and completes human Turn 1.
        desktop.type_and_submit(alpha, kAlphaHuman1);
        require(alpha_human_sends == 1 && host.spawned_specs().size() == 1,
                "alpha Turn 1 launched alpha once");
        const auto* a1 = wait_for_stream(desktop, alpha_id);
        require(a1 && is_visible_stream_prefix(a1->streaming_text(), kAlphaHuman1Partial),
                "alpha Turn 1 streamed partial");
        enqueue_completion(host, "alpha", kAlphaHuman1Tail, kAlphaHuman1Answer);
        desktop.pump();
        require(desktop.selected_session() == alpha_id, "user remains focused on alpha");

        // 2. Peer message alpha -> beta (m1) -> beta receives & settles in background.
        require(server.drivers().start_driver(std::to_string(beta_id)).is_ok(),
                "start beta driver for peer conversation");
        desktop.pump();

        bus::SendRequest req1;
        req1.from_session = alpha_id;
        req1.to = "beta";
        req1.subject = kPeer1Subject;
        req1.body = kPeer1Body;
        const auto rc1 = server.bus().send(req1);
        require(rc1.status.ok && !rc1.message_id.empty(),
                "peer message alpha -> beta succeeded with message_id m1");
        const std::string m1 = rc1.message_id;

        require(desktop.pump_until([&] { return beta_peer_sends == 1; }),
                "beta received peer message m1");
        const auto* b1 = wait_for_stream(desktop, beta_id);
        require(b1 && is_visible_stream_prefix(b1->streaming_text(), kBetaPeerPartial),
                "beta streamed peer reply in background");
        require(desktop.selected_session() == alpha_id,
                "peer message to beta did not steal focus from alpha");

        enqueue_completion(host, "beta", kBetaPeerTail, kBetaPeerAnswer);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(beta_id);
                    return v && v->streaming_text().empty() && v->committed_entries().size() == 2;
                }),
                "beta settled peer turn in background");
        require_beta_settled(desktop, beta_id, "beta settled peer turn m1 cleanly");
        require(desktop.selected_session() == alpha_id,
                "beta completion kept focus on alpha");

        // 3. Peer reply beta -> alpha with reply_to = m1 -> alpha receives & settles live on active tab.
        bus::SendRequest req2;
        req2.from_session = beta_id;
        req2.to = "alpha";
        req2.subject = kPeer2Subject;
        req2.body = kPeer2Body;
        req2.reply_to = m1;
        const auto rc2 = server.bus().send(req2);
        require(rc2.status.ok && !rc2.message_id.empty(),
                "peer reply beta -> alpha (reply_to=m1) succeeded");

        require(desktop.pump_until([&] { return alpha_peer_sends == 1; }),
                "alpha received peer reply m2 on active tab");
        const auto* a2 = wait_for_stream(desktop, alpha_id);
        require(a2 && is_visible_stream_prefix(a2->streaming_text(), kAlphaPeerPartial),
                "alpha streamed peer reply live on active tab");
        desktop.verify_render_clean();

        enqueue_completion(host, "alpha", kAlphaPeerTail, kAlphaPeerAnswer);
        require(desktop.pump_until([&] {
                    const auto* v = desktop.transcript(alpha_id);
                    return v && v->streaming_text().empty() && v->committed_entries().size() == 4;
                }),
                "alpha settled peer reply m2 on active tab");
        desktop.verify_render_clean();

        // 4. User submits human follow-up Turn 3 on alpha -> settles cleanly (6 entries).
        desktop.type_and_submit(alpha, kAlphaHuman3);
        require(alpha_human_sends == 2 && host.spawned_specs().size() == 2,
                "alpha human follow-up Turn 3 reused live driver");
        const auto* a3 = wait_for_stream(desktop, alpha_id);
        require(a3 && is_visible_stream_prefix(a3->streaming_text(), kAlphaHuman3Partial),
                "alpha Turn 3 streamed partial");
        enqueue_completion(host, "alpha", kAlphaHuman3Tail, kAlphaHuman3Answer);
        desktop.pump();
        desktop.verify_render_clean();
        require_alpha_full_thread(desktop, alpha_id, "alpha holds complete 6-entry thread");
        require_beta_settled(desktop, beta_id, "beta still holds exact 2-entry peer turn");
    }

    // Full server + desktop reopen -> both transcripts persist verbatim, zero duplicates, zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        desktop.shell().set_hide_mode(false); // Inspect the complete bus envelope.
        desktop.pump();
        desktop.verify_render_clean();

        require(desktop.tab("alpha").session_id == alpha_id &&
                    desktop.tab("beta").session_id == beta_id,
                "reopened roster retained alpha and beta session identities");
        require_alpha_full_thread(desktop, alpha_id, "reopened alpha thread persisted verbatim");
        require_beta_settled(desktop, beta_id, "reopened beta peer turn persisted verbatim");
        require(alpha_human_sends == 2 && alpha_peer_sends == 1 && beta_peer_sends == 1 &&
                    host.spawned_specs().size() == 2,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_bus_reply_thread(argv[1]);
        std::cout << "desktop two-way peer bus reply_to thread, human follow-up, and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
