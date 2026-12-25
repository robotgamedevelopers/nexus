#include "desktop_test_harness.h"

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
using nexus::app::test::Desktop;
using nexus::app::test::PerSessionMockHost;
using nexus::app::test::Scratch;
using nexus::app::test::is_visible_stream_prefix;
using nexus::app::test::require;
using nexus::app::test::wait_for_stream;
using nexus::app::test::write_roster_fixtures;

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(static_cast<char>(c)); break;
        }
    }
    return out;
}

std::string make_escaped_delta(std::string_view delta) {
    return std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") +
           json_escape(delta) + R"("}}})";
}

void enqueue_escaped_completion(PerSessionMockHost& host,
                                const std::string& seat,
                                std::string_view tail_delta,
                                std::string_view full_answer) {
    host.enqueue_stdout(seat, make_escaped_delta(tail_delta));
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout(
        seat, R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout(
        seat, std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
                  json_escape(full_answer) + R"("})");
}

void require_verbatim_turn(const Desktop& desktop,
                           std::uint64_t alpha_id,
                           std::string_view expected_prompt,
                           std::string_view expected_reply,
                           const char* context) {
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), context);
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 &&
                entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == expected_prompt &&
                entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == expected_reply,
            context);
}

void test_desktop_multiline_composer(const char* repo_root) {
    Scratch state("nexus-multiline");
    (void)write_roster_fixtures(
        state.path,
        R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})");

    const std::string line1 = R"(Check "quoted" path C:\path\to\file and {"k":[1,2]})";
    const std::string pasted_block = "```cpp\nint x = 1; // \"a\\b\"\n```";
    const std::string expected_prompt = line1 + "\n" + pasted_block;
    const std::string escaped_expected_prompt = json_escape(expected_prompt);

    const std::string reply_partial = "Rendered summary for $\\alpha + \\beta = \\gamma$:\n\n";
    const std::string reply_tail =
        "```cpp\nint y = x + 1;\n```\n\n"
        "| col1 | col2 |\n"
        "| --- | --- |\n"
        "| \"a\\b\" | caf\xC3\xA9 \xF0\x9F\x9A\x80 |\n\n"
        "Unicode check: caf\xC3\xA9 \xE2\x80\x94 na\xC3\xAFve \xE2\x80\x94 \xF0\x9F\x9A\x80";
    const std::string full_reply = reply_partial + reply_tail;

    unsigned sends = 0;
    bool received_exact_escaped_prompt = false;
    PerSessionMockHost host([&](const std::string& seat, std::string_view line) -> std::vector<std::string> {
        if (seat != "alpha") return {};
        if (line.find(escaped_expected_prompt) != std::string_view::npos) {
            ++sends;
            received_exact_escaped_prompt = true;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"ml-m1"}}})",
                make_escaped_delta(reply_partial),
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7fa";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("open server: " + opening.what);

        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        require(alpha_id != 0, "alpha primary session provisioned");
        desktop.select(alpha);

        // 1. Type line 1, insert newline via Shift+Enter, paste code fence block with embedded \n.
        {
            ci::Input t1;
            t1.kind = ci::InputKind::text;
            t1.text = line1;
            desktop.window().route_input(t1);

            ci::Input shift_enter;
            shift_enter.kind = ci::InputKind::key_down;
            shift_enter.key_sym = 13;
            shift_enter.modifiers = ci::mod::shift;
            desktop.window().route_input(shift_enter);
            desktop.pump();
            require(sends == 0, "Shift+Enter inserted newline without submitting");

            ci::Input t2;
            t2.kind = ci::InputKind::text;
            t2.text = pasted_block;
            desktop.window().route_input(t2);
            require(desktop.shell().draft_for_session(alpha_id).text == expected_prompt,
                    "multi-line draft preserved quotes, backslashes, JSON, and Markdown fences verbatim");
            desktop.verify_render_clean();
        }

        // 2. Submit via plain Enter -> verify exact uncorrupted string reaches mock driver.
        {
            ci::Input enter;
            enter.kind = ci::InputKind::key_down;
            enter.key_sym = 13;
            nexus::app::test::send_with_enter(desktop.window(), enter);
            desktop.pump();
            require(desktop.shell().draft_for_session(alpha_id).text.empty(),
                    "submitting multi-line prompt cleared draft");
        }

        require(sends == 1 && received_exact_escaped_prompt && host.spawned_specs().size() == 1,
                "exact uncorrupted multi-line/special-char prompt reached alpha mock driver");

        // 3. Observe rich Markdown + math + table + Unicode reply streaming & settling cleanly.
        const auto* st = wait_for_stream(desktop, alpha_id);
        require(st && is_visible_stream_prefix(st->streaming_text(), reply_partial),
                "rich partial reply streamed cleanly");
        desktop.verify_render_clean();

        enqueue_escaped_completion(host, "alpha", reply_tail, full_reply);
        desktop.pump();
        desktop.verify_render_clean();
        require_verbatim_turn(desktop, alpha_id, expected_prompt, full_reply,
                              "settled prompt and rich Markdown/math/table/Unicode reply matched verbatim");
    }

    // 4. Full server + desktop reopen on same state_dir -> byte-for-byte persistence, zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopen server: " + opening.what);
        Desktop desktop(server, config);
        desktop.verify_render_clean();

        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        require_verbatim_turn(desktop, alpha_id, expected_prompt, full_reply,
                              "reopened desktop preserved multi-line prompt and rich reply byte-for-byte");
        require(sends == 1 && host.spawned_specs().size() == 1,
                "reopen caused zero duplicate sends or driver relaunches");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_desktop_multiline_composer(argv[1]);
        std::cout << "desktop multi-line special-char composer, rich Markdown/math/table/Unicode reply, and reopen passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
