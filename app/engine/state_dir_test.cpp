// engine_state_dir_test: the engine keeps one durable state store across starts under the production launch path.
//
// Production is core's own `core app server <root> <build_id>` (core/supervisor/cli_main.cpp run_app_host): it
// verifies the placed package, sets NEXUS_APP_ROOT, dlopens application.{dylib,so} and calls nexus_app_run_server on
// its fd 0. This test places the real engine module with `core place-app`, starts it that way twice with a clean
// environment (no NEXUS_ENGINE_STATE_DIR), writes a record over the interface in the first start and reads it back in
// the second. It also checks that a server start with no state dir at all is refused, not given a throwaway store.

#include "core/interface/interface.h"
#include "core/platform/platform.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

#define SD_CHECK(cond)                                                                       \
    do {                                                                                     \
        if (!(cond)) {                                                                       \
            std::fprintf(stderr, "STATE DIR CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                    \
        }                                                                                    \
    } while (0)

namespace {

namespace cp = nexus::core::platform;
namespace ci = nexus::core::interface;
namespace fs = std::filesystem;

const char* kSignSeeds =
    "state-dir-test:101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f:"
    "505152535455565758595a5b5c5d5e5f606162636465666768696a6b6c6d6e6f";

std::vector<std::string> clean_env(const std::string& home) {
    std::vector<std::string> env = {"HOME=" + home, "PATH=/usr/bin:/bin:/usr/sbin:/sbin"};
    if (const char* td = std::getenv("TMPDIR"); td && *td) env.push_back(std::string("TMPDIR=") + td);
    return env;
}

std::string read_all(cp::Handle& h) {
    std::string out;
    char buf[4096];
    for (;;) {
        std::size_t got = 0;
        if (!cp::read_some_timeout(h, buf, sizeof(buf), 30000, got).ok() || got == 0) break;
        out.append(buf, got);
    }
    return out;
}

// `core place-app --root <root> --app <lib> --sign-seeds ... --activate`: the build id it prints.
std::string place_app(const std::string& home, const std::string& root) {
    cp::Handle out_r, out_w;
    SD_CHECK(cp::local_pair(out_r, out_w).ok());
    cp::SpawnOptions sp;
    sp.argv = {NEXUS_SD_CORE_BIN, "place-app", "--root", root, "--app", NEXUS_SD_APP_LIB, "--sign-seeds", kSignSeeds,
               "--activate"};
    sp.inherit_environment = false;
    sp.environment = clean_env(home);
    sp.handles = {{1, out_w.get()}, {2, 2}};
    cp::Process proc;
    SD_CHECK(cp::Process::spawn(sp, proc).ok());
    out_w.reset();
    std::string id = read_all(out_r);
    cp::ExitStatus ex{};
    SD_CHECK(proc.wait(ex).ok());
    SD_CHECK(!ex.signaled && ex.code == 0);
    while (!id.empty() && (id.back() == '\n' || id.back() == '\r')) id.pop_back();
    SD_CHECK(!id.empty());
    return id;
}

std::string rpc(ci::Session& sess, cp::Handle& conn, const std::string& req) {
    ci::Message msg;
    msg.kind = ci::MessageKind::channel;
    msg.channel.op = ci::ChannelOp::data;
    msg.channel.id = 1;
    msg.channel.name = "nexus.mcp";
    msg.channel.payload.assign(req.begin(), req.end());
    SD_CHECK(sess.send(conn, msg).ok());
    ci::Message reply{};
    SD_CHECK(sess.recv(conn, reply).ok());
    SD_CHECK(reply.kind == ci::MessageKind::channel);
    return std::string(reinterpret_cast<const char*>(reply.channel.payload.data()), reply.channel.payload.size());
}

// One start of the server side exactly as core's DaemonAppPeer starts it; sends `req` and returns the reply.
std::string start_once(const std::string& home, const std::string& root, const std::string& id, const std::string& req,
                       const std::string& extra_env = {}) {
    cp::Handle core_conn, app_conn, rdy_p, rdy_c;
    SD_CHECK(cp::local_pair(core_conn, app_conn).ok());
    SD_CHECK(cp::local_pair(rdy_p, rdy_c).ok());
    cp::SpawnOptions sp;
    sp.argv = {NEXUS_SD_CORE_BIN, "app", "server", root, id};
    sp.inherit_environment = false;
    sp.environment = clean_env(home);
    if (!extra_env.empty()) sp.environment.push_back(extra_env);
    sp.handles = {{0, app_conn.get()}, {1, rdy_c.get()}, {2, 2}};
    cp::Process proc;
    SD_CHECK(cp::Process::spawn(sp, proc).ok());
    app_conn.reset();
    rdy_c.reset();
    char hdr[64] = {};
    std::size_t got = 0;
    SD_CHECK(cp::read_some_timeout(rdy_p, hdr, sizeof(hdr) - 1, 30000, got).ok());
    SD_CHECK(std::string(hdr, got).find("IFACE") != std::string::npos);

    ci::Session sess(ci::Role::core);
    ci::Hello hello{};
    SD_CHECK(sess.accept_hello(core_conn, hello).ok());
    SD_CHECK(hello.side == ci::Side::server);
    ci::Message ready{};
    SD_CHECK(sess.recv(core_conn, ready).ok());
    SD_CHECK(ready.kind == ci::MessageKind::ready);
    const std::string reply = rpc(sess, core_conn, req);
    core_conn.reset();
    cp::ExitStatus ex{};
    SD_CHECK(proc.wait(ex).ok());
    return reply;
}

void two_starts_share_one_store(const std::string& base) {
    const std::string home = base + "/home", root = home + "/.nexus/core";
    fs::create_directories(home + "/.nexus");
    const std::string id = place_app(home, root);

    const std::string put = start_once(home, root, id,
        "{\"op\":\"store.put\",\"kind\":\"state-dir-test\",\"key\":\"k\",\"value\":\"written-by-start-1\"}");
    std::printf("start 1 put: %s\n", put.c_str());
    SD_CHECK(put.find("\"ok\":true") != std::string::npos);

    const std::string get = start_once(home, root, id, "{\"op\":\"store.get\",\"kind\":\"state-dir-test\",\"key\":\"k\"}");
    std::printf("start 2 get: %s\n", get.c_str());
    SD_CHECK(get.find("\"found\":true") != std::string::npos);
    SD_CHECK(get.find("written-by-start-1") != std::string::npos);
    // The store is beside core's home (<root>/.. = ~/.nexus), where the cutover puts the migrated one.
    SD_CHECK(fs::is_directory(home + "/.nexus/store"));
    std::printf("[PASS] two starts under core share the store at %s/.nexus/store\n", home.c_str());
}

// NEXUS_ENGINE_STATE_DIR (inherited from the core daemon's environment) beats the parent of NEXUS_APP_ROOT.
void override_beats_app_root(const std::string& base) {
    const std::string home = base + "/home-override", root = home + "/.nexus/core", over = base + "/override-state";
    fs::create_directories(home + "/.nexus");
    const std::string id = place_app(home, root);
    const std::string put = start_once(home, root, id,
        "{\"op\":\"store.put\",\"kind\":\"state-dir-test\",\"key\":\"k\",\"value\":\"v\"}",
        "NEXUS_ENGINE_STATE_DIR=" + over);
    SD_CHECK(put.find("\"ok\":true") != std::string::npos);
    SD_CHECK(fs::is_directory(over + "/store"));
    SD_CHECK(!fs::exists(home + "/.nexus/store"));
#if !defined(_WIN32)
    for (const std::string& p : {over, over + "/store", over + "/vault", over + "/work",
                                 over + "/work/emma", over + "/tmp", over + "/broker",
                                 over + "/broker/gh-empty"}) {
        struct stat st {};
        SD_CHECK(::lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode));
        SD_CHECK((st.st_mode & 0777) == 0700);
    }
#endif
    std::printf("[PASS] NEXUS_ENGINE_STATE_DIR beats the parent of NEXUS_APP_ROOT\n");
}

// A server start of nexus-engine with `extra_env` must be refused with `want` on stderr. The core end is closed at
// once, so an engine that does not refuse fails its handshake instead of hanging the test.
void engine_start_is_refused(const std::string& base, const std::string& extra_env, const std::string& want) {
    cp::Handle core_conn, app_conn, err_r, err_w;
    SD_CHECK(cp::local_pair(core_conn, app_conn).ok());
    SD_CHECK(cp::local_pair(err_r, err_w).ok());
    cp::SpawnOptions sp;
    sp.argv = {NEXUS_SD_ENGINE_BIN, "server", "--connection-fd", "3"};
    sp.inherit_environment = false;
    sp.environment = clean_env(base);
    if (!extra_env.empty()) sp.environment.push_back(extra_env);
    sp.directory = base;
    sp.handles = {{1, 1}, {2, err_w.get()}, {3, app_conn.get()}};
    cp::Process proc;
    SD_CHECK(cp::Process::spawn(sp, proc).ok());
    app_conn.reset();
    err_w.reset();
    core_conn.reset();
    const std::string err = read_all(err_r);
    cp::ExitStatus ex{};
    SD_CHECK(proc.wait(ex).ok());
    std::printf("[%s] exit %d: %s", extra_env.c_str(), ex.code, err.c_str());
    SD_CHECK(!ex.signaled && ex.code != 0);
    SD_CHECK(err.find(want) != std::string::npos);
    std::printf("[PASS] refused: %s\n", want.c_str());
}

}  // namespace

int main() {
    const std::string base = (fs::temp_directory_path() / ("nexus-state-dir-test-" + std::to_string(::getpid()))).string();
    fs::remove_all(base);
    fs::create_directories(base);
    two_starts_share_one_store(base);
    override_beats_app_root(base);
    engine_start_is_refused(base, "", "no durable state dir");
    engine_start_is_refused(base, "NEXUS_ENGINE_STATE_DIR=relative-state", "NEXUS_ENGINE_STATE_DIR must be an absolute path");
#if !defined(_WIN32)
    {
        // Pre-existing permissive (0755) state_dir is tightened to 0700 on engine start.
        const std::string perm_dir = base + "/perm-state";
        fs::create_directories(perm_dir);
        SD_CHECK(::chmod(perm_dir.c_str(), 0755) == 0);
        const std::string perm_home = base + "/perm-home";
        const std::string perm_root = perm_home + "/.nexus/core";
        fs::create_directories(perm_home + "/.nexus");
        const std::string id = place_app(perm_home, perm_root);
        const std::string res = start_once(perm_home, perm_root, id, "{\"op\":\"store.put\",\"kind\":\"perm-test\",\"key\":\"k\",\"value\":\"v\"}",
                                           "NEXUS_ENGINE_STATE_DIR=" + perm_dir);
        SD_CHECK(res.find("\"ok\":true") != std::string::npos);
        struct stat st {};
        SD_CHECK(::lstat(perm_dir.c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);

        // Symlinked state_dir, vault subdir, and jobs_audit.tsv MUST refuse startup.
        const std::string real_target = base + "/real-target";
        fs::create_directories(real_target);
        const std::string sym_state = base + "/sym-state";
        SD_CHECK(::symlink(real_target.c_str(), sym_state.c_str()) == 0);
        engine_start_is_refused(base, "NEXUS_ENGINE_STATE_DIR=" + sym_state, "refusing symbolic link");

        const std::string bad_vault_state = base + "/bad-vault-state";
        fs::create_directories(bad_vault_state);
        SD_CHECK(::symlink(real_target.c_str(), (bad_vault_state + "/vault").c_str()) == 0);
        engine_start_is_refused(base, "NEXUS_ENGINE_STATE_DIR=" + bad_vault_state, "refusing symbolic link");

        const std::string bad_audit_state = base + "/bad-audit-state";
        fs::create_directories(bad_audit_state);
        SD_CHECK(::symlink((real_target + "/elsewhere.tsv").c_str(),
                           (bad_audit_state + "/jobs_audit.tsv").c_str()) == 0);
        engine_start_is_refused(base, "NEXUS_ENGINE_STATE_DIR=" + bad_audit_state, "symbolic link");
    }
#endif
    fs::remove_all(base);
    return 0;
}
