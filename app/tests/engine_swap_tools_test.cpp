// Row swap-tools (found in the read of #2185, per-seat MCP endpoints): a driver held across a live swap keeps its
// nexus tools.
//
// The requirement, stated against #2185's engine and session manager: when the server swaps (the old engine detaches
// its drivers, closes, and a new engine opens with them, UnifiedServerEngine::open(false, &live_drivers)), every held
// driver can call a nexus tool afterwards,
//   - through the address the harness already holds (the socket, dial fd and Claude --mcp-config file it was started
//     with: a running harness cannot be handed a new one; see docs/design/swap-held-driver-tools.md),
//   - with the same transport-bound identity (ai_name, session_id, is_child) as before the swap,
//   - without the harness being started again (no new spawn),
// and the old engine's binding is dead: its credential names nobody in the new engine.
//
// Expected to fail until the fix lands: today close() shuts every endpoint and adoption never acquires one, so after a
// swap the held session has no endpoint. Only there, with everything before it right, does the test print
// "SWAP-TOOLS held-driver V1-NOT-MET" and stop; app/CMakeLists.txt passes it on that line alone. Any other failure (the
// rig, the adoption, a crash, a sanitizer) prints no such line and fails. When the fix lands the line is not printed,
// the marked test fails, and the mark is removed with the fix.
//
// Unit test: no real time, no sockets (the engine's synthetic seat endpoints over MockProcessHost), no processes.
#include "app/tests/claude_token_fixture.h"
#include "app/drivers/json.h"
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

class FakeBusClock final : public bus::Clock {
public:
    explicit FakeBusClock(std::uint64_t initial_ms) : now_(initial_ms) {}
    std::uint64_t now_ms() const override { return now_.load(std::memory_order_acquire); }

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

std::optional<std::string> read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in.is_open()) return std::nullopt;
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// A made-up roster: one non-admin seat (walled) and one admin seat.
void setup_roster_dir(const std::string& dir) {
    (void)cp::remove_tree(dir);
    CHECK(cp::durable_make_directory(dir).ok());
    const fs::path cfg = fs::path(dir) / "nexus-config";
    fs::create_directories(cfg);
    write_file(cfg / "accounts.json",
               R"({"version":3,"owner":"pat","workspace_org":"example-org",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_file(cfg / "ais.json",
               R"({"version":2,"ais":[)"
               R"({"name":"emma","accounts":["fixture"],"admin":false},)"
               R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
    nexus::app::test::store_claude_fixture_tokens(cfg);
}

std::string argv_value_after(const std::vector<std::string>& argv, std::string_view flag) {
    for (std::size_t i = 0; i + 1 < argv.size(); ++i) {
        if (argv[i] == flag) return argv[i + 1];
    }
    return {};
}

std::string fleet_status_call(int id) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
           ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_fleet\",\"arguments\":{\"action\":\"status\"}}}";
}

void plan_fleet_status(engine::UnifiedServerEngine& eng, std::vector<broker::CallerContext>& seen) {
    eng.set_async_mcp_tool_planner(
        [&seen](const broker::CallerContext& caller, const std::string& tool_name,
                const broker::JsonValue&) -> std::optional<engine::UnifiedServerEngine::AsyncMcpToolPlan> {
            if (tool_name != "nexus_fleet") return std::nullopt;
            seen.push_back(caller);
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
}

// One tools/call through the engine's own endpoint for (session_id, is_child); the reply text, or empty.
std::string call_tool(engine::UnifiedServerEngine& eng, const std::string& sid, bool is_child, int id) {
    if (eng.seat_endpoints() == nullptr) return {};
    std::vector<std::string> replies;
    const std::string sync = eng.seat_endpoints()->send_virtual_request(
        sid, is_child, fleet_status_call(id), [&replies](std::string r) { replies.push_back(std::move(r)); });
    if (!sync.empty()) return sync;  // answered at once: a refusal
    if (!eng.async_jobs().run_next_manual_work()) return {};
    if (eng.drain_async_completions() != 1) return {};
    return replies.size() == 1 ? replies.front() : std::string{};
}

struct HeldEndpoint {
    std::string session_id;
    bool is_child = false;
    std::string ai_name;
    drivers::DriverSessionManager::SeatMcpBinding binding;  // as the old engine handed it to the harness
};

void test_held_driver_keeps_its_tools_across_a_swap() {
    const std::string dir = "swap-tools-held";
    setup_roster_dir(dir);
    FakeBusClock clock(5000);
    drivers::MockProcessHost host;

    engine::EngineConfig cfg;
    cfg.state_dir = fs::absolute(fs::path(dir)).string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = true;

    const fs::path work_emma = fs::absolute(fs::path(dir) / "work" / "emma");
    const fs::path work_rowan = fs::absolute(fs::path(dir) / "work" / "rowan");
    const fs::path acct_emma = fs::absolute(fs::path(cfg.state_dir) / "harness" / "claude" / "emma");
    fs::create_directories(work_emma);
    fs::create_directories(work_rowan);
    fs::create_directories(acct_emma);

    std::vector<HeldEndpoint> held;
    std::map<std::string, std::int64_t> pids;
    std::string claude_config_arg;
    std::optional<std::string> claude_config_before;
    std::size_t spawns_before = 0;
    std::map<std::string, drivers::HandoverProcessState> live_drivers;

    {
        engine::UnifiedServerEngine before(cfg);
        if (!before.open().ok()) {
            CHECK(false && "open the engine before the swap");
            return;
        }

        drivers::SessionConfig s_emma;
        s_emma.session_id = "61";
        s_emma.ai_name = "emma";  // non-admin: walled, Claude reads its tools from --mcp-config
        s_emma.harness = drivers::Harness::Claude;
        s_emma.account = "fixture";
        s_emma.binary = "/bin/sh";
        s_emma.account_home = acct_emma.string();
        s_emma.project_dir = work_emma.string();
        s_emma.include_project_tools = true;
        CHECK(before.drivers().create_or_update_session(s_emma).is_ok());
        CHECK(before.drivers().start_driver("61").is_ok());
        if (!host.spawned_specs().empty()) {
            claude_config_arg = argv_value_after(host.spawned_specs().back().argv, "--mcp-config");
        }

        drivers::SessionConfig s_rowan;
        s_rowan.session_id = "62";
        s_rowan.ai_name = "rowan";  // admin
        s_rowan.harness = drivers::Harness::Mock;
        s_rowan.binary = "/bin/mock";
        s_rowan.project_dir = work_rowan.string();
        s_rowan.include_project_tools = true;
        CHECK(before.drivers().create_or_update_session(s_rowan).is_ok());
        CHECK(before.drivers().start_driver("62").is_ok());

        drivers::DriverSessionManager::SeatMcpBinding child_binding;
        CHECK(before.drivers().acquire_child_seat_mcp("61", child_binding).is_ok());

        for (const auto& [sid, is_child, ai] : std::vector<std::tuple<std::string, bool, std::string>>{
                 {"61", false, "emma"}, {"61", true, "emma"}, {"62", false, "rowan"}}) {
            const auto* b = is_child ? before.drivers().active_child_seat_mcp(sid) : before.drivers().active_seat_mcp(sid);
            CHECK(b != nullptr);
            if (b == nullptr) return;
            held.push_back(HeldEndpoint{sid, is_child, ai, *b});
        }
        CHECK(!claude_config_arg.empty());
        CHECK(claude_config_arg == held[0].binding.claude_mcp_config_path);
        claude_config_before = read_file(claude_config_arg);
        CHECK(claude_config_before.has_value());

        // Before the swap every endpoint answers, with its own identity (the baseline the swap must keep).
        std::vector<broker::CallerContext> seen;
        plan_fleet_status(before, seen);
        int id = 1;
        for (const auto& h : held) CHECK(call_tool(before, h.session_id, h.is_child, id++).find("fleet-ok") != std::string::npos);
        CHECK(seen.size() == held.size());

        pids["61"] = before.drivers().driver_pid("61");
        pids["62"] = before.drivers().driver_pid("62");
        CHECK(pids["61"] > 0 && pids["62"] > 0);
        spawns_before = host.spawned_specs().size();

        // The swap: drivers detached and held, the old engine closed.
        CHECK(before.drivers().detach_session_for_handover("61", live_drivers["61"]).is_ok());
        CHECK(before.drivers().detach_session_for_handover("62", live_drivers["62"]).is_ok());
        before.close();
    }

    engine::UnifiedServerEngine after(cfg);
    if (!after.open(false, &live_drivers).ok()) {
        CHECK(false && "open the new engine with the held drivers");
        (void)cp::remove_tree(dir);
        return;
    }

    // Precondition: both drivers were adopted, not started again.
    CHECK(after.drivers().driver_pid("61") == pids["61"]);
    CHECK(after.drivers().driver_pid("62") == pids["62"]);
    CHECK(host.spawned_specs().size() == spawns_before);

    // 1. The old engine's binding is dead: its credential names nobody in the new engine.
    for (const auto& h : held) {
        CHECK(!h.binding.credential.empty());
        CHECK(!after.identity_for_driver_credential(h.binding.credential).has_value());
    }

    // 2. Each held driver has an endpoint in the new engine, at the address its harness already holds.
    // The one expected failure: none of them has one.
    if (after.drivers().active_seat_mcp("61") == nullptr && after.drivers().active_child_seat_mcp("61") == nullptr &&
        after.drivers().active_seat_mcp("62") == nullptr && check::failures() == 0) {
        after.close();
        (void)cp::remove_tree(dir);
        std::printf("SWAP-TOOLS held-driver V1-NOT-MET\n");
        std::exit(1);
    }
    for (const auto& h : held) {
        const auto* nb = h.is_child ? after.drivers().active_child_seat_mcp(h.session_id)
                                    : after.drivers().active_seat_mcp(h.session_id);
        CHECK(nb != nullptr);
        if (nb == nullptr) {
            std::fprintf(stderr, "swap-tools: session %s%s has no endpoint after the swap\n", h.session_id.c_str(),
                         h.is_child ? " (child)" : "");
            continue;
        }
        CHECK(nb->credential != h.binding.credential);  // re-minted, never carried
        CHECK(nb->mcp_socket == h.binding.mcp_socket);
        CHECK(nb->dial_fd == h.binding.dial_fd);
        CHECK(nb->mcp_command.command == h.binding.mcp_command.command);
        CHECK(nb->mcp_command.args == h.binding.mcp_command.args);
        CHECK(nb->claude_mcp_config_path == h.binding.claude_mcp_config_path);
        const auto id = after.identity_for_driver_credential(nb->credential);
        CHECK(id.has_value());
        if (id) {
            CHECK(id->ai_name == h.ai_name && id->session_id == h.session_id && id->is_child == h.is_child);
        }
    }

    // 3. The held Claude's --mcp-config file is still there, unchanged: Claude reads it at start only.
    const auto claude_config_after = read_file(claude_config_arg);
    CHECK(claude_config_after.has_value());
    CHECK(claude_config_after == claude_config_before);

    // 4. A tool call from each held driver is answered, with the same transport-bound identity as before the swap.
    std::vector<broker::CallerContext> seen;
    plan_fleet_status(after, seen);
    int id = 100;
    for (const auto& h : held) {
        const std::string reply = call_tool(after, h.session_id, h.is_child, id++);
        CHECK(reply.find("fleet-ok") != std::string::npos);
        if (reply.find("fleet-ok") == std::string::npos) {
            std::fprintf(stderr, "swap-tools: session %s%s tool call after the swap: %s\n", h.session_id.c_str(),
                         h.is_child ? " (child)" : "", reply.c_str());
        }
    }
    CHECK(seen.size() == held.size());
    if (seen.size() == held.size()) {
        for (std::size_t i = 0; i < held.size(); ++i) {
            CHECK(seen[i].ai_name == held[i].ai_name);
            CHECK(seen[i].session_id == held[i].session_id);
            CHECK(seen[i].is_child == held[i].is_child);
            CHECK(seen[i].is_admin == (held[i].ai_name == "rowan"));
        }
    }

    after.close();
    (void)cp::remove_tree(dir);
}

}  // namespace

int main() {
    test_held_driver_keeps_its_tools_across_a_swap();
    return check::finish("app_engine_swap_tools_test");
}
