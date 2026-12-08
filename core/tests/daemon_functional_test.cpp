// Functional tests of the real daemon, `core run` (core/supervisor/daemon.h), as the launcher starts it: the core
// binary, a root of its own, an application placed with `core place-app`, and the launcher's lifeline on its standard
// input. Real processes, real files, a little real time; no network.
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "platform/platform.h"

using namespace nexus::core;
namespace fs = std::filesystem;

namespace {

const std::string kSeeds =
    "daemon-test:"
    "101112131415161718191a1b1c1d1e1f202122232425262728292a2b2c2d2e2f:"
    "505152535455565758595a5b5c5d5e5f606162636465666768696a6b6c6d6e6f";

// A clean environment: no NEXUS_* of the session that runs the tests (core refuses installs from inside a session).
std::vector<std::string> clean_env(const std::string& home) {
    std::vector<std::string> env = {"HOME=" + home, "NEXUS_CORE_HOME=" + home + "/core"};
    std::string path;
    if (platform::environment_value("PATH", path)) env.push_back("PATH=" + path);
#if defined(_WIN32)
    std::string sysroot;
    if (platform::environment_value("SystemRoot", sysroot)) env.push_back("SystemRoot=" + sysroot);
#endif
    return env;
}

struct Ran {
    int code = -1;
    std::string out;
};

// Runs the core CLI to its end, with its standard output and error read into `out`.
Ran run_cli(const std::vector<std::string>& args, const std::vector<std::string>& env) {
    Ran ran;
    platform::Handle mine, theirs;
    if (!platform::local_pair(mine, theirs).ok()) return ran;
    platform::SpawnOptions sp{};
    sp.argv = {NEXUS_CORE_BIN};
    sp.argv.insert(sp.argv.end(), args.begin(), args.end());
    sp.inherit_environment = false;
    sp.environment = env;
    sp.handles = {{1, theirs.get()}, {2, theirs.get()}};
    platform::Process proc;
    if (!platform::Process::spawn(sp, proc).ok()) return ran;
    theirs.reset();
    char buf[1024];
    for (;;) {
        std::size_t got = 0;
        if (!platform::read_some_timeout(mine, buf, sizeof buf, 20000, got).ok() || got == 0) break;
        ran.out.append(buf, got);
    }
    platform::ExitStatus ex{};
    if (proc.wait(ex).ok() && !ex.signaled) ran.code = ex.code;
    return ran;
}

bool wait_for(int ms, const std::function<bool()>& done) {
    for (int waited = 0; waited < ms; waited += 20) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

// A root with this core installed as a build of its own, and the application at `app` placed (last_good).
struct Root {
    std::string home, root, core_id, app_id;
    std::vector<std::string> env;

    Root(const std::string& name, const std::string& app) {
        home = fs::absolute(name).string();
        root = home + "/core";
        fs::remove_all(home);
        fs::create_directories(home);
        env = clean_env(home);
        Ran inst = run_cli({"install", root, NEXUS_CORE_BIN}, env);
        CHECK(inst.code == 0);
        std::string text;
        CHECK_OK(platform::read_file(root + "/current", 64, text));
        core_id = text.substr(0, text.find('\n'));
        Ran placed = run_cli({"place-app", "--root", root, "--app", app, "--sign-seeds", kSeeds}, env);
        CHECK(placed.code == 0);
        app_id = placed.out.substr(0, placed.out.find('\n'));
    }

    bool good() const { return fs::exists(root + "/cores/" + core_id + "/good"); }
    std::string status() { return run_cli({"status", root}, env).out; }
};

// The daemon as the launcher runs it: `cores/<id>/core run ROOT ID --headless`, its lifeline on standard input.
struct Daemon {
    platform::Handle lifeline;
    platform::Process proc;

    explicit Daemon(const Root& r) {
        platform::Handle theirs;
        CHECK_OK(platform::local_pair(lifeline, theirs));
        platform::SpawnOptions sp{};
        sp.argv = {r.root + "/cores/" + r.core_id + "/core", "run", r.root, r.core_id, "--headless"};
        sp.inherit_environment = false;
        sp.environment = r.env;
        sp.handles = {{0, theirs.get()}};
        CHECK_OK(platform::Process::spawn(sp, proc));
    }

    bool running() {
        bool ended = false;
        platform::ExitStatus ex{};
        if (!proc.running()) return false;
        return proc.poll(ended, ex).ok() && !ended;
    }

    // Closes the lifeline (the launcher is gone): the daemon ends, with 0.
    int stop() {
        lifeline.reset();
        platform::ExitStatus ex{};
        if (!wait_for(10000, [&] { return !running(); })) {
            (void)proc.kill_group();
            (void)proc.wait(ex);
            return -1;
        }
        return 0;
    }
};

// An application that is not a library at all: every start fails. The old `core run` exited 1 after 5 s, before
// its good mark, and the launcher refused the core. Now it shows rescue, stays up, and marks its build good.
void test_broken_application() {
    std::printf("-- a broken application: core run stays up in rescue and marks itself good\n");
    const std::string junk = fs::absolute("not-a-library").string();
    std::ofstream(junk, std::ios::binary) << "this is not a shared library\n";
    Root r("broken", junk);
    Daemon d(r);
    CHECK(wait_for(20000, [&] { return r.good(); }));
    CHECK(wait_for(20000, [&] { return r.status().find("app.phase=rescue") != std::string::npos; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(6000));  // past the old 5 s window
    CHECK(d.running());
    CHECK(!fs::exists(r.root + "/cores/" + r.core_id + "/refused"));
    CHECK(d.stop() == 0);
}

}  // namespace

int main() {
    test_broken_application();
    return check::finish("core_daemon_functional_test");
}
