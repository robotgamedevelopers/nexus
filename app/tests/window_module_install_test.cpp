// The window module in a real install (roadmap row 4.3): the application library and its window module go into core's
// signed package (`core place-app --window-module`), core places both in apps/<build id>/, and the window role that core
// starts there (`core app window ROOT ID`, core/supervisor/cli_main.cpp run_app_host) loads the module from beside the
// library. Without the module in the package, the window role finds none there and says where it looked; a module
// changed after placing is refused by core before the application is loaded at all.
// Functional test: it runs core's own program; every read of its output is bounded. It works in its own directory.
#include "core/crypto/pq_sign.h"
#include "core/platform/platform.h"
#include "core/supervisor/supervisor.h"
#include "window_module_sha256.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#else
extern char** environ;
#endif

#if !defined(NEXUS_WI_CORE_BIN) || !defined(NEXUS_WI_APP_LIB) || !defined(NEXUS_WI_WINDOW_MODULE)
#error "NEXUS_WI_CORE_BIN, NEXUS_WI_APP_LIB and NEXUS_WI_WINDOW_MODULE name what this build made"
#endif

namespace {

namespace fs = std::filesystem;
namespace cp = nexus::core::platform;
namespace sup = nexus::core::supervisor;

int failures = 0, checks = 0;

void check(bool passed, const std::string& what) {
    ++checks;
    if (passed) return;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
}

const char* kSeeds =
    "window-install-test:101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f:"
    "505152535455565758595a5b5c5d5e5f606162636465666768696a6b6c6d6e6f";

void clear_origin_env() {
#if defined(__APPLE__)
    char** envp = *_NSGetEnviron();
#else
    char** envp = environ;
#endif
    std::vector<std::string> names;
    for (char** p = envp; p != nullptr && *p != nullptr; ++p) {
        if (std::strncmp(*p, "NEXUS_", 6) != 0) continue;
        if (const char* eq = std::strchr(*p, '=')) names.emplace_back(*p, static_cast<std::size_t>(eq - *p));
    }
    for (const auto& n : names) (void)::unsetenv(n.c_str());
}

std::string slurp(std::FILE* f) {
    std::fflush(f);
    std::rewind(f);
    std::string s;
    char buf[512];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) s.append(buf, n);
    return s;
}

// `core place-app --root ROOT --app <application> [--window-module <application_window>]`, in-process; the build id.
std::string place(const std::string& dir, const std::string& root, bool with_module) {
    std::string line;
    check(nexus::core::crypto::format_trusted_key_from_seeds(kSeeds, line).ok(), "trusted key line");
    check(cp::durable_make_directory(root).ok(), "make " + root);
    check(cp::durable_replace(root + "/trusted_keys", line.data(), line.size()).ok(), "pin the key");
    std::vector<std::string> args = {"place-app", "--root", root, "--app", NEXUS_WI_APP_LIB, "--sign-seeds", kSeeds};
    if (with_module) {
        args.push_back("--window-module");
        args.push_back(NEXUS_WI_WINDOW_MODULE);
    }
    std::FILE* fo = std::fopen((dir + "/_out.txt").c_str(), "wb+");
    std::FILE* fe = std::fopen((dir + "/_err.txt").c_str(), "wb+");
    if (fo == nullptr || fe == nullptr) {
        check(false, "capture files");
        return {};
    }
    const int rc = sup::recovery_verb(args, fo, fe);
    std::string id = slurp(fo);
    const std::string err = slurp(fe);
    std::fclose(fo);
    std::fclose(fe);
    while (!id.empty() && (id.back() == '\n' || id.back() == '\r')) id.pop_back();
    check(rc == 0 && !id.empty(), "core place-app: " + err);
    return id;
}

// One window role exactly as core starts it: `core app window ROOT ID` on a connection of its own. Returns what it wrote
// on its standard error up to its first line from the window entry (or its end); the connection is then closed and
// the role ends.
struct Started {
    std::string err;
    bool iface = false;
    cp::ExitStatus exit{};
};

Started start_window(const std::string& home, const std::string& root, const std::string& id) {
    Started r;
    cp::Handle core_conn, app_conn, rdy_p, rdy_c, err_p, err_c;
    check(cp::local_pair(core_conn, app_conn).ok() && cp::local_pair(rdy_p, rdy_c).ok() && cp::local_pair(err_p, err_c).ok(),
          "local pairs");
    cp::SpawnOptions sp;
    sp.argv = {NEXUS_WI_CORE_BIN, "app", "window", root, id};
    sp.inherit_environment = false;
    sp.environment = {"HOME=" + home, "PATH=/usr/bin:/bin:/usr/sbin:/sbin", "TMPDIR=" + home,
                      "NEXUS_SILENT=1"};  // no test plays a sound
    sp.handles = {{0, app_conn.get()}, {1, rdy_c.get()}, {2, err_c.get()}};
    cp::Process proc;
    if (!cp::Process::spawn(sp, proc).ok()) {
        check(false, "spawn core app window");
        return r;
    }
    app_conn.reset();
    rdy_c.reset();
    err_c.reset();
    char buf[4096];
    std::size_t got = 0;
    if (cp::read_some_timeout(rdy_p, buf, sizeof buf, 30000, got).ok() && got > 0)
        r.iface = std::string(buf, got).find("IFACE") != std::string::npos;
    // Until the window entry's line, or the end of its standard error (a refusal before it), each read bounded.
    for (;;) {
        const std::size_t nl = r.err.find("nexus window: ");
        if (nl != std::string::npos && r.err.find('\n', nl) != std::string::npos) break;
        got = 0;
        if (!cp::read_some_timeout(err_p, buf, sizeof buf, 30000, got).ok() || got == 0) break;
        r.err.append(buf, got);
    }
    core_conn.reset();
    // Its standard error ends when it does (got 0: it is ending, and is waited for); if it has not within the bound, it
    // is ended.
    bool closed = false;
    for (;;) {
        got = 0;
        if (!cp::read_some_timeout(err_p, buf, sizeof buf, 30000, got).ok()) break;
        if (got == 0) {
            closed = true;
            break;
        }
        r.err.append(buf, got);
    }
    if (!closed) {
        check(false, "the window role did not end within the bound: " + r.err);
        (void)proc.kill_group();
    }
    (void)proc.wait(r.exit);
    return r;
}

}  // namespace

int main() {
    clear_origin_env();
    const fs::path base = fs::current_path() / "work";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "home", ec);
    const std::string dir = base.string(), home = (base / "home").string();

    // The name core places the module under is the name the build gives it, which the window entry looks for.
    check(std::string(sup::window_module_name()) == NEXUS_WINDOW_MODULE_FILE,
          std::string("core places the module as ") + sup::window_module_name() + ", the window entry looks for " +
              NEXUS_WINDOW_MODULE_FILE);

    // 1. The package with its window module: the window role core starts loads it from apps/<id>/.
    const std::string root = dir + "/core";
    const std::string id = place(dir, root, true);
    const std::string app_dir = root + "/apps/" + id;
    check(fs::exists(app_dir + "/" + sup::window_module_name()), "core placed the window module in apps/<id>/");
    Started with = start_window(home, root, id);
    check(with.iface, "core started the application's window role: " + with.err);
    check(with.err.find("nexus window: the Prax window module loaded from " + app_dir + "/" + NEXUS_WINDOW_MODULE_FILE) !=
              std::string::npos,
          "the window role loaded the module core placed beside it: " + with.err);

    // 2. The package without it: the role looks in apps/<id>/, finds none, and draws without it (the reversed witness:
    //    the line of case 1 is the module's doing, and the place it looks is the install's).
    const std::string plain_root = dir + "/plain";
    const std::string plain_id = place(dir, plain_root, false);
    Started without = start_window(home, plain_root, plain_id);
    check(without.iface, "core started the window role of the package without a module: " + without.err);
    check(without.err.find("nexus window: drawing without the Prax window: no window module at " + plain_root + "/apps/" + plain_id +
                           "/" + NEXUS_WINDOW_MODULE_FILE) != std::string::npos &&
              without.err.find("module loaded") == std::string::npos,
          "without the module in the package the window role finds none in apps/<id>/: " + without.err);

    // 3. The module changed after core placed it: core refuses the build before it loads the application.
    {
        std::string bytes;
        check(cp::read_file(app_dir + "/" + sup::window_module_name(), std::size_t(512) << 20, bytes).ok() && !bytes.empty(),
              "read the placed module");
        bytes.back() = static_cast<char>(bytes.back() ^ 0x01);
        check(cp::durable_replace(app_dir + "/" + sup::window_module_name(), bytes.data(), bytes.size(), true).ok(),
              "change the placed module");
        Started changed = start_window(home, root, id);
        check(!changed.iface && changed.err.find("verification failed") != std::string::npos && !changed.exit.signaled &&
                  changed.exit.code != 0,
              "a module changed after placing is refused by core: " + changed.err);
    }

    fs::remove_all(base, ec);
    if (checks == 0) {
        std::fprintf(stderr, "no check ran\n");
        return 1;
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d of %d checks failed\n", failures, checks);
        return 1;
    }
    std::printf("window_module_install_test: %d checks passed\n", checks);
    return 0;
}
