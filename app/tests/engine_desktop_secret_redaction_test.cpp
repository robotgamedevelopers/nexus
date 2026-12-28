// Standalone behavioral acceptance test: Mock Desktop Split-Chunk Streaming Secret Redaction
// & Reopen Persistence Fixture.
// Uses ONLY a synthetic dummy string ("DUMMY_SYNTHETIC_TOKEN_9876543210") — never a real credential.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Register synthetic dummy secret in UnifiedServerEngine's shared_redactor().
//   2. Submit turn 1 on alpha and stream a reply splitting the dummy secret across 3 chunks:
//      "Result: DUMMY_SYNTHETIC_", "TOKEN_987654", "3210 done." + Done.
//   3. At EVERY stage (live streaming_text(), settled WindowShell transcript, replicated
//      kKindSessionTranscript bytes, persisted driver_session store record, and after full
//      server + desktop reopen), the raw dummy secret NEVER appears anywhere while benign
//      surrounding text ("Result: " and " done.") and "<SYNTHETIC_TOKEN>" survive cleanly.
#include "app/engine/engine.h"
#include "claude_token_fixture.h"
#include "desktop_send.h"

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

constexpr char kPrompt[] = "Print the synthetic result";
constexpr char kDummySecret[] = "DUMMY_SYNTHETIC_TOKEN_9876543210";
constexpr char kChunk1[] = "Result: DUMMY_SYNTHETIC_";
constexpr char kChunk2[] = "TOKEN_987654";
constexpr char kChunk3[] = "3210 done.";
constexpr char kFullRaw[] = "Result: DUMMY_SYNTHETIC_TOKEN_9876543210 done.";
constexpr char kExpectedRedacted[] = "Result: <SYNTHETIC_TOKEN> done.";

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
        std::string tmpl = (base / "nexus-secret-redact-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        require(made != nullptr, "cannot create mkdtemp scratch directory");
        path = made;
#else
        path = base / "nexus-secret-redact-win";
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

bool bytes_contain(const store::Bytes& buf, std::string_view needle) {
    const std::string_view sv(reinterpret_cast<const char*>(buf.data()), buf.size());
    return sv.find(needle) != std::string_view::npos;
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

    void pump(unsigned rounds = 8) {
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

void emit_delta(drivers::MockProcessHost& host, std::string_view text) {
    host.enqueue_stdout_all(
        std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") +
        std::string(text) + R"("}}})");
}

void verify_redacted_everywhere(engine::UnifiedServerEngine& server,
                                const Desktop& desktop,
                                std::uint64_t alpha_id) {
    // 1. Settled WindowShell transcript
    const auto* view = desktop.transcript(alpha_id);
    require(view != nullptr && view->streaming_text().empty(), "settled window transcript present");
    const auto& entries = view->committed_entries();
    require(entries.size() == 2u, "exact 2 committed entries (prompt + redacted reply)");
    require(entries[0].kind == window::TranscriptEntryKind::Person && entries[0].text == kPrompt,
            "prompt entry preserved");
    require(entries[1].kind == window::TranscriptEntryKind::Ai && entries[1].closed,
            "ai entry settled and closed");
    require(entries[1].text.find(kDummySecret) == std::string::npos,
            "raw dummy secret NEVER appears in WindowShell transcript");
    require(entries[1].text.find("DUMMY_SYNTHETIC_") == std::string::npos,
            "secret prefix NEVER appears in WindowShell transcript");
    require(entries[1].text == kExpectedRedacted,
            "benign surrounding text and <SYNTHETIC_TOKEN> marker survived intact");

    // 2. Replicated kKindSessionTranscript raw bytes in A2 Store
    const auto tx_rec = sync::whole_transcript_record(server.store(), std::to_string(alpha_id));
    require(tx_rec.has_value(), "replicated kKindSessionTranscript record exists");
    require(!bytes_contain(tx_rec->value, kDummySecret),
            "raw dummy secret NEVER appears in kKindSessionTranscript store bytes");
    require(bytes_contain(tx_rec->value, "<SYNTHETIC_TOKEN>"),
            "redaction marker present in kKindSessionTranscript store bytes");

    // 3. Persisted driver_session store records + in-memory SessionSnapshot
    auto driver_recs = server.store().list("driver_session");
    require(!driver_recs.empty(), "driver_session store record persisted");
    const auto entry_recs = server.store().list(drivers::kTranscriptEntryKind);
    require(!entry_recs.empty(), "its transcript's entries persisted");
    driver_recs.insert(driver_recs.end(), entry_recs.begin(), entry_recs.end());
    for (const auto& rec : driver_recs) {
        require(!bytes_contain(rec.value, kDummySecret),
                "raw dummy secret NEVER appears in driver_session store record");
    }
    const auto* snap = server.drivers().session(std::to_string(alpha_id));
    require(snap != nullptr && snap->transcript.size() == 2u, "driver snapshot has 2 transcript entries");
    require(snap->transcript[1].text.find(kDummySecret) == std::string::npos,
            "raw dummy secret NEVER appears in driver snapshot");
    require(snap->transcript[1].text == kExpectedRedacted,
            "driver snapshot preserves benign surrounding text and redaction marker");
}

void test_split_chunk_secret_redaction(const char* repo_root) {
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
    drivers::MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        if (line.find(kPrompt) == std::string_view::npos) return {};
        ++sends;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"sec-m1"}}})",
        };
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7ee";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.local_roster_window = true;

    std::uint64_t alpha_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        require(server.shared_redactor() != nullptr, "shared redactor available");
        server.shared_redactor()->add_secret_view("SYNTHETIC_TOKEN", kDummySecret);

        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        alpha_id = alpha.session_id;
        require(alpha_id != 0, "alpha primary session provisioned");

        desktop.type_and_submit(alpha, kPrompt);
        require(sends == 1 && host.spawned_specs().size() == 1, "prompt submitted once");

        // Chunk 1: "Result: DUMMY_SYNTHETIC_" -> benign prefix "Result: " visible, secret prefix held back!
        emit_delta(host, kChunk1);
        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            desktop.pump(2);
            const auto* st = desktop.transcript(alpha_id);
            if (st && st->streaming_text().find("Result: ") != std::string::npos) break;
        }
        {
            const auto* st = desktop.transcript(alpha_id);
            require(st != nullptr, "streaming view present after chunk 1");
            require(st->streaming_text().find("Result: ") != std::string::npos,
                    "benign prefix visible after chunk 1");
            require(st->streaming_text().find("DUMMY_SYNTHETIC_") == std::string::npos,
                    "split secret prefix NOT leaked during chunk 1 streaming");
        }

        // Chunk 2: "TOKEN_987654" -> still held back, zero leak!
        emit_delta(host, kChunk2);
        desktop.pump(4);
        {
            const auto* st = desktop.transcript(alpha_id);
            require(st != nullptr, "streaming view present after chunk 2");
            require(st->streaming_text().find("DUMMY_SYNTHETIC_") == std::string::npos &&
                        st->streaming_text().find("TOKEN_987654") == std::string::npos,
                    "split secret middle NOT leaked during chunk 2 streaming");
        }

        // Chunk 3: "3210 done." -> secret scrubbed to <SYNTHETIC_TOKEN>, benign suffix visible!
        emit_delta(host, kChunk3);
        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            desktop.pump(2);
            const auto* st = desktop.transcript(alpha_id);
            if (st && st->streaming_text().find("<SYNTHETIC_TOKEN>") != std::string::npos) break;
        }
        {
            const auto* st = desktop.transcript(alpha_id);
            require(st != nullptr, "streaming view present after chunk 3");
            require(st->streaming_text().find(kDummySecret) == std::string::npos,
                    "raw dummy secret NOT leaked after chunk 3");
            require(st->streaming_text().find("<SYNTHETIC_TOKEN>") != std::string::npos,
                    "redaction marker surfaced in live streaming text");
        }

        // Turn finish (including raw secret in final result field, which must also be redacted).
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout_all(
            std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
            kFullRaw + R"("})");
        desktop.pump(10);

        verify_redacted_everywhere(server, desktop, alpha_id);
    }

    // Full server + desktop reopen: verify redaction persists across restart with zero replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);

        Desktop reopened(server, config);
        const auto alpha = reopened.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened server retained alpha session_id");
        reopened.select(alpha);
        verify_redacted_everywhere(server, reopened, alpha_id);
        require(sends == 1 && host.spawned_specs().size() == 1,
                "reopen did not replay prompt or respawn driver");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_split_chunk_secret_redaction(argv[1]);
        std::cout << "app_engine_desktop_secret_redaction_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
