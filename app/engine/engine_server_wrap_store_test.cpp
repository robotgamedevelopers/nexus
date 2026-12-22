// t-sp-later-vault: every engine that opens a real state directory (the server, nexus-engine self-check and
// ssp-server, the cutover's probe engine) is given the server's wrapping-key store by give_server_wrap_store, and
// its vault then holds the server's seat key only wrapped. An engine given no store (tests) writes it in
// plaintext: that is why each of those entry points calls give_server_wrap_store before opening.
#include "app/engine/engine.h"
#include "app/engine/no_core_dumps.h"
#include "app/engine/server_wrap_store.h"
#include "app/bus/traits.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#if !defined(_WIN32)
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#endif

namespace fs = std::filesystem;
namespace eng = nexus::app::engine;

namespace {

int failures = 0;

void check(bool cond, const std::string& what) {
    if (!cond) {
        std::fprintf(stderr, "CHECK failed: %s\n", what.c_str());
        ++failures;
    }
}

std::string read_bytes(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

// Opens an engine on cfg and says whether the server's seat key on disk is wrapped.
bool open_and_server_key_wrapped(eng::EngineConfig cfg) {
    nexus::app::bus::ManualClock clock(1'700'000'000'000ull);  // no real time in a unit test
    cfg.clock_override = &clock;
    eng::UnifiedServerEngine e(cfg);
    const auto st = e.open(false);
    check(st.ok(), "the engine opens: " + st.what);
    e.close();
    return read_bytes(fs::path(cfg.state_dir) / "vault" / "keys" / "server.nxkey").rfind("NXKWRAP1", 0) == 0;
}

void test_give_server_wrap_store() {
#if !defined(_WIN32)
    ::unsetenv("NEXUS_VAULT_WRAP");
    ::unsetenv("NEXUS_VAULT_WRAP_DIR");
#endif
    const fs::path base = fs::current_path() / "server-wrap";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base, ec);

    // No store: the server's seat key lands in plaintext.
    eng::EngineConfig bare;
    bare.state_dir = (base / "bare").string();
    check(!open_and_server_key_wrapped(bare), "an engine with no store writes the server seat key in plaintext");

    // The entry points' store: beside the state dir, and the server seat key only wrapped.
    eng::EngineConfig cfg;
    cfg.state_dir = (base / "state").string();
    check(eng::give_server_wrap_store(cfg).ok(), "the server's store is made");
    check(cfg.vault_wrap_store && cfg.vault_wrap_store->directory() == cfg.state_dir + "-vault-wrap",
          "the store is the file beside the state dir");
    const auto kept = cfg.vault_wrap_store;
    check(eng::give_server_wrap_store(cfg).ok() && cfg.vault_wrap_store == kept, "a store already given is kept");
    check(open_and_server_key_wrapped(cfg), "the server seat key is wrapped");
    check(fs::exists(fs::path(cfg.state_dir) / "vault" / "wrap.nvmeta"), "the vault's wrap marker is there");

#if !defined(_WIN32)
    // A refused place leaves the config without a store, so the caller stops.
    eng::EngineConfig inside;
    inside.state_dir = (base / "inside").string();
    ::setenv("NEXUS_VAULT_WRAP_DIR", (base / "inside" / "keys").string().c_str(), 1);
    check(!eng::give_server_wrap_store(inside).ok() && !inside.vault_wrap_store,
          "a wrap dir inside the state dir is refused");
    ::unsetenv("NEXUS_VAULT_WRAP_DIR");
#endif
    fs::remove_all(base, ec);
}

#if !defined(_WIN32)
// The guard turns core files off, soft and hard, and on Linux makes the process not dumpable (in a child, so this
// test's own process is left as it was).
void test_no_core_dumps() {
    const pid_t pid = ::fork();
    if (pid == 0) {
        if (!eng::no_core_dumps()) ::_exit(10);
        struct rlimit core {};
        if (::getrlimit(RLIMIT_CORE, &core) != 0 || core.rlim_cur != 0 || core.rlim_max != 0) ::_exit(11);
        struct rlimit up {1024, 1024};
        // The hard limit holds: an unprivileged process cannot raise it again.
        if (::geteuid() != 0 && ::setrlimit(RLIMIT_CORE, &up) == 0) ::_exit(12);
#if defined(__linux__)
        if (::prctl(PR_GET_DUMPABLE, 0, 0, 0, 0) != 0) ::_exit(13);
#endif
        ::_exit(0);
    }
    int status = 0;
    check(pid > 0 && ::waitpid(pid, &status, 0) == pid, "the child ran");
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "core files off in the child (exit " + std::to_string(WIFEXITED(status) ? WEXITSTATUS(status) : -1) + ")");
}
#endif

}  // namespace

int main() {
    test_give_server_wrap_store();
#if !defined(_WIN32)
    test_no_core_dumps();
#endif
    if (failures != 0) return 1;
    std::printf("app_engine_server_wrap_store_test: ok\n");
    return 0;
}
