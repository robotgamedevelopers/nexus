// Parity proof by running — Item 14 Part B:
// nexus_bus_status advertises "start" and "restart" in tools/list action.enum, but UnifiedServerEngine wires empty
// AnswerFn{} callbacks into BusSessionTools (app/engine/engine.cpp), returning isError=true ("This nexus server does
// not start or restart an AI's driver for another AI yet...") instead of v1.0.80's non-error driver start/restart
// readout (src/server/drivers.cpp:2954-3094).
//
// Real UnifiedServerEngine + MockProcessHost + virtual seat endpoints (modeled on app/tests/engine_tools_test.cpp).
#include "app/tests/claude_token_fixture.h"
#include "app/broker/json.h"
#include "app/engine/engine.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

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

void write_file(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    CHECK(static_cast<bool>(out.flush()));
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string request(const std::string& tool, const std::vector<std::pair<std::string, std::string>>& args) {
    static int id = 10;
    broker::JsonValue fields = broker::JsonValue::make_object();
    for (const auto& kv : args) fields.set(kv.first, broker::JsonValue::make_string(kv.second));
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id++) + ",\"method\":\"tools/call\",\"params\":{\"name\":\"" +
           tool + "\",\"arguments\":" + broker::dump_json(fields) + "}}";
}

struct ToolReply {
    bool parsed = false;
    bool is_error = true;
    std::string text;
};

ToolReply parse_tool_reply(const std::string& raw) {
    ToolReply out;
    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(raw, doc, why)) {
        out.text = "not JSON: " + raw;
        return out;
    }
    const broker::JsonValue* result = doc.find("result");
    if (result == nullptr) {
        out.text = "no result: " + raw;
        return out;
    }
    out.parsed = true;
    out.is_error = false;
    (void)result->get_bool("isError", out.is_error);
    const broker::JsonValue* content = result->find("content");
    if (content != nullptr && content->is_array() && !content->array_val.empty()) {
        (void)content->array_val[0].get_string("text", out.text);
    }
    return out;
}

struct Rig {
    fs::path root = fs::absolute("parity-item14b");
    fs::path wall_dir;
    TestClock clock;
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    std::uint64_t emma = 0, rowan = 0;

    Rig() {
        (void)cp::remove_tree(root.string());
#if !defined(_WIN32)
        // Stage nexus-wall-exec in a 0700 dir under sticky /tmp so Linux benches with 0775 home trees pass parent-mode checks.
        if (const char* env_wall = std::getenv("NEXUS_WALL_EXEC"); env_wall != nullptr && fs::exists(env_wall)) {
            wall_dir = fs::temp_directory_path() / ("parity-item14b-wall-" + std::to_string(::getpid()));
            (void)cp::remove_tree(wall_dir.string());
            fs::create_directories(wall_dir);
            (void)::chmod(wall_dir.c_str(), 0700);
            const fs::path dst = wall_dir / "nexus-wall-exec";
            fs::copy_file(env_wall, dst, fs::copy_options::overwrite_existing);
            (void)::chmod(dst.c_str(), 0700);
            cfg.wall_exec_bin = dst.string();
        }
#endif
        const fs::path conf = root / "state" / "nexus-config";
        write_file(conf / "accounts.json",
                   R"({"version":3,"owner":"pat","workspace_org":"example-org",)"
                   R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
        write_file(conf / "ais.json",
                   R"({"version":2,"ais":[{"name":"emma","accounts":["fixture"],"admin":false},)"
                   R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
        nexus::app::test::store_claude_fixture_tokens(conf);
        cfg.state_dir = (root / "state").string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.clock_override = &clock;
        cfg.driver_process_host_override = &host;
        cfg.async_jobs_manual_executor = true;

        const fs::path source = root / "build-item14b" / "drivers" / "source";
        write_file(source / "NEXUS-SOURCE", "commit 31fb976\nchanges none\nversion 2.0.0\nfiles 1\n");
        cfg.app_dir = (root / "build-item14b").string();
        cfg.build_id = "build-item14b";
    }
    ~Rig() {
        (void)cp::remove_tree(root.string());
        if (!wall_dir.empty()) (void)cp::remove_tree(wall_dir.string());
    }

    void sessions(engine::UnifiedServerEngine& eng) {
        for (auto [ai, id] : {std::pair<const char*, std::uint64_t*>{"emma", &emma}, {"rowan", &rowan}}) {
            for (const auto& tab : eng.bus().snapshot().sessions) {
                if (tab.ai_name == ai && *id == 0) *id = tab.id;
            }
            CHECK(*id != 0);
            drivers::SessionConfig s;
            s.session_id = std::to_string(*id);
            s.ai_name = ai;
            s.harness = drivers::Harness::Claude;
            s.account = "fixture";
            s.binary = "/bin/sh";
            s.model = std::string("model-of-") + ai;
            s.account_home = (root / "state" / "harness" / "claude" / ai).string();
            s.project_dir = (root / "work" / ai).string();
            s.include_project_tools = true;
            fs::create_directories(s.account_home);
            fs::create_directories(s.project_dir);
            CHECK(eng.drivers().create_or_update_session(s).is_ok());
            const auto started = eng.drivers().start_driver(s.session_id);
            if (!started.is_ok()) {
                std::fprintf(stderr, "%s's driver did not start: %s\n", ai, started.message().c_str());
            }
            CHECK(started.is_ok());
        }
    }
};

void test_item14b_bus_status_start_and_restart() {
    Rig rig;
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.sessions(eng);

    // 1. Verify tools/list on nexus_bus_status advertises "start" and "restart" in action.enum.
    const std::string list_raw = eng.seat_endpoints()->send_virtual_request(
        std::to_string(rig.rowan), false, R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
    broker::JsonValue list_doc;
    std::string why;
    CHECK(broker::parse_json(list_raw, list_doc, why, false, 4u << 20));

    std::set<std::string> action_enum;
    std::string enum_csv;
    if (const auto* result = list_doc.find("result"); result != nullptr && result->find("tools") != nullptr) {
        for (const auto& tool : result->find("tools")->array_val) {
            std::string name;
            (void)tool.get_string("name", name);
            if (name != "nexus_bus_status") continue;
            const auto* schema = tool.find("inputSchema");
            const auto* props = schema != nullptr ? schema->find("properties") : nullptr;
            const auto* act = props != nullptr ? props->find("action") : nullptr;
            const auto* en = act != nullptr ? act->find("enum") : nullptr;
            if (en != nullptr && en->is_array()) {
                for (const auto& item : en->array_val) {
                    if (item.is_string()) {
                        action_enum.insert(item.string_val);
                        enum_csv += (enum_csv.empty() ? "" : ", ") + item.string_val;
                    }
                }
            }
        }
    }
    std::printf("[Item 14b - tools/list nexus_bus_status action.enum]\n  advertised=[%s]\n", enum_csv.c_str());
    CHECK(action_enum.count("start") == 1u);
    CHECK(action_enum.count("restart") == 1u);

    // 2. Call nexus_bus_status {"action":"start","name":"emma"} from admin AI rowan.
    const ToolReply start_got = parse_tool_reply(eng.seat_endpoints()->send_virtual_request(
        std::to_string(rig.rowan), false, request("nexus_bus_status", {{"action", "start"}, {"name", "emma"}})));
    CHECK(start_got.parsed);

    // v1.0.80 src/server/drivers.cpp:2954-2981 (Drivers::adminStart on an idle session):
    const std::string expected_v1_start =
        "session " + std::to_string(rig.emma) +
        ": emma is not down (idle): nothing to start. Its next prompt or message starts its driver when it has none";

    std::printf("\n[Item 14b - nexus_bus_status {\"action\":\"start\",\"name\":\"emma\"} from admin rowan]\n"
                "  OBSERVED v2: isError=%s text=%s\n"
                "  EXPECTED v1: isError=false text=%s\n",
                start_got.is_error ? "true" : "false",
                broker::dump_json(broker::JsonValue::make_string(start_got.text)).c_str(),
                broker::dump_json(broker::JsonValue::make_string(expected_v1_start)).c_str());

    // 3. Call nexus_bus_status {"action":"restart","name":"emma"} from admin AI rowan.
    const ToolReply restart_got = parse_tool_reply(eng.seat_endpoints()->send_virtual_request(
        std::to_string(rig.rowan), false, request("nexus_bus_status", {{"action", "restart"}, {"name", "emma"}})));
    CHECK(restart_got.parsed);

    // v1.0.80 src/server/drivers.cpp:3029-3094 (Drivers::adminRestart on an idle running driver):
    const std::string expected_v1_restart_prefix =
        "Restarting emma as the person's stop does (the blank slate: every turn, child agent and background "
        "program of it stopped, its queued prompts, self-wakes and declarations dropped, messages from other AIs "
        "kept), its harness then started afresh on the same conversation for what waits."
        " Its stop ends with the restart, so what other AIs sent it goes on."
        " It is told who restarted it and what was ended, in its notice of ended work.\n"
        "session " + std::to_string(rig.emma) + ": no turn open; its driver (pid ";

    std::printf("\n[Item 14b - nexus_bus_status {\"action\":\"restart\",\"name\":\"emma\"} from admin rowan]\n"
                "  OBSERVED v2: isError=%s text=%s\n"
                "  EXPECTED v1: isError=false text_prefix=%s\n\n",
                restart_got.is_error ? "true" : "false",
                broker::dump_json(broker::JsonValue::make_string(restart_got.text)).c_str(),
                broker::dump_json(broker::JsonValue::make_string(expected_v1_restart_prefix)).c_str());
    std::fflush(stdout);

    // Assert v1.0.80 parity (fails on v2 @ 31fb97672 because BusSessionTools receives empty AnswerFn{} callbacks):
    CHECK(!start_got.is_error);
    CHECK(start_got.text == expected_v1_start);
    CHECK(!restart_got.is_error);
    CHECK(has(restart_got.text, expected_v1_restart_prefix));

    eng.close();
}

}  // namespace

int main() {
    test_item14b_bus_status_start_and_restart();
    return check::finish("app_parity_item14b_bus_start_restart_test");
}
