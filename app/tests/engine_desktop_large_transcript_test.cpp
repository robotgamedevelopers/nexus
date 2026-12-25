// Standalone behavioral acceptance test: Mock Desktop Multi-Turn Large Streaming
// + Multi-Byte UTF-8 + Multi-Chunk Snapshot Reconnect & Reopen Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. 6 consecutive turns on alpha:
//      - Turn 1: multi-byte UTF-8 prompt & streaming reply ("café 🚀 日本語 — π ≈ 3.14" in 4 chunks)
//      - Turn 2: large ~32 KiB streaming reply (16 x 2 KiB chunks) exercising multi-chunk sync & render
//      - Turns 3..6: 4 rapid back-to-back turns verifying exact ordering and zero duplicate entries
//   2. Mid-session window disconnect + reconnect forcing a multi-chunk full snapshot of the 32 KiB+ transcript
//   3. Full server + desktop reopen preserving all 12 entries byte-for-byte with zero duplicates & zero replay
#include "app/engine/engine.h"
#include "claude_token_fixture.h"
#include "desktop_send.h"
#include "desktop_stream_wait.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace {

using namespace nexus::app;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

int g_checks = 0;

void require(bool ok, const char* message) {
    ++g_checks;
    if (!ok) throw std::runtime_error(message);
}

class Scratch {
public:
    Scratch() {
        const auto base = fs::temp_directory_path();
#if !defined(_WIN32)
        std::string tmpl = (base / "nexus-large-tx-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        require(made != nullptr, "cannot create mkdtemp scratch directory");
        path = made;
#else
        path = base / "nexus-large-tx-win";
        fs::create_directories(path);
#endif
    }
    ~Scratch() {
        std::error_code error;
        if (!path.empty()) fs::remove_all(path, error);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    fs::path path;
};

void write_fixture(const fs::path& path, std::string_view contents) {
    std::ofstream out(path);
    out << contents;
    out.close();
    require(static_cast<bool>(out), "cannot write synthetic fixture");
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 16u);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else out.push_back(c);
    }
    return out;
}

class Desktop {
public:
    Desktop(engine::UnifiedServerEngine& server, const engine::EngineConfig& config)
        : server_(server), window_(config) {
        sync::ServerOptions options;
        options.expose_kind = [](std::string_view kind) {
            return kind == "roster" || kind == sync::kKindSessionCursor ||
                   kind == sync::kKindSessionStatus || kind == sync::kKindSessionTranscript ||
                   kind == sync::kKindSessionPromptQueue;
        };
        require(server_.start_sync_channel(link_.server_side(), std::move(options)).ok(),
                "start local WindowSync server");
        require(window_.open(&link_.window_side()).ok(), "open desktop window engine");
        pump();
        require(window_.window_sync()->ready(), "desktop WindowSync became ready");
    }
    ~Desktop() { server_.stop_sync_channel(); }

    void pump(unsigned rounds = 10) {
        for (unsigned round = 0; round < rounds; ++round) {
            server_.pump_sync();
            require(window_.render_surface_rgba("scripts/sprint/dashboard.star", "build_sprint_dashboard",
                                                "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                    "render desktop frame");
        }
    }

    window::TabState tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return t;
        }
        throw std::runtime_error("configured AI tab did not appear: " + std::string(title));
    }

    void select(const window::TabState& t) {
        auto& sh = window_.shell();
        require(sh.select_tab(t.tab_id, 0).is_ok(), "select AI tab");
        pump();
        require(sh.focused_composer_session() == t.session_id, "selected AI composer owns focus");
    }

    void type_and_submit(const window::TabState& t, std::string_view prompt) {
        auto& sh = window_.shell();
        select(t);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        require(sh.draft_for_session(t.session_id).text == prompt, "typed text reached draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        nexus::app::test::send_with_enter(window_, enter);
        pump();
        require(sh.draft_for_session(t.session_id).text.empty(), "accepted command cleared draft");
    }

    const window::SessionTranscript* transcript(std::uint64_t id) const {
        return window_.shell().find_transcript_for_session(id);
    }

private:
    engine::UnifiedServerEngine& server_;
    sync::MemoryChannelPair link_;
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

void emit_stream_delta(drivers::MockProcessHost& host, std::string_view chunk) {
    host.enqueue_stdout_all(
        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")" +
        json_escape(chunk) + R"("}}})");
}

void emit_turn_finish(drivers::MockProcessHost& host, std::string_view full_answer) {
    host.enqueue_stdout_all(
        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout_all(
        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout_all(
        R"({"type":"result","subtype":"success","is_error":false,"result":")" +
        json_escape(full_answer) + R"("})");
}

void verify_all_entries(const Desktop& desktop,
                        std::uint64_t sid,
                        const std::vector<std::string>& prompts,
                        const std::vector<std::string>& answers) {
    require(prompts.size() == answers.size(), "prompt/answer vector size match");
    const auto* view = desktop.transcript(sid);
    require(view != nullptr, "transcript exists");
    require(view->streaming_text().empty(), "no leftover streaming text after settled turns");
    const auto& entries = view->committed_entries();
    require(entries.size() == prompts.size() * 2u, "exact 2*N committed entries with zero duplicates");
    for (std::size_t i = 0; i < prompts.size(); ++i) {
        const auto& p_entry = entries[i * 2u];
        const auto& a_entry = entries[i * 2u + 1u];
        require(p_entry.kind == window::TranscriptEntryKind::Person && p_entry.text == prompts[i],
                "person entry matches prompt verbatim");
        require(a_entry.kind == window::TranscriptEntryKind::Ai && a_entry.closed && a_entry.text == answers[i],
                "ai entry matches answer verbatim");
    }
}

void test_large_utf8_multi_turn_and_reopen(const char* repo_root) {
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

    // Prepare 6 turns:
    //   Turn 0: Multi-byte UTF-8 prompt & 4-chunk streaming reply
    //   Turn 1: Large ~32 KiB streaming reply (16 x 2 KiB chunks)
    //   Turns 2..5: 4 rapid back-to-back turns
    const std::string utf8_prompt = "Prompt UTF-8: caf\xC3\xA9 \xF0\x9F\x9A\x80 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E";
    const std::vector<std::string> utf8_chunks = {
        "caf\xC3\xA9 ",
        "\xF0\x9F\x9A\x80 ",
        "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xE2\x80\x94 ",
        "\xCF\x80 \xE2\x89\x88 3.14",
    };
    const std::string utf8_answer =
        "caf\xC3\xA9 \xF0\x9F\x9A\x80 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xE2\x80\x94 \xCF\x80 \xE2\x89\x88 3.14";

    std::vector<std::string> large_chunks;
    std::string large_answer;
    large_answer.reserve(32768u);
    for (std::size_t c = 0; c < 16u; ++c) {
        std::string chunk = "[chunk-" + std::to_string(c) + ":";
        chunk.append(2048u - chunk.size() - 1u, static_cast<char>('a' + (c % 26u)));
        chunk.push_back(']');
        require(chunk.size() == 2048u, "each large chunk is 2 KiB");
        large_answer += chunk;
        large_chunks.push_back(std::move(chunk));
    }
    require(large_answer.size() == 32768u, "large answer is exactly 32 KiB");

    const std::vector<std::string> prompts = {
        utf8_prompt,
        "Generate 32 KiB streaming reply",
        "Rapid turn 3",
        "Rapid turn 4",
        "Rapid turn 5",
        "Rapid turn 6",
    };
    const std::vector<std::string> answers = {
        utf8_answer,
        large_answer,
        "Rapid answer 3",
        "Rapid answer 4",
        "Rapid answer 5",
        "Rapid answer 6",
    };

    unsigned sends = 0;
    drivers::MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        // Count each incoming user prompt line and emit message_start immediately.
        if (line.find("\"type\":\"user\"") == std::string_view::npos &&
            line.find(prompts[0]) == std::string_view::npos &&
            line.find(prompts[1]) == std::string_view::npos &&
            line.find("Rapid turn ") == std::string_view::npos) {
            return {};
        }
        const unsigned idx = sends++;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"m-)" +
            std::to_string(idx) + R"("}}})",
        };
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7dd";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

        // Session 1: Run all 6 consecutive turns.
        {
            Desktop desktop(server, config);
            const auto alpha = desktop.tab("alpha");
            alpha_id = alpha.session_id;
            require(alpha_id != 0, "alpha primary session provisioned");

            // Turn 0: Multi-byte UTF-8 streamed in 4 chunks.
            desktop.type_and_submit(alpha, prompts[0]);
            require(sends == 1, "turn 1 sent");
            std::string accum;
            for (std::size_t ci = 0; ci < utf8_chunks.size(); ++ci) {
                emit_stream_delta(host, utf8_chunks[ci]);
                accum += utf8_chunks[ci];
                const window::SessionTranscript* st = nullptr;
                for (unsigned attempt = 0; attempt < 32; ++attempt) {
                    desktop.pump(2);
                    st = desktop.transcript(alpha_id);
                    if (ci + 1u < utf8_chunks.size()) {
                        if (st && nexus::app::test::is_visible_stream_prefix(st->streaming_text(), accum)) break;
                    } else {
                        if (st && st->streaming_text().rfind("caf\xC3\xA9 \xF0\x9F\x9A\x80 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E", 0) == 0) break;
                    }
                }
                require(st != nullptr, "streaming transcript present during UTF-8 chunks");
                if (ci + 1u < utf8_chunks.size()) {
                    require(nexus::app::test::is_visible_stream_prefix(st->streaming_text(), accum), "UTF-8 partial stream matches");
                } else {
                    require(st->streaming_text().rfind("caf\xC3\xA9 \xF0\x9F\x9A\x80 \xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E", 0) == 0,
                            "UTF-8 streaming prefix intact before turn finish");
                }
            }
            emit_turn_finish(host, answers[0]);
            desktop.pump();

            // Turn 1: Large 32 KiB streamed in 16 x 2 KiB chunks.
            desktop.type_and_submit(alpha, prompts[1]);
            require(sends == 2, "turn 2 sent");
            for (std::size_t c = 0; c < large_chunks.size(); ++c) {
                emit_stream_delta(host, large_chunks[c]);
                if (c % 4u == 3u) desktop.pump(8);
            }
            emit_turn_finish(host, answers[1]);
            desktop.pump(12);

            // Turns 2..5: 4 rapid back-to-back turns.
            for (std::size_t t = 2u; t < prompts.size(); ++t) {
                desktop.type_and_submit(alpha, prompts[t]);
                require(sends == static_cast<unsigned>(t + 1u), "rapid turn sent");
                emit_stream_delta(host, answers[t]);
                emit_turn_finish(host, answers[t]);
                desktop.pump();
            }

            verify_all_entries(desktop, alpha_id, prompts, answers);
            require(sends == 6 && host.spawned_specs().size() == 1,
                    "all 6 turns ran on 1 driver process");
        }

        // Mid-session disconnect + reconnect on the SAME live server: forces multi-chunk full snapshot!
        {
            Desktop reconnected(server, config);
            const auto alpha = reconnected.tab("alpha");
            require(alpha.session_id == alpha_id, "reconnected window retained alpha session_id");
            reconnected.select(alpha);
            verify_all_entries(reconnected, alpha_id, prompts, answers);
            require(sends == 6 && host.spawned_specs().size() == 1,
                    "mid-session reconnect did not replay or respawn");
        }
    }

    // Full server + desktop reopen on the same state_dir.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);

        Desktop reopened(server, config);
        const auto alpha = reopened.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened server retained alpha session_id");
        reopened.select(alpha);
        verify_all_entries(reopened, alpha_id, prompts, answers);

        const auto* durable = server.drivers().session(std::to_string(alpha_id));
        require(durable && durable->open_turn == 0 && durable->next_turn == 7 &&
                    durable->transcript.size() == 12u,
                "durable driver store retained all 12 entries across reopen");
        require(sends == 6 && host.spawned_specs().size() == 1,
                "full reopen did not replay any prompt or respawn driver");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_large_utf8_multi_turn_and_reopen(argv[1]);
        std::cout << "app_engine_desktop_large_transcript_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
