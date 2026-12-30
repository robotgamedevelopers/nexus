// Deterministic unit tests for Row 1.3 ("Every driver is handed its nexus tools:
// a per-seat endpoint bound at the transport, carrying the session id and the child flag,
// for all five harnesses: Claude, Codex, Grok, Antigravity and Muse"):
//   1. All 5 harnesses receive their exact per-seat MCP endpoint config & protocol handshake
//      (Claude --mcp-config <readable path>, Codex initialize sessionMcp + -c mcp_servers.nexus.* + approved tools,
//      Grok session/new & session/load mcpServers + child batch endpoint, Antigravity session/new & session/load
//      mcpServers + room/.agents/mcp_config.json after session open, Muse initialize sessionMcp + session/start
//      promptUnmatched & session/resume config.mcpServers.nexus lineDelimitedJson).
//   2. Transport-bound (ai_name, session_id, is_child) arrives intact at McpServer CallerContext (never "0" or owner),
//      child-only policy refusals fire on is_child=true endpoints (even for admin AI children), cross-seat spoofing
//      is refused, and stopping/restarting a session revokes its prior credential.
//   3. Cross-AI /stop async-job isolation over per-seat endpoints: /stop on Seat A cancels Seat A's async jobs
//      while Seat B's async jobs continue and deliver their replies untouched.
// Zero real time, zero real threads, zero real network/Unix sockets, and zero OS child processes.
#include "app/drivers/json.h"
#include "app/drivers/tests/muse_answers.h"
#include "app/drivers/wall_spec.h"
#include "app/engine/engine.h"
#include "app/tests/claude_token_fixture.h"
#include "core/platform/platform.h"
#include "app/store/fs.h"
#include "tests/check.h"
#include "../../core/tests/cases.h"

#include <atomic>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace sync_layer = nexus::app::sync;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

class FakeBusClock final : public bus::Clock {
public:
    explicit FakeBusClock(std::uint64_t initial_ms = 1000) : now_(initial_ms) {}
    std::uint64_t now_ms() const override { return now_.load(std::memory_order_acquire); }
    void advance_ms(std::uint64_t delta) { now_.fetch_add(delta, std::memory_order_acq_rel); }

private:
    std::atomic<std::uint64_t> now_;
};

void write_file(const fs::path& p, std::string_view text) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    CHECK(static_cast<bool>(out));
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    CHECK(in.is_open());
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void setup_roster_dir(const std::string& dir) {
    (void)cp::remove_tree(dir);
    CHECK(cp::durable_make_directory(dir).ok());
    const fs::path cfg = fs::path(dir) / "nexus-config";
    fs::create_directories(cfg);
    write_file(cfg / "accounts.json",
               R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"})"
               R"(,{"name":"fixture-codex","provider":"codex","billing":"subscription"},{"name":"fixture-grok","provider":"grok","billing":"subscription"},{"name":"fixture-antigravity","provider":"antigravity","billing":"subscription"},{"name":"fixture-muse","provider":"muse","billing":"subscription"}]})");
    write_file(cfg / "ais.json",
               R"({"version":2,"ais":[)"
               R"({"name":"emma","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":false},)"
               R"({"name":"rowan","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":true}]})");
    nexus::app::test::store_claude_fixture_tokens(cfg);
}

bool argv_contains(const std::vector<std::string>& argv, std::string_view needle) {
    for (const auto& a : argv) {
        if (a == needle) return true;
    }
    return false;
}

bool argv_contains_prefix(const std::vector<std::string>& argv, std::string_view prefix) {
    for (const auto& a : argv) {
        if (a.size() >= prefix.size() && std::string_view(a).substr(0, prefix.size()) == prefix) return true;
    }
    return false;
}

std::string argv_value_after(const std::vector<std::string>& argv, std::string_view flag) {
    for (std::size_t i = 0; i + 1 < argv.size(); ++i) {
        if (argv[i] == flag) return argv[i + 1];
    }
    return {};
}

// The last line that opened a session: what a driver is asked after it (its models) is not looked at here.
std::string last_open(const std::vector<std::string>& lines) {
    for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
        for (const char* method : {"\"session/new\"", "\"session/load\"", "\"initialize\"", "\"thread/start\"", "\"session/start\"", "\"session/resume\""}) {
            if (it->find(method) != std::string::npos) return *it;
        }
    }
    return {};
}

std::string last_initialize(const std::vector<std::string>& lines) {
    for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
        if (it->find("\"initialize\"") != std::string::npos) return *it;
    }
    return {};
}

bool check_driver_start(const drivers::Status& status, const char* session) {
    CHECK(status.is_ok());
    if (!status.is_ok()) {
        std::fprintf(stderr, "session %s did not start: %s\n", session, status.message().c_str());
    }
    return status.is_ok();
}

void test_all_five_harnesses_receive_per_seat_endpoints() {
    nexus::app::store::MemFs disk;  // the store's: nothing here asks anything of a real one
    const std::string dir = "seat-ep-five-harnesses";
    setup_roster_dir(dir);
    FakeBusClock clock(1000);
    std::vector<std::string> written_stdin;
    drivers::MockProcessHost host([&written_stdin](std::string_view line) -> std::vector<std::string> {
        // Which models a harness offers is asked beside its opening (model_catalog.cpp), and is no part of this.
        if (line.find("\"model/list\"") == std::string_view::npos) written_stdin.emplace_back(line);
        return {};
    });

    const fs::path work_root = fs::absolute(fs::path(dir) / "work");
    const fs::path acct_root = fs::absolute(fs::path(dir) / "harness");
    fs::create_directories(work_root / "rowan");
    fs::create_directories(work_root / "emma");

    engine::EngineConfig cfg;
    cfg.store_fs_override = &disk;
    cfg.state_dir = fs::absolute(fs::path(dir)).string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine eng(cfg);
    const auto close_fixture = [&] {
        eng.close();
        (void)cp::remove_tree(dir);
    };
    const auto opened = eng.open();
    CHECK(opened.ok());
    if (!opened.ok()) {
        close_fixture();
        return;
    }

    // ---- 1. Claude (unwalled admin + walled non-admin --mcp-config <readable file>) ----
    {
        drivers::SessionConfig sc;
        sc.session_id = "101";
        sc.ai_name = "rowan";  // admin seat (unwalled)
        sc.harness = drivers::Harness::Claude;
        sc.account = "fixture";
        sc.binary = "/bin/sh";
        sc.account_home = (acct_root / "claude/rowan").string();
        sc.project_dir = (work_root / "rowan").string();
        sc.include_project_tools = true;
        fs::create_directories(sc.account_home);

        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        if (!check_driver_start(eng.drivers().start_driver("101"), "101")) {
            close_fixture();
            return;
        }

        const auto* binding = eng.drivers().active_seat_mcp("101");
        CHECK(binding != nullptr);
        if (binding == nullptr) {
            close_fixture();
            return;
        }
        CHECK(!binding->credential.empty());
        CHECK(!binding->claude_mcp_config_path.empty());
        CHECK(binding->mcp_config_dir.find("/mcp/rowan/ep-") != std::string::npos ||
              binding->mcp_config_dir.find("\\mcp\\rowan\\ep-") != std::string::npos);
        CHECK(fs::is_regular_file(binding->claude_mcp_config_path));

        // Invalid ai_name path segments MUST be refused before touching the filesystem!
        drivers::SessionConfig bad_ai = sc;
        bad_ai.session_id = "bad-seg";
        bad_ai.ai_name = "../rowan";
        drivers::DriverSessionManager::SeatMcpBinding bad_out;
        CHECK(!eng.seat_endpoints()->acquire(bad_ai, true, false, bad_out).is_ok());

        const auto spawned = host.spawned_specs();
        CHECK(!spawned.empty());
        const auto& claude_argv = spawned.back().argv;
        const std::string mcp_cfg_arg = argv_value_after(claude_argv, "--mcp-config");
        CHECK(mcp_cfg_arg == binding->claude_mcp_config_path);

        drivers::JsonValue doc;
        CHECK(drivers::parse_json(read_file(mcp_cfg_arg), doc).is_ok());
        const auto* nexus_srv = doc.get("mcpServers") ? doc.get("mcpServers")->get("nexus") : nullptr;
        CHECK(nexus_srv != nullptr);
        CHECK(nexus_srv->get_str("type").value_or("") == "stdio");
        CHECK(nexus_srv->get_str("command").value_or("") == binding->mcp_command.command);
        CHECK(nexus_srv->get("args") != nullptr && nexus_srv->get("args")->as_array() != nullptr);
        // Its tools are loaded from the start, and a call that is long silent is not ended (v1 driver.ts:553-555).
        CHECK(nexus_srv->get_bool("alwaysLoad") == true && nexus_srv->get_i64("timeout") == 2147483647);
    }

    // ---- 2. Codex (initialize sessionMcp + -c mcp_servers.nexus.* + 27 approved tools + thread/start) ----
    {
        drivers::SessionConfig sc;
        sc.session_id = "102";
        sc.ai_name = "rowan";
        sc.harness = drivers::Harness::Codex;
        sc.account = "fixture-codex";
        sc.binary = "/bin/sh";
        sc.account_home = (acct_root / "codex/rowan").string();
        sc.project_dir = (work_root / "rowan").string();
        sc.include_project_tools = true;
        fs::create_directories(sc.account_home);

        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        if (!check_driver_start(eng.drivers().start_driver("102"), "102")) {
            close_fixture();
            return;
        }

        const auto* binding = eng.drivers().active_seat_mcp("102");
        CHECK(binding != nullptr);
        if (binding == nullptr) {
            close_fixture();
            return;
        }
        const auto& codex_argv = host.spawned_specs().back().argv;
        CHECK(argv_contains_prefix(codex_argv, "mcp_servers.nexus.command="));
        CHECK(argv_contains_prefix(codex_argv, "mcp_servers.nexus.args="));
        CHECK(argv_contains(codex_argv, "mcp_servers.nexus.startup_timeout_sec=15"));
        CHECK(argv_contains(codex_argv, "mcp_servers.nexus.tool_timeout_sec=2147483647"));
        for (const auto& approved : drivers::codex_approved_mcp_tools()) {
            CHECK(argv_contains(codex_argv, "mcp_servers.nexus.tools." + approved + ".approval_mode=\"approve\""));
        }

        const auto lines = written_stdin;
        CHECK(!lines.empty());
        drivers::JsonValue init_doc;
        CHECK(drivers::parse_json(last_open(lines), init_doc).is_ok());
        CHECK(init_doc.get_str("method").value_or("") == "initialize");
        const auto* caps = init_doc.get("params") ? init_doc.get("params")->get("capabilities") : nullptr;
        CHECK(caps != nullptr && caps->get_bool("experimentalApi") == true);
        const auto* req_caps = caps->get("requestedCapabilities") ? caps->get("requestedCapabilities")->as_array() : nullptr;
        CHECK(req_caps != nullptr && req_caps->size() == 1 && ((*req_caps)[0].as_string() ? *(*req_caps)[0].as_string() : "") == "sessionMcp");
    }

    // ---- 3. Grok (session/new & session/load mcpServers + separate child batch endpoint is_child=true) ----
    {
        drivers::SessionConfig sc;
        sc.session_id = "103";
        sc.ai_name = "rowan";
        sc.harness = drivers::Harness::Grok;
        sc.account = "fixture-grok";
        sc.binary = "/bin/sh";
        sc.account_home = (acct_root / "grok/rowan").string();
        sc.project_dir = (work_root / "rowan").string();
        sc.include_project_tools = true;
        fs::create_directories(sc.account_home);

        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        if (!check_driver_start(eng.drivers().start_driver("103"), "103")) {
            close_fixture();
            return;
        }

        const auto* parent_mcp = eng.drivers().active_seat_mcp("103");
        CHECK(parent_mcp != nullptr);
        const auto lines = written_stdin;
        CHECK(lines.size() >= 2);
        drivers::JsonValue snew;
        CHECK(drivers::parse_json(last_open(lines), snew).is_ok());
        CHECK(snew.get_str("method").value_or("") == "session/new");
        const auto* params = snew.get("params");
        const auto* mcp_servers = params ? params->get("mcpServers") : nullptr;
        const auto* srvs = mcp_servers ? mcp_servers->as_array() : nullptr;
        CHECK(srvs != nullptr && srvs->size() == 1);
        if (parent_mcp == nullptr || srvs == nullptr || srvs->size() != 1) {
            close_fixture();
            return;
        }
        CHECK((*srvs)[0].get_str("name").value_or("") == "nexus_project");
        CHECK((*srvs)[0].get_str("command").value_or("") == parent_mcp->mcp_command.command);
        CHECK((*srvs)[0].get("env") != nullptr && (*srvs)[0].get("env")->as_array() != nullptr);

        // Grok start_driver automatically provisions a distinct is_child=true endpoint for GrokBatchRunner workers!
        const auto* auto_child_mcp = eng.drivers().active_child_seat_mcp("103");
        CHECK(auto_child_mcp != nullptr);
        if (auto_child_mcp != nullptr) {
            CHECK(!auto_child_mcp->credential.empty() && auto_child_mcp->credential != parent_mcp->credential);
            const auto parent_id = eng.identity_for_driver_credential(parent_mcp->credential);
            const auto child_id = eng.identity_for_driver_credential(auto_child_mcp->credential);
            CHECK(parent_id.has_value() && parent_id->ai_name == "rowan" && parent_id->session_id == "103" && !parent_id->is_child);
            CHECK(child_id.has_value() && child_id->ai_name == "rowan" && child_id->session_id == "103" && child_id->is_child);
        }
        host.inject_crash_all(9);
        (void)eng.drivers().poll_session("101", 0, 1100); (void)eng.drivers().poll_session("102", 0, 1100); (void)eng.drivers().poll_session("103", 0, 1100);
    }

    // ---- 4. Antigravity (parent ACP gets is_child=false; room/.agents/mcp_config.json gets is_child=true!) ----
    {
        const fs::path agy_home = acct_root / "antigravity/rowan";
        const fs::path stale_mcp = agy_home / "room" / "tab-104" / ".agents" / "mcp_config.json";
        write_file(stale_mcp, R"({"mcpServers":{"stale":{"command":"/bin/false"}}})");
        CHECK(fs::exists(stale_mcp));

        drivers::SessionConfig sc;
        sc.session_id = "104";
        sc.ai_name = "rowan";
        sc.harness = drivers::Harness::Antigravity;
        sc.account = "fixture-antigravity";
        sc.binary = "/bin/sh";
        sc.account_home = agy_home.string();
        sc.project_dir = (work_root / "rowan").string();
        sc.include_project_tools = true;

        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        if (!check_driver_start(eng.drivers().start_driver("104"), "104")) {
            close_fixture();
            return;
        }
        // Stale room mcp_config.json removed via O_NOFOLLOW unlinkat before session/new opens (v1 nexus#2116)!
        CHECK(!fs::exists(stale_mcp));

        const auto* agy_mcp = eng.drivers().active_seat_mcp("104");
        const auto* agy_child_mcp = eng.drivers().active_child_seat_mcp("104");
        CHECK(agy_mcp != nullptr && agy_child_mcp != nullptr);
        if (agy_mcp == nullptr || agy_child_mcp == nullptr) {
            close_fixture();
            return;
        }
        CHECK(agy_mcp->credential != agy_child_mcp->credential);
        CHECK(agy_mcp->mcp_command.args != agy_child_mcp->mcp_command.args);
        const auto agy_parent_id = eng.identity_for_driver_credential(agy_mcp->credential);
        const auto agy_child_id = eng.identity_for_driver_credential(agy_child_mcp->credential);
        CHECK(agy_parent_id.has_value() && !agy_parent_id->is_child);
        CHECK(agy_child_id.has_value() && agy_child_id->is_child);

        drivers::JsonValue snew;
        CHECK(drivers::parse_json(last_open(written_stdin), snew).is_ok());
        CHECK(snew.get_str("method").value_or("") == "session/new");
        CHECK(snew.get("params")->get_str("cwd") == (agy_home / "room/tab-104").string());
        const auto* srvs = snew.get("params")->get("mcpServers")->as_array();
        CHECK(srvs != nullptr && srvs->size() == 1);
        CHECK((*srvs)[0].get_str("name").value_or("") == "nexus_project");
        const auto* snew_args = (*srvs)[0].get("args")->as_array();
        CHECK(snew_args != nullptr && !snew_args->empty());
        // Parent ACP session/new MUST receive the is_child=false endpoint!
        CHECK((snew_args->back().as_string() ? *snew_args->back().as_string() : "") ==
              agy_mcp->mcp_command.args.back());

        // Once agy answers session/new with sessionId, room/.agents/mcp_config.json receives is_child=true!
        host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"agy-conv-104"}})");
        CHECK(eng.drivers().poll_session("104", 0, 1200).is_ok());
        CHECK(fs::is_regular_file(stale_mcp));
        drivers::JsonValue room_doc;
        CHECK(drivers::parse_json(read_file(stale_mcp), room_doc).is_ok());
        const auto* room_srv = room_doc.get("mcpServers")->get("nexus_project");
        CHECK(room_srv != nullptr);
        CHECK(room_srv->get_bool("eager") == true);
        CHECK(room_srv->get_str("command").value_or("") == agy_child_mcp->mcp_command.command);
        const auto* first_room_arr = room_srv->get("args")->as_array();
        CHECK(first_room_arr != nullptr && !first_room_arr->empty());
        CHECK((first_room_arr->back().as_string() ? *first_room_arr->back().as_string() : "") ==
              agy_child_mcp->mcp_command.args.back());
        const auto first_child_endpoint = agy_child_mcp->mcp_config_dir;

        // Calls over the Antigravity child endpoint (is_child=true, as written to room/.agents/mcp_config.json)
        // are answered as rowan's own are.
        const std::string agy_subagent_cairn = eng.seat_endpoints()->send_virtual_request(
            "104", /*is_child=*/true,
            R"({"jsonrpc":"2.0","id":77,"method":"tools/call","params":{"name":"nexus_cairn","arguments":{"action":"append","args":["note"]}}})");
        CHECK(!agy_subagent_cairn.empty() && agy_subagent_cairn.find("child subagents") == std::string::npos);

        // Resume path A (ACP session/load returns {"jsonrpc":"2.0","id":2,"result":{}} WITHOUT sessionId!):
        std::string agy_restart_ans;
        CHECK(eng.drivers().restart_driver("104", 1250, &agy_restart_ans).is_ok());
        // start_driver removed stale mcp_config.json before session/load!
        CHECK(!fs::exists(stale_mcp));
        drivers::JsonValue sload;
        CHECK(drivers::parse_json(last_open(written_stdin), sload).is_ok());
        CHECK(sload.get_str("method").value_or("") == "session/load");
        CHECK(sload.get("params")->get_str("cwd") == (agy_home / "room/tab-104").string());
        const std::uint64_t load_id = sload.get_u64("id").value_or(0);
        CHECK(load_id != 0);

        host.enqueue_stdout_all("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(load_id) + ",\"result\":{}}");
        CHECK(eng.drivers().poll_session("104", 0, 1260).is_ok());
        // room/.agents/mcp_config.json MUST be re-written with the fresh is_child=true endpoint!
        CHECK(fs::is_regular_file(stale_mcp));
        const auto* resumed_parent_mcp = eng.drivers().active_seat_mcp("104");
        const auto* resumed_child_mcp = eng.drivers().active_child_seat_mcp("104");
        CHECK(resumed_parent_mcp != nullptr && resumed_child_mcp != nullptr);
        if (resumed_parent_mcp == nullptr || resumed_child_mcp == nullptr) {
            close_fixture();
            return;
        }
        CHECK(resumed_child_mcp->mcp_config_dir != first_child_endpoint);
        CHECK(resumed_child_mcp->mcp_command.args != resumed_parent_mcp->mcp_command.args);
        drivers::JsonValue resumed_room_doc;
        CHECK(drivers::parse_json(read_file(stale_mcp), resumed_room_doc).is_ok());
        const auto* resumed_arr = resumed_room_doc.get("mcpServers")->get("nexus_project")->get("args")->as_array();
        CHECK(resumed_arr != nullptr && !resumed_arr->empty());
        CHECK((resumed_arr->back().as_string() ? *resumed_arr->back().as_string() : "") ==
              resumed_child_mcp->mcp_command.args.back());

        // Resume path B (the person prompts before the load is answered): the prompt waits for the answer (row 2.3), and
        // the room's mcp_config.json is there before its line is written.
        CHECK(eng.drivers().restart_driver("104", 1270, &agy_restart_ans).is_ok());
        CHECK(!fs::exists(stale_mcp));
        CHECK(eng.drivers().submit_prompt("104", "turn after resume", nullptr, false, 1280).is_ok());
        drivers::JsonValue second_load;
        CHECK(drivers::parse_json(written_stdin.back(), second_load).is_ok());
        CHECK(second_load.get_str("method").value_or("") == "session/load");
        host.enqueue_stdout_all("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(second_load.get_u64("id").value_or(0)) +
                                ",\"result\":{}}");
        CHECK(eng.drivers().poll_session("104", 0, 1290).is_ok());
        CHECK(fs::is_regular_file(stale_mcp));
        CHECK(written_stdin.back().find("turn after resume") != std::string::npos);

#if !defined(_WIN32)
        // Follow-up D: O_NOFOLLOW symlink refusal on Antigravity pre-boot mcp_config.json removal!
        const fs::path victim_dir = acct_root / "symlink-victim";
        const fs::path victim_file = victim_dir / "mcp_config.json";
        write_file(victim_file, "DO_NOT_UNLINK");
        const fs::path bad_home = acct_root / "agy-symlink-home";
        fs::create_directories(bad_home / "room");
        std::error_code sym_ec;
        fs::create_directory_symlink(victim_dir, bad_home / "room" / ".agents", sym_ec);
        if (!sym_ec) {
            CHECK(!drivers::remove_antigravity_mcp_config_nofol(bad_home.string()).is_ok());
            CHECK(fs::exists(victim_file) && read_file(victim_file) == "DO_NOT_UNLINK");
        }
#endif

        host.inject_crash_all(9);
        (void)eng.drivers().poll_session("104", 0, 1300);
    }

    // ---- 5. Muse (initialize sessionMcp, session/start promptUnmatched + config.mcpServers.nexus, session/resume) ----
    {
        const fs::path muse_home = acct_root / "muse/rowan";
        fs::create_directories(muse_home);
        drivers::SessionConfig sc;
        sc.session_id = "105";
        sc.ai_name = "rowan";
        sc.harness = drivers::Harness::Muse;
        sc.account = "fixture-muse";
        sc.binary = "/bin/sh";
        sc.account_home = muse_home.string();
        sc.project_dir = (work_root / "rowan").string();
        sc.model = "muse-spark-1.3";
        sc.include_project_tools = true;

        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        if (!check_driver_start(eng.drivers().start_driver("105"), "105")) {
            close_fixture();
            return;
        }
        // Its start asks one thing after another (muse_host.cpp): answered up to the open.
        const auto up_to_open = [&](std::uint64_t now) {
            for (int i = 0; i < drivers::muse_answers::kStartPolls; ++i) {
                drivers::JsonValue asked;
                CHECK(drivers::parse_json(written_stdin.back(), asked).is_ok());
                const std::string method = asked.get_str("method").value_or("");
                if (method == "session/start" || method == "session/resume") return;
                for (const auto& l : drivers::muse_answers::at_start(written_stdin.back(), "")) host.enqueue_stdout_all(l);
                CHECK(eng.drivers().poll_session("105", 0, now).is_ok());
            }
        };
        up_to_open(1450);

        const auto* muse_mcp = eng.drivers().active_seat_mcp("105");
        CHECK(muse_mcp != nullptr);
        if (muse_mcp == nullptr) {
            close_fixture();
            return;
        }
        const auto lines = written_stdin;
        CHECK(lines.size() >= 2);
        drivers::JsonValue init_doc, start_doc;
        CHECK(drivers::parse_json(last_initialize(lines), init_doc).is_ok());
        CHECK(drivers::parse_json(last_open(lines), start_doc).is_ok());

        const auto* req_caps = init_doc.get("params")->get("capabilities")->get("requestedCapabilities")->as_array();
        CHECK(req_caps != nullptr && req_caps->size() == 1 && ((*req_caps)[0].as_string() ? *(*req_caps)[0].as_string() : "") == "sessionMcp");

        CHECK(start_doc.get_str("method").value_or("") == "session/start");
        const auto* sp = start_doc.get("params");
        CHECK(sp != nullptr);
        CHECK(sp->get_str("approvalMode").value_or("") == "promptUnmatched");
        CHECK(sp->get_str("modelId").value_or("") == "muse-spark-1.3");
        const auto* msrv = sp->get("config")->get("mcpServers")->get("nexus");
        CHECK(msrv != nullptr);
        CHECK(msrv->get_str("transport").value_or("") == "stdio");
        CHECK(msrv->get_str("framing").value_or("") == "lineDelimitedJson");
        CHECK(msrv->get_str("command").value_or("") == muse_mcp->mcp_command.command);

        // Bind Muse sessionId, restart driver, and verify session/resume carries config.mcpServers.nexus too!
        for (const auto& l : drivers::muse_answers::at_start(lines.back(), "muse-sid-99")) host.enqueue_stdout_all(l);
        CHECK(eng.drivers().poll_session("105", 0, 1500).is_ok());
        CHECK(eng.drivers().session("105")->vendor_session_id == "muse-sid-99");

        const std::string old_cred = muse_mcp->credential;
        std::string restart_ans;
        CHECK(eng.drivers().restart_driver("105", 1600, &restart_ans).is_ok());
        // Old credential MUST be revoked on restart!
        CHECK(!eng.identity_for_driver_credential(old_cred).has_value());
        CHECK(eng.handle_driver_rpc(old_cred, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})")
                  .find("REFUSED: unknown driver credential") != std::string::npos);

        up_to_open(1610);
        const auto lines_after = written_stdin;
        drivers::JsonValue resume_doc;
        CHECK(drivers::parse_json(last_open(lines_after), resume_doc).is_ok());
        CHECK(resume_doc.get_str("method").value_or("") == "session/resume");
        const auto* rp = resume_doc.get("params");
        CHECK(rp != nullptr);
        CHECK(rp->get_str("sessionId").value_or("") == "muse-sid-99");
        CHECK(rp->get_bool("excludeItems") == true);
        CHECK(rp->get_str("missingInputAssets").value_or("") == "report");
        CHECK(rp->get("config")->get("mcpServers")->get("nexus")->get_str("framing").value_or("") == "lineDelimitedJson");
    }

    // ---- 6. Linux --dial-fd launch spec verification across harnesses (synthetic dial_fd mode) ----
    {
        drivers::HarnessLaunchOptions codex_linux;
        codex_linux.harness = drivers::Harness::Codex;
        codex_linux.binary = "/usr/bin/codex";
        codex_linux.account_home = (acct_root / "codex-linux").string();
        codex_linux.include_project_tools = true;
        codex_linux.wall.dial_fd = 37;
        codex_linux.wall.mcp_bridge_bin = "/opt/nexus/nexus-wall-exec";
        drivers::HarnessLaunchSpec lspec;
        CHECK(drivers::build_launch_spec(codex_linux, lspec).is_ok());
        CHECK(argv_contains(lspec.argv, "mcp_servers.nexus.command=\"/opt/nexus/nexus-wall-exec\""));
        CHECK(argv_contains(lspec.argv, "mcp_servers.nexus.args=[\"dial\",\"--fd\",\"37\"]"));
    }

    close_fixture();
}

void test_transport_caller_context_child_refusals_and_spoof_resistance() {
    nexus::app::store::MemFs disk;  // the store's: nothing here asks anything of a real one
    const std::string dir = "seat-ep-identity-policy";
    setup_roster_dir(dir);
    FakeBusClock clock(2000);
    drivers::MockProcessHost host;

    engine::EngineConfig cfg;
    cfg.store_fs_override = &disk;
    cfg.state_dir = fs::absolute(fs::path(dir)).string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    // Capture exact CallerContext observed at the broker for every async tool call!
    std::vector<broker::CallerContext> seen_callers;
    eng.set_async_mcp_tool_planner(
        [&seen_callers](const broker::CallerContext& caller,
                        const std::string& tool_name,
                        const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            seen_callers.push_back(caller);
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 5000;
            plan.work = [ai = caller.ai_name, sid = caller.session_id, ch = caller.is_child](
                            const std::atomic<bool>&) {
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "fleet-ok:" + ai + ":" + sid + ":" + (ch ? "1" : "0");
                r.capability = "fleet.status";
                return r;
            };
            return plan;
        });

    const fs::path work_emma = fs::absolute(fs::path(dir) / "work" / "emma");
    const fs::path work_rowan = fs::absolute(fs::path(dir) / "work" / "rowan");
    fs::create_directories(work_emma);
    fs::create_directories(work_rowan);

    const fs::path acct_emma = fs::absolute(fs::path(dir) / "harness" / "claude" / "emma");
    fs::create_directories(acct_emma);
    drivers::SessionConfig s_emma;
    s_emma.session_id = "41";
    s_emma.ai_name = "emma";  // non-admin seat (walled!)
    s_emma.harness = drivers::Harness::Claude;
    s_emma.account = "fixture";
    s_emma.binary = "/bin/sh";
    s_emma.account_home = acct_emma.string();
    s_emma.project_dir = work_emma.string();
    s_emma.include_project_tools = true;
    CHECK(eng.drivers().create_or_update_session(s_emma).is_ok());
    CHECK(eng.drivers().start_driver("41").is_ok());

    drivers::SessionConfig s_rowan;
    s_rowan.session_id = "42";
    s_rowan.ai_name = "rowan";  // admin seat
    s_rowan.harness = drivers::Harness::Mock;
    s_rowan.binary = "/bin/mock";
    s_rowan.project_dir = work_rowan.string();
    s_rowan.include_project_tools = true;
    CHECK(eng.drivers().create_or_update_session(s_rowan).is_ok());
    CHECK(eng.drivers().start_driver("42").is_ok());

    drivers::DriverSessionManager::SeatMcpBinding emma_child;
    drivers::DriverSessionManager::SeatMcpBinding rowan_child;
    CHECK(eng.drivers().acquire_child_seat_mcp("41", emma_child).is_ok());
    CHECK(eng.drivers().acquire_child_seat_mcp("42", rowan_child).is_ok());

    // 1. Parent and child seat endpoints carry real session_id ("41", "42" — NEVER "0"!) and bound is_child!
    std::vector<std::string> async_out;
    for (const auto& [sid, is_ch, id] : std::vector<std::tuple<std::string, bool, int>>{
             {"41", false, 1}, {"41", true, 2}, {"42", false, 3}, {"42", true, 4}}) {
        CHECK(eng.seat_endpoints()->send_virtual_request(
            sid, is_ch,
            "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_fleet\",\"arguments\":{\"action\":\"status\"}}}",
            [&async_out](std::string r) { async_out.push_back(std::move(r)); }).empty());
        CHECK(eng.async_jobs().run_next_manual_work());
        CHECK(eng.drain_async_completions() == 1);
    }
    CHECK(async_out.size() == 4);
    for (const auto& ao : async_out) {
        CHECK(ao.find("fleet-ok") != std::string::npos);
    }

    CHECK(seen_callers.size() == 4);
    if (seen_callers.size() == 4) {
        CHECK(seen_callers[0].ai_name == "emma" && seen_callers[0].session_id == "41" && !seen_callers[0].is_child && !seen_callers[0].is_admin);
        CHECK(seen_callers[1].ai_name == "emma" && seen_callers[1].session_id == "41" && seen_callers[1].is_child && !seen_callers[1].is_admin);
        CHECK(seen_callers[2].ai_name == "rowan" && seen_callers[2].session_id == "42" && !seen_callers[2].is_child && seen_callers[2].is_admin);
        CHECK(seen_callers[3].ai_name == "rowan" && seen_callers[3].session_id == "42" && seen_callers[3].is_child && seen_callers[3].is_admin);
    }

    // 2. A sub-agent may do what its AI may (v1: one connection for both), and the audit marks the call.
    const std::string cairn_child = eng.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"nexus_cairn","arguments":{"action":"append","args":["note"]}}})");
    CHECK(!cairn_child.empty() && cairn_child.find("child subagents") == std::string::npos);

    const std::string sec_set_child = eng.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"nexus_secrets","arguments":{"action":"set","name":"FOO"}}})");
    CHECK(!sec_set_child.empty() && sec_set_child.find("child subagents") == std::string::npos);

    // The admin's sub-agent is answered as the admin, and the audit says it was the sub-agent. Direct engine ops and
    // nexus_game_call, which v1 did not have, stay the AI's own.
    const std::string admin_child_grant = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":12,"method":"tools/call","params":{"name":"nexus_secrets","arguments":{"action":"grant","seat":"emma","names":["TOK"]}}})");
    CHECK(!admin_child_grant.empty() && admin_child_grant.find("SEC REFUSED") == std::string::npos);
    CHECK(eng.tool_audit().back().is_child && eng.tool_audit().back().caller_ai == "rowan");

    const std::string admin_child_gh = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":13,"method":"tools/call","params":{"name":"nexus_github","arguments":{"args":["pr","merge","1","--repo","robotgamedevelopers/nexus"]}}})");
    CHECK(!admin_child_gh.empty() && admin_child_gh.find("SEC-02 REFUSED") == std::string::npos);

    // Follow-up A: Seat endpoints serve JSON-RPC 2.0 MCP ONLY (raw {"op": ...} refused for BOTH child AND parent,
    // including admin seat "42"!). Direct C++ handle_driver_rpc also retains its inner child defense-in-depth check.
    const std::string child_raw_op = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/true,
        R"({"op":"store.get","kind":"user.pref","key":"k"})");
    CHECK(child_raw_op.find("REFUSED: seat MCP endpoints accept JSON-RPC 2.0 MCP requests only") != std::string::npos);

    const std::string admin_parent_raw_op = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/false,
        R"({"op":"starlark.reload"})");
    CHECK(admin_parent_raw_op.find("REFUSED: seat MCP endpoints accept JSON-RPC 2.0 MCP requests only") !=
          std::string::npos);

    const std::string inner_child_raw = eng.handle_driver_rpc(
        rowan_child.credential, R"({"op":"store.get","kind":"user.pref","key":"k"})");
    CHECK(inner_child_raw.find("REFUSED: child subagent endpoints only serve MCP tools") != std::string::npos);

    const std::string child_game_call = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":14,"method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"scripts/sprint/mcp_verbs.star","fn":"dispatch","args":["status",{}]}}})");
    CHECK(child_game_call.find("REFUSED: child subagents cannot invoke direct Starlark RPCs") != std::string::npos);

    // 3. Follow-up E: Cross-seat spoofing refused at strict schema gate AND transport CallerContext verified by exact fields!
    seen_callers.clear();
    const std::string schema_spoof = eng.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/false,
        R"({"jsonrpc":"2.0","id":20,"method":"tools/call","params":{"name":"nexus_duty","arguments":{"state":"available","caller":"rowan"}}})");
    drivers::JsonValue schema_spoof_doc;
    CHECK(drivers::parse_json(schema_spoof, schema_spoof_doc).is_ok());
    const auto* schema_res = schema_spoof_doc.get("result");
    CHECK(schema_res != nullptr && schema_res->get_bool("isError") == true);
    const auto* schema_arr = (schema_res && schema_res->get("content")) ? schema_res->get("content")->as_array() : nullptr;
    CHECK(schema_arr != nullptr && schema_arr->size() == 1);
    if (schema_arr != nullptr && !schema_arr->empty()) {
        const std::string err_txt = (*schema_arr)[0].get_str("text").value_or("");
        CHECK(err_txt == "SEC REFUSED: caller identity fields cannot appear in tool arguments; caller is bound by session");
    }
    CHECK(seen_callers.empty());

    // Even when a valid-schema tool carries free-form args mentioning "rowan", transport CallerContext is strictly ("emma", "41", is_child=false, is_admin=false)!
    std::string spoof_async_reply;
    CHECK(eng.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/false,
        R"({"jsonrpc":"2.0","id":21,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status","args":["--as=rowan"]}}})",
        [&spoof_async_reply](std::string r) { spoof_async_reply = std::move(r); }).empty());
    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(eng.drain_async_completions() == 1);
    CHECK(seen_callers.size() == 1);
    if (!seen_callers.empty()) {
        CHECK(seen_callers[0].ai_name == "emma");
        CHECK(seen_callers[0].session_id == "41");
        CHECK(!seen_callers[0].is_child);
        CHECK(!seen_callers[0].is_admin);
    }
    drivers::JsonValue spoof_doc;
    CHECK(drivers::parse_json(spoof_async_reply, spoof_doc).is_ok());
    const auto* spoof_content = spoof_doc.get("result") ? spoof_doc.get("result")->get("content") : nullptr;
    const auto* spoof_arr = spoof_content ? spoof_content->as_array() : nullptr;
    CHECK(spoof_arr != nullptr && spoof_arr->size() == 1);
    if (spoof_arr != nullptr && !spoof_arr->empty()) {
        const std::string text = (*spoof_arr)[0].get_str("text").value_or("");
        CHECK(text == "fleet-ok:emma:41:0");
        CHECK(text.find("rowan") == std::string::npos);
    }

    const std::string emma_store = eng.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/false,
        R"({"op":"store.put","kind":"user.notes","key":"x","value":"y"})");
    CHECK(emma_store.find("REFUSED: seat MCP endpoints accept JSON-RPC 2.0 MCP requests only") != std::string::npos);

    eng.close();
    (void)cp::remove_tree(dir);
}

void test_slash_stop_cancels_only_target_seat_async_jobs() {
    nexus::app::store::MemFs disk;  // the store's: nothing here asks anything of a real one
    // Rowan's required Row 1.3 test: Seat A ("emma", session "41") and Seat B ("rowan", session "42")
    // each have an active async job submitted over their respective per-seat endpoints; /stop on Seat A
    // cancels Seat A's job while Seat B's job continues and delivers its reply untouched!
    const std::string dir = "seat-ep-cross-ai-stop";
    setup_roster_dir(dir);
    FakeBusClock clock(5000);
    sync_layer::MemoryChannelPair link;
    drivers::MockProcessHost host;

    engine::EngineConfig cfg;
    cfg.store_fs_override = &disk;
    cfg.state_dir = fs::absolute(fs::path(dir)).string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;
    cfg.allow_window_prompt = [](const std::string& sid, const std::string& ai) {
        return (sid == "41" && ai == "emma") || (sid == "42" && ai == "rowan");
    };

    engine::UnifiedServerEngine server(cfg);
    CHECK(server.open().ok());

    int emma_cancels = 0;
    int rowan_cancels = 0;
    std::map<std::string, std::uint64_t> jid_by_ai;
    server.set_async_mcp_tool_planner(
        [&](const broker::CallerContext& caller,
            const std::string& tool_name,
            const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 60000;
            plan.work = [ai = caller.ai_name, sid = caller.session_id](const std::atomic<bool>&) {
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "ok-from-" + ai + "-session-" + sid;
                r.capability = "fleet.status";
                return r;
            };
            plan.on_cancel = [ai = caller.ai_name, &emma_cancels, &rowan_cancels]() {
                if (ai == "emma") ++emma_cancels;
                if (ai == "rowan") ++rowan_cancels;
            };
            plan.on_submitted = [ai = caller.ai_name, &jid_by_ai](std::uint64_t jid) {
                jid_by_ai[ai] = jid;
            };
            return plan;
        });

    for (const auto& [sid, ai] : std::vector<std::pair<std::string, std::string>>{{"41", "emma"}, {"42", "rowan"}}) {
        const fs::path pdir = fs::absolute(fs::path(dir) / "work" / ai);
        const fs::path adir = fs::absolute(fs::path(dir) / "harness" / "claude" / ai);
        fs::create_directories(pdir);
        fs::create_directories(adir);
        drivers::SessionConfig sc;
        sc.session_id = sid;
        sc.ai_name = ai;
        sc.harness = (ai == "emma") ? drivers::Harness::Claude : drivers::Harness::Mock;
        sc.account = "fixture";
        sc.binary = (ai == "emma") ? "/bin/sh" : "/bin/mock";
        sc.account_home = adir.string();
        sc.project_dir = pdir.string();
        sc.include_project_tools = true;
        CHECK(server.drivers().create_or_update_session(sc).is_ok());
        CHECK(server.drivers().start_driver(sid).is_ok());
    }

    CHECK(server.start_sync_channel(link.server_side()).ok());
    engine::UnifiedWindowEngine window(cfg);
    CHECK(window.open(&link.window_side()).ok());
    auto* replica = window.window_sync();
    CHECK(replica != nullptr);
    const auto pump = [&] {
        for (int i = 0; i < 6; ++i) {
            server.pump_sync();
            CHECK(replica->tick().is_ok());
        }
    };
    pump();

    std::vector<std::string> emma_replies;
    std::vector<std::string> rowan_replies;

    // emma is in a turn, as a tool's caller is: her driver, and with it her endpoint, outlives the /stop until it ends.
    CHECK(window.submit_session_prompt("41", "ask the fleet").is_ok());
    pump();
    CHECK(server.drivers().session("41")->open_turn != 0);
    // Both emma (session 41) and rowan (session 42) submit async jobs over their per-seat endpoints!
    CHECK(server.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/false,
        R"({"jsonrpc":"2.0","id":101,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        [&emma_replies](std::string r) { emma_replies.push_back(std::move(r)); }).empty());
    CHECK(server.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/false,
        R"({"jsonrpc":"2.0","id":102,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        [&rowan_replies](std::string r) { rowan_replies.push_back(std::move(r)); }).empty());

    CHECK(server.running_async_job_count() == 2);
    clock.advance_ms(3000);
    // Drain refusal names BOTH real AI seats ("emma" and "rowan"), never the owner ("pat")!
    CHECK(server.async_drain_refusal() ==
          "async jobs in flight: emma nexus_fleet 3s, rowan nexus_fleet 3s");

    // Issue "/stop" on emma's tab ("41")!
    CHECK(window.submit_session_prompt("41", "/stop").is_ok());
    pump();

    // emma's job is cancelled immediately; rowan's job is untouched!
    CHECK(emma_cancels == 1);
    CHECK(rowan_cancels == 0);
    CHECK(server.running_async_job_count() == 1);
    CHECK(server.drain_async_completions() == 1);
    CHECK(emma_replies.size() == 1 && emma_replies[0].find("STOPPED:") != std::string::npos);
    CHECK(rowan_replies.empty());
    CHECK(server.async_jobs().finish_manual_worker(jid_by_ai["emma"]));

    // rowan's job finishes and delivers normally with session_id="42"!
    CHECK(server.async_jobs().finish_manual_worker(jid_by_ai["rowan"]));
    CHECK(server.drain_async_completions() == 1);
    CHECK(rowan_replies.size() == 1);
    CHECK(rowan_replies[0].find("ok-from-rowan-session-42") != std::string::npos);
    CHECK(emma_replies.size() == 1);
    CHECK(server.async_drain_refusal().empty());

    server.close();
    (void)cp::remove_tree(dir);
}

void test_deferred_async_reply_never_leaks_other_seat_starlark_error() {
    nexus::app::store::MemFs disk;  // the store's: nothing here asks anything of a real one
    const std::string dir = "seat-ep-no-starlark-err-leak";
    setup_roster_dir(dir);
    FakeBusClock clock(4000);
    drivers::MockProcessHost host;

    const fs::path game_root = fs::absolute(fs::path(dir) / "game");
    write_file(game_root / "scripts" / "ok.star", "def ping():\n    return 1\n");

    engine::EngineConfig cfg;
    cfg.store_fs_override = &disk;
    cfg.state_dir = fs::absolute(fs::path(dir)).string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.game_dir = game_root.string();
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    eng.set_async_mcp_tool_planner(
        [](const broker::CallerContext& caller,
           const std::string& tool_name,
           const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 30000;
            plan.work = [ai = caller.ai_name](const std::atomic<bool>&) {
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "clean-async-reply-" + ai;
                r.capability = "fleet.status";
                return r;
            };
            return plan;
        });

    const fs::path work_emma = fs::absolute(fs::path(dir) / "work" / "emma");
    const fs::path acct_emma = fs::absolute(fs::path(dir) / "harness" / "claude" / "emma");
    const fs::path work_rowan = fs::absolute(fs::path(dir) / "work" / "rowan");
    fs::create_directories(work_emma);
    fs::create_directories(acct_emma);
    fs::create_directories(work_rowan);

    drivers::SessionConfig s_emma;
    s_emma.session_id = "41";
    s_emma.ai_name = "emma";
    s_emma.harness = drivers::Harness::Claude;
    s_emma.account = "fixture";
    s_emma.binary = "/bin/sh";
    s_emma.account_home = acct_emma.string();
    s_emma.project_dir = work_emma.string();
    s_emma.include_project_tools = true;
    CHECK(eng.drivers().create_or_update_session(s_emma).is_ok());
    CHECK(eng.drivers().start_driver("41").is_ok());

    const auto* emma_mcp = eng.drivers().active_seat_mcp("41");
    CHECK(emma_mcp != nullptr);
    const std::string emma_ep_dir = emma_mcp->mcp_config_dir;
    CHECK(emma_ep_dir.find("/mcp/emma/ep-") != std::string::npos ||
          emma_ep_dir.find("\\mcp\\emma\\ep-") != std::string::npos);
    CHECK(fs::is_directory(emma_ep_dir));

    drivers::SessionConfig s_rowan;
    s_rowan.session_id = "42";
    s_rowan.ai_name = "rowan";
    s_rowan.harness = drivers::Harness::Mock;
    s_rowan.binary = "/bin/mock";
    s_rowan.project_dir = work_rowan.string();
    s_rowan.include_project_tools = true;
    CHECK(eng.drivers().create_or_update_session(s_rowan).is_ok());
    CHECK(eng.drivers().start_driver("42").is_ok());

    // 1. Seat A (emma) starts a deferred async MCP tool call.
    std::vector<std::string> emma_late_replies;
    CHECK(eng.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/false,
        R"({"jsonrpc":"2.0","id":301,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        [&emma_late_replies](std::string r) { emma_late_replies.push_back(std::move(r)); }).empty());
    CHECK(eng.running_async_job_count() == 1);

    // 2. While Seat A's async call is in flight, a broken Starlark reload populates starlark_last_error(),
    //    and Seat B's unrelated synchronous RPC reply says nothing of it.
    write_file(game_root / "scripts" / "broken.star", "def broken(:\n");
    (void)eng.reload_starlark_if_changed();
    CHECK(!eng.starlark_last_error().empty());
    const std::string rowan_sync = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/false,
        R"({"jsonrpc":"2.0","id":302,"method":"tools/list"})");
    CHECK(rowan_sync.find("starlark_error") == std::string::npos && rowan_sync.find("broken.star") == std::string::npos);

    // 3. Seat A's async worker completes and delivers: the starlark_error MUST NOT leak onto Seat A's reply either!
    CHECK(eng.async_jobs().run_next_manual_work());
    CHECK(eng.drain_async_completions() == 1);
    CHECK(emma_late_replies.size() == 1);
    if (!emma_late_replies.empty()) {
        CHECK(emma_late_replies[0].find("clean-async-reply-emma") != std::string::npos);
        CHECK(emma_late_replies[0].find("starlark_error") == std::string::npos);
    }

    // 4. Releasing Seat A's endpoint removes claude-mcp.json and rmdir's ep_dir cleanly!
    eng.seat_endpoints()->release("41", /*is_child=*/false);
    CHECK(!fs::exists(emma_ep_dir));

    eng.close();
    (void)cp::remove_tree(dir);
}

}  // namespace

void test_removed_and_demoted_ais_json_seats_across_reopen() {
    nexus::app::store::MemFs disk;  // the store's: nothing here asks anything of a real one
    // BLOCKING 2: Boot 1 has "keep_admin" (admin: true), "former_admin" (admin: true), and "removed_ai" (admin: false).
    // Boot 2 on the same state_dir removes "removed_ai" and demotes "former_admin" to admin: false.
    // Stale store("roster", "ai:removed_ai") is erased, "removed_ai" cannot issue credentials, and
    // "former_admin" no longer holds is_admin == true!
    const std::string dir = "seat-ep-stale-roster-reopen";
    (void)cp::remove_tree(dir);
    write_file(fs::path(dir) / "nexus-config" / "accounts.json",
               R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"})"
               R"(,{"name":"fixture-codex","provider":"codex","billing":"subscription"},{"name":"fixture-grok","provider":"grok","billing":"subscription"},{"name":"fixture-antigravity","provider":"antigravity","billing":"subscription"},{"name":"fixture-muse","provider":"muse","billing":"subscription"}]})");
    write_file(fs::path(dir) / "nexus-config" / "ais.json",
               R"({"version":2,"ais":[)"
               R"({"name":"keep_admin","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":true},)"
               R"({"name":"former_admin","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":true},)"
               R"({"name":"removed_ai","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":false}]})");
    nexus::app::test::store_claude_fixture_tokens(fs::path(dir) / "nexus-config");

    FakeBusClock clock(1000);
    drivers::MockProcessHost host;

    {
        engine::EngineConfig cfg;
        cfg.store_fs_override = &disk;
        cfg.state_dir = fs::absolute(fs::path(dir)).string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;

        engine::UnifiedServerEngine eng1(cfg);
        CHECK(eng1.open().ok());
        CHECK(eng1.seat_is_admin("keep_admin"));
        CHECK(eng1.seat_is_admin("former_admin"));
        CHECK(!eng1.seat_is_admin("removed_ai"));

        std::string cred_removed;
        CHECK(eng1.issue_seat_credential("removed_ai", "81", false, cred_removed).ok());
        CHECK(!cred_removed.empty());
        CHECK(eng1.store().get("roster", "ai:removed_ai").has_value());
        eng1.close();
    }

    // Boot 2 on the SAME state_dir: remove "removed_ai" and demote "former_admin" -> admin: false!
    write_file(fs::path(dir) / "nexus-config" / "ais.json",
               R"({"version":2,"ais":[)"
               R"({"name":"keep_admin","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":true},)"
               R"({"name":"former_admin","accounts":["fixture","fixture-codex","fixture-grok","fixture-antigravity","fixture-muse"],"admin":false}]})");

    {
        engine::EngineConfig cfg;
        cfg.store_fs_override = &disk;
        cfg.state_dir = fs::absolute(fs::path(dir)).string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;

        engine::UnifiedServerEngine eng2(cfg);
        CHECK(eng2.open().ok());

        // Stale store record "ai:removed_ai" MUST be erased on reopen!
        CHECK(!eng2.store().get("roster", "ai:removed_ai").has_value());
        std::string cred_removed2;
        CHECK(!eng2.issue_seat_credential("removed_ai", "81", false, cred_removed2).ok());
        CHECK(!eng2.seat_is_admin("removed_ai"));

        // Demoted "former_admin" MUST NOT retain admin status from boot 1 store or vault!
        CHECK(eng2.seat_is_admin("keep_admin"));
        CHECK(!eng2.seat_is_admin("former_admin"));

        const fs::path work_fa = fs::absolute(fs::path(dir) / "work" / "former_admin");
        const fs::path acct_fa = fs::absolute(fs::path(dir) / "harness" / "claude" / "former_admin");
        fs::create_directories(work_fa);
        fs::create_directories(acct_fa);
        drivers::SessionConfig s_fa;
        s_fa.session_id = "82";
        s_fa.ai_name = "former_admin";
        s_fa.harness = drivers::Harness::Claude;
        s_fa.account = "fixture";
        s_fa.binary = "/bin/sh";
        s_fa.account_home = acct_fa.string();
        s_fa.project_dir = work_fa.string();
        s_fa.include_project_tools = true;
        CHECK(eng2.drivers().create_or_update_session(s_fa).is_ok());
        CHECK(eng2.drivers().start_driver("82").is_ok());

        // Admin-only nexus_secrets exec MUST be refused for demoted former_admin!
        const std::string fa_exec = eng2.seat_endpoints()->send_virtual_request(
            "82", /*is_child=*/false,
            R"({"jsonrpc":"2.0","id":82,"method":"tools/call","params":{"name":"nexus_secrets","arguments":{"action":"exec","only":["TOK"],"command":["/bin/true"]}}})");
        CHECK(fa_exec.find("v2-secrets-exec-scope") != std::string::npos);

        eng2.close();
    }
    (void)cp::remove_tree(dir);
}

void test_clear_session_context_releases_parent_and_child_endpoints() {
    nexus::app::store::MemFs disk;  // the store's: nothing here asks anything of a real one
    // BLOCKING 4 + Follow-up C: clear_session_context (/clear) immediately revokes both parent (is_child=false)
    // and child (is_child=true) credentials, closes their endpoints + ep-<pid>-<id> directories, and closes
    // in-flight async connections so late completions are dropped.
    const std::string dir = "seat-ep-clear-session";
    setup_roster_dir(dir);
    FakeBusClock clock(4000);
    drivers::MockProcessHost host;

    engine::EngineConfig cfg;
    cfg.store_fs_override = &disk;
    cfg.state_dir = fs::absolute(fs::path(dir)).string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    eng.set_async_mcp_tool_planner(
        [](const broker::CallerContext&,
           const std::string& tool_name,
           const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 60000;
            plan.work = [](const std::atomic<bool>&) {
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "late-after-clear";
                r.capability = "fleet.status";
                return r;
            };
            return plan;
        });

    const fs::path agy_home = fs::absolute(fs::path(dir) / "harness" / "antigravity" / "rowan");
    const fs::path work_rowan = fs::absolute(fs::path(dir) / "work" / "rowan");
    fs::create_directories(agy_home);
    fs::create_directories(work_rowan);

    drivers::SessionConfig sc;
    sc.session_id = "91";
    sc.ai_name = "rowan";
    sc.harness = drivers::Harness::Antigravity;
    sc.account = "fixture-antigravity";
    sc.binary = "/bin/sh";
    sc.account_home = agy_home.string();
    sc.project_dir = work_rowan.string();
    sc.include_project_tools = true;
    CHECK(eng.drivers().create_or_update_session(sc).is_ok());
    if (!check_driver_start(eng.drivers().start_driver("91"), "91")) {
        eng.close();
        (void)cp::remove_tree(dir);
        return;
    }

    const auto* parent_mcp = eng.drivers().active_seat_mcp("91");
    const auto* child_mcp = eng.drivers().active_child_seat_mcp("91");
    CHECK(parent_mcp != nullptr && child_mcp != nullptr);
    const std::string parent_cred = parent_mcp ? parent_mcp->credential : "";
    const std::string child_cred = child_mcp ? child_mcp->credential : "";
    const std::string parent_ep_dir = parent_mcp ? parent_mcp->mcp_config_dir : "";
    const std::string child_ep_dir = child_mcp ? child_mcp->mcp_config_dir : "";

    // Follow-up C: ep_dir leaf carries process-unique ep-<pid>-<id> format!
    const auto last_dash_pos = parent_ep_dir.rfind('-');
    const auto ep_pos = parent_ep_dir.rfind("ep-");
    CHECK(ep_pos != std::string::npos && last_dash_pos != std::string::npos && last_dash_pos > ep_pos + 3);
    CHECK(fs::is_directory(parent_ep_dir) && fs::is_directory(child_ep_dir));
    CHECK(eng.seat_endpoints()->open_endpoint_count() == 2);

    std::vector<std::string> delivered;
    CHECK(eng.seat_endpoints()->send_virtual_request(
        "91", /*is_child=*/false,
        R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        [&delivered](std::string r) { delivered.push_back(std::move(r)); }).empty());
    CHECK(eng.seat_endpoints()->send_virtual_request(
        "91", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":2,"method":"tools/call","params":{"name":"nexus_fleet","arguments":{"action":"status"}}})",
        [&delivered](std::string r) { delivered.push_back(std::move(r)); }).empty());
    CHECK(eng.running_async_job_count() == 2);

    // /clear -> clear_session_context("91") MUST release both parent and child seat MCP endpoints!
    CHECK(eng.drivers().clear_session_context("91").is_ok());
    CHECK(eng.drivers().active_seat_mcp("91") == nullptr);
    CHECK(eng.drivers().active_child_seat_mcp("91") == nullptr);
    CHECK(!eng.identity_for_driver_credential(parent_cred).has_value());
    CHECK(!eng.identity_for_driver_credential(child_cred).has_value());
    CHECK(eng.seat_endpoints()->open_endpoint_count() == 0);
    CHECK(!fs::exists(parent_ep_dir) && !fs::exists(child_ep_dir));

    // /clear already marked both jobs conn_closed: running_async_job_count() is 0, queued work is retired without running, and zero replies are delivered!
    CHECK(eng.running_async_job_count() == 0);
    CHECK(!eng.async_jobs().run_next_manual_work());
    CHECK(!eng.has_active_async_work());
    CHECK(eng.drain_async_completions() == 0);
    CHECK(delivered.empty());

    eng.close();
    (void)cp::remove_tree(dir);
}

// What Muse did to the AI's connection to these tools is told once (app/drivers/tool_link.h): with the first answer that can
// carry it, given at once or late, never to a sub-agent, and not with a call that came before the drop.
void test_the_ai_is_told_its_tools_came_back() {
    nexus::app::store::MemFs disk;  // the store's: nothing here asks anything of a real one
    const std::string dir = "seat-ep-tool-note";
    setup_roster_dir(dir);
    FakeBusClock clock(6000);
    drivers::MockProcessHost host([](std::string_view line) {
        drivers::JsonValue v;
        if (drivers::parse_json(line, v).is_ok() && v.get_str("method") == "mcpServer/reconnect") {
            return std::vector<std::string>{R"({"jsonrpc":"2.0","id":)" + v.get("id")->dump() + R"(,"result":{"reconnected":true}})"};
        }
        return drivers::muse_answers::at_start(line, "root");
    });
    engine::EngineConfig cfg;
    cfg.store_fs_override = &disk;
    cfg.state_dir = fs::absolute(fs::path(dir)).string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());
    eng.set_async_mcp_tool_planner(
        [](const broker::CallerContext&, const std::string& tool_name,
           const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            engine::UnifiedServerEngine::AsyncMcpToolPlan plan;
            plan.timeout_ms = 30000;
            plan.work = [](const std::atomic<bool>&) {
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "fleet-ok";
                r.capability = "fleet.status";
                return r;
            };
            return plan;
        });
    drivers::SessionConfig sc;
    sc.session_id = "61";
    sc.ai_name = "rowan";
    sc.harness = drivers::Harness::Muse;
    sc.account = "fixture-muse";
    sc.binary = "/bin/sh";
    sc.account_home = fs::absolute(fs::path(dir) / "harness" / "muse" / "rowan").string();
    sc.project_dir = fs::absolute(fs::path(dir) / "work" / "rowan").string();
    sc.include_project_tools = true;
    fs::create_directories(sc.account_home);
    fs::create_directories(sc.project_dir);
    CHECK(eng.drivers().create_or_update_session(sc).is_ok());
    CHECK(eng.drivers().start_driver("61").is_ok());
    drivers::DriverSessionManager::SeatMcpBinding child;
    CHECK(eng.drivers().acquire_child_seat_mcp("61", child).is_ok());
    std::uint64_t now = 6000;
    const auto polls = [&](int n) {
        for (int i = 0; i < n; ++i) (void)eng.drivers().poll_session("61", 0, now += 10);
    };
    polls(drivers::muse_answers::kStartPolls);
    const auto drop = [&] {
        host.enqueue_stdout_all(R"({"jsonrpc":"2.0","method":"mcpServer/forfeited","params":{"sessionId":"root","server":"nexus","reason":"operationTimeout"}})");
        polls(2);
    };
    const std::string kNote = "nexus: your connection to the nexus tools dropped";
    std::string late;
    int id = 0;  // one is refused if it comes twice on a connection
    const auto call = [&](const char* tool, bool is_child) {
        late.clear();
        return eng.seat_endpoints()->send_virtual_request(
            "61", is_child,
            R"({"jsonrpc":"2.0","id":)" + std::to_string(++id) + R"(,"method":"tools/call","params":{"name":")" + std::string(tool) +
                R"(","arguments":{"action":"status"}}})",
            [&late](std::string r) { late = std::move(r); });
    };
    const auto finish = [&] {
        CHECK(eng.async_jobs().run_next_manual_work());
        CHECK(eng.drain_async_completions() == 1);
    };

    CHECK(call("nexus_fleet", false).empty());  // came before the drop
    drop();
    finish();
    CHECK(late.find("fleet-ok") != std::string::npos && late.find(kNote) == std::string::npos);
    CHECK(call("nexus_fleet", true).empty());
    finish();
    CHECK(late.find("fleet-ok") != std::string::npos && late.find(kNote) == std::string::npos);
    CHECK(call("nexus_fleet", false).empty());
    finish();
    CHECK(late.find("fleet-ok") != std::string::npos && late.find(kNote) != std::string::npos);
    CHECK(call("nexus_fleet", false).empty());
    finish();
    CHECK(late.find("fleet-ok") != std::string::npos && late.find(kNote) == std::string::npos);

    drop();
    CHECK(call("nexus_fleet", false).empty());  // a call that is still out holds the note for nobody
    CHECK(call("no_such_tool", false).find(kNote) != std::string::npos);  // an answer given at once
    CHECK(call("no_such_tool", false).find(kNote) == std::string::npos);
    finish();
    CHECK(late.find("fleet-ok") != std::string::npos && late.find(kNote) == std::string::npos);
    eng.close();
    (void)cp::remove_tree(dir);
}

// Grok, Antigravity and Muse ask nexus before each tool call, and the driver answers for the person: allowed once for a
// tool the session's own endpoint serves, by the list that endpoint gives, and refused for any other. Refused for all of
// them, those AIs have no nexus tools at all, whatever the endpoint offers.
void test_a_harness_that_asks_is_allowed_what_its_endpoint_serves() {
    nexus::app::store::MemFs disk;  // the store's: nothing here asks anything of a real one
    const std::string dir = "seat-ep-approvals";
    setup_roster_dir(dir);
    FakeBusClock clock(1000);
    std::vector<std::string> written;
    drivers::MockProcessHost host([&written](std::string_view line) -> std::vector<std::string> {
        written.emplace_back(line);
        return {};
    });
    engine::EngineConfig cfg;
    cfg.store_fs_override = &disk;
    cfg.state_dir = fs::absolute(fs::path(dir)).string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;
    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    std::uint64_t now = 2000;
    int next_ask = 900;
    int number = 200;
    for (const auto harness : {drivers::Harness::Grok, drivers::Harness::Antigravity, drivers::Harness::Muse}) {
        for (const bool project_tools : {true, false}) {
            const std::string sid = std::to_string(++number);
            const std::string name = std::string(drivers::harness_name(harness)) + (project_tools ? "" : " without project tools");
            drivers::SessionConfig sc;
            sc.session_id = sid;
            sc.ai_name = "rowan";
            sc.harness = harness;
            sc.account = "fixture-" + std::string(drivers::harness_name(harness));
            sc.binary = "/bin/sh";
            sc.account_home = fs::absolute(fs::path(dir) / "harness" / std::string(drivers::harness_name(harness)) / "rowan").string();
            sc.project_dir = fs::absolute(fs::path(dir) / "projects" / "rowan").string();
            sc.include_project_tools = project_tools;
            fs::create_directories(sc.account_home);
            fs::create_directories(sc.project_dir);
            CHECK(eng.drivers().create_or_update_session(sc).is_ok());
            CHECK(eng.drivers().start_driver(sid).is_ok());
            // The harness opens its session: every request of the start is answered, the session named "s".
            std::size_t answered = 0;
            const auto settle = [&] {
                for (int i = 0; i < 8; ++i) {
                    for (; answered < written.size(); ++answered) {
                        drivers::JsonValue line;
                        if (!drivers::parse_json(written[answered], line).is_ok() || !line.get("method") || !line.get("id")) continue;
                        // The start checks the account too: a paid one, signed in.
                        const std::string method = line.get_str("method").value_or("");
                        const char* result = method == "_x.ai/billing" ? R"({"subscription_tier":"SuperGrok","on_demand_enabled":false})"
                                             : method == "account/read" ? R"({"state":"accountLogin","credentialRequired":true})"
                                             : method == "usage/refresh" ? R"({"subscriptionActive":true,"tierName":"Fixture"})"
                                                                         : R"({"sessionId":"s","session":{"id":"s"}})";
                        host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + line.get("id")->dump() + R"(,"result":)" + result + "}");
                    }
                    CHECK(eng.drivers().poll_session(sid, 0, now += 10).is_ok());
                }
            };
            written.clear();
            CHECK(eng.drivers().restart_driver(sid, now += 10, nullptr).is_ok());
            settle();

            {
                const auto* snap = eng.drivers().session(sid);
                CHECK(snap != nullptr && snap->driver_alive);
                if (snap != nullptr && !snap->driver_alive) {
                    std::fprintf(stderr, "%s: down %d, sign-in held %d, error '%s' '%s'\n", name.c_str(), snap->driver_down,
                                 snap->sign_in_held, snap->last_error_code.c_str(), snap->last_error_message.c_str());
                }
            }

            // What the endpoint says it serves.
            std::vector<std::string> served;
            if (project_tools) {
                drivers::JsonValue list;
                CHECK(drivers::parse_json(eng.seat_endpoints()->send_virtual_request(
                          sid, false, R"({"jsonrpc":"2.0","id":)" + std::to_string(++next_ask) + R"(,"method":"tools/list"})"), list).is_ok());
                const auto* tools = list.get("result") ? list.get("result")->get("tools") : nullptr;
                CHECK(tools != nullptr && tools->as_array() != nullptr && tools->as_array()->size() > 10u);
                if (tools != nullptr && tools->as_array() != nullptr) {
                    for (const auto& t : *tools->as_array()) served.push_back(t.get_str("name").value_or(""));
                }
                // v1's shell among them: these harnesses have none of their own.
                CHECK(std::count(served.begin(), served.end(), std::string("project_shell")) == 1);
            }

            const auto allowed = [&](const std::string& tool) {
                const std::string id = std::to_string(++next_ask);
                std::string ask;
                if (harness == drivers::Harness::Grok) {
                    ask = R"("method":"session/request_permission","params":{"sessionId":"s","options":[{"optionId":"yes","kind":"allow_once"},{"optionId":"no","kind":"reject_once"}],"toolCall":{"toolCallId":"c","rawInput":{"variant":"UseTool","tool_name":"nexus_project__)" +
                          tool + R"(","tool_input":{}},"_meta":{"x.ai/tool":{"version":1,"name":"use_tool"}}}})";
                } else if (harness == drivers::Harness::Antigravity) {
                    const std::string args = R"({"Arguments":{},"ServerName":"nexus_project","ToolName":")" + tool + "\"}";
                    ask = R"("method":"session/request_permission","params":{"sessionId":"s","options":[{"optionId":"yes","kind":"allow_once"},{"optionId":"no","kind":"reject_once"}],"toolCall":{"toolCallId":"c","name":"call_mcp_tool","args":)" +
                          args + R"(,"rawInput":)" + args + "}}";
                } else {
                    ask = R"("method":"approval/request","params":{"sessionId":"s","approvalId":"ap-)" + id + R"(","toolName":"mcp__nexus__)" + tool +
                          R"(","subject":{"kind":"tool","toolName":"mcp__nexus__)" + tool +
                          R"("},"availableChoices":[{"choiceId":"yes","decision":"approved","scope":"once"},{"choiceId":"no","decision":"abort","scope":"once"}]})";
                }
                written.clear();
                host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + id + "," + ask + "}");
                CHECK(eng.drivers().poll_session(sid, 0, now += 10).is_ok());
                std::string said;
                for (const auto& line : written) said += line + "\n";
                const bool yes = said.find(harness == drivers::Harness::Muse ? R"("choiceId":"yes")" : R"("optionId":"yes")") != std::string::npos;
                const bool no = said.find(harness == drivers::Harness::Muse ? R"("choiceId":"no")" : R"("optionId":"no")") != std::string::npos;
                if (yes == no) std::fprintf(stderr, "%s asked for %s and was answered: %s\n", name.c_str(), tool.c_str(), said.c_str());
                CHECK(yes != no);  // answered, one way
                return yes;
            };
            for (const std::string& tool : served) {
                if (allowed(tool)) continue;
                std::fprintf(stderr, "%s was refused %s, which its endpoint serves\n", name.c_str(), tool.c_str());
                CHECK(false);
            }
            for (const char* tool : {"nexus_no_such_tool", "nexus_game_call", "run_terminal_cmd", ""}) CHECK(!allowed(tool));
            if (!project_tools) CHECK(!allowed("nexus_version"));
            CHECK(eng.drivers().clear_session_context(sid).is_ok());
        }
    }
    eng.close();
}

int main(int argc, char** argv) {
    const int asked = cases::run(argc, argv, {
        {"a_harness_that_asks_is_allowed_what_its_endpoint_serves", test_a_harness_that_asks_is_allowed_what_its_endpoint_serves},
        {"the_ai_is_told_its_tools_came_back", test_the_ai_is_told_its_tools_came_back},
        {"all_five_harnesses_receive_per_seat_endpoints", test_all_five_harnesses_receive_per_seat_endpoints},
        {"transport_caller_context_child_refusals_and_spoof_resistance", test_transport_caller_context_child_refusals_and_spoof_resistance},
        {"slash_stop_cancels_only_target_seat_async_jobs", test_slash_stop_cancels_only_target_seat_async_jobs},
        {"deferred_async_reply_never_leaks_other_seat_starlark_error", test_deferred_async_reply_never_leaks_other_seat_starlark_error},
        {"removed_and_demoted_ais_json_seats_across_reopen", test_removed_and_demoted_ais_json_seats_across_reopen},
        {"clear_session_context_releases_parent_and_child_endpoints", test_clear_session_context_releases_parent_and_child_endpoints},
    });
    if (asked != 0) return asked;
    return check::finish("app_engine_seat_endpoint_test");
}
