#include "desktop_test_harness.h"

#include <cstdint>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace fs = std::filesystem;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_fixture;

constexpr char kPrompt1[] = "Start a long answer that will be interrupted";
constexpr char kPartial1Final[] = "Partial answer before interrupt.";
constexpr char kPrompt2[] = "Now give a clean follow-up answer";
constexpr char kPrefix2[] = "Clean ";
constexpr char kAnswer2[] = "Clean follow-up completed.";

void verify_both_turns(const Desktop& desktop, std::uint64_t alpha_id) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), "settled transcript has no streaming row");
    const auto& entries = view->committed_entries();
    require(entries.size() == 4u, "exact 4 chronological entries (2 turns, zero duplicates)");
    require(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == kPrompt1,
            "entry 0 is turn 1 prompt");
    require(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed &&
                entries[1].text.find(kPartial1Final) != std::string::npos,
            "entry 1 is sealed turn 1 partial");
    require(entries[2].kind == window::TranscriptEntryKind::Person && entries[2].text == kPrompt2,
            "entry 2 is turn 2 prompt");
    require(entries[3].kind == window::TranscriptEntryKind::Ai && entries[3].closed &&
                entries[3].text == kAnswer2,
            "entry 3 is completed turn 2 reply");
}

void test_mid_turn_interrupt_and_continuation(const char* repo_root) {
    Scratch state;
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_fixture(config_dir / "ais.json",
                  R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");
    const auto binary = (state.path.root_path() / "fixture/bin/claude").generic_string();
    write_fixture(config_dir / "driver-launch.json",
                  R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");
    nexus::app::test::store_claude_fixture_tokens(config_dir);

    unsigned sends = 0;
    unsigned interrupts = 0;
    drivers::MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        if (line.find("\"control_request\"") != std::string_view::npos &&
            line.find("\"interrupt\"") != std::string_view::npos) {
            ++interrupts;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})",
                R"({"type":"result","subtype":"success","is_error":false,"result":"Partial answer before interrupt."})",
            };
        }
        if (line.find(kPrompt1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"int-m1"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Partial answer before interrupt. "}}})",
            };
        }
        if (line.find(kPrompt2) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"int-m2"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Clean "}}})",
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ff";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        require(alpha_id != 0, "alpha primary session provisioned");

        // 1. Submit turn 1 and observe partial streaming text while open_turn == 1 & cursor is active.
        desktop.type_and_submit(alpha, kPrompt1);
        require(sends == 1 && host.spawned_specs().size() == 1, "turn 1 submitted once");
        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            desktop.pump(2);
            const auto* st = desktop.transcript(alpha_id);
            if (st && is_visible_stream_prefix(st->streaming_text(), "Partial answer before interrupt. ")) break;
        }
        {
            const auto* snap = server.drivers().session(std::to_string(alpha_id));
            require(snap != nullptr && snap->open_turn == 1u, "turn 1 is open on server");
            const auto* st = desktop.transcript(alpha_id);
            require(st != nullptr && is_visible_stream_prefix(st->streaming_text(), "Partial answer before interrupt. "),
                    "turn 1 partial streaming text visible");
            require(desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Pulse,
                    "cursor is pulsing (busy) during open turn 1");
        }

        // 2. Trigger mid-turn interrupt via DriverSessionManager::stop_open_turn.
        require(server.drivers().stop_open_turn(std::to_string(alpha_id)).is_ok(),
                "stop_open_turn succeeded");
        require(interrupts == 1, "mock driver received control_request interrupt");
        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            desktop.pump(2);
            const auto* snap = server.drivers().session(std::to_string(alpha_id));
            if (snap && snap->open_turn == 0u &&
                desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey) {
                break;
            }
        }
        {
            const auto* snap = server.drivers().session(std::to_string(alpha_id));
            require(snap != nullptr && snap->open_turn == 0u, "open_turn returned to 0 after interrupt");
            require(desktop.shell().cursor_for_session(alpha_id).state().look == sync::CursorLook::Grey,
                    "cursor returned to Grey (idle) after interrupt");
            const auto* view = desktop.transcript(alpha_id);
            require(view != nullptr && view->streaming_text().empty(),
                    "streaming row cleared after interrupt sealed partial");
            require(view->committed_entries().size() == 2u &&
                        view->committed_entries()[1].closed &&
                        view->committed_entries()[1].text.find(kPartial1Final) != std::string::npos,
                    "partial text sealed cleanly in transcript");
            require(sends == 1, "interrupt triggered zero silent prompt replay");
        }

        // 3. Immediately submit turn 2 via desktop composer -> stream & settle cleanly.
        desktop.type_and_submit(alpha, kPrompt2);
        require(sends == 2 && host.spawned_specs().size() == 1,
                "turn 2 submitted on same driver process without respawn");
        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            desktop.pump(2);
            const auto* st = desktop.transcript(alpha_id);
            if (st && is_visible_stream_prefix(st->streaming_text(), kPrefix2)) break;
        }
        {
            const auto* st = desktop.transcript(alpha_id);
            require(st != nullptr && is_visible_stream_prefix(st->streaming_text(), kPrefix2),
                    "turn 2 partial streaming text visible");
        }
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"follow-up completed."}}})");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout_all(
            R"({"type":"result","subtype":"success","is_error":false,"result":"Clean follow-up completed."})");
        desktop.pump(10);

        verify_both_turns(desktop, alpha_id);
    }

    // 4. Full server + desktop reopen: both turns persist verbatim with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);

        Desktop reopened(server, config);
        const auto alpha = reopened.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened server retained alpha session_id");
        reopened.select(alpha);
        verify_both_turns(reopened, alpha_id);

        const auto* durable = server.drivers().session(std::to_string(alpha_id));
        require(durable != nullptr && durable->open_turn == 0u && durable->next_turn == 3u &&
                    durable->transcript.size() == 4u,
                "durable driver store retained both turns across reopen");
        require(sends == 2 && interrupts == 1 && host.spawned_specs().size() == 1,
                "reopen did not replay prompts or respawn driver");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_mid_turn_interrupt_and_continuation(argv[1]);
        std::cout << "app_engine_desktop_turn_interrupt_test: PASS\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
