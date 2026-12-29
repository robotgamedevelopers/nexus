// Parity test (Item 11): non-admin walled AI calling `nexus_sandbox` (`check`, `probe`, `run`, and
// default open-network `run`) through its per-seat MCP endpoint on `UnifiedServerEngine`.
//
// In v1.0.80 (`drivers/rpc/nexus_rpc/nova_tool.py`, `drivers/claude/src/nova.ts`, `tools/nova/main.go`),
// the driver runs outside the seat's kernel sandbox and invokes the packaged `nexus-sandbox` directly,
// so `check`, `probe`, cold `run` (defaulting `--read` to the AI's work directory), and default
// `netDeny: false` (`net=open`) all succeed with `Exit 0` on both macOS and Linux.
//
// In v2, `async_nova_bridge` (`app/engine/engine.cpp`) submits `nexus_sandbox` to `WalledProcessRunner`
// as `WalledRunMode::PinnedHelper` with `server_helper = false`, wrapping `nexus-sandbox` inside the
// non-admin seat's outer wall (`sandbox-exec` on macOS, `nexus-wall-exec` Landlock+seccomp with
// `net_deny = true` and zero egress/bind ports on Linux).
#include "app/broker/json.h"
#include "app/engine/engine.h"
#include "app/engine/seat_endpoints.h"
#include "app/tests/claude_token_fixture.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <cerrno>
#include <climits>
#include <csignal>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#if !defined(_WIN32)

namespace {

namespace fs = std::filesystem;
namespace broker = nexus::app::broker;
namespace drivers = nexus::app::drivers;
namespace engine = nexus::app::engine;
namespace cp = nexus::core::platform;

std::string resolve_repo_root() {
#if defined(NEXUS_REPO_ROOT)
    return NEXUS_REPO_ROOT;
#else
    std::error_code ec;
    const fs::path p = fs::canonical(fs::path(__FILE__).parent_path().parent_path().parent_path(), ec);
    return ec ? std::string(".") : p.string();
#endif
}

bool is_exec_regular(const fs::path& p) {
    struct stat st{};
    if (::stat(p.c_str(), &st) != 0) return false;
    return S_ISREG(st.st_mode) && (st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0 &&
           ::access(p.c_str(), X_OK) == 0;
}

fs::path current_executable_dir() {
#if defined(__APPLE__)
    char buf[PATH_MAX];
    auto sz = static_cast<std::uint32_t>(sizeof(buf));
    if (_NSGetExecutablePath(buf, &sz) == 0) {
        std::error_code ec;
        const fs::path real_exe = fs::canonical(buf, ec);
        if (!ec) return real_exe.parent_path();
    }
#elif defined(__linux__)
    char buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1u);
    if (n > 0) {
        buf[static_cast<std::size_t>(n)] = '\0';
        return fs::path(buf).parent_path();
    }
#endif
    return {};
}

fs::path locate_sandbox_helper() {
    std::vector<fs::path> candidates;
#if defined(NEXUS_SANDBOX_BIN)
    candidates.emplace_back(NEXUS_SANDBOX_BIN);
#endif
    const fs::path exe_dir = current_executable_dir();
    if (!exe_dir.empty()) {
        candidates.push_back(exe_dir / "helpers" / "nexus-sandbox");
        candidates.push_back(exe_dir.parent_path() / "helpers" / "nexus-sandbox");
        candidates.push_back(exe_dir / "nexus-sandbox");
        candidates.push_back(exe_dir / "nova-sandbox");
    }
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        candidates.push_back(fs::path(home) / ".local" / "bin" / "nexus-sandbox");
        candidates.push_back(fs::path(home) / ".local" / "bin" / "nova-sandbox");
    }
    candidates.emplace_back("/opt/nova/bin/nexus-sandbox");
    candidates.emplace_back("/opt/nova/bin/nova-sandbox");
    if (const char* path_env = std::getenv("PATH"); path_env != nullptr) {
        std::stringstream ss(path_env);
        std::string dir;
        while (std::getline(ss, dir, ':')) {
            if (dir.empty()) continue;
            candidates.push_back(fs::path(dir) / "nexus-sandbox");
            candidates.push_back(fs::path(dir) / "nova-sandbox");
        }
    }
    for (const fs::path& cand : candidates) {
        if (!cand.empty() && is_exec_regular(cand)) {
            std::error_code ec;
            const fs::path real_cand = fs::canonical(cand, ec);
            return ec ? cand : real_cand;
        }
    }
    return {};
}

#if defined(__linux__)
fs::path locate_linux_wall_exec() {
    std::vector<fs::path> candidates;
    if (const char* env_p = std::getenv("NEXUS_WALL_EXEC"); env_p != nullptr && *env_p != '\0') {
        candidates.emplace_back(env_p);
    }
    const fs::path exe_dir = current_executable_dir();
    if (!exe_dir.empty()) {
        candidates.push_back(exe_dir / "nexus-wall-exec");
        candidates.push_back(exe_dir.parent_path() / "nexus-wall-exec");
        candidates.push_back(exe_dir / "core" / "wall" / "nexus-wall-exec");
    }
    for (const fs::path& cand : candidates) {
        if (!cand.empty() && is_exec_regular(cand)) {
            std::error_code ec;
            const fs::path real_cand = fs::canonical(cand, ec);
            return ec ? cand : real_cand;
        }
    }
    return {};
}
#endif

void write_text_file(const fs::path& p, const std::string& data, mode_t mode = 0600) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs << data;
        CHECK(static_cast<bool>(ofs.flush()));
    }
    CHECK(::chmod(p.c_str(), mode) == 0);
}

void install_helper_copy(const fs::path& src, const fs::path& dst) {
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    fs::remove(dst, ec);
    CHECK(fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec) && !ec);
    CHECK(::chmod(dst.c_str(), static_cast<mode_t>(0755)) == 0);
}

struct LoopbackHttpResponder {
    int listen_fd = -1;
    int port = 0;
    std::string body;
    std::atomic<bool> stop{false};
    std::atomic<int> hits{0};
    std::thread worker;

    explicit LoopbackHttpResponder(std::string payload) : body(std::move(payload)) {
        listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
        CHECK(listen_fd >= 0);
        int one = 1;
        (void)::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, static_cast<socklen_t>(sizeof(one)));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(0);
        CHECK(::bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr), static_cast<socklen_t>(sizeof(addr))) == 0);
        CHECK(::listen(listen_fd, 8) == 0);
        sockaddr_in bound{};
        auto blen = static_cast<socklen_t>(sizeof(bound));
        CHECK(::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&bound), &blen) == 0);
        port = static_cast<int>(ntohs(bound.sin_port));
        CHECK(port > 0);

        worker = std::thread([this]() {
            const std::string response =
                "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nContent-Length: " +
                std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
            while (!stop.load(std::memory_order_relaxed)) {
                pollfd pfd{};
                pfd.fd = listen_fd;
                pfd.events = POLLIN;
                const int pr = ::poll(&pfd, 1, 20);
                if (pr <= 0 || (pfd.revents & POLLIN) == 0) continue;
                const int cfd = ::accept(listen_fd, nullptr, nullptr);
                if (cfd < 0) continue;
                hits.fetch_add(1, std::memory_order_relaxed);
                pollfd cpfd{};
                cpfd.fd = cfd;
                cpfd.events = POLLIN;
                if (::poll(&cpfd, 1, 200) > 0 && (cpfd.revents & POLLIN) != 0) {
                    char rbuf[512]{};
                    (void)::recv(cfd, rbuf, sizeof(rbuf), 0);
                }
                (void)::send(cfd, response.data(), response.size(), 0);
                ::close(cfd);
            }
        });
    }

    ~LoopbackHttpResponder() {
        stop.store(true, std::memory_order_relaxed);
        if (worker.joinable()) worker.join();
        if (listen_fd >= 0) ::close(listen_fd);
    }
};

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

struct McpReply {
    bool is_error = false;
    std::string text;
    std::string raw;
};

McpReply call_seat_mcp(engine::UnifiedServerEngine& eng,
                       const std::string& session_id,
                       int id,
                       const std::string& tool_name,
                       const broker::JsonValue& arguments) {
    broker::JsonValue req = broker::JsonValue::make_object();
    req.set("jsonrpc", broker::JsonValue::make_string("2.0"));
    req.set("id", broker::JsonValue::make_int(id));
    req.set("method", broker::JsonValue::make_string("tools/call"));
    broker::JsonValue params = broker::JsonValue::make_object();
    params.set("name", broker::JsonValue::make_string(tool_name));
    params.set("arguments", arguments);
    req.set("params", std::move(params));

    std::optional<std::string> async_out;
    CHECK(eng.seat_endpoints() != nullptr);
    const std::string imm = eng.seat_endpoints()->send_virtual_request(
        session_id,
        /*is_child=*/false,
        broker::dump_json(req),
        [&](std::string reply) { async_out = std::move(reply); });
    std::string raw = imm;
    if (raw.empty()) {
        CHECK(pump_engine_until(eng, [&]() { return async_out.has_value(); }, 60000));
        raw = async_out.value_or(std::string{});
    }

    McpReply out;
    out.raw = raw;
    broker::JsonValue doc;
    std::string err;
    CHECK(broker::parse_json(raw, doc, err));
    if (const broker::JsonValue* res = doc.find("result"); res != nullptr && res->is_object()) {
        (void)res->get_bool("isError", out.is_error);
        if (const broker::JsonValue* content = res->find("content");
            content != nullptr && content->is_array() && !content->array_val.empty()) {
            (void)content->array_val[0].get_string("text", out.text);
        }
    } else if (const broker::JsonValue* jerr = doc.find("error"); jerr != nullptr && jerr->is_object()) {
        out.is_error = true;
        (void)jerr->get_string("message", out.text);
    } else {
        out.is_error = true;
    }
    return out;
}

bool starts_with(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool contains(std::string_view s, std::string_view needle) {
    return s.find(needle) != std::string_view::npos;
}

void print_case_receipt(const char* label,
                        const char* expected_v1,
                        const McpReply& rep,
                        bool matched) {
    std::printf("\n=== %s ===\n", label);
    std::printf("EXPECTED v1: %s\n", expected_v1);
    std::printf("OBSERVED v2: isError=%s\n%s%s",
                rep.is_error ? "true" : "false",
                rep.text.c_str(),
                (!rep.text.empty() && rep.text.back() == '\n') ? "" : "\n");
    std::printf("VERDICT: %s\n", matched ? "PASS" : "FAIL (v2 diverges from v1.0.80)");
    std::fflush(stdout);
}

void run_item11_walled_sandbox_parity_test() {
    (void)::signal(SIGPIPE, SIG_IGN);

    const fs::path sandbox_src = locate_sandbox_helper();
    if (sandbox_src.empty()) {
        std::fprintf(stderr, "FATAL: could not locate nexus-sandbox or nova-sandbox helper on this host\n");
        CHECK(!sandbox_src.empty());
        return;
    }
    std::printf("Using packaged sandbox helper source: %s\n", sandbox_src.c_str());

    std::error_code ec;
    const fs::path tmp_root = fs::canonical(fs::temp_directory_path(), ec);
    CHECK(!ec && !tmp_root.empty());
    if (ec || tmp_root.empty()) return;

    const fs::path base = tmp_root / ("nx_item11_sandbox_" + std::to_string(cp::current_process_id()));
    (void)cp::remove_tree(base.string());
    fs::create_directories(base, ec);
    CHECK(!ec);
    CHECK(::chmod(base.c_str(), static_cast<mode_t>(0700)) == 0);

    struct BaseCleanup {
        fs::path p;
        ~BaseCleanup() { (void)cp::remove_tree(p.string()); }
    } cleanup{base};

    const fs::path state_dir = base / "state";
    const fs::path conf_dir = state_dir / "nexus-config";
    const fs::path bin_dir = base / "pinned_helpers";
    const fs::path emma_work = base / "work" / "emma";
    const fs::path emma_acct = state_dir / "harness" / "claude" / "emma";

    fs::create_directories(conf_dir, ec);
    fs::create_directories(bin_dir, ec);
    fs::create_directories(emma_work, ec);
    fs::create_directories(emma_acct, ec);
    CHECK(::chmod(state_dir.c_str(), static_cast<mode_t>(0700)) == 0);
    CHECK(::chmod(bin_dir.c_str(), static_cast<mode_t>(0755)) == 0);
    CHECK(::chmod(emma_work.c_str(), static_cast<mode_t>(0700)) == 0);
    CHECK(::chmod(emma_acct.c_str(), static_cast<mode_t>(0700)) == 0);

    write_text_file(emma_work / "hello.txt", "emma-workspace-file\n", 0600);
    install_helper_copy(sandbox_src, bin_dir / "nexus-sandbox");

    write_text_file(conf_dir / "accounts.json",
                    R"({"version":3,"owner":"glenn","workspace_org":"robotgamedevelopers",)"
                    R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_text_file(conf_dir / "ais.json",
                    R"({"version":2,"ais":[)"
                    R"({"name":"emma","accounts":["fixture"],"admin":false},)"
                    R"({"name":"rowan","accounts":["fixture"],"admin":true}]})");
    nexus::app::test::store_claude_fixture_tokens(conf_dir);

    drivers::MockProcessHost mock_host;
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.repo_root = resolve_repo_root();
    cfg.nova_bin_dir = bin_dir.string();
#if defined(__linux__)
    const fs::path wall_exec_src = locate_linux_wall_exec();
    if (!wall_exec_src.empty()) {
        install_helper_copy(wall_exec_src, bin_dir / "nexus-wall-exec");
        cfg.wall_exec_bin = (bin_dir / "nexus-wall-exec").string();
    }
#endif
    cfg.driver_process_host_override = &mock_host;
    cfg.async_jobs_manual_executor = false;

    engine::UnifiedServerEngine eng(cfg);
    const cp::Status open_st = eng.open();
    if (!open_st.ok()) {
        std::fprintf(stderr, "UnifiedServerEngine::open failed: %s\n", open_st.what.c_str());
        CHECK(open_st.ok());
        return;
    }

    std::uint64_t emma_conv_id = 0;
    for (const auto& tab : eng.bus().snapshot().sessions) {
        if (tab.ai_name == "emma") {
            emma_conv_id = tab.id;
            break;
        }
    }
    CHECK(emma_conv_id != 0);
    if (emma_conv_id == 0) return;
    const std::string emma_session_id = std::to_string(emma_conv_id);

    drivers::SessionConfig s;
    s.session_id = emma_session_id;
    s.ai_name = "emma";
    s.harness = drivers::Harness::Claude;
    s.account = "fixture";
    s.binary = "/bin/sh";
    s.model = "model-of-emma";
    s.account_home = emma_acct.string();
    s.project_dir = emma_work.string();
    s.include_project_tools = true;
    CHECK(eng.drivers().create_or_update_session(s).is_ok());
    const auto started = eng.drivers().start_driver(s.session_id);
    if (!started.is_ok()) {
        std::fprintf(stderr, "emma driver start failed: %s\n", started.message().c_str());
        CHECK(started.is_ok());
        return;
    }

    // 1. nexus_sandbox {"action": "check"}
    broker::JsonValue check_args = broker::JsonValue::make_object();
    check_args.set("action", broker::JsonValue::make_string("check"));
    const McpReply check_rep = call_seat_mcp(eng, emma_session_id, 1, "nexus_sandbox", check_args);
    const bool check_ok =
        !check_rep.is_error && starts_with(check_rep.text, "Exit 0\n") && contains(check_rep.text, "CHECK OK backend=");
    print_case_receipt(
        "[1/4] nexus_sandbox {\"action\":\"check\"} (non-admin seat)",
        "isError=false, starts with \"Exit 0\\n\", contains \"CHECK OK backend=\"",
        check_rep,
        check_ok);

    // 2. nexus_sandbox {"action": "probe"}
    broker::JsonValue probe_args = broker::JsonValue::make_object();
    probe_args.set("action", broker::JsonValue::make_string("probe"));
    const McpReply probe_rep = call_seat_mcp(eng, emma_session_id, 2, "nexus_sandbox", probe_args);
    const bool probe_ok =
        !probe_rep.is_error && starts_with(probe_rep.text, "Exit 0\n") && contains(probe_rep.text, "PROBE OK backend=");
    print_case_receipt(
        "[2/4] nexus_sandbox {\"action\":\"probe\"} (non-admin seat)",
        "isError=false, starts with \"Exit 0\\n\", contains \"PROBE OK backend=\"",
        probe_rep,
        probe_ok);

    // 3. nexus_sandbox {"action": "run", "argv": ["/bin/echo", "sandbox-ok"]}
    broker::JsonValue run_echo_args = broker::JsonValue::make_object();
    run_echo_args.set("action", broker::JsonValue::make_string("run"));
    broker::JsonValue echo_argv = broker::JsonValue::make_array();
    echo_argv.array_val.push_back(broker::JsonValue::make_string("/bin/echo"));
    echo_argv.array_val.push_back(broker::JsonValue::make_string("sandbox-ok"));
    run_echo_args.set("argv", std::move(echo_argv));
    const McpReply run_echo_rep = call_seat_mcp(eng, emma_session_id, 3, "nexus_sandbox", run_echo_args);
    const bool run_echo_ok = !run_echo_rep.is_error && starts_with(run_echo_rep.text, "Exit 0\n") &&
                             contains(run_echo_rep.text, "sandbox-ok");
    print_case_receipt(
        "[3/4] nexus_sandbox {\"action\":\"run\",\"argv\":[\"/bin/echo\",\"sandbox-ok\"]} (non-admin seat)",
        "isError=false, starts with \"Exit 0\\n\", contains \"sandbox-ok\"",
        run_echo_rep,
        run_echo_ok);

    // 4. nexus_sandbox {"action": "run", "argv": [...]} with netDeny omitted (default net=open in v1.0.80)
    LoopbackHttpResponder loopback("SANDBOX_NET_OK\n");
    const std::string url = "http://127.0.0.1:" + std::to_string(loopback.port) + "/";
    broker::JsonValue run_net_args = broker::JsonValue::make_object();
    run_net_args.set("action", broker::JsonValue::make_string("run"));
    broker::JsonValue net_argv = broker::JsonValue::make_array();
    if (is_exec_regular("/usr/bin/curl")) {
        net_argv.array_val.push_back(broker::JsonValue::make_string("/usr/bin/curl"));
        net_argv.array_val.push_back(broker::JsonValue::make_string("-fsS"));
        net_argv.array_val.push_back(broker::JsonValue::make_string("--noproxy"));
        net_argv.array_val.push_back(broker::JsonValue::make_string("*"));
        net_argv.array_val.push_back(broker::JsonValue::make_string("--max-time"));
        net_argv.array_val.push_back(broker::JsonValue::make_string("5"));
        net_argv.array_val.push_back(broker::JsonValue::make_string(url));
    } else {
        net_argv.array_val.push_back(broker::JsonValue::make_string("/usr/bin/python3"));
        net_argv.array_val.push_back(broker::JsonValue::make_string("-c"));
        net_argv.array_val.push_back(broker::JsonValue::make_string(
            "import urllib.request,sys; sys.stdout.write(urllib.request.urlopen('" + url + "', timeout=5).read().decode())"));
    }
    run_net_args.set("argv", std::move(net_argv));
    const McpReply run_net_rep = call_seat_mcp(eng, emma_session_id, 4, "nexus_sandbox", run_net_args);
    const bool run_net_ok = !run_net_rep.is_error && starts_with(run_net_rep.text, "Exit 0\n") &&
                            contains(run_net_rep.text, "SANDBOX_NET_OK") &&
                            loopback.hits.load(std::memory_order_relaxed) >= 1;
    print_case_receipt(
        "[4/4] nexus_sandbox {\"action\":\"run\"} default open network (netDeny omitted -> loopback TCP)",
        "isError=false, starts with \"Exit 0\\n\", contains \"SANDBOX_NET_OK\", loopback hits >= 1",
        run_net_rep,
        run_net_ok);

    // Assert v1.0.80 parity after all 4 receipts have been printed.
    CHECK(check_ok);
    CHECK(probe_ok);
    CHECK(run_echo_ok);
    CHECK(run_net_ok);
}

}  // namespace

int main() {
    run_item11_walled_sandbox_parity_test();
    return check::finish("app_parity_item11_walled_sandbox_test");
}

#else
int main() { return 0; }
#endif
