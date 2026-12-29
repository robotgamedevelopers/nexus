// Parity test for nexus_github against v1.0.80's broker_tools.py: the first line of its answer is gh's exit code, also when
// gh printed something.
//   (a) gh pr checks prints "1 check pending\n" and exits 8: isError=true, text="Exit 8\n1 check pending\n".
//   (b) gh pr view prints "PR #1\n" and exits 0: isError=false, text="Exit 0\nPR #1\n".
//
// Uses the real UnifiedServerEngine, per-seat MCP endpoint (SeatEndpointManager), MockProcessHost for the harness
// session, and a real OS-spawned /bin/sh stand-in gh executable with made-up token "MADE_UP_GH_TOKEN_000111"
// (zero real GitHub calls).

#include "app/broker/json.h"
#include "app/drivers/child_process.h"
#include "app/engine/engine.h"
#include "app/engine/seat_endpoints.h"
#include "app/engine/walled_runner.h"
#include "app/tests/claude_token_fixture.h"
#include "core/platform/platform.h"
#include "core/tests/check.h"
#include "nexus/vault/vault.h"

#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>


namespace {

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace drivers = nexus::app::drivers;
namespace vault = nexus::app::vault;
namespace cp = nexus::core::platform;

constexpr const char* kFakeToken = "MADE_UP_GH_TOKEN_000111";

void write_mode_file(const fs::path& p, const std::string& content, mode_t mode = 0600) {
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out << content;
    }
    (void)::chmod(p.c_str(), mode);
}

std::string escape_for_log(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c == '"') out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c < 0x20 || c == 0x7f) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\x%02x", static_cast<unsigned>(c));
            out += buf;
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    out.push_back('"');
    return out;
}

// Redirects BrokerOwned gh executions to our local /bin/sh stand-in gh script (zero real gh or GitHub traffic).
class StandInGhWallBuilder final : public engine::SeatWallBuilder {
public:
    explicit StandInGhWallBuilder(std::string stand_in_gh) : stand_in_gh_(std::move(stand_in_gh)) {}

    cp::Status wrap_seat_argv(const engine::SeatWallRequest&, std::vector<std::string>&,
                              std::vector<std::string>&, std::vector<int>&) const override {
        return cp::Status{};
    }

    cp::Status wrap_broker_argv(const engine::BrokerWallRequest&, std::vector<std::string>& argv,
                                std::vector<std::string>&, std::vector<int>&) const override {
        if (!argv.empty()) {
            const std::string& prog = argv[0];
            if (prog == "gh" || (prog.size() >= 3 && prog.compare(prog.size() - 3, 3, "/gh") == 0)) {
                argv[0] = stand_in_gh_;
            }
        }
        return cp::Status{};
    }

private:
    std::string stand_in_gh_;
};

struct McpReply {
    bool got_reply = false;
    bool is_error = false;
    std::string text;
    std::string raw;
};

McpReply call_seat_mcp(engine::UnifiedServerEngine& eng, const std::string& session_id, int id,
                       const std::string& tool_name, const std::string& args_json, int timeout_ms = 15000) {
    McpReply out;
    const std::string req = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
                            ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool_name +
                            "\",\"arguments\":" + args_json + "}}";
    std::optional<std::string> late;
    const std::string immediate = eng.seat_endpoints()->send_virtual_request(
        session_id, /*is_child=*/false, req, [&late](std::string reply) { late = std::move(reply); });
    if (!immediate.empty()) {
        out.got_reply = true;
        out.raw = immediate;
    } else {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!late.has_value() && std::chrono::steady_clock::now() < deadline) {
            (void)eng.check_async_deadlines();
            (void)eng.drain_async_completions();
            if (late.has_value()) break;
            eng.wait_for_async_wakeup(10);
        }
        (void)eng.check_async_deadlines();
        (void)eng.drain_async_completions();
        if (late.has_value()) {
            out.got_reply = true;
            out.raw = std::move(*late);
        }
    }
    if (!out.got_reply) return out;

    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(out.raw, doc, why)) return out;
    const broker::JsonValue* res = doc.find("result");
    if (res == nullptr) return out;
    res->get_bool("isError", out.is_error);
    const broker::JsonValue* content = res->find("content");
    if (content != nullptr && content->is_array() && !content->array_val.empty()) {
        content->array_val[0].get_string("text", out.text);
    }
    return out;
}

}  // namespace

int main() {
    const fs::path base = fs::temp_directory_path() / ("item08a_" + std::to_string(::getpid()));
    (void)cp::remove_tree(base.string());
    std::error_code ec;
    fs::create_directories(base, ec);
    (void)::chmod(base.c_str(), 0700);
    struct Cleanup {
        fs::path p;
        ~Cleanup() { (void)cp::remove_tree(p.string()); }
    } cleanup{base};

    const fs::path fake_home = base / "fake_home";
    fs::create_directories(fake_home, ec);
    (void)::chmod(fake_home.c_str(), 0700);
    ::setenv("HOME", fake_home.c_str(), 1);

    // The stand-in gh, a /bin/sh script: no network.
    const fs::path stand_in_gh = base / "bin" / "gh";
    write_mode_file(
        stand_in_gh,
        "#!/bin/sh\n"
        "if [ \"$1\" = pr ] && [ \"$2\" = checks ]; then\n"
        "  printf '1 check pending\\n'\n"
        "  exit 8\n"
        "fi\n"
        "if [ \"$1\" = pr ] && [ \"$2\" = view ]; then\n"
        "  printf 'PR #1\\n'\n"
        "  exit 0\n"
        "fi\n"
        "printf 'unexpected args: %s\\n' \"$*\" >&2\n"
        "exit 2\n",
        0755);

    const fs::path state_dir = base / "state";
    fs::create_directories(state_dir / "nexus-config", ec);
    (void)::chmod(state_dir.c_str(), 0700);
    write_mode_file(state_dir / "nexus-config" / "accounts.json",
                    R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
                    R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_mode_file(state_dir / "nexus-config" / "ais.json",
                    R"({"version":2,"ais":[)"
                    R"({"name":"emma","accounts":["fixture"],"admin":false},)"
                    R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
    nexus::app::test::store_claude_fixture_tokens(state_dir / "nexus-config");

    drivers::MockProcessHost mock_host;
    StandInGhWallBuilder gh_wall(stand_in_gh.string());

    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.login_home = fake_home.string();
    if (const char* we = std::getenv("NEXUS_WALL_EXEC"); we && *we && fs::exists(we, ec)) {
        const fs::path trusted_dir = base / "trusted_bin";
        fs::create_directories(trusted_dir, ec);
        (void)::chmod(trusted_dir.c_str(), 0700);
        const fs::path trusted_we = trusted_dir / "nexus-wall-exec";
        fs::copy_file(we, trusted_we, fs::copy_options::overwrite_existing, ec);
        (void)::chmod(trusted_we.c_str(), 0700);
        cfg.wall_exec_bin = trusted_we.string();
    }
    cfg.driver_process_host_override = &mock_host;
    cfg.seat_wall_builder_override = &gh_wall;
    cfg.seat_endpoints_live_transport = false;
    cfg.async_jobs_manual_executor = false;

    engine::UnifiedServerEngine eng(cfg);
    CHECK_OK(eng.open());
    CHECK(eng.seat_endpoints() != nullptr);

    drivers::SessionConfig sc;
    sc.session_id = "81";
    sc.ai_name = "emma";
    sc.harness = drivers::Harness::Claude;
    sc.account = "fixture";
    sc.binary = "/bin/sh";
    sc.account_home = (state_dir / "harness" / "claude" / "emma").string();
    sc.project_dir = (base / "work" / "emma").string();
    sc.include_project_tools = true;
    fs::create_directories(sc.account_home, ec);
    fs::create_directories(sc.project_dir, ec);
    CHECK(eng.drivers().create_or_update_session(sc).is_ok());
    const auto start_st = eng.drivers().start_driver("81");
    if (!start_st.is_ok()) std::fprintf(stderr, "start_driver(81) failed: %s\n", start_st.message().c_str());
    CHECK(start_st.is_ok());

    const auto* seat_mcp = eng.drivers().active_seat_mcp("81");
    CHECK(seat_mcp != nullptr);
    if (seat_mcp == nullptr || eng.seat_endpoints() == nullptr) {
        eng.close();
        return check::finish("app_parity_item08a_github_exit_code_test");
    }

    vault::PqIdentity server_id;
    CHECK(eng.vault().load_local_identity("server", server_id).ok());
    CHECK(eng.vault().accept_secret("server", "GH_TOKEN", vault::SecretBytes(std::string_view(kFakeToken)), server_id).ok());

    // `gh pr checks` -> stdout "1 check pending\n", exit 8
    const McpReply r2a = call_seat_mcp(
        eng, "81", 2, "nexus_github", R"({"args":["pr","checks","1","--repo","robotgamedevelopers/nexus"]})");
    const std::string expected_v1_case2a = "Exit 8\n1 check pending\n";

    std::printf("\n=== nexus_github non-zero exit with output (`gh pr checks` -> exit 8) ===\n");
    std::printf("OBSERVED v2: got_reply=%d isError=%s text=%s\n",
                r2a.got_reply ? 1 : 0, r2a.is_error ? "true" : "false", escape_for_log(r2a.text).c_str());
    std::printf("EXPECTED v1: got_reply=1 isError=true text=%s\n",
                escape_for_log(expected_v1_case2a).c_str());
    std::fflush(stdout);

    CHECK(r2a.got_reply);
    CHECK(r2a.is_error);
    CHECK(r2a.text == expected_v1_case2a);

    // `gh pr view` -> stdout "PR #1\n", exit 0
    const McpReply r2b = call_seat_mcp(
        eng, "81", 3, "nexus_github", R"({"args":["pr","view","1","--repo","robotgamedevelopers/nexus"]})");
    const std::string expected_v1_case2b = "Exit 0\nPR #1\n";

    std::printf("\n=== nexus_github zero exit with output (`gh pr view` -> exit 0) ===\n");
    std::printf("OBSERVED v2: got_reply=%d isError=%s text=%s\n",
                r2b.got_reply ? 1 : 0, r2b.is_error ? "true" : "false", escape_for_log(r2b.text).c_str());
    std::printf("EXPECTED v1: got_reply=1 isError=false text=%s\n",
                escape_for_log(expected_v1_case2b).c_str());
    std::fflush(stdout);

    CHECK(r2b.got_reply);
    CHECK(!r2b.is_error);
    CHECK(r2b.text == expected_v1_case2b);

    eng.close();
    return check::finish("app_parity_item08a_github_exit_code_test");
}
