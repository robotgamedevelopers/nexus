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
#include "app/drivers/wall_spec.h"
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <atomic>
#include <cstdint>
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
               R"({"version":3,"owner":"glenn","workspace_org":"robotgamedevelopers",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_file(cfg / "ais.json",
               R"({"version":2,"ais":[)"
               R"({"name":"emma","accounts":["fixture"],"admin":false},)"
               R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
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

void test_all_five_harnesses_receive_per_seat_endpoints() {
    const std::string dir = "seat-ep-five-harnesses";
    setup_roster_dir(dir);
    FakeBusClock clock(1000);
    std::vector<std::string> written_stdin;
    drivers::MockProcessHost host([&written_stdin](std::string_view line) -> std::vector<std::string> {
        written_stdin.emplace_back(line);
        return {};
    });

    const fs::path work_root = fs::absolute(fs::path(dir) / "projects");
    const fs::path acct_root = fs::absolute(fs::path(dir) / "accounts");
    fs::create_directories(work_root / "rowan");
    fs::create_directories(work_root / "emma");

    engine::EngineConfig cfg;
    cfg.state_dir = fs::absolute(fs::path(dir)).string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;

    engine::UnifiedServerEngine eng(cfg);
    CHECK(eng.open().ok());

    // ---- 1. Claude (unwalled admin + walled non-admin --mcp-config <readable file>) ----
    {
        drivers::SessionConfig sc;
        sc.session_id = "101";
        sc.ai_name = "rowan";  // admin seat (unwalled)
        sc.harness = drivers::Harness::Claude;
        sc.binary = "/bin/sh";
        sc.account_home = (acct_root / "claude-rowan").string();
        sc.project_dir = (work_root / "rowan").string();
        sc.include_project_tools = true;
        fs::create_directories(sc.account_home);

        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        CHECK(eng.drivers().start_driver("101").is_ok());

        const auto* binding = eng.drivers().active_seat_mcp("101");
        CHECK(binding != nullptr);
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
    }

    // ---- 2. Codex (initialize sessionMcp + -c mcp_servers.nexus.* + 27 approved tools + thread/start) ----
    {
        drivers::SessionConfig sc;
        sc.session_id = "102";
        sc.ai_name = "rowan";
        sc.harness = drivers::Harness::Codex;
        sc.binary = "/bin/sh";
        sc.account_home = (acct_root / "codex-rowan").string();
        sc.project_dir = (work_root / "rowan").string();
        sc.include_project_tools = true;
        fs::create_directories(sc.account_home);

        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        CHECK(eng.drivers().start_driver("102").is_ok());

        const auto* binding = eng.drivers().active_seat_mcp("102");
        CHECK(binding != nullptr);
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
        CHECK(drivers::parse_json(lines.back(), init_doc).is_ok());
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
        sc.binary = "/bin/sh";
        sc.account_home = (acct_root / "grok-rowan").string();
        sc.project_dir = (work_root / "rowan").string();
        sc.include_project_tools = true;
        fs::create_directories(sc.account_home);

        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        CHECK(eng.drivers().start_driver("103").is_ok());

        const auto* parent_mcp = eng.drivers().active_seat_mcp("103");
        CHECK(parent_mcp != nullptr);
        const auto lines = written_stdin;
        CHECK(lines.size() >= 2);
        drivers::JsonValue snew;
        CHECK(drivers::parse_json(lines.back(), snew).is_ok());
        CHECK(snew.get_str("method").value_or("") == "session/new");
        const auto* srvs = snew.get("params") ? snew.get("params")->get("mcpServers")->as_array() : nullptr;
        CHECK(srvs != nullptr && srvs->size() == 1);
        CHECK((*srvs)[0].get_str("name").value_or("") == "nexus_project");
        CHECK((*srvs)[0].get_str("command").value_or("") == parent_mcp->mcp_command.command);
        CHECK((*srvs)[0].get("env") != nullptr && (*srvs)[0].get("env")->as_array() != nullptr);

        // Acquire Grok child batch endpoint (is_child = true): distinct server-bound credential & endpoint!
        drivers::DriverSessionManager::SeatMcpBinding child_mcp;
        CHECK(eng.drivers().acquire_child_seat_mcp("103", child_mcp).is_ok());
        CHECK(!child_mcp.credential.empty() && child_mcp.credential != parent_mcp->credential);
        const auto parent_id = eng.identity_for_driver_credential(parent_mcp->credential);
        const auto child_id = eng.identity_for_driver_credential(child_mcp.credential);
        CHECK(parent_id.has_value() && parent_id->ai_name == "rowan" && parent_id->session_id == "103" && !parent_id->is_child);
        CHECK(child_id.has_value() && child_id->ai_name == "rowan" && child_id->session_id == "103" && child_id->is_child);
        host.inject_crash_all(9);
        (void)eng.drivers().poll_session("101", 0, 1100); (void)eng.drivers().poll_session("102", 0, 1100); (void)eng.drivers().poll_session("103", 0, 1100);
    }

    // ---- 4. Antigravity (stale room mcp_config.json removed pre-open, session/new mcpServers, written on Session) ----
    {
        const fs::path agy_home = acct_root / "agy-rowan";
        const fs::path stale_mcp = agy_home / "room" / ".agents" / "mcp_config.json";
        write_file(stale_mcp, R"({"mcpServers":{"stale":{"command":"/bin/false"}}})");
        CHECK(fs::exists(stale_mcp));

        drivers::SessionConfig sc;
        sc.session_id = "104";
        sc.ai_name = "rowan";
        sc.harness = drivers::Harness::Antigravity;
        sc.binary = "/bin/sh";
        sc.account_home = agy_home.string();
        sc.project_dir = (work_root / "rowan").string();
        sc.include_project_tools = true;

        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        CHECK(eng.drivers().start_driver("104").is_ok());
        // Stale room mcp_config.json removed before session/new opens (v1 nexus#2116)!
        CHECK(!fs::exists(stale_mcp));

        const auto* agy_mcp = eng.drivers().active_seat_mcp("104");
        CHECK(agy_mcp != nullptr);
        drivers::JsonValue snew;
        CHECK(drivers::parse_json(written_stdin.back(), snew).is_ok());
        CHECK(snew.get_str("method").value_or("") == "session/new");
        const auto* srvs = snew.get("params")->get("mcpServers")->as_array();
        CHECK(srvs != nullptr && srvs->size() == 1);
        CHECK((*srvs)[0].get_str("name").value_or("") == "nexus_project");

        // Once agy answers session/new with sessionId, room/.agents/mcp_config.json is written for subagents!
        host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"agy-conv-104"}})");
        CHECK(eng.drivers().poll_session("104", 0, 1200).is_ok());
        CHECK(fs::is_regular_file(stale_mcp));
        drivers::JsonValue room_doc;
        CHECK(drivers::parse_json(read_file(stale_mcp), room_doc).is_ok());
        const auto* room_srv = room_doc.get("mcpServers")->get("nexus_project");
        CHECK(room_srv != nullptr);
        CHECK(room_srv->get_bool("eager") == true);
        CHECK(room_srv->get_str("command").value_or("") == agy_mcp->mcp_command.command);
        const auto first_args = agy_mcp->mcp_command.args;

        // Resume path A (ACP session/load returns {"jsonrpc":"2.0","id":2,"result":{}} WITHOUT sessionId!):
        std::string agy_restart_ans;
        CHECK(eng.drivers().restart_driver("104", true, 1250, &agy_restart_ans).is_ok());
        // start_driver removed stale mcp_config.json before session/load!
        CHECK(!fs::exists(stale_mcp));
        drivers::JsonValue sload;
        CHECK(drivers::parse_json(written_stdin.back(), sload).is_ok());
        CHECK(sload.get_str("method").value_or("") == "session/load");
        const std::uint64_t load_id = sload.get_u64("id").value_or(0);
        CHECK(load_id != 0);

        host.enqueue_stdout_all("{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(load_id) + ",\"result\":{}}");
        CHECK(eng.drivers().poll_session("104", 0, 1260).is_ok());
        // room/.agents/mcp_config.json MUST be re-written even though result had no sessionId!
        CHECK(fs::is_regular_file(stale_mcp));
        const auto* resumed_mcp = eng.drivers().active_seat_mcp("104");
        CHECK(resumed_mcp != nullptr && resumed_mcp->mcp_command.args != first_args);
        drivers::JsonValue resumed_room_doc;
        CHECK(drivers::parse_json(read_file(stale_mcp), resumed_room_doc).is_ok());
        const auto* resumed_arr = resumed_room_doc.get("mcpServers")->get("nexus_project")->get("args")->as_array();
        CHECK(resumed_arr != nullptr && !resumed_arr->empty());
        CHECK((resumed_arr->back().as_string() ? *resumed_arr->back().as_string() : "") ==
              resumed_mcp->mcp_command.args.back());

        // Resume path B (turn starts before session/load ack is observed): room mcp_config.json written pre-turn!
        CHECK(eng.drivers().restart_driver("104", true, 1270, &agy_restart_ans).is_ok());
        CHECK(!fs::exists(stale_mcp));
        CHECK(eng.drivers().submit_prompt("104", "turn after resume", nullptr, false, 1280).is_ok());
        CHECK(fs::is_regular_file(stale_mcp));

        host.inject_crash_all(9);
        (void)eng.drivers().poll_session("104", 0, 1300);
    }

    // ---- 5. Muse (initialize sessionMcp, session/start promptUnmatched + config.mcpServers.nexus, session/resume) ----
    {
        const fs::path muse_home = acct_root / "muse-rowan";
        fs::create_directories(muse_home);
        drivers::SessionConfig sc;
        sc.session_id = "105";
        sc.ai_name = "rowan";
        sc.harness = drivers::Harness::Muse;
        sc.binary = "/bin/sh";
        sc.account_home = muse_home.string();
        sc.project_dir = (work_root / "rowan").string();
        sc.model = "muse-spark-1.3";
        sc.include_project_tools = true;

        CHECK(eng.drivers().create_or_update_session(sc).is_ok());
        CHECK(eng.drivers().start_driver("105").is_ok());

        const auto* muse_mcp = eng.drivers().active_seat_mcp("105");
        CHECK(muse_mcp != nullptr);
        const auto lines = written_stdin;
        CHECK(lines.size() >= 2);
        drivers::JsonValue init_doc, start_doc;
        CHECK(drivers::parse_json(lines[lines.size() - 2], init_doc).is_ok());
        CHECK(drivers::parse_json(lines[lines.size() - 1], start_doc).is_ok());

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
        host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":2,"result":{"session":{"sessionId":"muse-sid-99"}}})");
        CHECK(eng.drivers().poll_session("105", 0, 1500).is_ok());
        CHECK(eng.drivers().session("105")->vendor_session_id == "muse-sid-99");

        const std::string old_cred = muse_mcp->credential;
        std::string restart_ans;
        CHECK(eng.drivers().restart_driver("105", true, 1600, &restart_ans).is_ok());
        // Old credential MUST be revoked on restart!
        CHECK(!eng.identity_for_driver_credential(old_cred).has_value());
        CHECK(eng.handle_driver_rpc(old_cred, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})")
                  .find("REFUSED: unknown driver credential") != std::string::npos);

        const auto lines_after = written_stdin;
        drivers::JsonValue resume_doc;
        CHECK(drivers::parse_json(lines_after.back(), resume_doc).is_ok());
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

    eng.close();
    (void)cp::remove_tree(dir);
}

void test_transport_caller_context_child_refusals_and_spoof_resistance() {
    const std::string dir = "seat-ep-identity-policy";
    setup_roster_dir(dir);
    FakeBusClock clock(2000);
    drivers::MockProcessHost host;

    engine::EngineConfig cfg;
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
            plan.work = [](const std::atomic<bool>&) {
                broker::BrokerInfraResult r;
                r.ok = true;
                r.text = "fleet-ok";
                r.capability = "fleet.status";
                return r;
            };
            return plan;
        });

    const fs::path work_emma = fs::absolute(fs::path(dir) / "work" / "emma");
    const fs::path work_rowan = fs::absolute(fs::path(dir) / "work" / "rowan");
    fs::create_directories(work_emma);
    fs::create_directories(work_rowan);

    const fs::path acct_emma = fs::absolute(fs::path(dir) / "acct" / "emma");
    fs::create_directories(acct_emma);
    drivers::SessionConfig s_emma;
    s_emma.session_id = "41";
    s_emma.ai_name = "emma";  // non-admin seat (walled!)
    s_emma.harness = drivers::Harness::Claude;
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

    // 2. Child-only policy refusals (Audit 04 M1) NOW FIRE on is_child=true endpoints!
    const std::string cairn_child = eng.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"nexus_cairn","arguments":{"action":"append","args":["note"]}}})");
    CHECK(cairn_child.find("child subagents cannot open or append session cairns") != std::string::npos);

    const std::string sec_set_child = eng.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"nexus_secrets","arguments":{"action":"set","name":"FOO"}}})");
    CHECK(sec_set_child.find("child subagents cannot open interactive vault secret prompt") != std::string::npos);

    // Even an ADMIN AI's child subagent (rowan_child) is refused nexus_secrets exec, mutating nexus_github,
    // direct engine ops, and nexus_game_call!
    const std::string admin_child_exec = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":12,"method":"tools/call","params":{"name":"nexus_secrets","arguments":{"action":"exec","only":["TOK"],"command":["/bin/true"]}}})");
    CHECK(admin_child_exec.find("non-child admin AIs") != std::string::npos);

    const std::string admin_child_gh = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":13,"method":"tools/call","params":{"name":"nexus_github","arguments":{"args":["pr","merge","1","--repo","robotgamedevelopers/nexus"]}}})");
    CHECK(admin_child_gh.find("non-child admin seat") != std::string::npos);

    const std::string child_raw_op = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/true,
        R"({"op":"store.get","kind":"user.pref","key":"k"})");
    CHECK(child_raw_op.find("REFUSED: child subagent endpoints only serve MCP tools") != std::string::npos);

    const std::string child_game_call = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/true,
        R"({"jsonrpc":"2.0","id":14,"method":"tools/call","params":{"name":"nexus_game_call","arguments":{"module":"scripts/sprint/mcp_verbs.star","fn":"dispatch","args":["status",{}]}}})");
    CHECK(child_game_call.find("REFUSED: child subagents cannot invoke direct Starlark RPCs") != std::string::npos);

    // 3. Cross-seat spoofing & owner store access refused on Seat A's endpoint!
    const std::string spoof_caller = eng.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/false,
        R"({"jsonrpc":"2.0","id":20,"method":"tools/call","params":{"name":"nexus_duty","arguments":{"action":"set","duty":"coding","caller":"rowan"}}})");
    CHECK(spoof_caller.find("caller") != std::string::npos);

    const std::string emma_store = eng.seat_endpoints()->send_virtual_request(
        "41", /*is_child=*/false,
        R"({"op":"store.put","kind":"user.notes","key":"x","value":"y"})");
    CHECK(emma_store.find("REFUSED") != std::string::npos);

    eng.close();
    (void)cp::remove_tree(dir);
}

void test_slash_stop_cancels_only_target_seat_async_jobs() {
    // Rowan's required Row 1.3 test: Seat A ("emma", session "41") and Seat B ("rowan", session "42")
    // each have an active async job submitted over their respective per-seat endpoints; /stop on Seat A
    // cancels Seat A's job while Seat B's job continues and delivers its reply untouched!
    const std::string dir = "seat-ep-cross-ai-stop";
    setup_roster_dir(dir);
    FakeBusClock clock(5000);
    sync_layer::MemoryChannelPair link;
    drivers::MockProcessHost host;

    engine::EngineConfig cfg;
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
        const fs::path adir = fs::absolute(fs::path(dir) / "acct" / ai);
        fs::create_directories(pdir);
        fs::create_directories(adir);
        drivers::SessionConfig sc;
        sc.session_id = sid;
        sc.ai_name = ai;
        sc.harness = (ai == "emma") ? drivers::Harness::Claude : drivers::Harness::Mock;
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
    // Drain refusal names BOTH real AI seats ("emma" and "rowan"), never the owner ("glenn")!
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
    const std::string dir = "seat-ep-no-starlark-err-leak";
    setup_roster_dir(dir);
    FakeBusClock clock(4000);
    drivers::MockProcessHost host;

    const fs::path game_root = fs::absolute(fs::path(dir) / "game");
    write_file(game_root / "scripts" / "ok.star", "def ping():\n    return 1\n");

    engine::EngineConfig cfg;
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
    const fs::path acct_emma = fs::absolute(fs::path(dir) / "acct" / "emma");
    const fs::path work_rowan = fs::absolute(fs::path(dir) / "work" / "rowan");
    fs::create_directories(work_emma);
    fs::create_directories(acct_emma);
    fs::create_directories(work_rowan);

    drivers::SessionConfig s_emma;
    s_emma.session_id = "41";
    s_emma.ai_name = "emma";
    s_emma.harness = drivers::Harness::Claude;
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
    //    and Seat B's synchronous RPC reply observes starlark_error!
    write_file(game_root / "scripts" / "broken.star", "def broken(:\n");
    (void)eng.reload_starlark_if_changed();
    CHECK(!eng.starlark_last_error().empty());
    const std::string rowan_sync = eng.seat_endpoints()->send_virtual_request(
        "42", /*is_child=*/false,
        R"({"jsonrpc":"2.0","id":302,"method":"tools/list"})");
    CHECK(rowan_sync.find("starlark_error") != std::string::npos);

    // 3. Seat A's async worker completes and delivers: Seat B's starlark_error MUST NOT leak onto Seat A's reply!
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

int main() {
    test_all_five_harnesses_receive_per_seat_endpoints();
    test_transport_caller_context_child_refusals_and_spoof_resistance();
    test_slash_stop_cancels_only_target_seat_async_jobs();
    test_deferred_async_reply_never_leaks_other_seat_starlark_error();
    return check::finish("app_engine_seat_endpoint_test");
}
