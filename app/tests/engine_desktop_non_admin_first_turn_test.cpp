// Standalone behavioral acceptance test: Non-Admin First Turn Desktop Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Non-admin seat ("alpha", admin=false) with restricted allow_window_prompt can select
//      its allowed AI tab, auto-focus composer, type & submit first turn, stream & settle
//      mock driver reply, and retain persisted transcript across reopen without replay.
//   2. Submitting to a disallowed AI session ("beta") and invoking admin-only RPCs as "alpha"
//      are cleanly refused without crashing, corrupting outbox, or leaking unauthorized state.
#include "app/engine/engine.h"
#include "claude_token_fixture.h"
#include "desktop_send.h"
#include "desktop_stream_wait.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <algorithm>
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

constexpr char kPrompt[] = "Hello from non-admin seat";
constexpr char kPrefix[] = "Non-admin ";
constexpr char kAnswer[] = "Non-admin reply ok.";
constexpr char kDisallowedPrompt[] = "Should be refused on beta";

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
        std::string tmpl = (base / "nexus-non-admin-ft-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        require(made != nullptr, "cannot create mkdtemp scratch directory");
        path = made;
#else
        path = base / "nexus-non-admin-ft-win";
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

    void pump() {
        for (unsigned round = 0; round < 8; ++round) {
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
        throw std::runtime_error("configured AI tab did not appear");
    }

    void select(const window::TabState& t) {
        auto& shell = window_.shell();
        require(shell.select_tab(t.tab_id, 0).is_ok(), "select configured AI tab");
        pump();
        require(shell.focused_composer_session() == t.session_id, "selected AI composer owns focus");
    }

    void type_and_enter(const window::TabState& t, std::string_view prompt) {
        auto& shell = window_.shell();
        select(t);
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        require(shell.draft_for_session(t.session_id).text == prompt, "typed text reached draft");
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        nexus::app::test::send_with_enter(window_, enter);
        pump();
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

void require_completed(const Desktop& desktop, std::uint64_t id) {
    const auto* view = desktop.transcript(id);
    require(view && view->streaming_text().empty(), "completed answer left the streaming row");
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 && entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == kPrompt && entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == kAnswer,
            "alpha transcript contains exactly one prompt and one completed answer");
}

void test_non_admin_first_turn_and_refusals(const char* repo_root) {
    Scratch state;
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    // alpha is a non-admin seat; beta is admin (and disallowed by allow_window_prompt below).
    write_fixture(config_dir / "ais.json",
                  R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":false},{"name":"beta","accounts":["fixture"],"admin":true}]})");
    // Create executable dummy driver + wall-exec binaries inside scratch so PlatformWallEnforcer
    // can build a real walled launch plan for non-admin seat "alpha" (MockProcessHost intercepts spawn).
    const auto bin_dir = state.path / "bin";
    fs::create_directories(bin_dir);
    const auto wall_exec_path = bin_dir / "nexus-wall-exec";
    write_fixture(wall_exec_path, "#!/bin/sh\nexit 0\n");
    fs::permissions(wall_exec_path, fs::perms::owner_all | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::replace);
    const std::string binary = fs::exists("/usr/bin/true") ? "/usr/bin/true" : "/bin/true";
    write_fixture(config_dir / "driver-launch.json",
                  R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");
    nexus::app::test::store_claude_fixture_tokens(config_dir);

    unsigned sends = 0;
    drivers::MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        if (line.find(kPrompt) == std::string_view::npos) return {};
        ++sends;
        return {
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"na-msg-1"}}})",
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Non-admin "}}})",
        };
    });

    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7aa";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.wall_exec_bin = wall_exec_path.generic_string();
    config.local_roster_window = true;
    // Non-admin window policy: allow ONLY non-admin seat "alpha"; refuse "beta".
    config.allow_window_prompt = [](const std::string&, const std::string& ai) {
        return ai == "alpha";
    };

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);
        require(!server.seat_is_admin("alpha"), "alpha seat must be non-admin");
        require(server.seat_is_admin("beta"), "beta seat must be admin");

        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;
        require(alpha_id != 0 && beta_id != 0 && alpha_id != beta_id,
                "both roster tabs have distinct primary sessions");

        // 1. Disallowed AI ("beta"): submitting a prompt must be cleanly refused with zero launch / zero outbox leak.
        desktop.type_and_enter(beta, kDisallowedPrompt);
        require(sends == 0 && host.spawned_specs().empty(),
                "disallowed beta prompt must not launch driver or send prompt");
        const auto* beta_srv = server.drivers().session(std::to_string(beta_id));
        require(beta_srv && beta_srv->transcript.empty() && !beta_srv->driver_alive,
                "disallowed beta server transcript stayed empty and driver stayed down");
        const auto* beta_tx = desktop.transcript(beta_id);
        if (beta_tx) {
            require(beta_tx->streaming_text().empty(), "disallowed beta has no streaming text");
            bool saw_notice = false;
            for (const auto& e : beta_tx->committed_entries()) {
                require(e.kind == window::TranscriptEntryKind::Notice,
                        "disallowed beta window view may only surface a refusal Notice");
                saw_notice = true;
            }
            require(saw_notice, "disallowed beta surfaced a visible refusal Notice");
        }
        require(server.store().list(sync::kKindPromptOutbox, "p/").empty(),
                "disallowed prompt must leave zero outbox rows");

        // 2. Admin-only RPCs invoked as non-admin actor "alpha" must be cleanly refused.
        const std::string grant_refused = server.handle_rpc(
            "alpha",
            R"({"op":"capability.grant","actor":"alpha","grant":"registry.machine.add"})");
        require(grant_refused.find("REFUSED") != std::string::npos,
                "non-admin capability.grant must be REFUSED");

        const std::string roster_refused = server.handle_rpc(
            "alpha",
            R"({"op":"store.put","kind":"roster","key":"owner","value":"alpha"})");
        require(roster_refused.find("REFUSED") != std::string::npos,
                "non-admin roster store.put must be REFUSED");

        const std::string fleet_refused = server.handle_rpc(
            "alpha",
            R"({"op":"starlark.call","module":"scripts/fleet/records.star","fn":"api_write",)"
            R"("args":[{"op":"add","kind":"machine","name":"unauth-box","actor":"alpha",)"
            R"("reason":"probe","fields":{"user":"alpha","os":"linux","arch":"x86_64"}}]})");
        require(fleet_refused.find("forbidden") != std::string::npos,
                "non-admin fleet api_write must be forbidden");
        require(!server.store().get("fleet_machine", "unauth-box").has_value(),
                "refused fleet api_write must not mutate store");

        // 3. Allowed non-admin AI ("alpha"): full first turn (auto-focus -> type -> submit -> stream -> settle).
        desktop.type_and_enter(alpha, kPrompt);
        require(desktop.shell().draft_for_session(alpha_id).text.empty(),
                "accepted alpha command cleared draft");
        require(sends == 1 && host.spawned_specs().size() == 1,
                "one non-admin input produced one mock launch and one prompt");
        // Verify non-admin seat launch was wrapped by PlatformWallEnforcer (not raw unwalled binary).
        const auto& launch = host.spawned_specs().front();
        require(!launch.argv.empty() && launch.argv.front() != binary,
                "non-admin seat launch must be wrapped by the platform wall");
        // Row 1.13: the wall's own program is first (Seatbelt on macOS, nexus-wall-exec on Linux), and Claude's
        // permission bypass is there with it, both flags together: prompts are off only inside the wall.
        const std::string& wall_program = launch.argv.front();
        const bool wall_first =
            wall_program == "/usr/bin/sandbox-exec" ||
            (wall_program.size() >= 15 && wall_program.compare(wall_program.size() - 15, 15, "nexus-wall-exec") == 0);
        if (!wall_first) std::fprintf(stderr, "launch argv[0]: %s\n", wall_program.c_str());
        require(wall_first, "non-admin seat launch must start with the wall's program (sandbox-exec or nexus-wall-exec)");
        const auto has_arg = [&](const char* a) {
            return std::find(launch.argv.begin(), launch.argv.end(), std::string(a)) != launch.argv.end();
        };
        require(has_arg("--permission-mode=bypassPermissions") && has_arg("--allow-dangerously-skip-permissions"),
                "the walled Claude launch carries the permission bypass, both flags together");

        const auto* stream = nexus::app::test::wait_for_stream(desktop, alpha_id);
        require(stream && nexus::app::test::is_visible_stream_prefix(stream->streaming_text(), kPrefix),
                "alpha displayed partial streaming answer before completion");

        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"reply ok."}}})");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout_all(
            R"({"type":"result","subtype":"success","is_error":false,"result":"Non-admin reply ok."})");
        desktop.pump();
        require_completed(desktop, alpha_id);

        // beta remained untouched on server (zero Person/Ai entries).
        const auto* beta_srv_after = server.drivers().session(std::to_string(beta_id));
        require(beta_srv_after && beta_srv_after->transcript.empty() && !beta_srv_after->driver_alive,
                "beta server transcript remained empty after alpha turn");
    }

    // 4. Reopen server + desktop: alpha session & completed transcript persist without replaying prompt.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);
        Desktop desktop(server, config);
        const auto alpha = desktop.tab("alpha");
        require(alpha.session_id == alpha_id, "reopened roster retained alpha session identity");
        desktop.select(alpha);
        require_completed(desktop, alpha_id);

        const auto* durable = server.drivers().session(std::to_string(alpha_id));
        require(durable && durable->open_turn == 0 && durable->next_turn == 2 &&
                    durable->transcript.size() == 2 && durable->transcript[0].text == kPrompt &&
                    durable->transcript[1].text == kAnswer,
                "reopened driver store retained non-admin completed first turn");
        require(sends == 1 && host.spawned_specs().size() == 1,
                "reopen did not replay non-admin first prompt");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_non_admin_first_turn_and_refusals(argv[1]);
        std::cout << "app_engine_desktop_non_admin_first_turn_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
