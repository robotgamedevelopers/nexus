// Functional (real OS wall, real ssh and ssh-keygen, no network): row 1.12 part 5, a broker nexus_ssh run's key. Through
// the engine's walled runner, a BrokerOwned run wrapped by broker::with_broker_key gets the caller's key as a file only
// its own processes read: on Linux a sealed 0600 memfd it inherits, opened again by ssh as /proc/<shell>/fd/<n> (ssh
// closes every inherited descriptor above 2 when it starts); elsewhere a 0600 file in the run's scratch directory.
// ssh-keygen -y reads the key twice through that path, as ssh does (its public half, then the private key), and
// passes OpenSSH's key-file permission check; ssh -v is given it as its identity file over a
// connection that says nothing (the wall gives the run no network). The key is made here with ssh-keygen in the test's own directory; every wait is bounded.
// POSIX only (registered so in CMake). Names and paths are made up.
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
                                     const std::string& key_text, std::vector<std::string> inner_argv) {
    broker::CommandSpec inner;
    inner.program = inner_argv.front();
    inner.argv = std::move(inner_argv);
    const broker::CommandSpec wrapped = broker::with_broker_key(inner);

    engine::WalledRunRequest req;
    req.caller_ai = "bo";
    req.conn = conn;
    req.tool_name = "nexus_ssh";
    req.mode = engine::WalledRunMode::BrokerOwned;
    req.argv = wrapped.argv;
    req.server_env = {"PATH=/usr/bin:/bin", "LANG=C"};
    req.broker_key_secret = [key_text](nexus::app::vault::SecretBytes& out) {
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

std::size_t count_of(const std::string& hay, const std::string& needle) {
    std::size_t n = 0;
    for (std::size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
    return n;
}

void dump(const char* what, const engine::WalledRunResult& r) {
    std::fprintf(stderr, "%s: ok=%d exit=%d err=%s\nstdout:\n%s\nstderr:\n%s\n", what, r.ok ? 1 : 0, r.exit_code,
                 r.error.c_str(), r.stdout_text.c_str(), r.stderr_text.c_str());
}

void run_suite() {
    for (const char* tool : {"/usr/bin/ssh", "/usr/bin/ssh-keygen"}) {
        if (::access(tool, X_OK) != 0) {
            std::fprintf(stderr, "%s is not on this machine: this functional test needs OpenSSH's client tools\n", tool);
            std::abort();
        }
    }
    const fs::path base = fs::current_path() / ("skf_" + std::to_string(cp::current_process_id()));
    (void)cp::remove_tree(base.string());
    std::error_code ec;
    fs::create_directories(base, ec);
    CHECK_F(::chmod(base.c_str(), 0700) == 0);
    struct Cleanup {
        fs::path p;
        ~Cleanup() { (void)cp::remove_tree(p.string()); }
    } cleanup{base};

    // A made-up key, made here (ed25519 stands in for the fleet's PQ type: the key file path is the same).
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

    const std::string token = std::string("IdentityFile=") + nexus::app::broker::kBrokerKeyFileToken;
    // 1. ssh-keygen reads the key file twice, as ssh does, and OpenSSH's permission check passes on it.
    const std::string twice =
        "f=${1#IdentityFile=}; f=${f#\\\"}; f=${f%\\\"}; echo \"path=$f\"; "
        "for i in 1 2; do /usr/bin/ssh-keygen -y -f \"$f\" </dev/null || exit 3; done";
    engine::WalledRunResult res = run_with_key(eng, conn, key_text, {"/bin/sh", "-c", twice, "x", token});
    if (!res.ok) dump("ssh-keygen", res);
    CHECK_F(res.ok && res.exit_code == 0);
    const std::string path = line_value(res.stdout_text, "path");
#if defined(__linux__)
    // /proc/<the key shell>/fd/<n>: no file on disk holds the key.
    CHECK_F(path.rfind("/proc/", 0) == 0 && path.find("/fd/") != std::string::npos);
#else
    CHECK_F(path.find("/broker/runs/bo-") != std::string::npos);
#endif
    CHECK_F(count_of(res.stdout_text, "ssh-ed25519 ") == 2);
    CHECK_F(res.stdout_text.find("PRIVATE KEY") == std::string::npos &&
            res.stderr_text.find("PRIVATE KEY") == std::string::npos);
    CHECK_F(res.stderr_text.find("UNPROTECTED") == std::string::npos);

    // 2. ssh itself, past its own close of inherited descriptors, is given it as its identity file. The wall gives the
    //    run no network, and newer OpenSSH names its identity files only once it is connected, so the connection is a
    //    program that says nothing and ends.
    res = run_with_key(eng, conn, key_text,
                       {"/usr/bin/ssh", "-v", "-F", "/dev/null", "-o", "IdentitiesOnly=yes", "-o", "IdentityAgent=none",
                        "-o", token, "-o", "BatchMode=yes", "-o", "ConnectTimeout=5", "-o",
                        "StrictHostKeyChecking=yes", "-o", "UserKnownHostsFile=/dev/null", "-o",
                        "ProxyCommand=/bin/sleep 1", "fixture.invalid", "true"});
    const std::size_t id_at = res.stderr_text.find("identity file ");
    if (id_at == std::string::npos) dump("ssh", res);
    CHECK_F(id_at != std::string::npos);
    // ssh names the key file it was given (the token replaced): a private key with no .pub beside it reads as
    // "type -1" here, as v1's -i file did; ssh reads it again at authentication, as ssh-keygen did twice above.
    const std::string id_line = res.stderr_text.substr(id_at, res.stderr_text.find('\n', id_at) - id_at);
#if defined(__linux__)
    CHECK_F(id_line.find("identity file /proc/") == 0 && id_line.find("/fd/") != std::string::npos);
#else
    CHECK_F(id_line.find("/broker/runs/bo-") != std::string::npos);
#endif
    CHECK_F(res.exit_code == 255);
    CHECK_F(res.stderr_text.find("PRIVATE KEY") == std::string::npos);

    // 2b. A copy that makes its missing folder is one script naming the key three times: the first copy, the mkdir and the
    //     second copy each get the key file. Stand-ins for scp and ssh say what they were given.
    {
        broker::CommandSpec scp;
        scp.program = "/bin/sh";
        scp.argv = {"/bin/sh", "-c",
                    "echo \"scp $1\" >> given; [ -e made ] && { cat given; exit 0; }; echo 'No such file or directory' >&2; exit 1",
                    "scp", token};
        const broker::CommandSpec both = broker::copy_to_making_folder(
            scp, {"/bin/sh", "-c", "echo \"mkdir $1\" >> given; : > made", "mkdir", token});
        res = run_with_key(eng, conn, key_text, both.argv);
        if (!res.ok) dump("copy making its folder", res);
        CHECK_F(res.ok && res.stdout_text.find("NEXUS KEY FILE") == std::string::npos);
        CHECK_F(count_of(res.stdout_text, "scp IdentityFile=") == 2 && count_of(res.stdout_text, "mkdir IdentityFile=") == 1);
    }

    // 3. A key ssh-keygen cannot load: exit 3, nothing of it printed.
    res = run_with_key(eng, conn,
                       "-----BEGIN OPENSSH PRIVATE KEY-----\nnot-a-key-at-all-fixture\n-----END OPENSSH PRIVATE KEY-----\n",
                       {"/bin/sh", "-c", twice, "x", token});
    CHECK_F(res.launched && res.exit_code == 3);
    CHECK_F(res.stdout_text.find("ssh-ed25519") == std::string::npos);
    CHECK_F(res.stderr_text.find("not-a-key-at-all") == std::string::npos);
    eng.close();
}

}  // namespace

int main() {
    run_suite();
    std::printf("app_engine_ssh_key_functional_test: ALL PASSED\n");
    return 0;
}
