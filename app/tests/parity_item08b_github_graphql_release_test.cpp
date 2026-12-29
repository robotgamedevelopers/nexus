// Parity test for Item 8 Part B (nexus_github v1.0.80 vs v2 @ 31fb97672):
//   - 8B.1: GraphQL mutations (e.g. resolveReviewThread) outside mas-bandwidth workspaces (even for admin: true)
//   - 8B.2: Read-only GraphQL query fields (e.g. closingIssuesReferences, timelineItems)
//   - 8B.3: gh release upload and gh release create with asset files from the AI's project_dir
//
// Runs through a real UnifiedServerEngine + real SeatEndpointManager + real VaultStore (seeded with a made-up fake
// GH_TOKEN) + MockProcessHost harness sessions + real WalledProcessRunner executing a local fake gh stand-in script.

#include "app/tests/claude_token_fixture.h"
#include "app/broker/json.h"
#include "app/engine/engine.h"
#include "app/engine/walled_runner.h"
#include "core/platform/platform.h"
#include "nexus/vault/vault.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <sys/stat.h>
#include <unistd.h>

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace drivers = nexus::app::drivers;
namespace vault = nexus::app::vault;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                                                   \
    do {                                                                                              \
        ++g_checks;                                                                                   \
        if (!(cond)) {                                                                                \
            ++g_failures;                                                                             \
            std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
        }                                                                                             \
    } while (0)

constexpr const char* kFakeGhToken = "MADE_UP_GH_TOKEN_222333";

bool has(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

void write_file(const fs::path& p, const std::string& data, mode_t mode = 0600) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        out << data;
        out.flush();
    }
    (void)::chmod(p.c_str(), mode);
}

// Redirects BrokerOwned `gh` spawns inside WalledProcessRunner to our local fake `gh` stand-in script
// so no system `/usr/bin/gh` or external network is ever touched.
class FakeGhBrokerWall final : public engine::SeatWallBuilder {
public:
    std::string fake_gh_path;

    cp::Status wrap_seat_argv(const engine::SeatWallRequest&, std::vector<std::string>&,
                              std::vector<std::string>&, std::vector<int>&) const override {
        return cp::Status{};
    }

    cp::Status wrap_broker_argv(const engine::BrokerWallRequest&, std::vector<std::string>& argv,
                                std::vector<std::string>&, std::vector<int>&) const override {
        if (!argv.empty() && fs::path(argv[0]).filename() == "gh") {
            argv[0] = fake_gh_path;
        }
        return cp::Status{};
    }
};

struct McpReply {
    bool ok_parse = false;
    bool is_error = true;
    std::string text;
    std::string raw;
};

McpReply decode_mcp_reply(const std::string& raw) {
    McpReply out;
    out.raw = raw;
    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(raw, doc, why)) {
        out.text = "JSON parse error: " + why + " raw=" + raw;
        return out;
    }
    const broker::JsonValue* res = doc.find("result");
    if (res == nullptr || !res->is_object()) {
        out.text = "no MCP result object: " + raw;
        return out;
    }
    out.ok_parse = true;
    res->get_bool("isError", out.is_error);
    const broker::JsonValue* content = res->find("content");
    if (content != nullptr && content->is_array() && !content->array_val.empty()) {
        content->array_val[0].get_string("text", out.text);
    }
    return out;
}

template <typename Pred>
bool pump_engine_until(engine::UnifiedServerEngine& eng, Pred&& pred, int max_ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(max_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        (void)eng.check_async_deadlines();
        (void)eng.drain_async_completions();
        if (pred()) return true;
        eng.wait_for_async_wakeup(10);
    }
    (void)eng.check_async_deadlines();
    (void)eng.drain_async_completions();
    return pred();
}

struct Rig {
    fs::path root = fs::current_path() / ("item08b_" + std::to_string(::getpid()));
    fs::path safe_helper_dir = fs::temp_directory_path() / ("item08b_wexec_" + std::to_string(::getpid()));
    drivers::MockProcessHost host;
    FakeGhBrokerWall fake_wall;
    engine::EngineConfig cfg;
    std::uint64_t rowan_sid = 0;
    std::uint64_t emma_sid = 0;
    int next_rpc_id = 1;

    Rig() {
        (void)cp::remove_tree(root.string());
        (void)cp::remove_tree(safe_helper_dir.string());
        fs::create_directories(root);
        (void)::chmod(root.c_str(), 0700);

        // Stage nexus-wall-exec inside a 0700 directory directly under sticky /tmp so PlatformWallEnforcer's
        // ancestor-permission check passes even when the build workspace sits under a 0775 parent directory.
        if (const char* w = std::getenv("NEXUS_WALL_EXEC"); w != nullptr && *w != '\0' && fs::is_regular_file(w)) {
            std::error_code ec;
            fs::create_directories(safe_helper_dir, ec);
            (void)::chmod(safe_helper_dir.c_str(), 0700);
            const fs::path dst = safe_helper_dir / "nexus-wall-exec";
            fs::copy_file(w, dst, fs::copy_options::overwrite_existing, ec);
            if (!ec) {
                (void)::chmod(dst.c_str(), 0755);
                cfg.wall_exec_bin = dst.string();
                (void)::setenv("NEXUS_WALL_EXEC", dst.c_str(), 1);
            }
        }

        const fs::path state = root / "state";
        fs::create_directories(state);
        (void)::chmod(state.c_str(), 0700);

        const fs::path conf = state / "nexus-config";
        write_file(conf / "accounts.json",
                   R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
                   R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
        write_file(conf / "ais.json",
                   R"({"version":2,"ais":[)"
                   R"({"name":"emma","accounts":["fixture"],"admin":false},)"
                   R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
        nexus::app::test::store_claude_fixture_tokens(conf);

        const fs::path fake_gh = root / "bin" / "gh";
        write_file(fake_gh,
                   "#!/bin/sh\n"
                   "set -eu\n"
                   "if [ ! -f \"$GH_CONFIG_DIR/hosts.yml\" ]; then\n"
                   "  echo \"missing hosts.yml in GH_CONFIG_DIR\" >&2\n"
                   "  exit 2\n"
                   "fi\n"
                   "printf '{\"ok\":true,\"gh_stand_in\":true,\"argc\":%d,\"args\":\"%s\"}\\n' \"$#\" \"$*\"\n",
                   0755);
        fake_wall.fake_gh_path = fake_gh.string();

        cfg.state_dir = state.string();
        cfg.repo_root = NEXUS_REPO_ROOT;
        cfg.driver_process_host_override = &host;
        cfg.seat_wall_builder_override = &fake_wall;
        cfg.async_jobs_manual_executor = false;
    }

    ~Rig() {
        (void)cp::remove_tree(root.string());
        (void)cp::remove_tree(safe_helper_dir.string());
    }

    void open_sessions_and_seed_vault(engine::UnifiedServerEngine& eng) {
        vault::PqIdentity server_id;
        CHECK(eng.vault().load_local_identity("server", server_id).ok());
        CHECK(eng.vault()
                  .accept_secret("server", "GH_TOKEN", vault::SecretBytes(std::string_view(kFakeGhToken)), server_id)
                  .ok());

        for (auto [ai, sid_ptr] :
             {std::pair<const char*, std::uint64_t*>{"emma", &emma_sid}, {"rowan", &rowan_sid}}) {
            for (const auto& tab : eng.bus().snapshot().sessions) {
                if (tab.ai_name == ai && *sid_ptr == 0) *sid_ptr = tab.id;
            }
            CHECK(*sid_ptr != 0);

            const fs::path account_home = root / "state" / "harness" / "claude" / ai;
            const fs::path project_dir = root / "state" / "work" / ai;
            fs::create_directories(account_home);
            fs::create_directories(project_dir);
            (void)::chmod(account_home.c_str(), 0700);
            (void)::chmod(project_dir.c_str(), 0700);

            // Dummy release asset inside the AI's project_dir for gh release upload / create.
            write_file(project_dir / "artifact.bin", "FAKE_RELEASE_ASSET_PAYLOAD_08B\n", 0600);

            drivers::SessionConfig scfg;
            scfg.session_id = std::to_string(*sid_ptr);
            scfg.ai_name = ai;
            scfg.harness = drivers::Harness::Claude;
            scfg.account = "fixture";
            scfg.binary = "/bin/sh";
            scfg.model = std::string("model-") + ai;
            scfg.account_home = account_home.string();
            scfg.project_dir = project_dir.string();
            scfg.include_project_tools = true;

            CHECK(eng.drivers().create_or_update_session(scfg).is_ok());
            const auto started = eng.drivers().start_driver(scfg.session_id);
            if (!started.is_ok()) {
                std::fprintf(stderr, "start_driver(%s) failed: %s\n", ai, started.message().c_str());
            }
            CHECK(started.is_ok());
        }
    }

    McpReply call_github(engine::UnifiedServerEngine& eng, std::uint64_t sid,
                         const std::vector<std::string>& gh_args) {
        broker::JsonValue arr = broker::JsonValue::make_array();
        for (const std::string& a : gh_args) arr.array_val.push_back(broker::JsonValue::make_string(a));
        broker::JsonValue arguments = broker::JsonValue::make_object();
        arguments.set("args", std::move(arr));

        const std::string req =
            "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(next_rpc_id++) +
            ",\"method\":\"tools/call\",\"params\":{\"name\":\"nexus_github\",\"arguments\":" +
            broker::dump_json(arguments) + "}}";

        std::optional<std::string> async_reply;
        const std::string sync_reply = eng.seat_endpoints()->send_virtual_request(
            std::to_string(sid), /*is_child=*/false, req, [&](std::string r) { async_reply = std::move(r); });

        if (!sync_reply.empty()) {
            return decode_mcp_reply(sync_reply);
        }
        const bool finished = pump_engine_until(eng, [&]() { return async_reply.has_value(); }, 10000);
        CHECK(finished);
        return decode_mcp_reply(async_reply.value_or(""));
    }
};

void print_case(const char* label, const char* seat, const std::string& expected_v1, const McpReply& got) {
    std::printf("\n=== %s (seat=%s, workspace_org=robotgamedevelopers) ===\n", label, seat);
    std::printf("  EXPECTED v1 (v1.0.80): %s\n", expected_v1.c_str());
    std::printf("  OBSERVED v2 (31fb976): isError=%s | text=%s\n",
                got.is_error ? "true" : "false", got.text.c_str());
    std::fflush(stdout);
}

}  // namespace

int main() {
    Rig rig;
    engine::UnifiedServerEngine eng(rig.cfg);
    CHECK(eng.open().ok());
    rig.open_sessions_and_seed_vault(eng);

    // Baseline controls: prove that allowed nexus_github calls for BOTH admin (`rowan`) and non-admin (`emma`)
    // traverse the real engine, seat MCP endpoint, vault GH_TOKEN secret file provisioning, WalledProcessRunner,
    // and local fake gh stand-in cleanly.
    for (auto [label, sid] : {std::pair<const char*, std::uint64_t>{"rowan (admin=true)", rig.rowan_sid},
                              {"emma (admin=false)", rig.emma_sid}}) {
        const McpReply ctrl = rig.call_github(eng, sid, {"pr", "view", "1", "--repo", "robotgamedevelopers/nexus"});
        print_case("Control (gh pr view)", label,
                   "isError=false | fake gh stand-in runs and returns {\"ok\":true,...}", ctrl);
        CHECK(ctrl.ok_parse);
        CHECK(!ctrl.is_error);
        CHECK(has(ctrl.text, "\"gh_stand_in\":true"));
        CHECK(!has(ctrl.raw, kFakeGhToken));
    }

    // Case 8B.1: GraphQL mutation resolveReviewThread as admin `rowan` in `robotgamedevelopers` org.
    // v1.0.80 (broker_tools.py:140-160, 214-224; server/github.star) allows resolveReviewThread regardless of workspace_org.
    {
        const McpReply r = rig.call_github(
            eng, rig.rowan_sid,
            {"api", "graphql", "-f",
             "query=mutation { resolveReviewThread(input:{threadId:\"PRRT_fake123\"}) { thread { isResolved } } }"});
        print_case("Case 8B.1 (gh api graphql mutation resolveReviewThread)", "rowan (admin=true)",
                   "isError=false | resolveReviewThread is in v1 GRAPHQL_MUTATIONS and allowed outside mas-bandwidth org",
                   r);
        CHECK(r.ok_parse && !r.is_error && has(r.text, "\"gh_stand_in\":true"));
    }

    // Case 8B.2a: Read-only GraphQL query field `closingIssuesReferences`.
    // v1.0.80 allows all read-only GraphQL query selection fields (only mutations are checked against GRAPHQL_MUTATIONS).
    {
        const McpReply r = rig.call_github(
            eng, rig.emma_sid,
            {"api", "graphql", "-f",
             "query=query { repository(owner:\"robotgamedevelopers\", name:\"nexus\") { pullRequest(number:1) { "
             "closingIssuesReferences(first:5) { nodes { number } } } } }"});
        print_case("Case 8B.2a (gh api graphql query field closingIssuesReferences)", "emma (admin=false)",
                   "isError=false | v1 allows read-only GraphQL query field closingIssuesReferences",
                   r);
        CHECK(r.ok_parse && !r.is_error && has(r.text, "\"gh_stand_in\":true"));
    }

    // Case 8B.2b: Read-only GraphQL query field `timelineItems`.
    {
        const McpReply r = rig.call_github(
            eng, rig.rowan_sid,
            {"api", "graphql", "-f",
             "query=query { repository(owner:\"robotgamedevelopers\", name:\"nexus\") { pullRequest(number:1) { "
             "timelineItems(first:5) { nodes { __typename } } } } }"});
        print_case("Case 8B.2b (gh api graphql query field timelineItems)", "rowan (admin=true)",
                   "isError=false | v1 allows read-only GraphQL query field timelineItems",
                   r);
        CHECK(r.ok_parse && !r.is_error && has(r.text, "\"gh_stand_in\":true"));
    }

    // Case 8B.3a: `gh release upload` with an asset file in project_dir.
    // v1.0.80 (broker_tools.py:57, 269-315, 467-468; server/github.star) copies artifact.bin out of project_dir and runs gh.
    {
        const McpReply r = rig.call_github(
            eng, rig.rowan_sid,
            {"release", "upload", "v0.0.1-fake", "artifact.bin", "--repo", "robotgamedevelopers/nexus"});
        print_case("Case 8B.3a (gh release upload with artifact.bin)", "rowan (admin=true)",
                   "isError=false | v1 stages artifact.bin from project_dir and runs gh release upload",
                   r);
        CHECK(r.ok_parse && !r.is_error && has(r.text, "\"gh_stand_in\":true"));
    }

    // Case 8B.3b: `gh release create` with an asset file in project_dir.
    {
        const McpReply r = rig.call_github(
            eng, rig.rowan_sid,
            {"release", "create", "v0.0.1-fake", "artifact.bin", "--repo", "robotgamedevelopers/nexus", "--notes", "fake"});
        print_case("Case 8B.3b (gh release create with artifact.bin)", "rowan (admin=true)",
                   "isError=false | v1 stages artifact.bin from project_dir and runs gh release create",
                   r);
        CHECK(r.ok_parse && !r.is_error && has(r.text, "\"gh_stand_in\":true"));
    }

    eng.close();

    std::printf("\nSummary: %d/%d checks passed (%d failed)\n", g_checks - g_failures, g_checks, g_failures);
    if (g_failures != 0) {
        return 1;
    }
    return 0;
}
