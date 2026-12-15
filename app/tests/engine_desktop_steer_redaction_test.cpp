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
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_roster_fixtures;

constexpr char kSecretName[] = "STEER_TOKEN";
constexpr char kDummySecret[] = "DUMMY_STEER_SECRET_888777666555";
constexpr char kRedactedTag[] = "<STEER_TOKEN>";

constexpr char kPrompt1[] = "Alpha, stream output while beta steers mid-turn.";
constexpr char kPeerSubject[] = "midturn-steer-redaction";
constexpr char kPeerBody[] = "beta-steer-check-redaction";

void require_no_raw_secret_anywhere(engine::UnifiedServerEngine& server,
                                    Desktop& desktop, std::uint64_t session_id,
                                    const char* context) {
    if (const auto* view = desktop.transcript(session_id)) {
        require(view->streaming_text().find(kDummySecret) == std::string::npos, context);
        for (const auto& entry : view->committed_entries()) {
            require(entry.text.find(kDummySecret) == std::string::npos, context);
        }
    }
    const std::string key = std::to_string(session_id);
    if (const auto raw = server.store().get(sync::kKindSessionTranscript, key); raw.has_value()) {
        const std::string bytes(reinterpret_cast<const char*>(raw->value.data()),
                                raw->value.size());
        require(bytes.find(kDummySecret) == std::string::npos, context);
    }
    if (const auto* ws = desktop.window_sync()) {
        if (const auto wraw = ws->get(sync::kKindSessionTranscript, key); wraw.has_value()) {
            const std::string bytes(reinterpret_cast<const char*>(wraw->value.data()),
                                    wraw->value.size());
            require(bytes.find(kDummySecret) == std::string::npos, context);
        }
    }
    if (const auto drec = server.store().get(drivers::DriverSessionManager::kSessionKind, key);
        drec.has_value()) {
        const std::string bytes(reinterpret_cast<const char*>(drec->value.data()),
                                drec->value.size());
        require(bytes.find(kDummySecret) == std::string::npos, context);
    }
    if (const auto* drv = server.drivers().session(key)) {
        require(drv->growing_text.find(kDummySecret) == std::string::npos, context);
        for (const auto& entry : drv->transcript) {
            require(entry.text.find(kDummySecret) == std::string::npos, context);
        }
    }
}

void require_settled_redacted_transcript(engine::UnifiedServerEngine& server,
                                         Desktop& desktop, std::uint64_t session_id,
                                         const char* context) {
    require_no_raw_secret_anywhere(server, desktop, session_id, context);
    const auto* view = desktop.transcript(session_id);
    require(view != nullptr && view->streaming_text().empty(), context);

    std::string combined_ai;
    for (const auto& entry : view->committed_entries()) {
        if (entry.kind == window::TranscriptEntryKind::Ai) {
            require(entry.closed, context);
            combined_ai += entry.text;
        }
    }
    require(combined_ai.find("Pre-steer") != std::string::npos &&
                combined_ai.find("Post-steer") != std::string::npos &&
                combined_ai.find(kRedactedTag) != std::string::npos &&
                combined_ai.find(kDummySecret) == std::string::npos,
            context);

    const std::string key = std::to_string(session_id);
    const auto raw = server.store().get(sync::kKindSessionTranscript, key);
    require(raw.has_value(), context);
    const std::string bytes(reinterpret_cast<const char*>(raw->value.data()), raw->value.size());
    require(bytes.find(kRedactedTag) != std::string::npos &&
                bytes.find(kDummySecret) == std::string::npos,
            context);
}

void test_desktop_steer_redaction(const char* repo_root) {
    Scratch state("nexus-steer-redact");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":true}]})");

    unsigned turn1_sends = 0;
    unsigned steer_sends = 0;
    std::string peer_steer_uuid;

    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kPrompt1) != std::string_view::npos) {
            ++turn1_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sr-m1"}}})",
                make_text_delta("Pre-steer token=DUMMY_STEER_"),
            };
        }
        if (line.find(kPeerBody) != std::string_view::npos) {
            ++steer_sends;
            const auto pos = line.find(R"("uuid":")");
            if (pos != std::string_view::npos) {
                const auto start = pos + 8;
                const auto end = line.find('"', start);
                if (end != std::string_view::npos) {
                    peer_steer_uuid.assign(line.substr(start, end - start));
                }
            }
            return {};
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b804";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);
        require(server.shared_redactor() != nullptr, "shared redactor initialized");
        server.shared_redactor()->add_secret_view(kSecretName, kDummySecret);

        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha primary session provisioned");

        // 1. Submit Turn 1; pre-steer chunk 1 splits the dummy secret mid-token.
        desktop.type_and_submit(alpha, kPrompt1);
        require(turn1_sends == 1u && host.spawned_specs().size() == 1u,
                "turn 1 launched alpha once");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && st1->streaming_text().find("Pre-steer") != std::string::npos &&
                    st1->streaming_text().find("DUMMY_STEER_") == std::string::npos,
                "pre-steer split chunk 1 held back secret prefix while streaming benign prefix");
        require_no_raw_secret_anywhere(server, desktop, alpha_id,
                                       "no raw secret leaked after pre-steer chunk 1");

        // Pre-steer chunk 2 completes the split secret -> replaced live with <STEER_TOKEN>.
        host.enqueue_stdout("alpha", make_text_delta("SECRET_888777666555 ok."));
        require(desktop.pump_until([&] {
                    const auto* st = desktop.transcript(alpha_id);
                    return st && st->streaming_text().find(kRedactedTag) != std::string::npos;
                }),
                "pre-steer split chunk 2 flushed <STEER_TOKEN> live");
        require_no_raw_secret_anywhere(server, desktop, alpha_id,
                                       "no raw secret leaked after pre-steer chunk 2");
        desktop.verify_render_clean();

        // 2. While Turn 1 is STILL OPEN, send peer bus steer beta -> alpha.
        bus::SendRequest sreq;
        sreq.from_ai = "beta";
        sreq.to = "alpha";
        sreq.subject = kPeerSubject;
        sreq.body = kPeerBody;
        require(server.bus().send(sreq).status.ok, "peer bus send beta -> alpha succeeded");
        require(desktop.pump_until([&] {
                    (void)server.tick_bus();
                    return steer_sends == 1u && !peer_steer_uuid.empty();
                }),
                "peer steer delivered to alpha's open turn with command uuid");

        // Emit pre-steer boundary result (keeps open_turn == 1 while awaiting command_lifecycle).
        enqueue_completion(host, "alpha", "",
                           std::string("Pre-steer token=") + kDummySecret + " ok.");
        desktop.pump();
        const auto* mid_drv = server.drivers().session(alpha_sid);
        require(mid_drv && mid_drv->open_turn == 1,
                "pre-steer boundary kept turn 1 open awaiting steer command_lifecycle");
        require_no_raw_secret_anywhere(server, desktop, alpha_id,
                                       "no raw secret leaked at pre-steer boundary");

        // 3. Emit command_lifecycle started -> split-chunk post-steer redacted text -> completed -> result.
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"started","command_uuid":")") +
                peer_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sr-steer"}}})");
        host.enqueue_stdout("alpha", make_text_delta("Post-steer key=DUMMY_STEER_SEC"));
        desktop.pump();
        require_no_raw_secret_anywhere(server, desktop, alpha_id,
                                       "no raw secret leaked after post-steer split chunk 1");

        host.enqueue_stdout("alpha", make_text_delta("RET_888777666555 done."));
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"command_lifecycle","state":"completed","command_uuid":")") +
                peer_steer_uuid + R"("})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"result","subtype":"success","is_error":false,"result":"Post-steer key=)") +
                kDummySecret + R"( done."})");

        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* v = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 2 &&
                           v && v->streaming_text().empty() &&
                           v->committed_entries().size() == 3;
                }),
                "post-steer command_lifecycle turn settled cleanly");
        desktop.verify_render_clean();
        require_settled_redacted_transcript(
            server, desktop, alpha_id,
            "settled transcript and store contain <STEER_TOKEN> and zero raw secret");
    }

    // 4. Full server + desktop reopen -> redacted transcript persists verbatim, zero raw secret, zero replay.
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
        require_settled_redacted_transcript(
            server, desktop, alpha_id,
            "reopened transcript and store contain <STEER_TOKEN> and zero raw secret");
        require(turn1_sends == 1u && steer_sends == 1u && host.spawned_specs().size() == 1u,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2 || !argv[1] || argv[1][0] == '\0') {
            throw std::runtime_error("usage: app_engine_desktop_steer_redaction_test <repo-root>");
        }
        test_desktop_steer_redaction(argv[1]);
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
    std::cout << "app_engine_desktop_steer_redaction_test: PASS\n";
    return 0;
}
