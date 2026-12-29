// Parity Item 07 live proof against UnifiedServerEngine + per-session seat endpoints + mock harness/process backends:
//   7A. nexus_bus_status (action "board post", attach) from a Claude session's actual spawned $TMPDIR
//       (<account_home>/tmp) and $CLAUDE_CODE_TMPDIR.
//   7B. nexus_ssh (action "copy_to" and "copy_from") using a Claude session's actual spawned $TMPDIR
//       (<account_home>/tmp) and $CLAUDE_CODE_TMPDIR.
//   7C. nexus_ssh (action "copy_from") into an existing directory ("existing_dir/" and "existing_dir") and into a
//       missing local parent directory ("missing_parent/out.txt") inside project_dir.
//
// Note: raw shared /tmp itself was not allowed in v1.0.80 either; every CHECK below asserts v1.0.80's behavior on the
// session's own $TMPDIR / $CLAUDE_CODE_TMPDIR and project_dir copy_from destinations.
// All names, addresses, keys and file contents are synthetic fixtures. No real network or external processes run.
#include "app/broker/json.h"
#include "app/drivers/wall_spec.h"
#include "app/engine/async_jobs.h"
#include "app/engine/engine.h"
#include "app/engine/seat_endpoints.h"
#include "app/engine/walled_runner.h"
#include "app/tests/claude_token_fixture.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace cp = nexus::core::platform;

namespace {

class TestClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return now; }
    std::uint64_t now = 1796000000000ULL;
};

void write_file(const fs::path& p, const std::string& text, unsigned mode = 0644) {
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    out.flush();
#if !defined(_WIN32)
    (void)::chmod(p.c_str(), static_cast<mode_t>(mode));
#else
    (void)mode;
#endif
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

class FakeRegistry final : public broker::ProcessRunner {
public:
    broker::CommandOutput run(const broker::CommandSpec& spec, int, std::string_view) override {
        broker::CommandOutput out;
        out.exit_code = 0;
        if (spec.program == "/usr/bin/ssh") {
            out.stdout_text = "ssh-ed25519\n";
        } else {
            out.stdout_text = R"({"items":[{"fields":{"name":"fakebench","address":"192.0.2.9","os":"linux"}}]})";
        }
        return out;
    }
};

class FakeSshBackend final : public engine::WalledProcessBackend {
public:
    int calls = 0;
    std::string last_staged_bytes;
    std::string remote_payload = "fetched-from-fakebench\n";

    cp::Status execute(const engine::WalledPreparedSpawn& prepared,
                       const std::vector<std::pair<std::string, nexus::app::vault::SecretBytes>>&,
                       std::uint64_t,
                       const std::atomic<bool>&,
                       const engine::WalledBackendCallbacks& cb,
                       engine::WalledBackendOutcome& out) override {
        ++calls;
        last_staged_bytes.clear();
        if (!prepared.scratch_dir.empty()) {
            std::error_code ec;
            for (const auto& entry : fs::directory_iterator(fs::path(prepared.scratch_dir) / "copy", ec)) {
                last_staged_bytes = read_file(entry.path());
            }
            if (!remote_payload.empty()) {
                std::ofstream(fs::path(prepared.scratch_dir) / "payload", std::ios::binary | std::ios::trunc)
                    << remote_payload;
            }
        }
        if (cb.on_spawned) cb.on_spawned();
        out.launched = true;
        out.exit_code = 0;
        return {};
    }
};

class FakeWall final : public engine::SeatWallBuilder {
public:
    cp::Status wrap_seat_argv(const engine::SeatWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                              std::vector<int>&) const override {
        return {};
    }
    cp::Status wrap_broker_argv(const engine::BrokerWallRequest&, std::vector<std::string>&, std::vector<std::string>&,
                                std::vector<int>&) const override {
        return {};
    }
};

struct ParsedReply {
    bool is_error = true;
    std::string text;
};

ParsedReply parse_mcp_reply(const std::string& raw) {
    ParsedReply out;
    broker::JsonValue doc;
    std::string why;
    if (!broker::parse_json(raw, doc, why)) {
        out.text = "unparseable JSON: " + raw;
        return out;
    }
    if (const broker::JsonValue* err = doc.find("error")) {
        std::string msg;
        err->get_string("message", msg);
        out.text = "JSON-RPC error: " + msg;
        return out;
    }
    const broker::JsonValue* res = doc.find("result");
    if (res == nullptr) {
        out.text = "missing result: " + raw;
        return out;
    }
    bool err_flag = false;
    (void)res->get_bool("isError", err_flag);
    out.is_error = err_flag;
    const broker::JsonValue* content = res->find("content");
    if (content != nullptr && content->is_array() && !content->array_val.empty()) {
        (void)content->array_val[0].get_string("text", out.text);
    }
    return out;
}

std::string make_call_json(int id, const std::string& tool, const broker::JsonValue& args) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) +
           ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool +
           "\",\"arguments\":" + broker::dump_json(args) + "}}";
}

ParsedReply call_seat_tool(engine::UnifiedServerEngine& eng,
                           std::uint64_t session_id,
                           int req_id,
                           const std::string& tool,
                           const broker::JsonValue& args) {
    std::string async_reply;
    const std::string immediate = eng.seat_endpoints()->send_virtual_request(
        std::to_string(session_id),
        /*is_child=*/false,
        make_call_json(req_id, tool, args),
        [&async_reply](std::string r) { async_reply = std::move(r); });
    if (!immediate.empty()) return parse_mcp_reply(immediate);
    int guard = 0;
    while (async_reply.empty() && guard++ < 32) {
        const bool ran = eng.async_jobs().run_next_manual_work();
        const std::size_t drained = eng.drain_async_completions();
        if (!ran && drained == 0) break;
    }
    return parse_mcp_reply(async_reply);
}

void make_private_dirs(const fs::path& leaf, const fs::path& stop_at) {
    std::error_code ec;
    fs::create_directories(leaf, ec);
#if !defined(_WIN32)
    for (fs::path cur = leaf; !cur.empty(); cur = cur.parent_path()) {
        (void)::chmod(cur.c_str(), 0700);
        if (cur == stop_at) break;
    }
#else
    (void)stop_at;
#endif
}

void run_item07_proof() {
#if !defined(_WIN32)
    const auto pid = cp::current_process_id();
    const fs::path base = fs::absolute("item07_" + std::to_string(pid));
    const fs::path wall_dir = fs::path("/tmp") / ("nx-item07-wall-" + std::to_string(pid));
    struct Cleanup {
        fs::path dir;
        fs::path wall_dir;
        fs::path claude_short_tmp;
        ~Cleanup() {
            if (!claude_short_tmp.empty()) (void)cp::remove_tree(claude_short_tmp.string());
            (void)cp::remove_tree(wall_dir.string());
            (void)cp::remove_tree(dir.string());
        }
    } cleanup{base, wall_dir, {}};
    (void)cp::remove_tree(wall_dir.string());
    make_private_dirs(wall_dir, wall_dir);
    write_file(wall_dir / "nexus-wall-exec", "#!/bin/sh\nexit 0\n", 0700);

    (void)cp::remove_tree(base.string());
    const fs::path state = base / "state";
    make_private_dirs(state, base);

    const fs::path nova_bin = base / "nova_bin";
    make_private_dirs(nova_bin, base);
    write_file(nova_bin / "nova-config", "#!/bin/sh\nexit 0\n", 0700);

    const fs::path conf = state / "nexus-config";
    make_private_dirs(conf, base);
    write_file(conf / "accounts.json",
               R"({"version":3,"owner":"pat","workspace_org":"example-org",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})",
               0600);
    write_file(conf / "ais.json",
               R"({"version":2,"ais":[{"name":"emma","accounts":["fixture"],"admin":false},)"
               R"({"name":"rowan","accounts":["fixture"],"admin":true}]})",
               0600);
    write_file(conf / "nova-registry.json", R"({"dsn":"postgres://reader@db.fixture.test/fleet"})", 0600);
    nexus::app::test::store_claude_fixture_tokens(conf);

    const fs::path ssh_home = base / "ssh_home";
    make_private_dirs(ssh_home / ".ssh" / "nexus-ai-login", base);
    write_file(ssh_home / ".ssh" / "nexus-ai-login" / "emma-pq", "fixture-login-key-of-emma\n", 0600);
    write_file(ssh_home / ".ssh" / "nova-fleet.known_hosts", "fakebench ssh-ed25519 AAAAfixture\n", 0600);

    TestClock clock;
    drivers::MockProcessHost proc_host;
    const auto registry = std::make_shared<FakeRegistry>();
    const auto ssh_backend = std::make_shared<FakeSshBackend>();
    const FakeWall wall;

    engine::EngineConfig cfg;
    cfg.state_dir = state.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.nova_bin_dir = nova_bin.string();
    cfg.wall_exec_bin = (wall_dir / "nexus-wall-exec").string();
    cfg.ssh_home_override = ssh_home.string();
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &proc_host;
    cfg.async_jobs_manual_executor = true;
    cfg.fleet_registry_runner_override = registry;
    cfg.walled_process_backend_override = ssh_backend;
    cfg.seat_wall_builder_override = &wall;

    engine::UnifiedServerEngine eng(cfg);
    const cp::Status opened = eng.open();
    if (!opened.ok()) std::fprintf(stderr, "engine.open failed: %s\n", opened.what.c_str());
    CHECK_OK(opened);
    if (!opened.ok()) return;

    std::uint64_t emma_sid = 0;
    for (const auto& tab : eng.bus().snapshot().sessions) {
        if (tab.ai_name == "emma" && emma_sid == 0) emma_sid = tab.id;
    }
    CHECK(emma_sid != 0);

    const fs::path emma_acct_home = state / "harness" / "claude" / "emma";
    const fs::path emma_work = base / "work" / "emma";
    // Match engine_tools_test.cpp setup: create account_home & project_dir (0700) before starting the walled Claude driver.
    make_private_dirs(emma_acct_home, base);
    make_private_dirs(emma_work, base);

    drivers::SessionConfig s;
    s.session_id = std::to_string(emma_sid);
    s.ai_name = "emma";
    s.harness = drivers::Harness::Claude;
    s.account = "fixture";
    s.binary = "/bin/sh";
    s.model = "model-of-emma";
    s.account_home = emma_acct_home.string();
    s.project_dir = emma_work.string();
    s.include_project_tools = true;
    CHECK(eng.drivers().create_or_update_session(s).is_ok());
    const auto started = eng.drivers().start_driver(s.session_id);
    if (!started.is_ok()) {
        std::fprintf(stderr, "emma start_driver failed: %s\n", started.message().c_str());
    }
    CHECK(started.is_ok());
    if (!started.is_ok() || proc_host.spawned_specs().empty()) {
        eng.close();
        return;
    }

    // Read the actual TMPDIR and CLAUDE_CODE_TMPDIR handed to emma's spawned Claude driver by UnifiedServerEngine.
    const auto& spawned_env = proc_host.spawned_specs().front().env;
    const std::string session_tmpdir = spawned_env.count("TMPDIR") ? spawned_env.at("TMPDIR") : "";
    const std::string session_claude_tmpdir =
        spawned_env.count("CLAUDE_CODE_TMPDIR") ? spawned_env.at("CLAUDE_CODE_TMPDIR") : "";
    if (!session_claude_tmpdir.empty()) cleanup.claude_short_tmp = session_claude_tmpdir;

    std::printf("[SPAWNED ENV] Claude session $TMPDIR             = %s\n", session_tmpdir.c_str());
    std::printf("[SPAWNED ENV] Claude session $CLAUDE_CODE_TMPDIR = %s\n", session_claude_tmpdir.c_str());
    std::printf("[BROKER CFG]  broker resolve_ai_temp_dir(emma)   = %s\n", (state / "tmp" / "emma").string().c_str());
    CHECK(session_tmpdir == (emma_acct_home / "tmp").string());
    CHECK(!session_claude_tmpdir.empty());

    make_private_dirs(session_tmpdir, base);
    fs::create_directories(session_claude_tmpdir);
    const fs::path tmpdir_draft = fs::path(session_tmpdir) / "draft.txt";
    const fs::path claude_tmp_draft = fs::path(session_claude_tmpdir) / "claude_draft.txt";
    write_file(tmpdir_draft, "draft-in-session-tmpdir\n", 0600);
    write_file(claude_tmp_draft, "draft-in-claude-code-tmpdir\n", 0600);
    write_file(emma_work / "work_ok.txt", "work-dir-control\n", 0644);
    fs::create_directories(emma_work / "existing_dir");

    int req_id = 1;

    // Baseline positive controls (confirming emma's seat endpoint + fakebench SSH + board post work cleanly for flat work_dir files).
    {
        broker::JsonValue bargs = broker::JsonValue::make_object();
        bargs.set("action", broker::JsonValue::make_string("board post"));
        bargs.set("text", broker::JsonValue::make_string("control"));
        broker::JsonValue att = broker::JsonValue::make_array();
        att.array_val.push_back(broker::JsonValue::make_string((emma_work / "work_ok.txt").string()));
        bargs.set("attach", std::move(att));
        const ParsedReply ctrl_board = call_seat_tool(eng, emma_sid, req_id++, "nexus_bus_status", bargs);
        std::printf("[CONTROL board post work_dir] isError=%d text=\"%s\"\n",
                    ctrl_board.is_error ? 1 : 0, ctrl_board.text.c_str());
        CHECK(!ctrl_board.is_error && has(ctrl_board.text, "Posted nb-") && has(ctrl_board.text, "with 1 file(s)"));

        broker::JsonValue sargs = broker::JsonValue::make_object();
        sargs.set("action", broker::JsonValue::make_string("copy_to"));
        sargs.set("host", broker::JsonValue::make_string("fakebench"));
        sargs.set("path", broker::JsonValue::make_string("work_ok.txt"));
        sargs.set("remote", broker::JsonValue::make_string("/tmp/work_ok.txt"));
        const int before = ssh_backend->calls;
        const ParsedReply ctrl_ssh = call_seat_tool(eng, emma_sid, req_id++, "nexus_ssh", sargs);
        std::printf("[CONTROL ssh copy_to work_dir] isError=%d scp_ran=%d text=\"%s\"\n",
                    ctrl_ssh.is_error ? 1 : 0, ssh_backend->calls - before, ctrl_ssh.text.c_str());
        CHECK(!ctrl_ssh.is_error && ssh_backend->calls == before + 1 && ssh_backend->last_staged_bytes == "work-dir-control\n");

        broker::JsonValue fargs = broker::JsonValue::make_object();
        fargs.set("action", broker::JsonValue::make_string("copy_from"));
        fargs.set("host", broker::JsonValue::make_string("fakebench"));
        fargs.set("remote", broker::JsonValue::make_string("/tmp/draft.txt"));
        fargs.set("path", broker::JsonValue::make_string("flat_control.txt"));
        const ParsedReply ctrl_from = call_seat_tool(eng, emma_sid, req_id++, "nexus_ssh", fargs);
        std::printf("[CONTROL ssh copy_from flat] isError=%d landed=%d text=\"%s\"\n",
                    ctrl_from.is_error ? 1 : 0, fs::is_regular_file(emma_work / "flat_control.txt") ? 1 : 0,
                    ctrl_from.text.c_str());
        CHECK(!ctrl_from.is_error && read_file(emma_work / "flat_control.txt") == "fetched-from-fakebench\n");
    }

    // =========================================================================
    // CASE 7A: nexus_bus_status board post attach from session $TMPDIR and $CLAUDE_CODE_TMPDIR
    // =========================================================================
    {
        // 7A-1: Claude session attaching from its spawned $TMPDIR (<account_home>/tmp/draft.txt)
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("board post"));
        args.set("text", broker::JsonValue::make_string("draft"));
        broker::JsonValue att = broker::JsonValue::make_array();
        att.array_val.push_back(broker::JsonValue::make_string(tmpdir_draft.string()));
        args.set("attach", std::move(att));

        const ParsedReply r = call_seat_tool(eng, emma_sid, req_id++, "nexus_bus_status", args);
        std::printf("\n=== CASE 7A-1: board post attach from session $TMPDIR (<account_home>/tmp/draft.txt) ===\n");
        std::printf("EXPECTED v1: isError=0 text=\"Posted nb-... on the shared board, with 1 file(s).\"\n");
        std::printf("OBSERVED v2: isError=%d text=\"%s\"\n", r.is_error ? 1 : 0, r.text.c_str());
        std::fflush(stdout);
        CHECK(!r.is_error && has(r.text, "Posted nb-") && has(r.text, "with 1 file(s)"));
    }
    {
        // 7A-2: Claude session attaching from its spawned $CLAUDE_CODE_TMPDIR
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("board post"));
        args.set("text", broker::JsonValue::make_string("draft"));
        broker::JsonValue att = broker::JsonValue::make_array();
        att.array_val.push_back(broker::JsonValue::make_string(claude_tmp_draft.string()));
        args.set("attach", std::move(att));

        const ParsedReply r = call_seat_tool(eng, emma_sid, req_id++, "nexus_bus_status", args);
        std::printf("\n=== CASE 7A-2: board post attach from session $CLAUDE_CODE_TMPDIR ===\n");
        std::printf("EXPECTED v1: isError=0 text=\"Posted nb-... on the shared board, with 1 file(s).\"\n");
        std::printf("OBSERVED v2: isError=%d text=\"%s\"\n", r.is_error ? 1 : 0, r.text.c_str());
        std::fflush(stdout);
        CHECK(!r.is_error && has(r.text, "Posted nb-") && has(r.text, "with 1 file(s)"));
    }

    // =========================================================================
    // CASE 7B: nexus_ssh copy_to / copy_from using session $TMPDIR and $CLAUDE_CODE_TMPDIR
    // =========================================================================
    {
        // 7B-1: nexus_ssh copy_to from session $TMPDIR (<account_home>/tmp/draft.txt)
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("copy_to"));
        args.set("host", broker::JsonValue::make_string("fakebench"));
        args.set("path", broker::JsonValue::make_string(tmpdir_draft.string()));
        args.set("remote", broker::JsonValue::make_string("/tmp/draft.txt"));

        const int before = ssh_backend->calls;
        const ParsedReply r = call_seat_tool(eng, emma_sid, req_id++, "nexus_ssh", args);
        std::printf("\n=== CASE 7B-1: nexus_ssh copy_to from session $TMPDIR (<account_home>/tmp/draft.txt) ===\n");
        std::printf("EXPECTED v1: isError=0 scp_ran=1 (accepted via brokerTmps / broker_tools.places)\n");
        std::printf("OBSERVED v2: isError=%d scp_ran=%d text=\"%s\"\n",
                    r.is_error ? 1 : 0, ssh_backend->calls - before, r.text.c_str());
        std::fflush(stdout);
        CHECK(!r.is_error && ssh_backend->calls == before + 1);
    }
    {
        // 7B-2: nexus_ssh copy_to from session $CLAUDE_CODE_TMPDIR
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("copy_to"));
        args.set("host", broker::JsonValue::make_string("fakebench"));
        args.set("path", broker::JsonValue::make_string(claude_tmp_draft.string()));
        args.set("remote", broker::JsonValue::make_string("/tmp/claude_draft.txt"));

        const int before = ssh_backend->calls;
        const ParsedReply r = call_seat_tool(eng, emma_sid, req_id++, "nexus_ssh", args);
        std::printf("\n=== CASE 7B-2: nexus_ssh copy_to from session $CLAUDE_CODE_TMPDIR ===\n");
        std::printf("EXPECTED v1: isError=0 scp_ran=1 (claudeTmpOf included in brokerTmps)\n");
        std::printf("OBSERVED v2: isError=%d scp_ran=%d text=\"%s\"\n",
                    r.is_error ? 1 : 0, ssh_backend->calls - before, r.text.c_str());
        std::fflush(stdout);
        CHECK(!r.is_error && ssh_backend->calls == before + 1);
    }
    {
        // 7B-3: nexus_ssh copy_from into session $TMPDIR (<account_home>/tmp/fetched.txt)
        const fs::path tmpdir_dest = fs::path(session_tmpdir) / "fetched.txt";
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("copy_from"));
        args.set("host", broker::JsonValue::make_string("fakebench"));
        args.set("remote", broker::JsonValue::make_string("/tmp/draft.txt"));
        args.set("path", broker::JsonValue::make_string(tmpdir_dest.string()));

        const int before = ssh_backend->calls;
        const ParsedReply r = call_seat_tool(eng, emma_sid, req_id++, "nexus_ssh", args);
        const bool landed = fs::is_regular_file(tmpdir_dest);
        std::printf("\n=== CASE 7B-3: nexus_ssh copy_from into session $TMPDIR (<account_home>/tmp/fetched.txt) ===\n");
        std::printf("EXPECTED v1: isError=0 landed=1 at <account_home>/tmp/fetched.txt (in_places allows session tmp)\n");
        std::printf("OBSERVED v2: isError=%d scp_ran=%d landed=%d text=\"%s\"\n",
                    r.is_error ? 1 : 0, ssh_backend->calls - before, landed ? 1 : 0, r.text.c_str());
        std::fflush(stdout);
        CHECK(!r.is_error && landed);
    }

    // =========================================================================
    // CASE 7C: nexus_ssh copy_from into "existing_dir/", "existing_dir", and "missing_parent/out.txt"
    // =========================================================================
    {
        // 7C-1: copy_from with trailing-slash directory destination "existing_dir/"
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("copy_from"));
        args.set("host", broker::JsonValue::make_string("fakebench"));
        args.set("remote", broker::JsonValue::make_string("/tmp/draft.txt"));
        args.set("path", broker::JsonValue::make_string("existing_dir/"));

        const int before = ssh_backend->calls;
        const ParsedReply r = call_seat_tool(eng, emma_sid, req_id++, "nexus_ssh", args);
        const bool landed = fs::is_regular_file(emma_work / "existing_dir" / "draft.txt");
        std::printf("\n=== CASE 7C-1: nexus_ssh copy_from to existing directory \"existing_dir/\" ===\n");
        std::printf("EXPECTED v1: isError=0 landed=1 at <project_dir>/existing_dir/draft.txt (path.endswith('/'))\n");
        std::printf("OBSERVED v2: isError=%d scp_ran=%d landed=%d text=\"%s\"\n",
                    r.is_error ? 1 : 0, ssh_backend->calls - before, landed ? 1 : 0, r.text.c_str());
        std::fflush(stdout);
        CHECK(!r.is_error && landed);
    }
    {
        // 7C-2: copy_from with bare existing directory destination "existing_dir" (no trailing slash)
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("copy_from"));
        args.set("host", broker::JsonValue::make_string("fakebench"));
        args.set("remote", broker::JsonValue::make_string("/tmp/draft.txt"));
        args.set("path", broker::JsonValue::make_string("existing_dir"));

        const int before = ssh_backend->calls;
        const ParsedReply r = call_seat_tool(eng, emma_sid, req_id++, "nexus_ssh", args);
        const bool landed = fs::is_regular_file(emma_work / "existing_dir" / "draft.txt");
        std::printf("\n=== CASE 7C-2: nexus_ssh copy_from to bare existing directory \"existing_dir\" ===\n");
        std::printf("EXPECTED v1: isError=0 landed=1 at <project_dir>/existing_dir/draft.txt (os.path.isdir(whole))\n");
        std::printf("OBSERVED v2: isError=%d scp_ran=%d landed=%d text=\"%s\"\n",
                    r.is_error ? 1 : 0, ssh_backend->calls - before, landed ? 1 : 0, r.text.c_str());
        std::fflush(stdout);
        CHECK(!r.is_error && landed);
    }
    {
        // 7C-3: copy_from with missing parent directory "missing_parent/out.txt"
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("copy_from"));
        args.set("host", broker::JsonValue::make_string("fakebench"));
        args.set("remote", broker::JsonValue::make_string("/tmp/draft.txt"));
        args.set("path", broker::JsonValue::make_string("missing_parent/out.txt"));

        const int before = ssh_backend->calls;
        const ParsedReply r = call_seat_tool(eng, emma_sid, req_id++, "nexus_ssh", args);
        const bool landed = fs::is_regular_file(emma_work / "missing_parent" / "out.txt");
        std::printf("\n=== CASE 7C-3: nexus_ssh copy_from to \"missing_parent/out.txt\" ===\n");
        std::printf("EXPECTED v1: isError=0 landed=1 at <project_dir>/missing_parent/out.txt (auto-creates missing parent dirs)\n");
        std::printf("OBSERVED v2: isError=%d scp_ran=%d landed=%d text=\"%s\"\n",
                    r.is_error ? 1 : 0, ssh_backend->calls - before, landed ? 1 : 0, r.text.c_str());
        std::fflush(stdout);
        CHECK(!r.is_error && landed);
    }

    eng.close();
#endif
}

}  // namespace

int main() {
    run_item07_proof();
    return check::finish("app_parity_item07_tmpdir_copy_test");
}
