// Functional (real OS wall, real ssh-agent and ssh-add, no network, no ssh to anywhere): row 1.12 part 5, a broker
// nexus_ssh run's own ssh-agent. Through the engine's walled runner, a BrokerOwned run wrapped by broker::ssh_agent_run
// gets its key on standard input (WalledRunRequest::broker_stdin_secret), and its command (here `ssh-add -l`, where
// nexus_ssh runs ssh or scp) sees exactly that one key through an agent whose socket lies in the run's scratch
// directory. Once the run ends the agent is gone and so is the socket. A key ssh-add cannot load fails the run with
// exit 255 and the wrapper's words. The key is made here with ssh-keygen in the test's own directory; every wait is
// bounded. POSIX only (registered so in CMake). Names and paths are made up.
#include "app/broker/ssh_github.h"
#include "app/engine/engine.h"
#include "app/engine/walled_runner.h"
#include "core/platform/platform.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

namespace fs = std::filesystem;
namespace engine = nexus::app::engine;
namespace broker = nexus::app::broker;
namespace cp = nexus::core::platform;

namespace {

#define CHECK_F(cond)                                                                             \
    do {                                                                                          \
        if (!(cond)) {                                                                            \
            std::fprintf(stderr, "CHECK_F failed at %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            std::abort();                                                                         \
        }                                                                                         \
    } while (0)

void write_text_file(const fs::path& p, const std::string& data, mode_t mode = 0600) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    {
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        ofs << data;
    }
    CHECK_F(::chmod(p.c_str(), mode) == 0);
}

std::string read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void setup_roster(const fs::path& state_dir) {
    (void)cp::remove_tree(state_dir.string());
    CHECK_F(cp::durable_make_directory(state_dir.string()).ok());
    CHECK_F(::chmod(state_dir.c_str(), 0700) == 0);
    const fs::path cfg = state_dir / "nexus-config";
    write_text_file(cfg / "accounts.json",
                    R"({"version":3,"owner":"pat","workspace_org":"robotgamedevelopers",)"
                    R"("accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})");
    write_text_file(cfg / "ais.json",
                    R"({"version":2,"ais":[)"
                    R"({"name":"bo","accounts":["fixture"],"admin":false},)"
                    R"({"name":"ada","accounts":["fixture"],"admin":true}]})");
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

std::string line_value(const std::string& text, const std::string& key) {
    const std::size_t at = text.find(key + "=");
    if (at == std::string::npos) return {};
    const std::size_t end = text.find('\n', at);
    return text.substr(at + key.size() + 1, end == std::string::npos ? std::string::npos : end - at - key.size() - 1);
}

engine::WalledRunResult run_with_key(engine::UnifiedServerEngine& eng, engine::AsyncConnectionTag conn,
                                     const std::string& key_text) {
    broker::CommandSpec inner;
    inner.program = "/bin/sh";
    inner.argv = {"/bin/sh", "-c",
                  "echo \"sock=$SSH_AUTH_SOCK\"; echo \"pwd=$(pwd)\"; echo \"pid=$SSH_AGENT_PID\"; "
                  "if [ -t 0 ] || read -r _; then echo STDIN_NOT_EOF; fi; /usr/bin/ssh-add -l"};
    const broker::CommandSpec wrapped = broker::ssh_agent_run(inner);

    engine::WalledRunRequest req;
    req.caller_ai = "bo";
    req.conn = conn;
    req.tool_name = "nexus_ssh";
    req.mode = engine::WalledRunMode::BrokerOwned;
    req.argv = wrapped.argv;
    req.server_env = {"PATH=/usr/bin:/bin", "LANG=C"};
    req.broker_stdin_secret = [key_text](nexus::app::vault::SecretBytes& out) {
        out.assign_utf8(key_text);
        return cp::Status{};
    };
    req.timeout_ms = 20000;
    std::optional<engine::WalledRunResult> res;
    const cp::Status st =
        eng.walled_runner()->submit(std::move(req), [&](engine::WalledRunResult r) { res = std::move(r); });
    if (!st.ok()) std::fprintf(stderr, "submit refused: %s\n", st.what.c_str());
    CHECK_F(st.ok());
    CHECK_F(pump_engine_until(eng, [&]() { return res.has_value(); }, 25000));
    return *res;
}

void run_suite() {
    for (const char* tool : {"/usr/bin/ssh-agent", "/usr/bin/ssh-add", "/usr/bin/ssh-keygen"}) {
        if (::access(tool, X_OK) != 0) {
            std::fprintf(stderr, "%s is not on this machine: this functional test needs OpenSSH's client tools\n", tool);
            std::abort();
        }
    }
    const fs::path base = fs::current_path() / ("sag_" + std::to_string(cp::current_process_id()));
    (void)cp::remove_tree(base.string());
    std::error_code ec;
    fs::create_directories(base, ec);
    CHECK_F(::chmod(base.c_str(), 0700) == 0);
    struct Cleanup {
        fs::path p;
        ~Cleanup() { (void)cp::remove_tree(p.string()); }
    } cleanup{base};

    // A made-up key, made here (ed25519 stands in for the fleet's PQ type: the agent path is the same).
    const fs::path key = base / "keys" / "bo-pq";
    fs::create_directories(key.parent_path(), ec);
    const std::string keygen = "/usr/bin/ssh-keygen -q -t ed25519 -N '' -C nexus-fixture-key -f '" + key.string() +
                               "' </dev/null >/dev/null 2>&1";
    CHECK_F(std::system(keygen.c_str()) == 0);
    const std::string key_text = read_file(key);
    CHECK_F(key_text.find("PRIVATE KEY") != std::string::npos);

    const fs::path state_dir = base / "state";
    setup_roster(state_dir);
    engine::EngineConfig cfg;
    cfg.state_dir = state_dir.string();
    cfg.repo_root = NEXUS_REPO_ROOT;
    cfg.async_jobs_manual_executor = false;
    engine::UnifiedServerEngine eng(cfg);
    const cp::Status open_st = eng.open();
    if (!open_st.ok()) std::fprintf(stderr, "engine open failed: %s\n", open_st.what.c_str());
    CHECK_F(open_st.ok());
    CHECK_F(eng.walled_runner() != nullptr);
    const engine::AsyncConnectionTag conn = eng.open_async_connection(302);

    // The key loads into the run's own agent; the command sees it alone, on a socket in the scratch directory.
    engine::WalledRunResult res = run_with_key(eng, conn, key_text);
    // Expected to fail until the broker wall admits the run's own unix socket: its seccomp program refuses
    // socket(AF_UNIX) (app/wall/policy.cpp build_seccomp) for every walled run, so ssh-agent cannot listen and ssh
    // cannot reach it. Only that refusal, at this one point, prints the expected line; anything else fails plainly.
    if (!res.ok && res.exit_code == 1 && res.stdout_text.empty() &&
        res.stderr_text.find("unix_listener: socket: Operation not permitted") != std::string::npos) {
        eng.close();
        std::printf("APP_ENGINE_SSH_AGENT agent_in_broker_wall V1-NOT-MET\n");
        std::exit(1);
    }
    if (!res.ok || res.exit_code != 0) {
        std::fprintf(stderr, "run failed: exit=%d err=%s\nstdout:\n%s\nstderr:\n%s\n", res.exit_code,
                     res.error.c_str(), res.stdout_text.c_str(), res.stderr_text.c_str());
    }
    CHECK_F(res.ok && res.exit_code == 0);
    const std::string& out = res.stdout_text;
    // The socket is agent.sock in the run's scratch directory (its working directory), named relative to it.
    CHECK_F(line_value(out, "sock") == "agent.sock");
    const std::string scratch = line_value(out, "pwd");
    CHECK_F(scratch.find("/broker/runs/bo-") != std::string::npos);
    const fs::path sock = fs::path(scratch) / "agent.sock";
    CHECK_F(out.find("nexus-fixture-key") != std::string::npos);
    CHECK_F(out.find("STDIN_NOT_EOF") == std::string::npos);
    // ssh-add -l prints one line per key: exactly one.
    std::size_t key_lines = 0;
    for (std::size_t at = out.find("(ED25519)"); at != std::string::npos; at = out.find("(ED25519)", at + 1)) ++key_lines;
    CHECK_F(key_lines == 1);
    // No key bytes came back.
    CHECK_F(out.find("PRIVATE KEY") == std::string::npos && res.stderr_text.find("PRIVATE KEY") == std::string::npos);
    // The agent is gone (bounded), and its socket with the scratch directory.
    const long pid = std::strtol(line_value(out, "pid").c_str(), nullptr, 10);
    CHECK_F(pid > 1);
    bool gone = false;
    for (int i = 0; i < 100 && !gone; ++i) {
        gone = ::kill(static_cast<pid_t>(pid), 0) != 0;
        if (!gone) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK_F(gone);
    CHECK_F(!fs::exists(sock, ec));
    CHECK_F(!fs::exists(fs::path(scratch), ec));

    // A key ssh-add cannot load: the command never runs, exit 255 with the wrapper's words.
    res = run_with_key(eng, conn, "-----BEGIN OPENSSH PRIVATE KEY-----\nnot-a-key-at-all-fixture\n-----END OPENSSH PRIVATE KEY-----\n");
    CHECK_F(res.launched && res.exit_code == 255);
    CHECK_F(res.stdout_text.find("sock=") == std::string::npos);
    CHECK_F(res.stderr_text.find("the login key could not be loaded") != std::string::npos);
    eng.close();
}

}  // namespace

int main() {
    run_suite();
    std::printf("app_engine_ssh_agent_functional_test: ALL PASSED\n");
    return 0;
}
