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

constexpr char kTurn1Prompt[] = "Turn 1 on m1/low.";
constexpr char kTurn1Partial[] = "Turn 1 partial ";
constexpr char kTurn1Suffix[] = "answer.";
constexpr char kTurn1Answer[] = "Turn 1 partial answer.";
constexpr char kTurn2Prompt[] = "Turn 2 on m2/max.";
constexpr char kTurn2Partial[] = "Turn 2 partial ";
constexpr char kTurn2Suffix[] = "answer.";
constexpr char kTurn2Answer[] = "Turn 2 partial answer.";

void require_full_transcript(const Desktop& desktop, std::uint64_t id, const char* context) {
    const auto* view = desktop.transcript(id);
    require(view && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 4, context);
    require(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == kTurn1Prompt, context);
    require(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed && entries[1].text == kTurn1Answer, context);
    require(entries[2].kind == window::TranscriptEntryKind::Person && entries[2].text == kTurn2Prompt, context);
    require(entries[3].kind == window::TranscriptEntryKind::Ai && entries[3].closed && entries[3].text == kTurn2Answer, context);
}

void test_model_effort_switch_across_turns_and_reopen(const char* repo_root) {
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

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(kTurn1Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"me-t1"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn1Partial + R"("}}})",
            };
        }
        if (line.find(kTurn2Prompt) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"me-t2"}}})",
                std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn2Partial + R"("}}})",
            };
        }
        return {};
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b801";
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
        const std::string alpha_sid = std::to_string(alpha_id);
        require(alpha_id != 0, "alpha has a valid primary session");

        // 1. Set initial model/effort ("m1" / "low") via desktop composer slash command, then complete turn 1.
        desktop.type_and_submit(alpha, "/model m1 low");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* row = desktop.shell().agents_for_session(alpha_id);
                    return drv && drv->config.model == "m1" && drv->config.effort == "low" &&
                           row && row->parent_model == "m1" && row->parent_effort == "low" &&
                           drv->transcript.empty() &&
                           view && view->committed_entries().empty() && view->streaming_text().empty();
                }),
                "initial /model m1 low updated driver and window settings silently");
        require(sends == 0 && host.spawned_specs().empty(),
                "slash command did not spawn driver or send prompt");

        desktop.type_and_submit(alpha, kTurn1Prompt);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return sends == 1 && view && view->streaming_text().find("Turn 1 ") != std::string::npos;
                }),
                "turn 1 streamed partial text on m1/low");

        host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn1Suffix + R"("}}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn1Answer + R"("})");

        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 2 &&
                           view->committed_entries()[1].text == kTurn1Answer;
                }),
                "turn 1 completed cleanly on m1/low");

        // 2. Reconfigure model/effort live via desktop composer (/model m2 high, /effort max), then run turn 2.
        desktop.type_and_submit(alpha, "/model m2 high");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* row = desktop.shell().agents_for_session(alpha_id);
                    return drv && drv->config.model == "m2" && drv->config.effort == "high" &&
                           row && row->parent_model == "m2" && row->parent_effort == "high" &&
                           drv->transcript.size() == 2 && view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Answer;
                }),
                "live /model m2 high updated driver config cleanly");

        desktop.type_and_submit(alpha, "/effort max");
        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    const auto* row = desktop.shell().agents_for_session(alpha_id);
                    return drv && drv->config.model == "m2" && drv->config.effort == "max" &&
                           row && row->parent_model == "m2" && row->parent_effort == "max" &&
                           drv->transcript.size() == 2 && view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 2 &&
                           view->committed_entries()[0].text == kTurn1Prompt &&
                           view->committed_entries()[1].text == kTurn1Answer;
                }),
                "live /effort max updated effort cleanly while keeping model m2");
        require(sends == 1, "live slash reconfigurations did not send prompts to driver");

        desktop.type_and_submit(alpha, kTurn2Prompt);
        require(desktop.pump_until([&] {
                    const auto* view = desktop.transcript(alpha_id);
                    return sends == 2 && view && view->streaming_text().find("Turn 2 ") != std::string::npos;
                }),
                "turn 2 streamed partial text on m2/max");

        host.enqueue_stdout("alpha", std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") + kTurn2Suffix + R"("}}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout("alpha", R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout("alpha", std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") + kTurn2Answer + R"("})");

        require(desktop.pump_until([&] {
                    const auto* drv = server.drivers().session(alpha_sid);
                    const auto* view = desktop.transcript(alpha_id);
                    return drv && drv->open_turn == 0 && drv->next_turn == 3 &&
                           view && view->streaming_text().empty() &&
                           view->committed_entries().size() == 4;
                }),
                "turn 2 completed cleanly while preserving turn 1 transcript");
        require(sends == 2 && host.spawned_specs().size() == 1,
                "both turns ran on the same live driver with exact send count");
        require_full_transcript(desktop, alpha_id,
                                "live transcript matches exact 4-entry order across model/effort switches");
    }

    // 3. Full server + desktop reopen: updated model/effort ("m2"/"max") and all 4 entries survive verbatim.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);

        const auto* settings = desktop.shell().agents_for_session(alpha_id);
        require(settings && settings->parent_model == "m2" && settings->parent_effort == "max",
                "reopened window received m2/max");
        require_full_transcript(desktop, alpha_id,
                                "reopened window transcript preserved both turns verbatim without setting notices");
        const auto* durable = server.drivers().session(std::to_string(alpha_id));
        require(durable && durable->open_turn == 0 && durable->next_turn == 3 &&
                    durable->config.model == "m2" && durable->config.effort == "max" &&
                    durable->transcript.size() == 4,
                "reopened driver store preserved updated model/effort (m2/max) and all 4 transcript items");
        require(sends == 2 && host.spawned_specs().size() == 1,
                "reopen did not replay turn 1 or turn 2");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_model_effort_switch_across_turns_and_reopen(argv[1]);
        std::cout << "desktop model/effort switch across turns and reopen: 3/3 phases passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
