// Item 12 parity test (v1.0.80 vs v2):
// Installed app bundle helper discovery (`Nexus.app/Contents/Resources/bin/{nexus-cairn,nexus-roadmap}`)
// through a real `UnifiedServerEngine` + `MockProcessHost` + session seat MCP endpoint.
//
// In an installed `Nexus.app`, `Contents/Resources/bin` holds packaged `nexus-*` helpers (`nexus-cairn`,
// `nexus-roadmap`, `nexus-config`, `nexus-sandbox`, `nexus-tools`) and zero `nova-*` binaries, while the
// user's `~/.local/bin` may hold raw CLI `nova-cairn` and `nova-roadmap`. Calling `nexus_cairn` (`files`
// inspection and `index`) and `nexus_roadmap` (`example`, inline `render` with `data` and no `pagePath`,
// and `version`) from a session must discover and invoke the packaged `nexus-cairn` and `nexus-roadmap`
// MCP helpers (matching v1.0.80), never skip `Contents/Resources/bin` or degrade to the raw `nova-*` CLIs.
#include "app/broker/json.h"
#include "app/engine/engine.h"
#include "app/engine/walled_runner.h"
#include "app/tests/claude_token_fixture.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <csignal>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace cp = nexus::core::platform;
namespace fs = std::filesystem;

namespace {

#if !defined(_WIN32)

class TestClock final : public bus::Clock {
public:
    std::uint64_t now_ms() const override { return now; }
    std::uint64_t now = 1796000000000ULL;
};

struct ScopedEnv {
    std::string key;
    bool had_prev = false;
    std::string prev;

    ScopedEnv(const char* name, const char* value) : key(name) {
        if (const char* old = std::getenv(name); old != nullptr) {
            had_prev = true;
            prev = old;
        }
        if (value != nullptr) {
            (void)::setenv(key.c_str(), value, 1);
        } else {
            (void)::unsetenv(key.c_str());
        }
    }
    ~ScopedEnv() {
        if (had_prev) {
            (void)::setenv(key.c_str(), prev.c_str(), 1);
        } else {
            (void)::unsetenv(key.c_str());
        }
    }
};

void write_file(const fs::path& p, const std::string& text, ::mode_t mode = 0600) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out << text;
    out.flush();
    out.close();
    (void)::chmod(p.c_str(), mode);
}

bool has(const std::string& text, const std::string& needle) {
    return text.find(needle) != std::string::npos;
}

std::string one_line(std::string s) {
    for (char& ch : s) {
        if (ch == '\n' || ch == '\r') ch = ' ';
    }
    while (!s.empty() && s.back() == ' ') s.pop_back();
    return s;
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
    if (const broker::JsonValue* res = doc.find("result"); res != nullptr && res->is_object()) {
        out.valid_rpc = true;
        out.is_error = false;
        (void)res->get_bool("isError", out.is_error);
        if (const broker::JsonValue* content = res->find("content");
            content != nullptr && content->is_array() && !content->array_val.empty()) {
            (void)content->array_val[0].get_string("text", out.text);
        }
        return out;
    }
    if (const broker::JsonValue* err = doc.find("error"); err != nullptr && err->is_object()) {
        out.valid_rpc = true;
        out.is_error = true;
        (void)err->get_string("message", out.text);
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
        eng.wait_for_async_wakeup(15);
    }
    (void)eng.check_async_deadlines();
    (void)eng.drain_async_completions();
    return pred();
}

McpToolAnswer call_seat_tool(engine::UnifiedServerEngine& eng,
                             std::uint64_t session_id,
                             int rpc_id,
                             const std::string& tool_name,
                             const broker::JsonValue& arguments) {
    broker::JsonValue req = broker::JsonValue::make_object();
    req.set("jsonrpc", broker::JsonValue::make_string("2.0"));
    req.set("id", broker::JsonValue::make_int(rpc_id));
    req.set("method", broker::JsonValue::make_string("tools/call"));
    broker::JsonValue params = broker::JsonValue::make_object();
    params.set("name", broker::JsonValue::make_string(tool_name));
    params.set("arguments", arguments);
    req.set("params", std::move(params));

    std::optional<std::string> async_reply;
    const std::string immediate = eng.seat_endpoints()->send_virtual_request(
        std::to_string(session_id),
        /*is_child=*/false,
        broker::dump_json(req),
        [&async_reply](std::string r) { async_reply = std::move(r); });
    if (!immediate.empty()) {
        return parse_answer(immediate);
    }
    const bool done = pump_engine_until(eng, [&async_reply]() { return async_reply.has_value(); }, 15000);
    if (!done || !async_reply.has_value()) {
        McpToolAnswer timed_out;
        timed_out.text = "timed out waiting for async seat MCP reply";
        return timed_out;
    }
    return parse_answer(*async_reply);
}

int run_inside_app_bundle(const fs::path& root) {
    (void)::signal(SIGPIPE, SIG_IGN);

    std::string self;
    CHECK_OK(cp::self_path(self));
    const fs::path expected_bundle_bin = root / "Nexus.app" / "Contents" / "Resources" / "bin";
    std::printf("Bundle self_path: %s\n", self.c_str());
    std::fflush(stdout);

    // 1. Direct helper_dir_beside check on the running app bundle executable.
    {
        std::string discovered;
        const cp::Status st = engine::helper_dir_beside(self, discovered);
        std::printf("OBSERVED v2 [helper_dir_beside]: status=%s dir=%s\n",
                    cp::code_name(st.code), discovered.c_str());
        std::printf("EXPECTED v1 [helper_dir_beside]: status=ok dir=%s\n",
                    expected_bundle_bin.string().c_str());
        std::fflush(stdout);
        CHECK(st.ok() && fs::path(discovered) == expected_bundle_bin);
    }

    // 2. Real UnifiedServerEngine + MockProcessHost + session seat MCP endpoint.
    const fs::path fake_home = root / "home";
    const fs::path login_bin = fake_home / ".local" / "bin";
    const fs::path state_dir = fake_home / ".nexus" / "server";     // where the wall denies all it is not told of
    const fs::path conf_dir = state_dir / "nexus-config";
    std::error_code ec;
    fs::create_directories(login_bin, ec);
    fs::create_directories(conf_dir, ec);
    (void)::chmod(fake_home.c_str(), 0700);
    (void)::chmod((fake_home / ".local").c_str(), 0755);
    (void)::chmod(login_bin.c_str(), 0755);
    (void)::chmod(state_dir.parent_path().c_str(), 0700);
    (void)::chmod(state_dir.c_str(), 0700);

    // Login ~/.local/bin holds raw CLI nova-cairn and nova-roadmap stand-ins (not the packaged nexus-* MCP sidecars).
    write_file(
        login_bin / "nova-cairn",
        "#!/bin/sh\n"
        "while IFS= read -r _line || [ -n \"$_line\" ]; do :; done\n"
        "if [ \"$1\" = \"index\" ]; then\n"
        "  printf 'NOVA_CLI_FALLBACK_USED: nova-cairn index: --store is not a directory I can open; name the directory open wrote\\n' >&2\n"
        "  exit 2\n"
        "fi\n"
        "printf 'NOVA_CLI_FALLBACK_USED tool=nova-cairn verb=%s\\n' \"$1\"\n"
        "exit 0\n",
        0755);
    write_file(
        login_bin / "nova-roadmap",
        "#!/bin/sh\n"
        "while IFS= read -r _line || [ -n \"$_line\" ]; do :; done\n"
        "printf 'NOVA_CLI_FALLBACK_USED tool=nova-roadmap verb=%s\\n' \"$1\"\n"
        "exit 0\n",
        0755);

    write_file(conf_dir / "accounts.json",
               R"({"version":3,"owner":"pat","workspace_org":"example-org",)"
               R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_file(conf_dir / "ais.json",
               R"({"version":2,"ais":[{"name":"emma","accounts":["fixture"],"admin":false},{"name":"rowan","accounts":["fixture"],"admin":true}]})");
    nexus::app::test::store_claude_fixture_tokens(conf_dir);

    ScopedEnv env_home("HOME", fake_home.string().c_str());
    ScopedEnv env_no_nova_bin("NEXUS_NOVA_BIN_DIR", nullptr);

    TestClock clock;
    drivers::MockProcessHost host;
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.app_dir = (root / "Nexus.app").string();
    cfg.login_home = fake_home.string();
    cfg.nova_bin_dir.clear();  // Installed app bundle discovers helpers beside self_path.
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.clock_override = &clock;
    cfg.driver_process_host_override = &host;
    cfg.async_jobs_manual_executor = false;

    engine::UnifiedServerEngine eng(cfg);
    const cp::Status open_st = eng.open();
    if (!open_st.ok()) {
        std::fprintf(stderr, "UnifiedServerEngine::open failed: %s\n", open_st.what.c_str());
    }
    CHECK_OK(open_st);

    std::uint64_t emma_sid = 0;
    for (const auto& tab : eng.bus().snapshot().sessions) {
        if (tab.ai_name == "emma") {
            emma_sid = tab.id;
            break;
        }
    }
    CHECK(emma_sid != 0);

    drivers::SessionConfig scfg;
    scfg.session_id = std::to_string(emma_sid);
    scfg.ai_name = "emma";
    scfg.harness = drivers::Harness::Claude;
    scfg.account = "fixture";
    scfg.binary = "/bin/sh";
    scfg.model = "model-of-emma";
    scfg.account_home = (state_dir / "harness" / "claude" / "emma").string();
    scfg.project_dir = (root / "work" / "emma").string();
    scfg.include_project_tools = true;
    fs::create_directories(scfg.account_home, ec);
    fs::create_directories(scfg.project_dir, ec);
    (void)::chmod(scfg.account_home.c_str(), 0700);
    (void)::chmod(scfg.project_dir.c_str(), 0700);
    CHECK(eng.drivers().create_or_update_session(scfg).is_ok());
    const auto started = eng.drivers().start_driver(scfg.session_id);
    if (!started.is_ok()) {
        std::fprintf(stderr, "start_driver failed: %s\n", started.message().c_str());
    }
    CHECK(started.is_ok());

    // 2a. nexus_cairn with inline `files` inspection (`{"action":"stats","files":{"notes/a.md":"# Note\n\nBody.\n"}}`).
    {
        broker::JsonValue files = broker::JsonValue::make_object();
        files.set("notes/a.md", broker::JsonValue::make_string("# Note\n\nBody words for inspection.\n"));
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("stats"));
        args.set("files", std::move(files));

        const McpToolAnswer ans = call_seat_tool(eng, emma_sid, 101, "nexus_cairn", args);
        std::printf("OBSERVED v2 [nexus_cairn stats+files]: isError=%s text=%s\n",
                    ans.is_error ? "true" : "false", one_line(ans.text).c_str());
        std::printf("EXPECTED v1 [nexus_cairn stats+files]: isError=false text=NEXUS_CAIRN_MCP_HELPER_USED argv=mcp-call\n");
        std::fflush(stdout);
        CHECK(ans.valid_rpc && !ans.is_error && has(ans.text, "NEXUS_CAIRN_MCP_HELPER_USED"));
    }

    // 2b. nexus_cairn `{"action":"index"}` on a fresh session store.
    {
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("index"));

        const McpToolAnswer ans = call_seat_tool(eng, emma_sid, 102, "nexus_cairn", args);
        std::printf("OBSERVED v2 [nexus_cairn index]: isError=%s text=%s\n",
                    ans.is_error ? "true" : "false", one_line(ans.text).c_str());
        std::printf("EXPECTED v1 [nexus_cairn index]: isError=false text=NEXUS_CAIRN_MCP_HELPER_USED argv=mcp-call (No notes yet.)\n");
        std::fflush(stdout);
        CHECK(ans.valid_rpc && !ans.is_error && has(ans.text, "NEXUS_CAIRN_MCP_HELPER_USED"));
    }

    // 2c. The notes nexus itself kept for this session are given to the helper beside the AI's store (v1's cairnPrevious):
    // it reads them, writes nothing there, and reads no other session's.
    {
        CHECK(!has(call_seat_tool(eng, emma_sid, 106, "nexus_cairn", [] {
            broker::JsonValue a = broker::JsonValue::make_object();
            a.set("action", broker::JsonValue::make_string("index"));
            return a;
        }()).text, "KEPT="));
        const fs::path kept = state_dir / "cairn";
        for (const std::string& session : {std::to_string(emma_sid), std::string("9999")}) {
            fs::create_directories(kept / session);
            (void)::chmod((kept / session).c_str(), 0700);
            write_file(kept / session / "kept.txt", "of-" + session + "\n", 0600);
        }
        (void)::chmod(kept.c_str(), 0700);
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("index"));
        const McpToolAnswer ans = call_seat_tool(eng, emma_sid, 107, "nexus_cairn", args);
        std::printf("OBSERVED v2 [nexus_cairn index beside kept notes]: isError=%s text=%s\n",
                    ans.is_error ? "true" : "false", one_line(ans.text).c_str());
        std::fflush(stdout);
        CHECK(ans.valid_rpc && !ans.is_error && has(ans.text, "KEPT=of-" + std::to_string(emma_sid)));
        CHECK(!has(ans.text, "OTHER=") && !has(ans.text, "WROTE") && !fs::exists(kept / std::to_string(emma_sid) / "new.txt"));
    }

    // 3a. nexus_roadmap `{"action":"example"}`.
    {
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("example"));

        const McpToolAnswer ans = call_seat_tool(eng, emma_sid, 103, "nexus_roadmap", args);
        std::printf("OBSERVED v2 [nexus_roadmap example]: isError=%s text=%s\n",
                    ans.is_error ? "true" : "false", one_line(ans.text).c_str());
        std::printf("EXPECTED v1 [nexus_roadmap example]: isError=false text=NEXUS_ROADMAP_MCP_HELPER_USED argv=mcp-call\n");
        std::fflush(stdout);
        CHECK(ans.valid_rpc && !ans.is_error && has(ans.text, "NEXUS_ROADMAP_MCP_HELPER_USED"));
    }

    // 3b. nexus_roadmap `{"action":"render","data":"(roadmap)"}` (inline render without `pagePath`).
    {
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("render"));
        args.set("data", broker::JsonValue::make_string("(roadmap)"));

        const McpToolAnswer ans = call_seat_tool(eng, emma_sid, 104, "nexus_roadmap", args);
        std::printf("OBSERVED v2 [nexus_roadmap render+data]: isError=%s text=%s\n",
                    ans.is_error ? "true" : "false", one_line(ans.text).c_str());
        std::printf("EXPECTED v1 [nexus_roadmap render+data]: isError=false text=NEXUS_ROADMAP_MCP_HELPER_USED argv=mcp-call\n");
        std::fflush(stdout);
        CHECK(ans.valid_rpc && !ans.is_error && has(ans.text, "NEXUS_ROADMAP_MCP_HELPER_USED"));
    }

    // 3c. nexus_roadmap `{"action":"version"}` (spawns the resolved helper binary under the seat wall).
    {
        broker::JsonValue args = broker::JsonValue::make_object();
        args.set("action", broker::JsonValue::make_string("version"));

        const McpToolAnswer ans = call_seat_tool(eng, emma_sid, 105, "nexus_roadmap", args);
        std::printf("OBSERVED v2 [nexus_roadmap version]: isError=%s text=%s\n",
                    ans.is_error ? "true" : "false", one_line(ans.text).c_str());
        std::printf("EXPECTED v1 [nexus_roadmap version]: isError=false text=NEXUS_ROADMAP_MCP_HELPER_USED argv=mcp-call\n");
        std::fflush(stdout);
        CHECK(ans.valid_rpc && !ans.is_error && has(ans.text, "NEXUS_ROADMAP_MCP_HELPER_USED"));
    }

    eng.close();
    return check::finish("app_parity_item12_cairn_roadmap_helpers_test");
}

int stage_bundle_and_reexec() {
    std::string orig_self;
    if (!cp::self_path(orig_self).ok() || orig_self.empty()) {
        std::fprintf(stderr, "Failed to resolve self_path\n");
        return 2;
    }

    std::error_code ec;
    fs::path tmp_base = fs::canonical(fs::temp_directory_path(), ec);
    if (ec || tmp_base.empty()) tmp_base = fs::temp_directory_path();
    const fs::path root = tmp_base / ("nx_i12_" + std::to_string(::getpid()));
    (void)cp::remove_tree(root.string());

    const fs::path app_dir = root / "Nexus.app";
    const fs::path contents_dir = app_dir / "Contents";
    const fs::path macos_dir = contents_dir / "MacOS";
    const fs::path resources_dir = contents_dir / "Resources";
    const fs::path res_bin_dir = resources_dir / "bin";
    fs::create_directories(macos_dir, ec);
    fs::create_directories(res_bin_dir, ec);
    (void)::chmod(root.c_str(), 0700);
    for (const fs::path& d : {app_dir, contents_dir, macos_dir, resources_dir, res_bin_dir}) {
        (void)::chmod(d.c_str(), 0755);
    }

    // Stage packaged MCP sidecars in Nexus.app/Contents/Resources/bin (matching app/CMakeLists.txt app_helpers).
    write_file(
        res_bin_dir / "nexus-cairn",
        "#!/bin/sh\n"
        "while IFS= read -r _line || [ -n \"$_line\" ]; do :; done\n"
        "printf 'NEXUS_CAIRN_MCP_HELPER_USED argv=%s\\nNo notes yet.\\n' \"$1\"\n"
        "[ -n \"$4\" ] || exit 0\n"
        "read -r kept < \"$4/kept.txt\" && printf 'KEPT=%s\\n' \"$kept\"\n"
        "read -r other < \"$4/../9999/kept.txt\" && printf 'OTHER=%s\\n' \"$other\"\n"
        "{ : > \"$4/new.txt\"; } 2>/dev/null && printf 'WROTE\\n'\n"
        "exit 0\n",
        0755);
    write_file(
        res_bin_dir / "nexus-roadmap",
        "#!/bin/sh\n"
        "while IFS= read -r _line || [ -n \"$_line\" ]; do :; done\n"
        "printf 'NEXUS_ROADMAP_MCP_HELPER_USED argv=%s\\n' \"$1\"\n"
        "exit 0\n",
        0755);

    const fs::path bundle_exe = macos_dir / "nexus-engine";
    fs::create_hard_link(orig_self, bundle_exe, ec);
    if (ec) {
        ec.clear();
        if (!fs::copy_file(orig_self, bundle_exe, fs::copy_options::overwrite_existing, ec) || ec) {
            std::fprintf(stderr, "Failed to stage %s: %s\n", bundle_exe.string().c_str(), ec.message().c_str());
            (void)cp::remove_tree(root.string());
            return 2;
        }
        (void)::chmod(bundle_exe.c_str(), 0755);
    }

    // On Linux, PlatformWallEnforcer looks for a regular trusted nexus-wall-exec beside self_path.
    fs::path wall_src;
    if (const char* env_wall = std::getenv("NEXUS_WALL_EXEC"); env_wall != nullptr && env_wall[0] != '\0') {
        wall_src = fs::canonical(fs::path(env_wall), ec);
    }
    if (wall_src.empty()) {
        const fs::path beside = fs::path(orig_self).parent_path() / "nexus-wall-exec";
        if (fs::exists(beside, ec)) wall_src = fs::canonical(beside, ec);
    }
    if (!wall_src.empty() && fs::exists(wall_src, ec)) {
        const fs::path dst_wall = macos_dir / "nexus-wall-exec";
        fs::copy_file(wall_src, dst_wall, fs::copy_options::overwrite_existing, ec);
        (void)::chmod(dst_wall.c_str(), 0755);
    }

    const pid_t pid = ::fork();
    if (pid < 0) {
        std::perror("fork");
        (void)cp::remove_tree(root.string());
        return 2;
    }
    if (pid == 0) {
        std::string exe_s = bundle_exe.string();
        std::string flag_s = "--inside-app-bundle";
        std::string root_s = root.string();
        char* child_argv[] = {exe_s.data(), flag_s.data(), root_s.data(), nullptr};
        ::execv(exe_s.c_str(), child_argv);
        std::perror("execv");
        _exit(127);
    }

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            status = 2 << 8;
            break;
        }
    }
    (void)cp::remove_tree(root.string());
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 1;
}

#endif  // !defined(_WIN32)

}  // namespace

int main(int argc, char** argv) {
#if defined(_WIN32)
    (void)argc;
    (void)argv;
    return 0;
#else
    if (argc == 3 && std::strcmp(argv[1], "--inside-app-bundle") == 0) {
        return run_inside_app_bundle(fs::path(argv[2]));
    }
    return stage_bundle_and_reexec();
#endif
}
