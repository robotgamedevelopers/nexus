// Standalone behavioral acceptance test: Mock Desktop Live Removal of CURRENTLY ACTIVE AI Tab
// + Empty-Roster Recovery Fixture.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot desktop server + window shell with 2 roster AIs (alpha, beta), select beta as
//      CURRENTLY ACTIVE tab, complete turn 1 on beta.
//   2. Remove beta (the currently active tab!) from the live roster while connected -> zero crash/UB,
//      active_tab_id falls back cleanly to a valid remaining tab, alpha's composer accepts typed input
//      and completes a full turn cleanly.
//   3. Remove the last remaining AI (alpha) from the live roster -> empty AI roster renders cleanly,
//      typing/Enter produces zero crashes, zero outbox entries, zero driver spawns.
//   4. Re-add a new AI (delta) to the live roster -> window recovers cleanly, selects/focuses delta,
//      completes a full turn, and survives server + desktop reopen with zero prompt replay.
#include "app/engine/engine.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>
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

constexpr char kBetaPrompt[] = "Beta active turn one";
constexpr char kBetaPrefix[] = "Beta ";
constexpr char kBetaAnswer[] = "Beta reply done.";

constexpr char kAlphaPrompt[] = "Alpha fallback turn one";
constexpr char kAlphaPrefix[] = "Alpha ";
constexpr char kAlphaAnswer[] = "Alpha reply done.";

constexpr char kDeltaPrompt[] = "Delta recovered turn one";
constexpr char kDeltaPrefix[] = "Delta ";
constexpr char kDeltaAnswer[] = "Delta reply done.";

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
        std::string tmpl = (base / "nexus-active-rem-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        require(made != nullptr, "cannot create mkdtemp scratch directory");
        path = made;
#else
        path = base / "nexus-active-rem-win";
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

store::Bytes to_bytes(std::string_view sv) {
    return store::Bytes(reinterpret_cast<const std::uint8_t*>(sv.data()),
                        reinterpret_cast<const std::uint8_t*>(sv.data()) + sv.size());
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
            require(window_.render_surface_rgba("game/sprint/dashboard.star", "build_sprint_dashboard",
                                                "", ++frame_, 640, 360, rgba_, 1.0f, nullptr, true).ok(),
                    "render desktop frame");
        }
    }

    bool has_tab(std::string_view title) const {
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai && t.title == title) return true;
        }
        return false;
    }

    std::size_t ai_tab_count() const {
        std::size_t n = 0;
        for (const auto& t : window_.shell().tab_strip().tabs()) {
            if (t.group == window::TabGroup::Ai) ++n;
        }
        return n;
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

    void type_raw_and_enter(std::string_view prompt) {
        ci::Input text;
        text.kind = ci::InputKind::text;
        text.text = std::string(prompt);
        window_.route_input(text);
        ci::Input enter;
        enter.kind = ci::InputKind::key_down;
        enter.key_sym = 13;
        window_.route_input(enter);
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

void require_completed(const Desktop& desktop, std::uint64_t id, std::string_view prompt, std::string_view answer) {
    const auto* view = desktop.transcript(id);
    require(view && view->streaming_text().empty(), "completed answer left streaming row");
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 && entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == prompt && entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == answer,
            "transcript contains exact prompt and completed answer");
}

void finish_mock_turn(drivers::MockProcessHost& host, std::string_view suffix, std::string_view full) {
    host.enqueue_stdout_all(
        std::string(R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":")") +
        std::string(suffix) + R"("}}})");
    host.enqueue_stdout_all(
        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
    host.enqueue_stdout_all(
        R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
    host.enqueue_stdout_all(
        std::string(R"({"type":"result","subtype":"success","is_error":false,"result":")") +
        std::string(full) + R"("})");
}

void test_active_tab_removal_and_empty_roster_recovery(const char* repo_root) {
    Scratch state;
    const auto config_dir = state.path / "nexus-config";
    fs::create_directory(config_dir);
    write_fixture(config_dir / "accounts.json",
                  R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_fixture(config_dir / "ais.json",
                  R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"beta","accounts":["fixture"],"admin":false}]})");

    const auto bin_dir = state.path / "bin";
    fs::create_directories(bin_dir);
    const auto wall_exec_path = bin_dir / "nexus-wall-exec";
    write_fixture(wall_exec_path, "#!/bin/sh\nexit 0\n");
    fs::permissions(wall_exec_path, fs::perms::owner_all | fs::perms::group_exec | fs::perms::others_exec,
                    fs::perm_options::replace);
    const std::string binary = fs::exists("/usr/bin/true") ? "/usr/bin/true" : "/bin/true";
    write_fixture(config_dir / "driver-launch.json",
                  R"({"version":1,"binaries":{"claude":")" + binary + R"("}})");

    unsigned beta_sends = 0;
    unsigned alpha_sends = 0;
    unsigned delta_sends = 0;
    drivers::MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        if (line.find(kBetaPrompt) != std::string_view::npos) {
            ++beta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"beta-m1"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Beta "}}})",
            };
        }
        if (line.find(kAlphaPrompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-m1"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Alpha "}}})",
            };
        }
        if (line.find(kDeltaPrompt) != std::string_view::npos) {
            ++delta_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"delta-m1"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Delta "}}})",
            };
        }
        return {};
    });

    std::set<std::string> allowed_ais = {"alpha", "beta"};
    bus::ManualClock clock;
    engine::EngineConfig config;
    config.state_dir = state.path.string();
    config.game_dir = repo_root;
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7cc";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.wall_exec_bin = wall_exec_path.generic_string();
    config.local_roster_window = false;
    config.allow_window_prompt = [&allowed_ais](const std::string&, const std::string& ai) {
        return allowed_ais.count(ai) > 0;
    };

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t delta_id = 0;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

        Desktop desktop(server, config);
        require(desktop.has_tab("alpha") && desktop.has_tab("beta"), "initial roster has alpha and beta");
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;

        // 1. Select beta as CURRENTLY ACTIVE tab and complete turn 1 on beta.
        desktop.type_and_submit(beta, kBetaPrompt);
        require(beta_sends == 1, "beta turn 1 sent once");
        require(desktop.shell().tab_strip().active_tab_id() == beta.tab_id, "beta is active tab");
        const auto* b_stream = desktop.transcript(beta_id);
        require(b_stream && b_stream->streaming_text() == kBetaPrefix, "beta streamed partial reply");
        finish_mock_turn(host, "reply done.", kBetaAnswer);
        desktop.pump();
        require_completed(desktop, beta_id, kBetaPrompt, kBetaAnswer);

        // 2. Remove beta (CURRENTLY ACTIVE tab!) from live roster while connected.
        allowed_ais.erase("beta");
        require(server.store().transact([&](store::Transaction& tx) -> store::Status {
            store::Status s1 = tx.erase("roster", "ai:beta");
            if (!s1.is_ok()) return s1;
            store::Status s2 = tx.erase("roster", "primary:beta");
            if (!s2.is_ok()) return s2;
            return tx.erase("roster", "session:" + std::to_string(beta_id));
        }).is_ok(), "remove active beta from live roster");

        desktop.pump();
        require(!desktop.has_tab("beta"), "removed active beta tab is gone");
        require(desktop.has_tab("alpha"), "remaining alpha tab is still present");
        const std::uint64_t fallback_tab = desktop.shell().tab_strip().active_tab_id();
        require(fallback_tab != beta.tab_id && desktop.shell().tab_strip().find_tab(fallback_tab) != nullptr,
                "active_tab_id fell back cleanly to a valid remaining tab");

        // Alpha's composer accepts typed input and completes a full turn cleanly.
        desktop.type_and_submit(alpha, kAlphaPrompt);
        require(alpha_sends == 1, "alpha turn 1 sent once");
        const auto* a_stream = desktop.transcript(alpha_id);
        require(a_stream && a_stream->streaming_text() == kAlphaPrefix, "alpha streamed partial reply");
        finish_mock_turn(host, "reply done.", kAlphaAnswer);
        desktop.pump();
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer);

        // 3. Remove the last remaining AI (alpha) from the live roster -> empty AI roster.
        allowed_ais.erase("alpha");
        require(server.store().transact([&](store::Transaction& tx) -> store::Status {
            store::Status s1 = tx.erase("roster", "ai:alpha");
            if (!s1.is_ok()) return s1;
            store::Status s2 = tx.erase("roster", "primary:alpha");
            if (!s2.is_ok()) return s2;
            return tx.erase("roster", "session:" + std::to_string(alpha_id));
        }).is_ok(), "remove last remaining AI alpha from live roster");

        desktop.pump();
        require(desktop.ai_tab_count() == 0u, "AI roster is now empty");
        require(desktop.shell().focused_composer_session() == 0u,
                "empty AI roster has no focused composer session");

        // Typing + Enter on empty AI roster must produce zero crash, zero outbox rows, zero extra spawns.
        const std::size_t spawns_before_empty = host.spawned_specs().size();
        desktop.type_raw_and_enter("typing into empty roster");
        require(host.spawned_specs().size() == spawns_before_empty,
                "empty roster typing produced zero driver spawns");
        require(server.store().list(sync::kKindPromptOutbox, "p/").empty(),
                "empty roster typing produced zero outbox rows");

        // 4. Re-add a new AI (delta) to the live roster -> recover cleanly & complete a full turn.
        require(server.bus().add_ai("delta").ok, "add delta to bus");
        require(server.bus().open_session("delta", delta_id, "main", "local", true).ok,
                "open delta primary bus session");
        require(delta_id != 0 && delta_id != alpha_id && delta_id != beta_id,
                "delta has distinct session id");

        drivers::SessionConfig dcfg;
        dcfg.session_id = std::to_string(delta_id);
        dcfg.ai_name = "delta";
        dcfg.harness = *drivers::parse_harness("claude");
        dcfg.account = "fixture";
        dcfg.binary = binary;
        dcfg.account_home = (state.path / "accounts/fixture").string();
        dcfg.project_dir = (state.path / "work/delta").string();
        fs::create_directories(dcfg.account_home);
        fs::create_directories(dcfg.project_dir);
        require(server.drivers().create_or_update_session(dcfg).is_ok(), "create delta driver session");
        allowed_ais.insert("delta");

        require(server.store().transact([&](store::Transaction& tx) -> store::Status {
            store::Status s1 = tx.put("roster", "ai:delta", to_bytes("1"));
            if (!s1.is_ok()) return s1;
            store::Status s2 = tx.put("roster", "primary:delta", to_bytes(std::to_string(delta_id)));
            if (!s2.is_ok()) return s2;
            return tx.put("roster", "session:" + std::to_string(delta_id), to_bytes("delta"));
        }).is_ok(), "publish delta in live roster");

        write_fixture(config_dir / "ais.json",
                      R"({"version":2,"ais":[{"name":"delta","accounts":["fixture"],"admin":true}]})");

        desktop.pump();
        require(desktop.ai_tab_count() == 1u && desktop.has_tab("delta"),
                "delta tab appeared after empty-roster recovery");
        const auto delta = desktop.tab("delta");
        desktop.type_and_submit(delta, kDeltaPrompt);
        require(delta_sends == 1, "delta turn 1 sent once");
        const auto* d_stream = desktop.transcript(delta_id);
        require(d_stream && d_stream->streaming_text() == kDeltaPrefix, "delta streamed partial reply");
        finish_mock_turn(host, "reply done.", kDeltaAnswer);
        desktop.pump();
        require_completed(desktop, delta_id, kDeltaPrompt, kDeltaAnswer);
    }

    // 5. Reopen server + desktop: only delta exists, transcript persists, zero prompt replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);

        Desktop desktop(server, config);
        require(desktop.ai_tab_count() == 1u && desktop.has_tab("delta"),
                "only delta survived reopen");
        require(!desktop.has_tab("alpha") && !desktop.has_tab("beta"),
                "removed alpha and beta stayed absent after reopen");
        const auto delta = desktop.tab("delta");
        require(delta.session_id == delta_id, "delta retained session identity across reopen");
        desktop.select(delta);
        require_completed(desktop, delta_id, kDeltaPrompt, kDeltaAnswer);
        require(beta_sends == 1 && alpha_sends == 1 && delta_sends == 1,
                "reopen did not replay any prompt");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_active_tab_removal_and_empty_roster_recovery(argv[1]);
        std::cout << "app_engine_desktop_active_tab_removal_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
