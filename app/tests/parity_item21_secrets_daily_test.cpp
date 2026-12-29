// v1.0.80 parity proof for Item 21 (daily nexus_secrets operations through UnifiedServerEngine seat endpoints):
//   21A. nexus_secrets(action="names") lists the calling AI's stored secret names ("MADE_UP_DAILY_SECRET").
//   21B. nexus_secrets(action="exec") honors <state_dir>/tool-grants ("secrets.exec" and "secrets.exec-name.<NAME>")
//        for a non-admin AI running a walled command.
//   21C. nexus_secrets(action="seat list") answers with isError=false instead of hitting an uninstalled broker runner.
//
// All secret names, secret values, accounts, and owners in this test are synthetic fixtures.
#include "app/broker/json.h"
#include "app/engine/engine.h"
#include "app/tests/claude_token_fixture.h"
#include "core/platform/platform.h"
#include "nexus/vault/vault.h"
#include "tests/check.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace vlt = nexus::app::vault;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

class TestClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return now; }
    std::uint64_t now = 1796000000000ULL;
};

void write_file_mode(const fs::path& p, const std::string& text, unsigned mode_octal = 0600) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    CHECK(static_cast<bool>(out.flush()));
    out.close();
#if !defined(_WIN32)
    CHECK(::chmod(p.c_str(), static_cast<mode_t>(mode_octal)) == 0);
#else
    (void)mode_octal;
#endif
}

std::string stage_trusted_wall_exec(const fs::path& bin_dir) {
    std::vector<fs::path> candidates;
    if (const char* env_we = std::getenv("NEXUS_WALL_EXEC"); env_we != nullptr && *env_we != '\0') {
        candidates.emplace_back(env_we);
    }
    std::string self;
    if (cp::self_path(self).ok() && !self.empty()) {
        const fs::path exe_dir = fs::path(self).parent_path();
        candidates.push_back(exe_dir / "nexus-wall-exec");
        candidates.push_back(exe_dir.parent_path() / "nexus-wall-exec");
    }
    std::error_code ec;
    for (const fs::path& cand : candidates) {
        const fs::path real_cand = fs::canonical(cand, ec);
        if (ec || !fs::is_regular_file(real_cand, ec)) continue;
        const fs::path staged = bin_dir / "nexus-wall-exec";
        fs::copy_file(real_cand, staged, fs::copy_options::overwrite_existing, ec);
        if (ec) continue;
#if !defined(_WIN32)
        if (::chmod(staged.c_str(), 0700) != 0) continue;
#endif
        return staged.string();
    }
    return {};
}

struct ToolReply {
    bool is_error = true;
    std::string text;
    std::string raw;
};

ToolReply parse_tool_reply(const std::string& raw) {
    ToolReply out;
    out.raw = raw;
    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(raw, doc, why)) {
        out.text = "not JSON: " + raw;
        return out;
    }
    const broker::JsonValue* result = doc.find("result");
    if (result == nullptr || !result->is_object()) {
        out.text = "no result object: " + raw;
        return out;
    }
    const broker::JsonValue* err_flag = result->find("isError");
    out.is_error = (err_flag != nullptr && err_flag->is_bool()) ? err_flag->bool_val : false;
    const broker::JsonValue* content = result->find("content");
    if (content != nullptr && content->is_array() && !content->array_val.empty()) {
        content->array_val[0].get_string("text", out.text);
    }
    return out;
}

template <typename Pred>
bool pump_until(engine::UnifiedServerEngine& eng, Pred&& pred, int max_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        (void)eng.check_async_deadlines();
        (void)eng.drain_async_completions();
        if (pred()) return true;
        eng.wait_for_async_wakeup(15);
    }
    (void)eng.check_async_deadlines();
    (void)eng.drain_async_completions();
    return pred();
}

ToolReply call_seat_tool(engine::UnifiedServerEngine& eng, std::uint64_t session_id, const std::string& tool_name,
                         const broker::JsonValue& args) {
    static int next_id = 1;
    const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_id++) +
                            ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool_name +
                            "\",\"arguments\":" + broker::dump_json(args) + "}}";
    std::optional<std::string> deferred;
    const std::string immediate = eng.seat_endpoints()->send_virtual_request(
        std::to_string(session_id), /*is_child=*/false, rpc, [&](std::string r) { deferred = std::move(r); });
    if (!immediate.empty()) return parse_tool_reply(immediate);
    CHECK(pump_until(eng, [&]() { return deferred.has_value(); }, 10000));
    return parse_tool_reply(deferred.value_or(std::string{}));
}

void run_item21_parity() {
    std::error_code tmp_ec;
    fs::path tmp_base = fs::temp_directory_path(tmp_ec);
    if (tmp_ec || tmp_base.empty()) tmp_base = fs::path("/tmp");
    const fs::path root = tmp_base / ("parity-item21-secrets-daily-" + std::to_string(cp::current_process_id()));
    (void)cp::remove_tree(root.string());
    std::error_code root_ec;
    fs::create_directories(root, root_ec);
    CHECK(!root_ec);
#if !defined(_WIN32)
    CHECK(::chmod(root.c_str(), 0700) == 0);
#endif
    struct Cleanup {
        fs::path dir;
        ~Cleanup() { (void)cp::remove_tree(dir.string()); }
    } cleanup{root};

    const fs::path state_dir = root / "state";
    const fs::path bin_dir = root / "bin";
    CHECK_OK(cp::durable_make_directory(state_dir.string()));
    CHECK_OK(cp::durable_make_directory(bin_dir.string()));
#if !defined(_WIN32)
    CHECK(::chmod(state_dir.c_str(), 0700) == 0);
    CHECK(::chmod(bin_dir.c_str(), 0700) == 0);
#endif

    const fs::path conf = state_dir / "nexus-config";
    write_file_mode(conf / "accounts.json",
                    R"({"version":3,"owner":"pat","workspace_org":"example-org",)"
                    R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_file_mode(conf / "ais.json",
                    R"({"version":2,"ais":[)"
                    R"({"name":"emma","accounts":["fixture"],"admin":false},)"
                    R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
    nexus::app::test::store_claude_fixture_tokens(conf);

    // v1.0.80 tool-grants (0600, owned by server login): grants non-admin emma walled nexus_secrets exec.
    write_file_mode(state_dir / "tool-grants",
                    "emma secrets.exec\n"
                    "emma secrets.exec-name.MADE_UP_DAILY_SECRET\n",
                    0600);

    TestClock clock;
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.nova_bin_dir = bin_dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.wall_exec_bin = stage_trusted_wall_exec(bin_dir);
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = false;

    engine::UnifiedServerEngine eng(cfg);
    const cp::Status open_st = eng.open();
    if (!open_st.ok()) std::fprintf(stderr, "UnifiedServerEngine::open failed: %s\n", open_st.what.c_str());
    CHECK_OK(open_st);

    std::uint64_t emma_sid = 0;
    std::uint64_t rowan_sid = 0;
    for (auto [ai, sid] : {std::pair<const char*, std::uint64_t*>{"emma", &emma_sid}, {"rowan", &rowan_sid}}) {
        for (const auto& tab : eng.bus().snapshot().sessions) {
            if (tab.ai_name == ai && *sid == 0) *sid = tab.id;
        }
        CHECK(*sid != 0);
        drivers::SessionConfig s;
        s.session_id = std::to_string(*sid);
        s.ai_name = ai;
        s.harness = drivers::Harness::Claude;
        s.account = "fixture";
        s.binary = "/bin/sh";
        s.model = std::string("fixture-model-") + ai;
        s.account_home = (state_dir / "harness" / "claude" / ai).string();
        s.project_dir = (root / "work" / ai).string();
        s.include_project_tools = true;
        fs::create_directories(s.account_home);
        fs::create_directories(s.project_dir);
        CHECK(eng.drivers().create_or_update_session(s).is_ok());
        const auto started = eng.drivers().start_driver(s.session_id);
        if (!started.is_ok()) {
            std::fprintf(stderr, "%s start_driver failed: %s\n", ai, started.message().c_str());
        }
        CHECK(started.is_ok());
    }

    // Store synthetic secret MADE_UP_DAILY_SECRET in emma's vault seat and confirm the vault holds it.
    {
        vlt::PqIdentity emma_id;
        CHECK(eng.vault().load_local_identity("emma", emma_id).ok());
        CHECK(eng.vault()
                  .accept_secret("emma", "MADE_UP_DAILY_SECRET",
                                 vlt::SecretBytes(std::string_view("fake_value_1234567890")), emma_id)
                  .ok());
        vlt::SecretBytes verify_back;
        CHECK(eng.vault().unwrap_secret("emma", "emma", "MADE_UP_DAILY_SECRET", emma_id, verify_back).ok());
        CHECK(verify_back.view_utf8() == "fake_value_1234567890");
    }

    // Case 21A: nexus_secrets(action="names") as emma.
    broker::JsonValue args_names = broker::JsonValue::make_object();
    args_names.set("action", broker::JsonValue::make_string("names"));
    const ToolReply rep_21a = call_seat_tool(eng, emma_sid, "nexus_secrets", args_names);

    // Case 21B: nexus_secrets(action="exec") as non-admin emma with tool-grants present.
    broker::JsonValue args_exec = broker::JsonValue::make_object();
    args_exec.set("action", broker::JsonValue::make_string("exec"));
    broker::JsonValue only_arr = broker::JsonValue::make_array();
    only_arr.array_val.push_back(broker::JsonValue::make_string("MADE_UP_DAILY_SECRET"));
    args_exec.set("only", std::move(only_arr));
    broker::JsonValue cmd_arr = broker::JsonValue::make_array();
    cmd_arr.array_val.push_back(broker::JsonValue::make_string("/bin/echo"));
    cmd_arr.array_val.push_back(broker::JsonValue::make_string("ok"));
    args_exec.set("command", std::move(cmd_arr));
    const ToolReply rep_21b = call_seat_tool(eng, emma_sid, "nexus_secrets", args_exec);

    // Case 21C: nexus_secrets(action="seat list") as admin rowan.
    broker::JsonValue args_seats = broker::JsonValue::make_object();
    args_seats.set("action", broker::JsonValue::make_string("seat list"));
    const ToolReply rep_21c = call_seat_tool(eng, rowan_sid, "nexus_secrets", args_seats);

    // Print all three OBSERVED v2 vs EXPECTED v1 comparisons before asserting v1 parity.
    std::printf("=== Item 21A: nexus_secrets(action=\"names\") as emma ===\n");
    std::printf("  OBSERVED v2: isError=%s text=\"%s\"\n", rep_21a.is_error ? "true" : "false", rep_21a.text.c_str());
    std::printf("  EXPECTED v1: isError=false text=\"MADE_UP_DAILY_SECRET\"\n");

    std::printf("=== Item 21B: non-admin tool-grants nexus_secrets(action=\"exec\") as emma ===\n");
    std::printf("  OBSERVED v2: isError=%s text=\"%s\"\n", rep_21b.is_error ? "true" : "false", rep_21b.text.c_str());
    std::printf("  EXPECTED v1: isError=false text containing \"ok\" and \"SECRETS EXEC EXIT 0\"\n");

    std::printf("=== Item 21C: nexus_secrets(action=\"seat list\") as admin rowan ===\n");
    std::printf("  OBSERVED v2: isError=%s text=\"%s\"\n", rep_21c.is_error ? "true" : "false", rep_21c.text.c_str());
    std::printf("  EXPECTED v1: isError=false seat list output (no SECRETS BRIDGE ERROR)\n");
    std::fflush(stdout);

    eng.close();

    // Assert v1.0.80 expected answers.
    CHECK(!rep_21a.is_error && rep_21a.text == "MADE_UP_DAILY_SECRET");
    CHECK(!rep_21b.is_error && rep_21b.text.find("ok") != std::string::npos &&
          rep_21b.text.find("SECRETS EXEC EXIT 0") != std::string::npos);
    CHECK(!rep_21c.is_error && !rep_21c.text.empty() &&
          rep_21c.text.find("SECRETS BRIDGE ERROR") == std::string::npos);
}

}  // namespace

int main() {
    run_item21_parity();
    return check::finish("app_parity_item21_secrets_daily_test");
}
