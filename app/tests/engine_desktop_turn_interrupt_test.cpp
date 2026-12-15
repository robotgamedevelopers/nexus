// Standalone behavioral acceptance test: Mock Desktop Mid-Turn Cancel / Interrupt
// & Clean Next-Turn Continuation Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot desktop server + window shell with alpha, submit turn 1 via desktop composer,
//      observe partial streaming text while open_turn == 1 and cursor is active (Pulse).
//   2. Trigger mid-turn interrupt via DriverSessionManager::stop_open_turn -> mock driver
//      receives control_request/interrupt and completes turn 1 with sealed partial text ->
//      verify open_turn == 0, cursor returns to idle (Grey), partial text is sealed cleanly
//      without hanging or crashing, and zero silent replay occurs.
//   3. Immediately submit turn 2 via alpha's desktop composer -> stream & settle turn 2 cleanly ->
//      verify exact chronological transcript (4 entries: turn 1 prompt + sealed partial +
//      turn 2 prompt + full reply, zero duplicates) and full server + desktop reopen preserves
//      both turns verbatim with zero replay (sends == 2, spawned_specs().size() == 1).
#include "app/engine/engine.h"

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

constexpr char kPrompt1[] = "Start a long answer that will be interrupted";
constexpr char kPartial1Final[] = "Partial answer before interrupt.";

constexpr char kPrompt2[] = "Now give a clean follow-up answer";
constexpr char kPrefix2[] = "Clean ";
constexpr char kAnswer2[] = "Clean follow-up completed.";

int g_checks = 0;

void require(bool ok, const char* message) {
    ++g_checks;
    if (!ok) throw std::runtime_error(message);
}

// Open-stream helper: StreamRedactor may hold trailing token bytes until whitespace or turn finish.
bool is_visible_stream_prefix(std::string_view shown, std::string_view expected_prefix) {
    return !shown.empty() && shown.rfind(expected_prefix, 0) == 0;
}

class Scratch {
public:
    Scratch() {
        const auto base = fs::temp_directory_path();
#if !defined(_WIN32)
        std::string tmpl = (base / "nexus-turn-int-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        require(made != nullptr, "cannot create mkdtemp scratch directory");
        path = made;
#else
        path = base / "nexus-turn-int-win";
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
            require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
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
        window_.route_input(enter);
        pump();
        require(sh.draft_for_session(t.session_id).text.empty(), "accepted command cleared draft");
    }

    const window::SessionTranscript* transcript(std::uint64_t id) const {
        return window_.shell().find_transcript_for_session(id);
    }

    window::WindowShell& shell() { return window_.shell(); }

private:
    engine::UnifiedServerEngine& server_;
    sync::MemoryChannelPair link_;
    engine::UnifiedWindowEngine window_;
    std::vector<std::uint8_t> rgba_;
    std::uint64_t frame_ = 0;
};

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
            if (st && is_visible_stream_prefix(st->streaming_text(), kPartial1Final)) break;
        }
        {
            const auto* snap = server.drivers().session(std::to_string(alpha_id));
            require(snap != nullptr && snap->open_turn == 1u, "turn 1 is open on server");
            const auto* st = desktop.transcript(alpha_id);
            require(st != nullptr && is_visible_stream_prefix(st->streaming_text(), kPartial1Final),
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
        std::cout << "app_engine_desktop_turn_interrupt_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
