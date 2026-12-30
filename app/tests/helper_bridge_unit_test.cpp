// Deterministic zero-time, zero-process, zero-socket unit tests for the helper bridge:
//   1. v1.0.80 MCP schemas and typed fields across all 9 helper tools (cairn, roadmap,
//      reserve, sandbox, sprint, fleet, config, registry, go-cache-clean) + nexus_tools.
//   2. Word-by-word caller-identity flag refusal (`--as`, `-as`, `---as=x`, `-actor=y`, etc.)
//      across every string/array/map field, plus per-tool unknown-key refusal.
//   3. `--as` omitted on cairn, roadmap, reserve, sandbox, fleet, config, registry, and
//      go-cache-clean; placed after args on nova-sprint (omitted on help/version).
//   4. 10800 s default timeout with no upper cap (0 unbounded), v1 grants (`admin` or `fleet.run` / `reserve.set`).
//   5. Server-derived `pinned_helper_net_tcp` ports & post-plan `vault::SecretBytes`
//      (`NOVA_PG_DSN`, `NOVA_PG_PASSWORD`, `NOVA_BUS_PASSWORD`), refused on `SeatWorkspace`.
#include "app/tests/v1_tool_fields.h"
#include "app/broker/mcp_server.h"
#include "app/broker/ssh_github.h"
#include "app/engine/walled_runner.h"

#if defined(NEXUS_HAS_UNIFIED_ENGINE)
#include "app/engine/engine.h"
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace broker = nexus::app::broker;
namespace engine = nexus::app::engine;
namespace cp = nexus::core::platform;
namespace vault = nexus::app::vault;

namespace {

#define HB_CHECK(cond, msg)                                                                   \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::fprintf(stderr, "helper_bridge_unit_test FAIL (%s:%d): %s\n",                \
                         __FILE__, __LINE__, (msg));                                          \
            std::exit(1);                                                                     \
        }                                                                                     \
    } while (false)

#if !defined(_WIN32)
class FakeSeatWallBuilder final : public engine::SeatWallBuilder {
public:
    mutable int wrap_calls = 0;
    mutable engine::SeatWallRequest last_req;

    cp::Status wrap_seat_argv(const engine::SeatWallRequest& req,
                              std::vector<std::string>& argv,
                              std::vector<std::string>& environment,
                              std::vector<int>&) const override {
        ++wrap_calls;
        last_req = req;
        std::vector<std::string> wrapped = {"/usr/bin/fake-wall", "--seat", req.seat_name, "--"};
        for (const std::string& a : argv) wrapped.push_back(a);
        argv = std::move(wrapped);
        environment.push_back("TMPDIR=/fake/tmp/" + req.seat_name);
        return cp::Status{};
    }
};

class FakeHelperBackend final : public engine::WalledProcessBackend {
public:
    int calls = 0;
    engine::WalledPreparedSpawn last_prepared;
    std::vector<std::pair<std::string, std::string>> last_secrets;
    std::uint64_t last_deadline_ms = 0;
    bool next_timed_out = false;
    int next_exit_code = 0;
    std::string next_stdout = "helper-ok\n";
    std::string next_stderr;

    cp::Status execute(const engine::WalledPreparedSpawn& prepared,
                       const std::vector<std::pair<std::string, vault::SecretBytes>>& secrets,
                       std::uint64_t deadline_ms,
                       const std::atomic<bool>&,
                       const engine::WalledBackendCallbacks& callbacks,
                       engine::WalledBackendOutcome& out) override {
        ++calls;
        last_prepared = prepared;
        last_secrets.clear();
        for (const auto& [k, v] : secrets) {
            last_secrets.emplace_back(k, std::string(v.view_utf8()));
        }
        last_deadline_ms = deadline_ms;
        if (callbacks.on_spawned) callbacks.on_spawned();
        (void)callbacks.register_live_cancel([]() {});
        if (!next_stdout.empty()) {
            callbacks.on_raw_chunk(engine::WalledStreamKind::Stdout, next_stdout);
        }
        if (!next_stderr.empty()) {
            callbacks.on_raw_chunk(engine::WalledStreamKind::Stderr, next_stderr);
        }
        if (callbacks.clear_live_cancel) callbacks.clear_live_cancel();
        out.launched = true;
        out.timed_out = next_timed_out;
        out.exit_code = next_timed_out ? -1 : next_exit_code;
        return cp::Status{};
    }
};

void write_executable_stub(const fs::path& p) {
    std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
    ofs << "#!/bin/sh\nexit 0\n";
    ofs.close();
    (void)::chmod(p.c_str(), 0755);
}
#endif

broker::JsonValue parse_obj(std::string_view j) {
    broker::JsonValue v;
    std::string err;
    HB_CHECK(broker::parse_json(j, v, err), err.c_str());
    return v;
}

bool vec_has(const std::vector<std::string>& v, std::string_view item) {
    return std::find(v.begin(), v.end(), item) != v.end();
}

void test_spoof_flag_word_by_word() {
    HB_CHECK(broker::is_spoof_cli_flag("--as"), "--as");
    HB_CHECK(broker::is_spoof_cli_flag("-as"), "-as");
    HB_CHECK(broker::is_spoof_cli_flag("---as"), "---as");
    HB_CHECK(broker::is_spoof_cli_flag("--as=stella"), "--as=stella");
    HB_CHECK(broker::is_spoof_cli_flag("-as=stella"), "-as=stella");
    HB_CHECK(broker::is_spoof_cli_flag("--AS=STELLA"), "--AS=STELLA");
    HB_CHECK(broker::is_spoof_cli_flag("--actor"), "--actor");
    HB_CHECK(broker::is_spoof_cli_flag("-actor=rowan"), "-actor=rowan");
    HB_CHECK(broker::is_spoof_cli_flag("--ai=rowan"), "--ai=rowan");
    HB_CHECK(broker::is_spoof_cli_flag("--from=rowan"), "--from=rowan");
    HB_CHECK(broker::is_spoof_cli_flag("--caller=rowan"), "--caller=rowan");

    HB_CHECK(!broker::is_spoof_cli_flag("as"), "bare word 'as' is not a flag");
    HB_CHECK(!broker::is_spoof_cli_flag("take"), "bare verb");
    HB_CHECK(!broker::is_spoof_cli_flag("--assert"), "--assert must not false-positive");
    HB_CHECK(!broker::is_spoof_cli_flag("--ascii"), "--ascii must not false-positive");
    HB_CHECK(!broker::is_spoof_cli_flag("-a"), "-a must not false-positive");
    HB_CHECK(!broker::is_spoof_cli_flag("--"), "bare '--' delimiter is not a spoof flag");
}

void test_v1_schemas_typed_fields_grants_and_ports(const fs::path& base) {
    const fs::path server_dir = base / "server";
    const fs::path work_base = server_dir / "work";
    const fs::path work_emma = work_base / "emma";
    const fs::path bin_dir = base / "bin";
    const fs::path gocache = base / "go-build";
    fs::create_directories(work_emma);
    fs::create_directories(bin_dir);
    fs::create_directories(gocache);
    {
        std::ofstream readme(gocache / "README", std::ios::binary | std::ios::trunc);
        readme << "This directory holds cached build artifacts from the Go build system.\n";
    }
#if !defined(_WIN32)
    (void)::chmod(server_dir.c_str(), 0700);
    (void)::chmod(bin_dir.c_str(), 0755);
#endif

    broker::BrokerDirectory dir;
    dir.owner = "glenn";
    dir.server_dir = server_dir.generic_string();
    dir.ai_work_root_base = work_base.generic_string();
    dir.nova_bin_dir = bin_dir.generic_string();
    dir.enable_host_nova_bridge = true;

    // 0. Verify McpServer tools/list advertises v1.0.80 typed fields (not generic {action,args})!
    {
        broker::BrokerConfig scfg;
        scfg.directory = dir;
        broker::McpServer srv(std::move(scfg));
        auto find_tool = [&](std::string_view name) -> const broker::ToolSpec* {
            for (const auto& t : srv.tools()) if (t.name == name) return &t;
            return nullptr;
        };
        const auto* t_cairn = find_tool("nexus_cairn");
        const auto* t_rm = find_tool("nexus_roadmap");
        const auto* t_res = find_tool("nexus_reserve");
        const auto* t_sb = find_tool("nexus_sandbox");
        const auto* t_sp = find_tool("nexus_sprint");
        const auto* t_fl = find_tool("nexus_fleet");
        const auto* t_gc = find_tool("nexus_go_cache_clean");
        HB_CHECK(t_cairn && t_cairn->input_schema.find("properties")->find("entry") != nullptr &&
                     t_cairn->input_schema.find("properties")->find("query") != nullptr &&
                     t_cairn->input_schema.find("properties")->find("args") == nullptr,
                 "nexus_cairn schema has v1 typed fields without args");
        HB_CHECK(t_rm && t_rm->input_schema.find("properties")->find("dataPath") != nullptr &&
                     t_rm->input_schema.find("properties")->find("pagePath") != nullptr &&
                     t_rm->input_schema.find("properties")->find("evidence") != nullptr,
                 "nexus_roadmap schema has v1 typed fields");
        HB_CHECK(t_res && t_res->input_schema.find("properties")->find("slots") != nullptr &&
                     t_res->input_schema.find("properties")->find("lease") != nullptr &&
                     t_res->input_schema.find("properties")->find("argv") != nullptr,
                 "nexus_reserve schema has v1 typed fields");
        HB_CHECK(t_sb && t_sb->input_schema.find("properties")->find("netDeny") != nullptr &&
                     t_sb->input_schema.find("properties")->find("read") != nullptr &&
                     t_sb->input_schema.find("properties")->find("argv") != nullptr,
                 "nexus_sandbox schema has v1 typed fields");
        HB_CHECK(t_sp && t_sp->input_schema.find("properties")->find("stdin") != nullptr &&
                     t_sp->input_schema.find("properties")->find("full") != nullptr,
                 "nexus_sprint schema has stdin + full");
        HB_CHECK(t_fl && t_fl->input_schema.find("properties")->find("secrets") != nullptr,
                 "nexus_fleet schema has secrets");
        HB_CHECK(t_gc && t_gc->input_schema.find("properties")->find("cache") != nullptr &&
                     t_gc->input_schema.find("properties")->find("ageMinutes") != nullptr,
                 "nexus_go_cache_clean schema has cache + ageMinutes");
    }

    broker::DefaultPolicyEvaluator policy(dir);
    auto make_caller = [](const char* ai, const char* sess, bool adm, bool child) {
        broker::CallerContext c;
        c.ai_name = ai;
        c.owner = "glenn";
        c.workspace_org = "mas-bandwidth";
        c.session_id = sess;
        c.is_admin = adm;
        c.is_child = child;
        return c;
    };
    const broker::CallerContext non_admin = make_caller("emma", "sess-1", false, false);
    const broker::CallerContext admin_seat = make_caller("rowan", "sess-2", true, false);
    const broker::CallerContext admin_child = make_caller("rowan", "sess-3", true, true);
    const std::vector<std::string> env = {
        "PATH=/usr/bin:/bin",
        "NOVA_SPRINT_ADDR=127.0.0.1:15431",
        "NOVA_PG_DSN=postgres://cfg:supersecretpgdsn@127.0.0.1:15432/nova",
        "NOVA_PG_PASSWORD=supersecretpgpassword123456",
        "NOVA_SPRINT_PG_PASSWORD=supersecretsprintpw123456",
        "NOVA_BUS_REDIS=127.0.0.1:16379",
        "NOVA_BUS_PASSWORD=supersecretbuspassword654321",
    };

    // 1. Word-by-word spoof inside action, args, typed fields (query, argv, read, lease, cache)
    {
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_sprint", parse_obj(R"({"action":"take card-1 --as stella"})"), policy, dir, env)
                     .immediate.refused,
                 "multi-word action --as refused");
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_sprint", parse_obj(R"({"action":"take","args":["card-1","---as=stella"]})"), policy, dir, env)
                     .immediate.refused,
                 "args ---as=stella refused");
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_cairn", parse_obj(R"({"action":"search","query":"notes -actor=rowan"})"), policy, dir, env)
                     .immediate.refused,
                 "cairn query -actor=rowan refused");
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_sandbox", parse_obj(R"({"action":"run","argv":["/bin/echo","--as=stella"]})"), policy, dir, env)
                     .helper_name == "nova-sandbox",
                 "a sandbox runs the AI's own command: --as is an argument like any other, as in v1");
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_sprint", parse_obj(R"({"action":"take","args":["--reason","drop the --as flag"]})"), policy, dir, env)
                     .helper_name == "nova-sprint",
                 "a word inside an argument is no flag");
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_reserve", parse_obj(R"({"action":"release","lease":"--as=stella"})"), policy, dir, env)
                     .immediate.refused,
                 "reserve lease --as=stella refused");
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_sprint", parse_obj(R"({"action":"take","as":"stella"})"), policy, dir, env)
                     .immediate.refused,
                 "JSON spoof key 'as' refused");
    }

    // 2. per-tool unknown/unused keys refused
    {
        auto u1 = broker::prepare_nova_bridge_call(
            non_admin, "nexus_cairn", parse_obj(R"({"action":"index","args":["foo"]})"), policy, dir, env);
        HB_CHECK(u1.has_immediate && u1.immediate.refused &&
                     u1.immediate.text.find("unknown argument key 'args'") != std::string::npos,
                 "nexus_cairn must reject legacy 'args'");

        auto u2 = broker::prepare_nova_bridge_call(
            non_admin, "nexus_roadmap", parse_obj(R"({"action":"check","args":["--strict"]})"), policy, dir, env);
        HB_CHECK(u2.has_immediate && u2.immediate.refused &&
                     u2.immediate.text.find("unknown argument key 'args'") != std::string::npos,
                 "nexus_roadmap must reject legacy 'args'");
    }

#if !defined(_WIN32)
    // 2a. The notes nexus kept for a session: named to the helper and granted to its run where they are, not named where
    //     there are none, and named without a grant where they could not be looked at, so that the helper can say so.
    if (::geteuid() != 0) {
        const fs::path kept_base = base / "kept-notes";
        const fs::path all = kept_base / "server" / "cairn";
        fs::create_directories(kept_base / "bin");
        fs::create_directories(all / "7");
        write_executable_stub(kept_base / "bin" / "nexus-cairn");
        broker::BrokerDirectory here = dir;
        here.nova_bin_dir = (kept_base / "bin").string();
        here.nova_program_dir = nullptr;
        here.server_dir = (kept_base / "server").string();
        const auto index_of = [&](const char* session) {
            broker::CallerContext who = non_admin;
            who.session_id = session;
            return broker::prepare_nova_bridge_call(who, "nexus_cairn", parse_obj(R"({"action":"index"})"), policy, here, env);
        };
        const std::string seven = (all / "7").string();
        const auto there = index_of("7");
        HB_CHECK(there.argv_after_bin.size() == 4u && there.argv_after_bin.back() == seven && there.session_notes_dir == seven,
                 "kept notes are named and granted");
        const auto none = index_of("8");
        HB_CHECK(none.argv_after_bin.size() == 3u && none.session_notes_dir.empty(), "a session with none is given none");
        (void)::chmod(all.c_str(), 0000);
        const auto unseen = index_of("7");
        (void)::chmod(all.c_str(), 0700);
        HB_CHECK(unseen.argv_after_bin.size() == 4u && unseen.argv_after_bin.back() == seven && unseen.session_notes_dir.empty(),
                 "kept notes that could not be looked at are not taken for none");
    }
#endif

    // 2b. The app's own helper is looked for by its name, as nova-* is: one that only the login's directory has is used, not
    //     passed over for nova-* because the program's own directory, which is named first, has none.
    {
        const fs::path login_bin = base / "login-bin";
        fs::create_directories(login_bin);
        broker::BrokerDirectory two = dir;
        two.nova_program_dir = [&](const std::string& program) {
            return fs::exists(login_bin / program) ? login_bin.generic_string() : std::string();
        };
        const std::pair<const char*, const char*> own[] = {
            {"nexus_cairn", R"({"action":"index"})"},
            {"nexus_roadmap", R"({"action":"example"})"},
            {"nexus_sandbox", R"({"action":"check"})"},
        };
        for (const auto& [tool, call] : own) {
            const std::string helper = "nexus-" + std::string(tool).substr(6);
            HB_CHECK(broker::prepare_nova_bridge_call(non_admin, tool, parse_obj(call), policy, two, env).helper_name != helper,
                     "with the app's own helper nowhere, it is not named");
            const fs::path file = login_bin / helper;
            { std::ofstream(file, std::ios::binary) << "#!/bin/sh\nexit 0\n"; }
            fs::permissions(file, fs::perms::owner_all, fs::perm_options::replace);
            const auto got = broker::prepare_nova_bridge_call(non_admin, tool, parse_obj(call), policy, two, env);
            HB_CHECK(!got.has_immediate && got.helper_name == helper && got.explicit_program_path == file.generic_string(),
                     "the app's own helper in the login's directory is the one that runs");
        }
    }

    // 3. Typed field translations, --as rules, 10800 s uncapped timeout, and zero-network local tools
    {
        auto rm = broker::prepare_nova_bridge_call(
            non_admin, "nexus_roadmap", parse_obj(R"({"action":"check","dataPath":"docs/roadmap.sexp","pagePath":"ROADMAP.md"})"),
            policy, dir, env);
        HB_CHECK(!rm.has_immediate && rm.helper_name == "nova-roadmap", "nexus_roadmap prepared");
        HB_CHECK((rm.argv_after_bin == std::vector<std::string>{"check", "--file", "docs/roadmap.sexp", "--out", "ROADMAP.md"}),
                 "nova-roadmap translates dataPath/pagePath without --as");
        HB_CHECK(rm.timeout_seconds == 10800ULL && rm.net_tcp_ports.empty() && rm.secret_env.empty(),
                 "nova-roadmap has 10800 s timeout, 0 TCP ports, 0 secrets");

        auto cr_app = broker::prepare_nova_bridge_call(
            non_admin, "nexus_cairn",
            parse_obj(R"({"action":"append","entry":"e-1","text":"kept words","timeoutSeconds":21600})"),
            policy, dir, env);
        HB_CHECK(!cr_app.has_immediate && cr_app.helper_name == "nova-cairn", "nexus_cairn append prepared");
        HB_CHECK(!vec_has(cr_app.argv_after_bin, "--as") && cr_app.stdin_data == "kept words",
                 "nova-cairn omits --as and pipes note text via stdin_data");
        HB_CHECK(cr_app.first_argv.size() == 5u && cr_app.first_argv.front() == "open", "the store is opened before a note");
        HB_CHECK(cr_app.timeout_seconds == 21600ULL && cr_app.net_tcp_ports.empty(),
                 "nova-cairn uncapped timeout & 0 TCP ports");

        auto sb = broker::prepare_nova_bridge_call(
            non_admin, "nexus_sandbox",
            parse_obj(R"({"action":"run","netDeny":true,"argv":["/usr/bin/uname","-s"]})"),
            policy, dir, env);
        HB_CHECK(!sb.has_immediate && sb.helper_name == "nova-sandbox", "nexus_sandbox run prepared");
        HB_CHECK((sb.argv_after_bin ==
                  std::vector<std::string>{"--read", work_emma.generic_string(), "--net-deny", "--", "/usr/bin/uname", "-s"}),
                 "nexus_sandbox defaults read to caller workspace and omits --as");
        HB_CHECK(sb.net_tcp_ports.empty(), "nexus_sandbox gets 0 host TCP ports");

        const std::string gc_json =
            "{\"action\":\"dry-run\",\"cache\":\"" + gocache.generic_string() + "\",\"ageMinutes\":120,\"warnPercent\":85}";
        auto gc = broker::prepare_nova_bridge_call(
            non_admin, "nexus_go_cache_clean", parse_obj(gc_json), policy, dir, env);
        HB_CHECK(!gc.has_immediate && gc.helper_name == "nova-go-cache-clean" && gc.argv_after_bin.empty(),
                 "nova-go-cache-clean takes 0 CLI args and omits --as");
        HB_CHECK(vec_has(gc.clean_env, "DISK_CLEAN_DRY=1") &&
                     vec_has(gc.clean_env, "DISK_CLEAN_AGE_MIN=120") &&
                     vec_has(gc.clean_env, "DISK_WARN_PCT=85") &&
                     gc.net_tcp_ports.empty(),
                 "nova-go-cache-clean sets DISK_CLEAN_* env and 0 TCP ports");

        // Non-cache directory without Go README is refused!
        const std::string bad_gc_json = "{\"action\":\"clean\",\"cache\":\"" + work_emma.generic_string() + "\"}";
        const auto not_go = broker::prepare_nova_bridge_call(
                     non_admin, "nexus_go_cache_clean", parse_obj(bad_gc_json), policy, dir, env);
        HB_CHECK(!not_go.has_immediate && not_go.check_before_start && !not_go.check_before_start().empty(),
                 "non-GOCACHE directory refused");
    }

    // 4. Networked helpers: nova-sprint (--as AFTER args + stdin on wake + 3 ports + 3 secrets),
    //    nexus-reserve (no port, no secret, set grant), nova-fleet (443 + PG port, no --as), nova-config (PG port)
    {
        auto sp = broker::prepare_nova_bridge_call(
            non_admin, "nexus_sprint", parse_obj(R"({"action":"stream status","args":["s-1"]})"), policy, dir, env);
        HB_CHECK(!sp.has_immediate && sp.helper_name == "nova-sprint", "nexus_sprint prepared");
        HB_CHECK((sp.argv_after_bin == std::vector<std::string>{"stream", "status", "s-1", "--as", "emma"}),
                 "nova-sprint places --as AFTER args");
        HB_CHECK(vec_has(sp.net_tcp_ports, "15431") &&
                     vec_has(sp.net_tcp_ports, "15432") &&
                     vec_has(sp.net_tcp_ports, "16379"),
                 "nova-sprint gets exact sprint + PG + Redis TCP ports");
        HB_CHECK(sp.secret_env.size() == 3, "nova-sprint gets NOVA_PG_DSN, NOVA_SPRINT_PG_PASSWORD, NOVA_BUS_PASSWORD");
        for (const std::string& kv : sp.clean_env) {
            HB_CHECK(kv.find("supersecret") == std::string::npos, "secrets never enter clean_env");
        }

        // stdin refused on non-wake sprint verb, accepted on wake
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_sprint", parse_obj(R"({"action":"take","args":["c1"],"stdin":"msg"})"), policy, dir, env)
                     .immediate.refused,
                 "nexus_sprint stdin refused when action != wake");
        auto sp_wake = broker::prepare_nova_bridge_call(
            non_admin, "nexus_sprint", parse_obj(R"({"action":"wake","stdin":"bus-payload"})"), policy, dir, env);
        HB_CHECK(!sp_wake.has_immediate && sp_wake.stdin_data == "bus-payload", "nexus_sprint wake pipes stdin");

        for (const char* cold : {"help", "version"}) {
            const auto q = broker::prepare_nova_bridge_call(
                non_admin, "nexus_sprint", parse_obj(std::string(R"({"action":")") + cold + "\"}"), policy, dir, env);
            HB_CHECK(!q.has_immediate && q.secret_env.empty(), "sprint help and version open nothing and hold nothing");
        }

        // The admin's relative files are its own directory's: nova-sprint does not run there.
        const auto sp_admin = broker::prepare_nova_bridge_call(
            admin_seat, "nexus_sprint",
            parse_obj(R"({"action":"work add","args":["--brief-file","a.md","b.md","--out=c.txt","--reason","d.md","--file","/e.md"]})"),
            policy, dir, env);
        HB_CHECK(!sp_admin.has_immediate && sp_admin.argv_after_bin.size() == 12u, "the admin's sprint is prepared");
        if (sp_admin.argv_after_bin.size() == 12u) {
            const std::string own = fs::path(sp_admin.working_directory).lexically_normal().generic_string();
            const auto& v = sp_admin.argv_after_bin;
            HB_CHECK(!own.empty() && v[3] == own + "/a.md" && v[4] == own + "/b.md" && v[5] == "--out=" + own + "/c.txt" &&
                         v[7] == "d.md" && v[9] == "/e.md",
                     "the admin's relative paths are its own directory's, and only paths change");
        }

        // Every field v1.0.80 gave a helper's tool changes what the helper is started with, or is refused by name.
        const std::vector<nexus::app::test::ToolField> rows = {
            {"nexus_cairn", "action", "{}", R"("stats")"},
            {"nexus_cairn", "entry", R"({"action":"receipt"})", R"("e1")"},
            {"nexus_cairn", "text", R"({"action":"append","entry":"e1"})", R"("hello")"},
            {"nexus_cairn", "query", R"({"action":"search"})", R"("hello")"},
            {"nexus_cairn", "limit", R"({"action":"index"})", "1"},
            {"nexus_cairn", "links", R"({"action":"verify"})", R"("info")"},
            {"nexus_cairn", "coverage", R"({"action":"verify"})", R"(["a"])"},
            {"nexus_cairn", "frontmatter", R"({"action":"verify"})", R"(["a"])"},
            {"nexus_cairn", "exclude", R"({"action":"stats"})", R"(["a"])"},
            {"nexus_cairn", "exempt", R"({"action":"verify"})", R"(["a"])"},
            {"nexus_cairn", "files", R"({"action":"verify"})", R"({"a.md":"text"})"},
            {"nexus_roadmap", "action", "{}", R"("version")"},
            {"nexus_roadmap", "topic", R"({"action":"help"})", R"("render")"},
            {"nexus_roadmap", "data", R"({"action":"check"})", R"("roadmap")"},
            {"nexus_roadmap", "page", R"({"action":"check"})", R"("page")"},
            {"nexus_roadmap", "dataPath", R"({"action":"check"})", R"("docs/roadmap.sexp")"},
            {"nexus_roadmap", "pagePath", R"({"action":"check"})", R"("ROADMAP.md")"},
            {"nexus_roadmap", "source", R"({"action":"check"})", R"("docs")"},
            {"nexus_roadmap", "evidence", R"({"action":"check"})", R"({"a":"b"})"},
            {"nexus_registry", "args", "{}", R"(["machine","list"])"},
            {"nexus_registry", "timeoutSeconds", R"({"args":["machine","list"]})", "7"},
            {"nexus_sprint", "action", "{}", R"("show")"},
            {"nexus_sprint", "args", R"({"action":"show"})", R"(["c1"])"},
            {"nexus_sprint", "stdin", R"({"action":"wake"})", R"("message")"},
            {"nexus_fleet", "action", "{}", R"("plays")"},
            {"nexus_fleet", "args", R"({"action":"show"})", R"(["health"])"},
            {"nexus_fleet", "secrets", R"({"action":"health"})", R"(["NOT_A_REAL_NAME"])"},
            {"nexus_fleet", "timeoutSeconds", R"({"action":"plays"})", "7"},
            {"nexus_sandbox", "action", "{}", R"("check")"},
            {"nexus_sandbox", "topic", R"({"action":"help"})", R"("run")"},
            {"nexus_sandbox", "argv", R"({"action":"run"})", R"(["uname"])"},
            {"nexus_sandbox", "read", R"({"action":"run","argv":["uname"]})", R"(["/usr"])"},
            {"nexus_sandbox", "write", R"({"action":"run","argv":["uname"]})", R"(["/usr"])"},
            {"nexus_sandbox", "netDeny", R"({"action":"run","argv":["uname"]})", "true"},
            {"nexus_sandbox", "netAllow", R"({"action":"run","argv":["uname"],"netDeny":true})", R"(["127.0.0.1:80"])"},
            {"nexus_sandbox", "gpu", R"({"action":"run","argv":["uname"]})", "true"},
            {"nexus_sandbox", "env", R"({"action":"run","argv":["uname"]})", R"(["LANG"])"},
            {"nexus_sandbox", "timeoutSeconds", R"({"action":"run","argv":["uname"]})", "7"},
            {"nexus_go_cache_clean", "action", R"({"cache":"/c"})", R"("dry-run")"},
            {"nexus_go_cache_clean", "cache", R"({"action":"clean"})", R"("/c")"},
            {"nexus_go_cache_clean", "ageMinutes", R"({"action":"clean","cache":"/c"})", "7"},
            {"nexus_go_cache_clean", "pressedMinutes", R"({"action":"clean","cache":"/c"})", "7"},
            {"nexus_go_cache_clean", "warnPercent", R"({"action":"clean","cache":"/c"})", "7"},
            {"nexus_go_cache_clean", "timeoutSeconds", R"({"action":"clean","cache":"/c"})", "7"},
        };
        const auto prepared = [&](const std::string& tool, const std::string& call) {
            const auto p = broker::prepare_nova_bridge_call(admin_seat, tool, parse_obj(call), policy, dir, env);
            std::string all = p.immediate.text + "|" + p.helper_name + "|" + p.stdin_data + "|" + std::to_string(p.timeout_seconds);
            for (const auto& a : p.argv_after_bin) all += "|" + a;
            for (const auto& e : p.clean_env) all += "|" + e;
            return all;
        };
        HB_CHECK(nexus::app::test::check_tool_fields(
                     std::string(NEXUS_REPO_ROOT) + "/tests/fixtures/v1-parity/tool-schemas/tools.json", rows,
                     {"nexus_cairn", "nexus_roadmap", "nexus_registry", "nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean"},
                     prepared) == 0,
                 "every field v1 gave a helper's tool is used");

        const std::string admin_dir = fs::path(sp_admin.working_directory).lexically_normal().generic_string();
        const auto prepared_argv = [&](const char* tool, const char* call) {
            return broker::prepare_nova_bridge_call(admin_seat, tool, parse_obj(call), policy, dir, env).argv_after_bin;
        };
        HB_CHECK(vec_has(prepared_argv("nexus_sprint", R"({"action":"policy check","args":["p.star"]})"), admin_dir + "/p.star") &&
                     vec_has(prepared_argv("nexus_sprint", R"({"action":"policy check","args":["12"]})"), "12"),
                 "policy check takes a file or a version");
        const auto play = prepared_argv(
            "nexus_fleet", R"({"action":"health","args":["--inventory","inv.ini","--","-l","web","-e","@vars.yml","-i","/i"]})");
        HB_CHECK(vec_has(play, admin_dir + "/inv.ini") && vec_has(play, "@" + admin_dir + "/vars.yml") && vec_has(play, "web") &&
                     vec_has(play, "/i"),
                 "a play's relative files are the admin's own directory's");

        // Non-admin --brief-file outside workspace refused!
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_sprint", parse_obj(std::string("{\"action\":\"work add\",\"args\":[\"--brief-file\",\"") + (base / "outside_secret.txt").generic_string() + "\"]}"),
                     policy, dir, env)
                     .immediate.refused,
                 "non-admin --brief-file outside workspace refused");

        // A file still to be written is the AI's own to name; a link to nowhere, another place, or a directory for --repo is not.
        {
            const auto sprint_call = [&](const std::string& words) {
                return broker::prepare_nova_bridge_call(
                    non_admin, "nexus_sprint", parse_obj("{\"action\":\"show\",\"args\":[" + words + "]}"), policy, dir, env);
            };
            const auto fresh = sprint_call(R"("--out","new.txt")");
            HB_CHECK(!fresh.has_immediate, "a new file in the AI's own directory");
            const fs::path own = fs::path(sprint_call(R"("c1")").working_directory);
            HB_CHECK(!fresh.has_immediate && fs::path(fresh.argv_after_bin[2]) == fs::canonical(own) / "new.txt", "by its whole path");
#if !defined(_WIN32)
            std::error_code link_ec;
            fs::create_symlink(base / "not_there_yet", own / "dangling", link_ec);
            HB_CHECK(!link_ec && sprint_call(R"("--out","dangling")").has_immediate, "a link to nowhere is refused");
#endif
            const auto one = sprint_call(R"("--brief-file=mine.md","card-1")");
            HB_CHECK(!one.has_immediate && vec_has(one.argv_after_bin, "card-1"), "the card after --brief-file=<file> is a card");
            const auto two = sprint_call(R"("--brief-file","a.md","b.md")");
            HB_CHECK(!two.has_immediate && vec_has(two.argv_after_bin, (fs::canonical(own) / "b.md").string()), "--brief-file a b names two files");
            HB_CHECK(sprint_call(R"("--brief-file=mine.md","../other/brief.md")").has_immediate &&
                         sprint_call(R"("--brief-file=mine.md","/etc/hosts")").has_immediate &&
                         sprint_call(R"("--brief-file=mine.md","x/../../other/brief.md")").has_immediate,
                     "a path after it is still a path");
            HB_CHECK(sprint_call(R"("--repo",".")").has_immediate && sprint_call(R"("--repo=/tmp/x")").has_immediate, "no directory for --repo");
            HB_CHECK(!sprint_call(R"("--repo","robotgamedevelopers/nexus")").has_immediate, "a repository by its name");
        }

        // Fleet grants & TCP ports
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_fleet", parse_obj(R"({"action":"up"})"), policy, dir, env)
                     .immediate.refused,
                 "non-admin fleet up refused without fleet.run");
#if !defined(_WIN32)  // the grants file is read on POSIX only
        // fleet.run runs a play with --check, --diff and host/tag selectors after --, NEVER up, commit-guard,
        // --inventory, -e, -i, -M, a file or a template.
        {
            const fs::path grants_file = server_dir / "tool-grants";
            std::string old_grants;
            {
                std::ifstream ifs(grants_file, std::ios::binary);
                old_grants.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
            }
            {
                std::ofstream ofs(grants_file, std::ios::binary | std::ios::trunc);
                ofs << old_grants << "\nemma fleet.run\n";
            }
            (void)::chmod(grants_file.c_str(), 0600);

            for (const char* allowed_call : {
                     R"({"action":"health","args":["--check","--diff","--","-l","hetzner2","-t","disk","--skip-tags=go","-vv"]})",
                     R"({"action":"health","args":["--","--limit=bench:&linux,!intel"]})",
                     R"({"action":"join","args":["--check"]})",
                     R"({"action":"plays"})",
                 }) {
                const auto ok_call = broker::prepare_nova_bridge_call(
                    non_admin, "nexus_fleet", parse_obj(allowed_call), policy, dir, env);
                HB_CHECK(!ok_call.has_immediate, allowed_call);
            }

            for (const char* blocked_call : {
                     R"({"action":"health","args":["--inventory","/work/emma/inv.sh"]})",
                     R"({"action":"health","args":["--inventory=/work/emma/inv.sh"]})",
                     R"({"action":"health","args":["--","-e","ansible_ssh_common_args='-o ProxyCommand=sh -c id'"]})",
                     R"({"action":"health","args":["--","--extra-vars","@/work/emma/vars.yml"]})",
                     R"({"action":"health","args":["--","-eansible_become_exe=/work/emma/x"]})",
                     R"({"action":"health","args":["--","-i","/work/emma/inv.sh"]})",
                     R"({"action":"health","args":["--","-M","/work/emma/modules"]})",
                     R"({"action":"health","args":["--","--ssh-common-args=-oProxyCommand=id"]})",
                     R"({"action":"health","args":["--","-u","root","--private-key","/work/emma/k"]})",
                     R"({"action":"health","args":["--","--vault-password-file","/work/emma/v.sh"]})",
                     R"({"action":"health","args":["--","-c","local"]})",
                     R"({"action":"health","args":["--","-l","@/work/emma/hosts"]})",
                     R"({"action":"health","args":["--","-l","{{lookup('pipe','id')}}"]})",
                     R"({"action":"health","args":["--","-l"]})",
                     R"({"action":"health","args":["newbox"]})",
                     R"({"action":"up","args":["--check","--tools","v1","box=10.0.0.1"]})",
                     R"({"action":"commit-guard","args":["--rules","/work/emma/r","HEAD"]})",
                     R"({"action":"commit-guard","args":["HEAD"]})",
                 }) {
                const auto bad = broker::prepare_nova_bridge_call(
                    non_admin, "nexus_fleet", parse_obj(blocked_call), policy, dir, env);
                HB_CHECK(bad.has_immediate && bad.immediate.refused &&
                             bad.immediate.text.find("admin mark") != std::string::npos,
                         blocked_call);
            }

            HB_CHECK(broker::prepare_nova_bridge_call(
                         non_admin, "nexus_fleet", parse_obj(R"({"action":"health","secrets":["ANSIBLE_SSH_COMMON_ARGS"]})"), policy, dir, env)
                         .immediate.refused, "no secret under a name the play's programs read");

            // The admin still runs every one of them without restriction.
            for (const char* admin_call : {
                     R"({"action":"health","args":["--check","--diff","--","-l","hetzner2","-e","name=value"]})",
                     R"({"action":"join","args":["newbox"]})",
                     R"({"action":"up","args":["--check","--tools","v1","box=10.0.0.1"]})",
                 }) {
                const auto adm = broker::prepare_nova_bridge_call(
                    admin_seat, "nexus_fleet", parse_obj(admin_call), policy, dir, env);
                HB_CHECK(!adm.has_immediate, admin_call);
            }

            {
                std::ofstream ofs(grants_file, std::ios::binary | std::ios::trunc);
                ofs << old_grants;
            }
            (void)::chmod(grants_file.c_str(), 0600);
        }
#endif
        // The admin's sub-agent asks as the admin; what it asks for holds a credential, which the engine starts for no
        // sub-agent (below, with nexus_sprint).
        const auto up_child = broker::prepare_nova_bridge_call(
            admin_child, "nexus_fleet", parse_obj(R"({"action":"up"})"), policy, dir, env);
        HB_CHECK(!up_child.has_immediate && !up_child.secret_env.empty(), "a sub-agent's fleet up carries the credential");
        auto fl_ro = broker::prepare_nova_bridge_call(
            non_admin, "nexus_fleet", parse_obj(R"({"action":"plays"})"), policy, dir, env);
        HB_CHECK(!fl_ro.has_immediate && (fl_ro.argv_after_bin == std::vector<std::string>{"plays"}) &&
                     fl_ro.net_tcp_ports == std::vector<std::string>{"443"} && fl_ro.secret_env.empty(),
                 "nova-fleet plays omits --as and gets no password: it reads no record");
        for (const char* reads : {"check", "show", "help"}) {
            const auto q = broker::prepare_nova_bridge_call(
                non_admin, "nexus_fleet", parse_obj(std::string(R"({"action":")") + reads + "\"}"), policy, dir, env);
            HB_CHECK(!q.has_immediate && q.secret_env.empty(), "a verb that reads no record gets no password");
        }
        HB_CHECK(broker::prepare_nova_bridge_call(admin_seat, "nexus_fleet", parse_obj(R"({"action":"rented"})"), policy, dir, env)
                         .secret_env.size() == 2u,
                 "rented reads the record");
        // friend watch streams for ever: refused, as v1's nexus_registry.
        HB_CHECK(broker::prepare_nova_bridge_call(non_admin, "nexus_config", parse_obj(R"({"action":"friend watch"})"), policy, dir, env)
                     .immediate.refused,
                 "friend watch is refused");

        // Reserve grants & Redis TCP port
        HB_CHECK(broker::prepare_nova_bridge_call(
                     non_admin, "nexus_reserve", parse_obj(R"({"action":"set","slots":8})"), policy, dir, env)
                     .immediate.refused,
                 "non-admin reserve set refused without reserve.set");
        // No packaged nexus-reserve: refused, never nova-reserve (it would hold the bus password beside the AI's argv).
        write_executable_stub(bin_dir / "nova-reserve");
        const std::string acquire = R"({"action":"acquire","slots":2,"minutes":15,"exclusive":true})";
        const auto rv_none =
            broker::prepare_nova_bridge_call(non_admin, "nexus_reserve", parse_obj(acquire), policy, dir, env);
        HB_CHECK(rv_none.has_immediate && rv_none.immediate.refused, "nexus_reserve never falls back to nova-reserve");

        // The bus is nexus's own: no nova-bus child for either tool.
        for (const char* t : {"nexus_bus_send", "nexus_bus_status"}) {
            const auto b = broker::prepare_nova_bridge_call(
                non_admin, t, parse_obj(R"({"to":"rowan","subject":"s","body":"--to stella"})"), policy, dir, env);
            HB_CHECK(b.has_immediate && b.immediate.refused && b.secret_env.empty(), "no nova-bus child");
        }

        // The AI's own command in a sandbox sees no NOVA_* setting (v1's sandboxEnv).
        const auto sb = broker::prepare_nova_bridge_call(
            non_admin, "nexus_sandbox", parse_obj(R"({"action":"run","argv":["/usr/bin/env"]})"), policy, dir, env);
        HB_CHECK(!sb.has_immediate && sb.secret_env.empty(), "sandbox run prepared without secrets");
        for (const std::string& kv : sb.clean_env) HB_CHECK(kv.rfind("NOVA_", 0) != 0, "sandbox run gets no NOVA_*");

        // A search word is never one of nova-cairn's own flags.
        HB_CHECK(broker::prepare_nova_bridge_call(non_admin, "nexus_cairn",
                                                  parse_obj(R"({"action":"search","query":"notes --root /etc"})"),
                                                  policy, dir, env)
                     .immediate.refused,
                 "cairn search refuses a flag among its words");

        // A play named secrets it would not be handed does not run without them.
        HB_CHECK(broker::prepare_nova_bridge_call(admin_seat, "nexus_fleet",
                                                  parse_obj(R"({"action":"health","secrets":["DEMO_KEY"]})"), policy, dir,
                                                  env)
                     .immediate.refused,
                 "fleet secrets are refused while they are not handed over");

        auto reg = broker::prepare_nova_bridge_call(
            non_admin, "nexus_registry", parse_obj(R"({"args":["machine","list","--json"]})"), policy, dir, env);
        HB_CHECK(!reg.has_immediate && (reg.net_tcp_ports == std::vector<std::string>{"15432"}) &&
                     reg.secret_env.size() == 2,
                 "nexus_registry gets PG port + PG secrets");
    }
}

#if !defined(_WIN32)
void test_off_loop_mcp_and_walled_runner(const fs::path& base) {
    const fs::path state_dir = base / "state";
    const fs::path work_emma = state_dir / "work" / "emma";
    const fs::path bin_dir = base / "pinned_bin";
    fs::create_directories(work_emma);
    fs::create_directories(bin_dir);
    (void)::chmod(state_dir.c_str(), 0700);
    (void)::chmod(bin_dir.c_str(), 0755);

    for (const char* h : {"nova-cairn", "nova-roadmap", "nova-sprint", "nova-config", "nova-reserve", "nova-go-cache-clean"}) {
        write_executable_stub(bin_dir / h);
    }

    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    FakeSeatWallBuilder wall_builder;
    auto backend = std::make_shared<FakeHelperBackend>();
    std::uint64_t now_ms = 50000;

    engine::WalledRunnerConfig wcfg;
    wcfg.state_dir = state_dir.string();
    wcfg.pinned_helper_dir = bin_dir.string();
    wcfg.wall_builder = &wall_builder;
    wcfg.backend = backend;
    wcfg.clock_ms = [&]() { return now_ms; };
    wcfg.seat_lookup = [&](std::string_view caller, engine::AsyncConnectionTag tag)
        -> std::optional<engine::WalledSeatConfig> {
        engine::WalledSeatConfig sc;
        sc.seat_name = std::string(caller);
        sc.session_id = "sess-" + std::to_string(tag.connection_id);
        sc.is_admin = false;
        sc.rw_roots = {work_emma.string()};
        return sc;
    };
    engine::WalledProcessRunner runner(coord, wcfg);
    const auto conn = coord.open_connection(7);

    // Verify SeatWorkspace REFUSES pinned_helper_net_tcp!
    {
        engine::WalledRunRequest bad_net;
        bad_net.caller_ai = "emma";
        bad_net.conn = conn;
        bad_net.mode = engine::WalledRunMode::SeatWorkspace;
        bad_net.argv = {"/bin/echo", "nope"};
        bad_net.pinned_helper_net_tcp = {"5432"};
        HB_CHECK(!runner.submit(std::move(bad_net), [](engine::WalledRunResult) {}).ok(),
                 "pinned_helper_net_tcp must be refused on SeatWorkspace");
    }

#if defined(NEXUS_HAS_UNIFIED_ENGINE)
    // Full UnifiedServerEngine::handle_rpc_async -> McpServer -> WalledProcessRunner integration
    {
        const fs::path eng_state = base / "eng_state";
        const fs::path cfg_dir = eng_state / "nexus-config";
        fs::create_directories(cfg_dir);
        (void)::chmod(eng_state.c_str(), 0700);
        {
            std::ofstream a1(cfg_dir / "accounts.json", std::ios::binary | std::ios::trunc);
            a1 << R"({"version":3,"owner":"glenn","workspace_org":"mas-bandwidth","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})";
            std::ofstream a2(cfg_dir / "ais.json", std::ios::binary | std::ios::trunc);
            a2 << R"({"version":2,"ais":[{"name":"emma","accounts":["fixture"],"admin":false},{"name":"rowan","accounts":["fixture"],"admin":true}]})";
        }

        auto eng_backend = std::make_shared<FakeHelperBackend>();
        eng_backend->next_stdout = "cairn-saved\n";
        FakeSeatWallBuilder eng_wall;

        engine::EngineConfig ecfg;
        ecfg.state_dir = eng_state.string();
        ecfg.nova_bin_dir = bin_dir.string();
        ecfg.async_jobs_manual_executor = true;
        ecfg.walled_process_backend_override = eng_backend;
        ecfg.seat_wall_builder_override = &eng_wall;

        engine::UnifiedServerEngine eng(ecfg);
        HB_CHECK(eng.open().ok(), "UnifiedServerEngine::open");

        // Synchronous handle_rpc refuses helper spawn immediately without blocking loop
        const std::string sync_rpc = eng.handle_rpc(
            "emma",
            R"({"jsonrpc":"2.0","id":10,"method":"tools/call","params":{"name":"nexus_cairn","arguments":{"action":"index"}}})");
        HB_CHECK(sync_rpc.find("REFUSED: helper bridge requires async transport") != std::string::npos,
                 "UnifiedServerEngine::handle_rpc refuses sync helper bridge");

        // Async non-admin nexus_cairn append: pipes stdin_data, 0 TCP ports, inside seat wall!
        const auto econn = eng.open_async_connection(42);
        std::optional<std::string> late_cairn;
        const std::string imm_cairn = eng.handle_rpc_async(
            "emma",
            R"({"jsonrpc":"2.0","id":11,"method":"tools/call","params":{"name":"nexus_cairn","arguments":{"action":"append","entry":"n-1","text":"hello-stdin-note"}}})",
            econn,
            [&](std::string r) { late_cairn = std::move(r); });
        HB_CHECK(imm_cairn.empty() && !late_cairn.has_value(), "handle_rpc_async defers cairn off-loop");
        // v1 opened the store before it kept a note; an AI's first one has none yet.
        HB_CHECK(eng.shared_async_jobs()->run_next_manual_work(), "the store is opened first");
        HB_CHECK(vec_has(eng_backend->last_prepared.argv, "open") && !vec_has(eng_backend->last_prepared.argv, "append"),
                 "the first run is nova-cairn open");
        (void)eng.drain_async_completions();
        HB_CHECK(!late_cairn.has_value(), "opening it is no answer");
        HB_CHECK(eng.shared_async_jobs()->run_next_manual_work(), "engine manual worker runs cairn");
        HB_CHECK(vec_has(eng_backend->last_prepared.argv, "append"), "the second run keeps the note");
        HB_CHECK(eng.drain_async_completions() == 1 && late_cairn.has_value(), "engine drains cairn reply");
        HB_CHECK(late_cairn->find("cairn-saved") != std::string::npos, "cairn output delivered");
        HB_CHECK(eng_backend->last_prepared.stdin_data == "hello-stdin-note" &&
                     eng_backend->last_prepared.net_tcp.empty() &&
                     eng_wall.last_req.net_tcp.empty(),
                 "non-admin cairn received stdin_data and 0 TCP ports in seat wall");

        // A helper replaced after the server started is not run; put back as it was, it is.
        const auto cairn_index = [&](int rid) {
            std::optional<std::string> late;
            const std::string imm = eng.handle_rpc_async(
                "emma",
                R"({"jsonrpc":"2.0","id":)" + std::to_string(rid) +
                    R"(,"method":"tools/call","params":{"name":"nexus_cairn","arguments":{"action":"index"}}})",
                econn, [&](std::string r) { late = std::move(r); });
            HB_CHECK(imm.empty(), "cairn index deferred");
            HB_CHECK(eng.shared_async_jobs()->run_next_manual_work(), "worker runs cairn index");
            HB_CHECK(eng.drain_async_completions() == 1 && late.has_value(), "cairn index answered");
            return *late;
        };
        const int before = eng_backend->calls;
        {
            std::ofstream ofs(bin_dir / "nova-cairn", std::ios::binary | std::ios::trunc);
            ofs << "#!/bin/sh\necho planted\n";
        }
        HB_CHECK(cairn_index(13).find("has changed since nexus started") != std::string::npos, "changed helper refused");
        HB_CHECK(eng_backend->calls == before, "the changed helper was never started");
        write_executable_stub(bin_dir / "nova-cairn");
        HB_CHECK(cairn_index(14).find("cairn-saved") != std::string::npos, "the pinned helper runs again");

        // The native bus answers with the bridge on; the roster is nexus's own.
        const std::string who = eng.handle_rpc(
            "emma",
            R"({"jsonrpc":"2.0","id":15,"method":"tools/call","params":{"name":"nexus_bus_status","arguments":{"action":"who"}}})");
        HB_CHECK(who.find("rowan") != std::string::npos && who.find("\"isError\":true") == std::string::npos,
                 "nexus_bus_status who is answered by nexus's own bus");

        // The admin's sub-agent is walled as any other AI's: only the seat itself has none.
        const auto child_conn = eng.open_async_connection(43, /*child=*/true);
        const int wraps = eng_wall.wrap_calls;
        std::optional<std::string> late_child;
        const std::string imm_child = eng.handle_rpc_async(
            "rowan",
            R"({"jsonrpc":"2.0","id":16,"method":"tools/call","params":{"name":"nexus_cairn","arguments":{"action":"index"}}})",
            child_conn, [&](std::string r) { late_child = std::move(r); });
        HB_CHECK(imm_child.empty() && eng_wall.wrap_calls == wraps + 1, "an admin's child runs inside the seat wall");
        HB_CHECK(eng.shared_async_jobs()->run_next_manual_work(), "worker runs the child's helper");
        HB_CHECK(eng.drain_async_completions() == 1 && late_child.has_value(), "the child's helper answered");

        // nexus_sprint needs the server's credentials: never inside a seat's wall, so it is the server's own run, for every AI
        // and its sub-agents as in v1, in a directory none of them writes.
        eng_backend->next_stdout = "sprint-taken\n";
        const char* const sprint =
            R"({"jsonrpc":"2.0","id":17,"method":"tools/call","params":{"name":"nexus_sprint","arguments":{"action":"take","args":["card-42"]}}})";
        const int walls_before = eng_wall.wrap_calls;
        const auto emmas_child = eng.open_async_connection(45, /*child=*/true);
        for (const auto& [who_calls, tag] : {std::pair{"emma", econn}, std::pair{"emma", emmas_child}, std::pair{"rowan", child_conn}}) {
            std::optional<std::string> late;
            const std::string imm = eng.handle_rpc_async(who_calls, sprint, tag, [&](std::string r) { late = std::move(r); });
            HB_CHECK(imm.empty() && eng.shared_async_jobs()->run_next_manual_work(), "sprint runs for every AI");
            HB_CHECK(eng.drain_async_completions() == 1 && late.has_value() && late->find("sprint-taken") != std::string::npos,
                     "sprint answered");
            HB_CHECK(eng_backend->last_prepared.unwalled && eng_backend->last_prepared.argv.back() == who_calls,
                     "outside the seat's wall, as the AI that asked");
            HB_CHECK(fs::path(eng_backend->last_prepared.working_directory).filename() == "helper-run", "where no seat writes");
        }
        HB_CHECK(eng_wall.wrap_calls == walls_before, "no seat's wall was built for it");
        // The registry: reading for all, writing by v1's grant. A play is not a sub-agent's.
        const auto asks = [&](const char* ai, engine::AsyncConnectionTag tag, const std::string& tool, const std::string& arguments) {
            std::optional<std::string> late;
            const std::string imm = eng.handle_rpc_async(
                ai, R"({"jsonrpc":"2.0","id":)" + std::to_string(1700 + eng_backend->calls * 10 + static_cast<int>(arguments.size())) +
                        R"(,"method":"tools/call","params":{"name":")" + tool + R"(","arguments":)" + arguments + "}}",
                tag, [&](std::string r) { late = std::move(r); });
            if (!imm.empty()) return imm;
            if (!late) {
                (void)eng.shared_async_jobs()->run_next_manual_work();
                (void)eng.drain_async_completions();
            }
            return late.value_or("no answer");
        };
        eng_backend->next_stdout = "[]\n";
        int calls = eng_backend->calls;
        HB_CHECK(asks("emma", econn, "nexus_registry", R"({"args":["machine","list"]})").find("\"isError\":true") == std::string::npos &&
                     eng_backend->calls == calls + 1, "every AI reads the registry");
        calls = eng_backend->calls;
        HB_CHECK(asks("emma", econn, "nexus_registry", R"({"args":["machine","remove","x1"]})").find("registry.machine.remove") != std::string::npos &&
                     eng_backend->calls == calls, "a write needs v1's grant, named");
        HB_CHECK(asks("rowan", child_conn, "nexus_fleet", R"({"action":"up"})").find("not a sub-agent's") != std::string::npos &&
                     eng_backend->calls == calls, "a sub-agent starts no play");
        eng_backend->next_stdout = "sprint-taken\n";
        const auto admin_conn = eng.open_async_connection(44);
        std::optional<std::string> late_sprint;
        const std::string imm_sprint =
            eng.handle_rpc_async("rowan", sprint, admin_conn, [&](std::string r) { late_sprint = std::move(r); });
        HB_CHECK(imm_sprint.empty() && eng.shared_async_jobs()->run_next_manual_work(), "the admin's sprint runs");
        HB_CHECK(eng.drain_async_completions() == 1 && late_sprint.has_value() &&
                     late_sprint->find("sprint-taken") != std::string::npos,
                 "the admin's sprint answered");
        const auto& sargv = eng_backend->last_prepared.argv;
        HB_CHECK(sargv.size() >= 3 && sargv[sargv.size() - 3] == "card-42" && sargv[sargv.size() - 2] == "--as" &&
                     sargv[sargv.size() - 1] == "rowan",
                 "nova-sprint placed --as rowan after card-42");
        const std::string ran_in = eng_backend->last_prepared.working_directory;
        HB_CHECK(fs::path(ran_in).filename() == "helper-run" && fs::is_directory(ran_in) && fs::is_empty(ran_in),
                 "a helper with a credential runs in the server's empty directory, never in a project a sub-agent writes");
        for (const std::string& kv : eng_backend->last_prepared.base_environment) {
            HB_CHECK(kv != "HOME=/nonexistent", "the admin's helper has the login's HOME");
        }

        // A README that is a FIFO: looked at by the worker, never waited for.
        const fs::path fifo_cache = base / "fifo-cache";
        fs::create_directories(fifo_cache);
        HB_CHECK(::mkfifo((fifo_cache / "README").c_str(), 0600) == 0, "mkfifo");
        std::optional<std::string> late_gc;
        const std::string imm_gc = eng.handle_rpc_async(
            "emma",
            R"({"jsonrpc":"2.0","id":18,"method":"tools/call","params":{"name":"nexus_go_cache_clean","arguments":{"action":"dry-run","cache":")" +
                fifo_cache.generic_string() + R"("}}})",
            econn, [&](std::string r) { late_gc = std::move(r); });
        HB_CHECK(imm_gc.empty(), "the cache is not looked at on the loop");
        HB_CHECK(eng.shared_async_jobs()->run_next_manual_work(), "the worker looks at it");
        HB_CHECK(eng.drain_async_completions() == 1 && late_gc.has_value() &&
                     late_gc->find("is not a Go build cache") != std::string::npos &&
                     late_gc->find("\"Exit 2") != std::string::npos,
                 "a README that is no file is refused");

        eng.close();
    }
#endif
}
#endif

}  // namespace

int main() {
    test_spoof_flag_word_by_word();

    const fs::path base = fs::current_path() /
                          ("nx_helper_bridge_ut_" + std::to_string(cp::current_process_id()));
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);
    struct Cleanup {
        fs::path p;
        ~Cleanup() {
            std::error_code e;
            fs::remove_all(p, e);
        }
    } cleanup{base};

    test_v1_schemas_typed_fields_grants_and_ports(base);
#if !defined(_WIN32)
    test_off_loop_mcp_and_walled_runner(base);
#endif
    std::printf("helper_bridge_unit_test: ALL PASSED\n");
    return 0;
}
