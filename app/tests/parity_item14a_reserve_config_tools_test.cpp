// Item 14 Part A parity test (v1.0.80 vs v2):
// Real UnifiedServerEngine + session seat MCP endpoint verifying that tools/list advertises
// nexus_reserve, nexus_config, and nexus_tools (plan/check/probe), and testing live tools/call
// requests expecting v1.0.80's non-error answers against populated server state.
#include "app/tests/claude_token_fixture.h"
#include "app/broker/json.h"
#include "app/engine/engine.h"
#include "app/engine/jobs_store.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

class TestClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return now; }
    std::uint64_t now = 1796000000000ULL;
};

void write_file(const fs::path& p, const std::string& text, ::mode_t file_mode = 0600) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    CHECK(static_cast<bool>(out.flush()));
    out.close();
    (void)::chmod(p.c_str(), file_mode);
}

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

struct McpToolAnswer {
    bool valid_rpc = false;
    bool is_error = true;
    std::string text;
    std::string raw;
};

McpToolAnswer parse_answer(const std::string& reply) {
    McpToolAnswer out;
    out.raw = reply;
    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(reply, doc, why)) {
        out.text = "not JSON: " + reply;
        return out;
    }
    const broker::JsonValue* result = doc.find("result");
    if (result == nullptr || !result->is_object()) {
        out.text = "no result object: " + reply;
        return out;
    }
    if (const broker::JsonValue* err_flag = result->find("isError"); err_flag != nullptr && err_flag->is_bool()) {
        out.is_error = err_flag->bool_val;
    } else {
        out.is_error = false;
    }
    const broker::JsonValue* content = result->find("content");
    if (content == nullptr || !content->is_array() || content->array_val.empty()) {
        out.text = "no content array: " + reply;
        return out;
    }
    (void)content->array_val[0].get_string("text", out.text);
    out.valid_rpc = true;
    return out;
}

struct Rig {
    fs::path root = fs::path("/tmp") / ("p14a-" + std::to_string(static_cast<long long>(::getpid())));
    TestClock clock;
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    std::uint64_t emma = 0;

    Rig() {
        (void)cp::remove_tree(root.string());
        fs::create_directories(root);
        (void)::chmod(root.c_str(), 0700);

        const fs::path bin_dir = root / "bin";
        fs::create_directories(bin_dir);
        (void)::chmod(bin_dir.c_str(), 0700);
        const fs::path wall_bin = bin_dir / "nexus-wall-exec";
        std::error_code ec;
        if (const char* env_we = std::getenv("NEXUS_WALL_EXEC");
            env_we != nullptr && *env_we != '\0' && fs::exists(env_we, ec)) {
            fs::copy_file(env_we, wall_bin, fs::copy_options::overwrite_existing, ec);
            (void)::chmod(wall_bin.c_str(), 0755);
        } else {
            write_file(wall_bin, "#!/bin/sh\nexit 0\n", 0755);
        }

        const fs::path conf = root / "state" / "nexus-config";
        write_file(conf / "accounts.json",
                   R"({"version":3,"owner":"pat","workspace_org":"example-org",)"
                   R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
        write_file(conf / "ais.json",
                   R"({"version":2,"ais":[{"name":"emma","accounts":["fixture"],"admin":false},)"
                   R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
        nexus::app::test::store_claude_fixture_tokens(conf);

        // Seed v1-compatible local fleet-config store (<state_dir>/fleet-config/state.json, owner-only 0700/0600)
        const fs::path fc_dir = root / "state" / "fleet-config";
        fs::create_directories(fc_dir);
        (void)::chmod(fc_dir.c_str(), 0700);
        write_file(fc_dir / "state.json",
                   R"({"Rows":{"friend":{"emma":{"Name":"emma","F":{"harness":"claude","model":"opus","pronouns":"she/her","note":""}}}}})",
                   0600);

        cfg.state_dir = (root / "state").string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.wall_exec_bin = wall_bin.string();
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.async_jobs_manual_executor = true;
    }

    ~Rig() { (void)cp::remove_tree(root.string()); }

    void start_session(engine::UnifiedServerEngine& eng) {
        for (const auto& tab : eng.bus().snapshot().sessions) {
            if (tab.ai_name == "emma" && emma == 0) emma = tab.id;
        }
        CHECK(emma != 0);

        // Seed a completed v1 fleet job receipt for this exact session scope (<sid>.fixture)
        const fs::path run_dir = root / "state" / "fleet-config" / "runs" / "emma" /
                                 (std::to_string(emma) + ".fixture") / "health" / "run-1";
        fs::create_directories(run_dir);
        (void)::chmod(run_dir.c_str(), 0700);
        write_file(run_dir / "status", R"({"state":"succeeded","exit":0})", 0600);

        drivers::SessionConfig s;
        s.session_id = std::to_string(emma);
        s.ai_name = "emma";
        s.harness = drivers::Harness::Claude;
        s.account = "fixture";
        s.binary = "/bin/sh";
        s.model = "model-of-emma";
        s.account_home = (root / "state" / "harness" / "claude" / "emma").string();
        s.project_dir = (root / "work" / "emma").string();
        s.include_project_tools = true;
        fs::create_directories(s.account_home);
        fs::create_directories(s.project_dir);
        CHECK(eng.drivers().create_or_update_session(s).is_ok());
        const auto started = eng.drivers().start_driver(s.session_id);
        if (!started.is_ok()) {
            std::fprintf(stderr, "emma's driver did not start: %s\n", started.message().c_str());
        }
        CHECK(started.is_ok());
    }

    McpToolAnswer call_json(engine::UnifiedServerEngine& eng, const std::string& tool, const std::string& args_json) {
        static int next_id = 10;
        const std::string req = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id++) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool +
                                "\",\"arguments\":" + args_json + "}}";
        std::string async_reply;
        std::string sync_reply = eng.seat_endpoints()->send_virtual_request(
            std::to_string(emma), false, req, [&async_reply](std::string r) { async_reply = std::move(r); });
        if (sync_reply.empty()) {
            while (eng.async_jobs().run_next_manual_work()) {
            }
            (void)eng.drain_async_completions();
            sync_reply = async_reply;
        }
        return parse_answer(sync_reply);
    }
};

void test_item14a_advertised_but_refused_tools() {
    Rig rig;
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.start_session(eng);

    // Seed A2ReserveStore with capacity = 4 and reload Engine's ReservePool so the server holds 4 build slots.
    CHECK(engine::A2ReserveStore(eng.store()).save(4, {}).ok());
    CHECK(eng.reserve_pool().load().ok());

    // 1. Inspect live tools/list from the session seat MCP endpoint.
    const std::string list_raw = eng.seat_endpoints()->send_virtual_request(
        std::to_string(rig.emma), false, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    broker::JsonValue list_doc;
    std::string why;
    CHECK(broker::parse_json(list_raw, list_doc, why, false, 4u << 20));

    std::map<std::string, std::string> descriptions;
    std::map<std::string, std::string> schemas;
    if (const auto* res = list_doc.find("result"); res != nullptr) {
        if (const auto* tools = res->find("tools"); tools != nullptr && tools->is_array()) {
            for (const auto& t : tools->array_val) {
                std::string name, desc;
                (void)t.get_string("name", name);
                (void)t.get_string("description", desc);
                descriptions[name] = desc;
                if (const auto* sc = t.find("inputSchema"); sc != nullptr) {
                    schemas[name] = broker::dump_json(*sc);
                }
            }
        }
    }

    std::printf("=== tools/list advertisement check (session %llu) ===\n",
                static_cast<unsigned long long>(rig.emma));
    std::printf("advertised nexus_reserve: %s\n", descriptions.count("nexus_reserve") ? "YES" : "NO");
    std::printf("advertised nexus_config:  %s\n", descriptions.count("nexus_config") ? "YES" : "NO");
    std::printf("advertised nexus_tools:   %s (mentions plan/check: %s; enum has plan/check/probe: %s)\n",
                descriptions.count("nexus_tools") ? "YES" : "NO",
                (has(descriptions["nexus_tools"], "preview a named fleet play with plan") &&
                 has(descriptions["nexus_tools"], "check the packaged controller or host sandbox"))
                    ? "YES"
                    : "NO",
                (has(schemas["nexus_tools"], "\"plan\"") && has(schemas["nexus_tools"], "\"check\"") &&
                 has(schemas["nexus_tools"], "\"probe\""))
                    ? "YES"
                    : "NO");

    CHECK(descriptions.count("nexus_reserve") == 1u);
    CHECK(descriptions.count("nexus_config") == 1u);
    CHECK(descriptions.count("nexus_tools") == 1u);
    CHECK(has(descriptions["nexus_tools"], "preview a named fleet play with plan"));
    CHECK(has(descriptions["nexus_tools"], "check the packaged controller or host sandbox"));
    CHECK(has(schemas["nexus_tools"], "\"plan\"") && has(schemas["nexus_tools"], "\"check\"") &&
          has(schemas["nexus_tools"], "\"probe\""));

    // 2. Execute live tools/call requests across all 3 advertised tools and print OBSERVED v2 vs EXPECTED v1.
    const McpToolAnswer res_status = rig.call_json(eng, "nexus_reserve", R"({"action":"status"})");
    const McpToolAnswer cfg_friends = rig.call_json(eng, "nexus_config", R"({"action":"friend list"})");
    const McpToolAnswer cfg_fleet =
        rig.call_json(eng, "nexus_config", R"({"action":"fleet status","name":"health","runId":"run-1"})");
    const McpToolAnswer tools_sb_check =
        rig.call_json(eng, "nexus_tools", R"({"action":"check","tool":"sandbox"})");
    const McpToolAnswer tools_sb_probe =
        rig.call_json(eng, "nexus_tools", R"({"action":"probe","tool":"sandbox"})");
    const McpToolAnswer tools_fl_plan =
        rig.call_json(eng, "nexus_tools", R"({"action":"plan","tool":"fleet","name":"health"})");

    std::printf("\n=== Case 1: nexus_reserve {\"action\":\"status\"} (A2ReserveStore seeded capacity=4) ===\n");
    std::printf("OBSERVED v2: isError=%s text=%s\n", res_status.is_error ? "true" : "false", res_status.text.c_str());
    std::printf("EXPECTED v1: isError=false text={\"state\":\"status\",\"pool\":\"...\",\"capacity\":4,\"available\":4}\n");

    std::printf("\n=== Case 2: nexus_config {\"action\":\"friend list\"} (fleet-config/state.json seeded friend=emma) ===\n");
    std::printf("OBSERVED v2: isError=%s text=%s\n", cfg_friends.is_error ? "true" : "false", cfg_friends.text.c_str());
    std::printf("EXPECTED v1: isError=false text=[{\"name\":\"emma\",\"harness\":\"claude\",\"model\":\"opus\",...}]\n");

    std::printf("\n=== Case 3: nexus_config {\"action\":\"fleet status\",\"name\":\"health\",\"runId\":\"run-1\"} ===\n");
    std::printf("OBSERVED v2: isError=%s text=%s\n", cfg_fleet.is_error ? "true" : "false", cfg_fleet.text.c_str());
    std::printf("EXPECTED v1: isError=false text={\"state\":\"succeeded\",\"exit\":0}\n");

    std::printf("\n=== Case 4: nexus_tools {\"action\":\"check\",\"tool\":\"sandbox\"} ===\n");
    std::printf("OBSERVED v2: isError=%s text=%s\n",
                tools_sb_check.is_error ? "true" : "false", tools_sb_check.text.c_str());
    std::printf("EXPECTED v1: isError=false text=CHECK OK backend=<landlock|seatbelt> ...\n");

    std::printf("\n=== Case 5: nexus_tools {\"action\":\"probe\",\"tool\":\"sandbox\"} ===\n");
    std::printf("OBSERVED v2: isError=%s text=%s\n",
                tools_sb_probe.is_error ? "true" : "false", tools_sb_probe.text.c_str());
    std::printf("EXPECTED v1: isError=false text=PROBE OK ...\n");

    std::printf("\n=== Case 6: nexus_tools {\"action\":\"plan\",\"tool\":\"fleet\",\"name\":\"health\"} ===\n");
    std::printf("OBSERVED v2: isError=%s text=%s\n",
                tools_fl_plan.is_error ? "true" : "false", tools_fl_plan.text.c_str());
    std::printf("EXPECTED v1: isError=false text=playbook: .../plays/health.yml (--list-tasks preview)\n\n");
    std::fflush(stdout);

    // 3. Assert v1.0.80 expected non-error parity answers (these fail on v2 @ 31fb97672, proving Item 14 Part A).
    CHECK(res_status.valid_rpc && !res_status.is_error);
    CHECK(has(res_status.text, "\"state\":\"status\"") && has(res_status.text, "\"capacity\":4") &&
          has(res_status.text, "\"available\":4"));

    CHECK(cfg_friends.valid_rpc && !cfg_friends.is_error);
    CHECK(has(cfg_friends.text, "\"emma\""));

    CHECK(cfg_fleet.valid_rpc && !cfg_fleet.is_error);
    CHECK(has(cfg_fleet.text, "\"state\":\"succeeded\""));

    CHECK(tools_sb_check.valid_rpc && !tools_sb_check.is_error);
    CHECK(has(tools_sb_check.text, "CHECK OK backend="));

    CHECK(tools_sb_probe.valid_rpc && !tools_sb_probe.is_error);
    CHECK(has(tools_sb_probe.text, "PROBE OK"));

    CHECK(tools_fl_plan.valid_rpc && !tools_fl_plan.is_error);
    CHECK(has(tools_fl_plan.text, "playbook:"));

    eng.close();
}

}  // namespace

int main() {
    test_item14a_advertised_but_refused_tools();
    return check::finish("app_parity_item14a_reserve_config_tools_test");
}
