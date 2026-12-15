// Standalone behavioral acceptance test: Mock Desktop Live Roster Add / Remove During Active Session.
// Verifies end-to-end (mock-only via EngineConfig::driver_process_host_override):
//   1. Boot desktop server + window shell with 2 roster AIs (alpha, beta); select alpha & complete turn 1.
//   2. Live roster add (gamma) while window is connected -> gamma tab dynamically appears without
//      disturbing alpha's active tab selection or transcript.
//   3. Select gamma's new tab -> composer auto-focuses -> type, submit, stream & settle turn 1 on gamma
//      with zero bleed onto alpha.
//   4. Live roster removal of inactive AI (beta) -> beta tab removed cleanly without losing alpha or gamma
//      transcripts; reopen server + desktop preserves alpha + gamma with zero prompt replay.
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

constexpr char kAlphaPrompt[] = "Alpha turn one prompt";
constexpr char kAlphaPrefix[] = "Alpha ";
constexpr char kAlphaAnswer[] = "Alpha reply settled.";

constexpr char kGammaPrompt[] = "Gamma live-added prompt";
constexpr char kGammaPrefix[] = "Gamma ";
constexpr char kGammaAnswer[] = "Gamma reply settled.";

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
        std::string tmpl = (base / "nexus-roster-live-XXXXXX").string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* made = ::mkdtemp(buf.data());
        require(made != nullptr, "cannot create mkdtemp scratch directory");
        path = made;
#else
        path = base / "nexus-roster-live-win";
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

void require_completed(const Desktop& desktop, std::uint64_t id, std::string_view prompt, std::string_view answer) {
    const auto* view = desktop.transcript(id);
    require(view && view->streaming_text().empty(), "completed answer left streaming row");
    const auto& entries = view->committed_entries();
    require(entries.size() == 2 && entries[0].kind == window::TranscriptEntryKind::Person &&
                entries[0].text == prompt && entries[1].kind == window::TranscriptEntryKind::Ai &&
                entries[1].closed && entries[1].text == answer,
            "transcript contains exact prompt and completed answer");
}

void test_live_roster_add_and_remove(const char* repo_root) {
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

    unsigned alpha_sends = 0;
    unsigned gamma_sends = 0;
    drivers::MockProcessHost host([&](std::string_view line) -> std::vector<std::string> {
        if (line.find(kAlphaPrompt) != std::string_view::npos) {
            ++alpha_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"alpha-m1"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Alpha "}}})",
            };
        }
        if (line.find(kGammaPrompt) != std::string_view::npos) {
            ++gamma_sends;
            return {
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_start","message":{"id":"gamma-m1"}}})",
                R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"Gamma "}}})",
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
    config.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7bb";
    config.clock_override = &clock;
    config.driver_process_host_override = &host;
    config.wall_exec_bin = wall_exec_path.generic_string();
    config.local_roster_window = false;
    config.allow_window_prompt = [&allowed_ais](const std::string&, const std::string& ai) {
        return allowed_ais.count(ai) > 0;
    };

    std::uint64_t alpha_id = 0;
    std::uint64_t beta_id = 0;
    std::uint64_t gamma_id = 0;

    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("fresh server: " + opening.what);

        Desktop desktop(server, config);
        require(desktop.has_tab("alpha") && desktop.has_tab("beta") && !desktop.has_tab("gamma"),
                "initial roster has alpha and beta only");
        const auto alpha = desktop.tab("alpha");
        const auto beta = desktop.tab("beta");
        alpha_id = alpha.session_id;
        beta_id = beta.session_id;

        // 1. Complete turn 1 on alpha.
        desktop.type_and_submit(alpha, kAlphaPrompt);
        require(alpha_sends == 1, "alpha turn 1 sent once");
        const auto* a_stream = desktop.transcript(alpha_id);
        require(a_stream && a_stream->streaming_text() == kAlphaPrefix,
                "alpha displayed partial streaming text");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"reply settled."}}})");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout_all(
            R"({"type":"result","subtype":"success","is_error":false,"result":"Alpha reply settled."})");
        desktop.pump();
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer);

        // 2. Live roster add of 3rd AI ("gamma") while window is connected and alpha is active.
        const std::uint64_t active_before_add = desktop.shell().tab_strip().active_tab_id();
        require(active_before_add == alpha.tab_id, "alpha is active before live roster add");

        require(server.bus().add_ai("gamma").ok, "add gamma to bus");
        require(server.bus().open_session("gamma", gamma_id, "main", "local", true).ok,
                "open gamma primary bus session");
        require(gamma_id != 0 && gamma_id != alpha_id && gamma_id != beta_id,
                "gamma has distinct session id");

        drivers::SessionConfig gcfg;
        gcfg.session_id = std::to_string(gamma_id);
        gcfg.ai_name = "gamma";
        gcfg.harness = *drivers::parse_harness("claude");
        gcfg.account = "fixture";
        gcfg.binary = binary;
        gcfg.account_home = (state.path / "accounts/fixture").string();
        gcfg.project_dir = (state.path / "work/gamma").string();
        fs::create_directories(gcfg.account_home);
        fs::create_directories(gcfg.project_dir);
        require(server.drivers().create_or_update_session(gcfg).is_ok(), "create gamma driver session");
        allowed_ais.insert("gamma");

        require(server.store().transact([&](store::Transaction& tx) -> store::Status {
            store::Status s1 = tx.put("roster", "ai:gamma", to_bytes("0"));
            if (!s1.is_ok()) return s1;
            store::Status s2 = tx.put("roster", "primary:gamma", to_bytes(std::to_string(gamma_id)));
            if (!s2.is_ok()) return s2;
            return tx.put("roster", "session:" + std::to_string(gamma_id), to_bytes("gamma"));
        }).is_ok(), "publish gamma in live roster store");

        desktop.pump();
        require(desktop.has_tab("gamma"), "gamma tab appeared dynamically on live window");
        require(desktop.shell().tab_strip().active_tab_id() == alpha.tab_id,
                "live roster add did not disturb alpha active tab selection");
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer);

        // 3. Select gamma's newly added tab -> auto-focus -> type & submit -> stream & settle turn 1.
        const auto gamma = desktop.tab("gamma");
        require(gamma.session_id == gamma_id, "gamma tab bound to gamma session_id");
        desktop.type_and_submit(gamma, kGammaPrompt);
        require(gamma_sends == 1 && alpha_sends == 1, "gamma turn 1 sent once without affecting alpha");
        const auto* g_stream = desktop.transcript(gamma_id);
        require(g_stream && g_stream->streaming_text() == kGammaPrefix,
                "gamma displayed partial streaming text");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":"reply settled."}}})");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"content_block_stop","index":0}})");
        host.enqueue_stdout_all(
            R"({"type":"stream_event","parent_tool_use_id":null,"event":{"type":"message_stop"}})");
        host.enqueue_stdout_all(
            R"({"type":"result","subtype":"success","is_error":false,"result":"Gamma reply settled."})");
        desktop.pump();
        require_completed(desktop, gamma_id, kGammaPrompt, kGammaAnswer);
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer);

        // 4. Live roster removal of inactive AI ("beta") while gamma is active.
        allowed_ais.erase("beta");
        require(server.store().transact([&](store::Transaction& tx) -> store::Status {
            store::Status s1 = tx.erase("roster", "ai:beta");
            if (!s1.is_ok()) return s1;
            store::Status s2 = tx.erase("roster", "primary:beta");
            if (!s2.is_ok()) return s2;
            return tx.erase("roster", "session:" + std::to_string(beta_id));
        }).is_ok(), "remove beta from live roster store");

        // Persist updated roster config for reopen verification.
        write_fixture(config_dir / "ais.json",
                      R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true},{"name":"gamma","accounts":["fixture"],"admin":false}]})");

        desktop.pump();
        require(!desktop.has_tab("beta"), "beta tab removed cleanly on live window");
        require(desktop.has_tab("alpha") && desktop.has_tab("gamma"),
                "alpha and gamma tabs remain after beta removal");
        require(desktop.shell().tab_strip().active_tab_id() == gamma.tab_id,
                "gamma stayed active after inactive beta removal");
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer);
        require_completed(desktop, gamma_id, kGammaPrompt, kGammaAnswer);
    }

    // 5. Reopen server + desktop: alpha & gamma persist cleanly, beta absent, zero prompt replay.
    {
        engine::UnifiedServerEngine server(config);
        const auto opening = server.open();
        if (!opening.ok()) throw std::runtime_error("reopened server: " + opening.what);

        Desktop desktop(server, config);
        require(!desktop.has_tab("beta"), "beta stayed absent after reopen");
        require(desktop.has_tab("alpha") && desktop.has_tab("gamma"),
                "alpha and gamma tabs survived reopen");

        const auto alpha = desktop.tab("alpha");
        const auto gamma = desktop.tab("gamma");
        require(alpha.session_id == alpha_id && gamma.session_id == gamma_id,
                "alpha and gamma retained session identities across reopen");

        desktop.select(alpha);
        require_completed(desktop, alpha_id, kAlphaPrompt, kAlphaAnswer);
        desktop.select(gamma);
        require_completed(desktop, gamma_id, kGammaPrompt, kGammaAnswer);

        require(alpha_sends == 1 && gamma_sends == 1,
                "reopen did not replay alpha or gamma prompts");
    }
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 2, "expected the Nexus source root");
        test_live_roster_add_and_remove(argv[1]);
        std::cout << "app_engine_desktop_roster_live_update_test: PASS (" << g_checks << " checks)\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
