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
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::make_text_delta;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_roster_fixtures;

// Synthetic dummy string only (never a real credential).
constexpr char kDummySecret[] = "DUMMY_TOOL_SECRET_555444333222";
constexpr char kSecretName[] = "TOOL_TOKEN";
constexpr char kRedactedTag[] = "<TOOL_TOKEN>";
constexpr char kPrompt1[] = "Run tool and summarize token status.";

std::size_t count_occurrences(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return 0;
    std::size_t count = 0;
    std::size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string_view::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

bool bytes_contain(const store::Bytes& bytes, std::string_view needle) {
    std::string_view view(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    return view.find(needle) != std::string_view::npos;
}

void require_no_raw_secret_anywhere(engine::UnifiedServerEngine& server,
                                    Desktop& desktop,
                                    std::uint64_t alpha_id,
                                    const char* context) {
    const std::string sid = std::to_string(alpha_id);
    if (const auto* tx = desktop.transcript(alpha_id)) {
        require(tx->streaming_text().find(kDummySecret) == std::string::npos, context);
        for (const auto& e : tx->committed_entries()) {
            require(e.text.find(kDummySecret) == std::string::npos, context);
        }
    }
    if (const auto rec = server.store().get(sync::kKindSessionTranscript, sid)) {
        require(!bytes_contain(rec->value, kDummySecret), context);
    }
    if (desktop.window_sync()) {
        if (const auto wrec = desktop.window_sync()->get(sync::kKindSessionTranscript, sid)) {
            require(!bytes_contain(wrec->value, kDummySecret), context);
        }
    }
    if (const auto drec = server.store().get(drivers::DriverSessionManager::kSessionKind, sid)) {
        require(!bytes_contain(drec->value, kDummySecret), context);
    }
}

void require_settled_redacted_transcript(engine::UnifiedServerEngine& server,
                                         Desktop& desktop,
                                         std::uint64_t alpha_id,
                                         const char* context) {
    require_no_raw_secret_anywhere(server, desktop, alpha_id, context);
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() >= 2 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == kPrompt1,
            context);
    std::string combined_ai;
    for (std::size_t i = 1; i < entries.size(); ++i) {
        if (entries[i].kind == window::TranscriptEntryKind::Ai) {
            combined_ai += entries[i].text;
        }
    }
    require(combined_ai.find("Before tool token=") != std::string::npos &&
                combined_ai.find("After tool key=") != std::string::npos &&
                combined_ai.find("finished.") != std::string::npos &&
                count_occurrences(combined_ai, kRedactedTag) >= 2 &&
                combined_ai.find(kDummySecret) == std::string::npos,
            context);
}

void test_desktop_tool_call_redaction(const char* repo_root) {
    Scratch state("nexus-tool-redact");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    unsigned sends = 0;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat == "alpha" && line.find(kPrompt1) != std::string_view::npos) {
            ++sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcr-m1"}}})",
                make_text_delta("Before tool token=DUMMY_TOOL_"),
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b801";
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
        require(alpha_id != 0, "alpha primary session provisioned");

        // 1. Submit Turn 1; pre-tool chunk 1 splits the dummy secret mid-token.
        desktop.type_and_submit(alpha, kPrompt1);
        require(sends == 1 && host.spawned_specs().size() == 1, "turn 1 launched alpha once");
        const auto* st1 = wait_for_stream(desktop, alpha_id);
        require(st1 && st1->streaming_text().find("Before tool") != std::string::npos &&
                    st1->streaming_text().find("DUMMY_TOOL_") == std::string::npos,
                "pre-tool split chunk 1 held back secret prefix while streaming benign prefix");
        require_no_raw_secret_anywhere(server, desktop, alpha_id,
                                       "no raw secret leaked after pre-tool chunk 1");

        // Pre-tool chunk 2 completes the split secret -> replaced with <TOOL_TOKEN>.
        host.enqueue_stdout("alpha", make_text_delta("SECRET_555444333222 done. "));
        require(desktop.pump_until([&] {
                    const auto* st = desktop.transcript(alpha_id);
                    return st && st->streaming_text().find(kRedactedTag) != std::string::npos;
                }),
                "pre-tool split chunk 2 flushed <TOOL_TOKEN> live");
        require_no_raw_secret_anywhere(server, desktop, alpha_id,
                                       "no raw secret leaked after pre-tool chunk 2");
        desktop.verify_render_clean();

        // 2. Emit ToolCall + ToolResult mid-turn.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"assistant","message":{"id":"tcr-tool","content":[{"type":"tool_use","id":"toolu_red_1","name":"Bash","input":{"command":"echo check"}}]}})");
        desktop.pump();
        require_no_raw_secret_anywhere(server, desktop, alpha_id,
                                       "no raw secret leaked during tool_use");

        host.enqueue_stdout(
            "alpha",
            R"({"type":"user","message":{"content":[{"type":"tool_result","tool_use_id":"toolu_red_1","is_error":false,"content":"ok"}]}})");
        desktop.pump();
        require_no_raw_secret_anywhere(server, desktop, alpha_id,
                                       "no raw secret leaked after tool_result");

        // 3. Stream split-chunk post-tool text also containing the dummy secret, then Done.
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"tcr-m2"}}})");
        host.enqueue_stdout("alpha", make_text_delta("After tool key=DUMMY_TOOL_SEC"));
        desktop.pump();
        require_no_raw_secret_anywhere(server, desktop, alpha_id,
                                       "no raw secret leaked after post-tool chunk 1");

        host.enqueue_stdout("alpha", make_text_delta("RET_555444333222 finished."));
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout(
            "alpha",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout(
            "alpha",
            std::string(R"({"type":"result","subtype":"success","is_error":false,"result":"Before tool token=)") +
                kDummySecret + " done. After tool key=" + kDummySecret + R"( finished."})");
        desktop.pump();
        desktop.verify_render_clean();

        require_settled_redacted_transcript(
            server, desktop, alpha_id,
            "settled transcript, store, and window sync contain <TOOL_TOKEN> and zero raw secret");
    }

    // 4. Full server + desktop reopen -> redacted transcript persists verbatim, zero raw secret, zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        desktop.verify_render_clean();

        require(desktop.tab("alpha").session_id == alpha_id,
                "reopened roster retained alpha session identity");
        require_settled_redacted_transcript(
            server, desktop, alpha_id,
            "reopened transcript and store contain <TOOL_TOKEN> and zero raw secret");
        require(sends == 1 && host.spawned_specs().size() == 1,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_tool_call_redaction(argv[1]);
        std::cout << "desktop pre-tool/post-tool split secret redaction and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
