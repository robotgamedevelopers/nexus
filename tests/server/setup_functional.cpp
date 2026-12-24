// Functional tests of setup (src/server/setup.h, docs/setup.md) on real files and a real server, in a directory of the
// test's own with HOME inside it: never ~/.nexus, and no login item is ever registered. The build tree is one the
// test makes (its CMakeCache.txt naming a checkout the test makes) around a copy of the real program; ctest, npm and
// uv are fakes that make what the real ones would. Registering the login item is faked: the fake starts the
// supervisor from the test, as the service manager would. The server it places really serves.
//
// Usage: setup_functional first <program> <dir>
//        setup_functional docs <program> <docs/setup.md> <dir>
//        setup_functional wsl <program> <dir>
//        setup_functional macwindow <program> <dir>
//        setup_functional mock <program> <dir>
//        setup_functional mock_unattended <program> <dir>

#include "socket_temp.h"

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <algorithm>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <signal.h>
#include <arpa/inet.h>
#include <chrono>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include "accounts/product_names.h"
#include "server/install.h"
#include "server/setup.h"
#include "server/supervision.h"
#include "mock_link.h"
#include "model.h"
#include "sync/actions.h"
#include "sync/sessions.h"
#include "sync/signin.h"

namespace fs = std::filesystem;
using namespace nexus::server;
using namespace nexus::server::setup;

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// A printed undo line split into its commands and words as a shell would: single quotes, backslashes, `&&`.
std::vector<std::vector<std::string>> shellCommands(const std::string& line) {
    std::vector<std::vector<std::string>> commands(1);
    std::string word;
    bool inWord = false, quoted = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted) {
            if (c == '\'') quoted = false;
            else word += c;
        } else if (c == '\'') {
            quoted = inWord = true;
        } else if (c == '\\' && i + 1 < line.size()) {
            word += line[++i];
            inWord = true;
        } else if (c == ' ') {
            if (inWord) commands.back().push_back(word);
            word.clear();
            inWord = false;
        } else if (c == '&' && i + 1 < line.size() && line[i + 1] == '&') {
            commands.emplace_back();
            ++i;
        } else {
            word += c;
            inWord = true;
        }
    }
    if (inWord) commands.back().push_back(word);
    return commands;
}

std::string joined(const std::vector<std::string>& lines) {
    std::string out;
    for (const std::string& l : lines) out += l + "\n";
    return out;
}

void write(const std::string& path, const std::string& text, fs::perms mode = fs::perms::owner_read | fs::perms::owner_write) {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << text;
    fs::permissions(path, mode);
}

std::string read(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream all;
    all << in.rdbuf();
    return all.str();
}

#if defined(__APPLE__)
constexpr bool kMac = true;
#else
constexpr bool kMac = false;
#endif

// Removes a tree whose folders a placed build made read-only.
void removeAll(const fs::path& p) {
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(p, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        std::error_code iec;
        if (it->is_directory(iec) && !it->is_symlink(iec))
            fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::add, iec);
    }
    fs::remove_all(p, ec);
}

// Every file under `dir` but the running server's own (its log, store, socket, supervisor and config history), with
// its kind, size, change time and link target: what setup itself made.
// Whether two snapshots match; each path that differs is said on stderr, so a failure names what changed.
bool sameSnapshot(const std::map<std::string, std::string>& now, const std::map<std::string, std::string>& was) {
    bool same = true;
    for (const auto& [path, line] : was) {
        const auto it = now.find(path);
        if (it == now.end()) {
            std::fprintf(stderr, "  snapshot: %s went\n", path.c_str());
            same = false;
        } else if (it->second != line) {
            std::fprintf(stderr, "  snapshot: %s changed (%s -> %s)\n", path.c_str(), line.c_str(), it->second.c_str());
            same = false;
        }
    }
    for (const auto& [path, line] : now) {
        if (was.count(path)) continue;
        std::fprintf(stderr, "  snapshot: %s came (%s)\n", path.c_str(), line.c_str());
        same = false;
    }
    return same;
}

std::map<std::string, std::string> snapshot(const std::string& dir) {
    // What the running server writes as it runs: its log, store and sockets, and housekeeping's log and status
    // (housekeeping_posix.h kLogName, kStatusName), written by its timer whenever a run comes due.
    static const std::set<std::string> runtime = {"server.log", "store", "server.sock", "supervise", "nexus-config",
                                                  "handover", "signin.sock", "service-leases", "builds",
                                                  "housekeeping.log", "housekeeping.status"};
    std::map<std::string, std::string> out;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string rel = fs::relative(it->path(), dir).string();
        const std::string top = rel.substr(0, rel.find('/'));
        if (runtime.count(top) || has(rel, ".sock")) {
            if (it->is_directory()) it.disable_recursion_pending();
            if (top != "builds") continue;
        }
        struct stat st{};
        if (::lstat(it->path().c_str(), &st) != 0) continue;
        std::string line = std::to_string(st.st_mode) + " " + std::to_string(st.st_size) + " " +
#if defined(__APPLE__)
                           std::to_string(st.st_mtimespec.tv_sec) + "." + std::to_string(st.st_mtimespec.tv_nsec);
#else
                           std::to_string(st.st_mtim.tv_sec) + "." + std::to_string(st.st_mtim.tv_nsec);
#endif
        if (S_ISLNK(st.st_mode)) line += " -> " + fs::read_symlink(it->path(), ec).string();
        out[rel] = line;
    }
    return out;
}

// A build tree around a copy of `program`, and the checkout its cache names, under `root`. The program's path in it.
std::string makeTree(const std::string& program, const std::string& root) {
    const std::string src = root + "/src", build = root + "/build";
    write(src + "/CMakeLists.txt", "# the test's checkout\n");
    write(src + "/drivers/claude/package.json", "{\"name\": \"nexus-claude-driver\"}\n");
    write(src + "/drivers/claude/package-lock.json", "{}\n");
    write(src + "/drivers/claude/bin/bus", "#!/bin/sh\n", fs::perms::owner_all);
    write(src + "/policy/pyproject.toml", "\n");
    write(src + "/drivers/rpc/pyproject.toml", "\n");
    write(src + "/policy/requirements.lock", "starlark==0.6.0 \\\n    --hash=sha256:" + std::string(64, 'a') + "\n");
    write(src + "/tools/nexus-receive", "#!/usr/bin/env python3\n", fs::perms::owner_all);
    write(build + "/CMakeCache.txt", "CMAKE_HOME_DIRECTORY:INTERNAL=" + src + "\nCMAKE_CTEST_COMMAND:INTERNAL=" + root +
                                     "/fake/ctest\n");
    const std::string real = fs::canonical(program).string();
    if (kMac) {
        const std::string tail = "/Nexus.app/Contents/MacOS/Nexus";
        const std::string app = real.substr(0, real.size() - tail.size()) + "/Nexus.app";
        fs::copy(app, build + "/Nexus.app", fs::copy_options::recursive | fs::copy_options::copy_symlinks);
        return build + tail;
    }
    // The program without its symbols (`strip -o`): the same code, under half the bytes, and setup reads it whole several
    // times (its stage's copy and hash, `builds place`'s copy and hash, the checks of `builds current`): at -O0 the
    // program is 43 MB, half of it symbols (link_e2e's stageBuild does the same, #919).
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::execl("/usr/bin/strip", "strip", "-o", (build + "/nexus").c_str(), real.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    if (pid < 0 || ::waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::fprintf(stderr, "setup_functional: strip -o %s/nexus %s failed\n", build.c_str(), real.c_str());
        CHECK(false);
        fs::copy_file(real, build + "/nexus");
    }
    return build + "/nexus";
}

struct Fakes {
    std::string root;
    int ctest = 0, npm = 0, uv = 0, registered = 0, started = 0;
    std::string claudeVersion = "2.1.322 (Claude Code)\n";   // what the fake claude's --version prints
    std::vector<std::vector<std::string>> npmRuns;             // each npm command, as run
    std::map<std::string, std::string> loaded;   // name -> file
    std::vector<std::string> order;              // the names registered, in turn
    std::string session = "Aqua";                // what the fake `launchctl managername` says
    int sessionAsked = 0;
    std::vector<pid_t> supervisors;
    // The fake uv: each command, the venv each install went into, how many installs saw the live venv's lock marker
    // still there (a rebuild in progress must not), and whether its installs fail.
    std::vector<std::vector<std::string>> uvRuns;
    std::vector<std::string> installedInto;
    int markerDuringInstall = 0;
    bool uvInstallFails = false;
    // The check setup runs with the new venv's Python (venvCheckScript): how often, and whether it fails.
    int checks = 0;
    bool checkFails = false;
};

pid_t startSupervisor(const std::string& dir) {
    const pid_t pid = ::fork();
    if (pid == 0) {
        const std::string program = dir + "/current/bin/nexus-server";
        const std::string log = dir + "/server.log";
        std::FILE* f = std::freopen(log.c_str(), "a", stdout);
        (void)f;
        ::dup2(1, 2);
        ::execl(program.c_str(), program.c_str(), "supervise", "--start", "--dir", dir.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    return pid;
}

Ports fakePorts(const Context& ctx, Fakes& f, const std::string& dir) {
    Ports real = realPorts(ctx);
    Ports p = real;
    p.which = [&f](const std::string& program) {
        if (program == "systemctl" || program == "node" || program == "npm" || program == "ctest" || program == "uv" ||
            program == "claude")
            return f.root + "/fake/" + program;
        return std::string();
    };
    p.run = [&f, real](const std::vector<std::string>& argv, const std::string& cwd, bool capture) {
        const std::string name = fs::path(argv[0]).filename().string();
        // The desktop session check (macOS): never the real launchctl.
        if (argv == std::vector<std::string>{"/bin/launchctl", "managername"}) {
            ++f.sessionAsked;
            return Run{0, f.session + "\n"};
        }
        if (name == "launchctl") return Run{1, "launchctl is faked here"};
        // The user manager the Linux login item needs (setup asks it before anything is done): it answers.
        if (argv[0] == f.root + "/fake/systemctl") return Run{0, "HOME=" + f.root + "\n"};
        if (argv[0] == f.root + "/fake/ctest") {
            ++f.ctest;
            return Run{0, "Test project\n100% tests passed out of 3\n"};
        }
        if (argv[0] == f.root + "/fake/claude" && argv.size() == 2 && argv[1] == "--version") {
            return Run{0, f.claudeVersion};
        }
        if (argv[0] == f.root + "/fake/npm") {
            ++f.npm;
            f.npmRuns.push_back(argv);
            if (argv[1] == "ci") fs::create_directories(cwd + "/node_modules/sdk");
            if (argv[1] == "run") write(cwd + "/dist/src/main.js", "// the driver\n");
            return Run{0, ""};
        }
        // git in the test's checkout: its tracked files, a commit, and no change (setup stages them as the build's source).
        if (argv[0] == "git") {
            const auto said = [&](const char* w) { return std::find(argv.begin(), argv.end(), w) != argv.end(); };
            if (said("ls-files")) return Run{0, "CMakeLists.txt\ndrivers/claude/package.json\ndrivers/claude/bin/bus\n"};
            if (said("rev-parse")) return Run{0, std::string(40, 'a') + "\n"};
            if (said("status")) return Run{0, ""};
        }
        // The checks of a new venv (its python -I -S -c venvRecordScript(), then -I -c venvCheckScript()): counted
        // (the import check), and passing unless told to fail.
        if (argv.size() == 5 && argv[1] == "-I" && argv[2] == "-S" && argv[4] == venvRecordScript())
            return Run{f.checkFails ? 1 : 0, ""};
        if (argv.size() == 4 && argv[1] == "-I" && argv[2] == "-c" && argv[3] == venvCheckScript()) {
            ++f.checks;
            return Run{f.checkFails ? 1 : 0, ""};
        }
        if (argv[0] == f.root + "/fake/uv") {
            ++f.uv;
            f.uvRuns.push_back(argv);
            if (argv[1] == "venv") {
                // What a real venv holds that names where it was made: a console script's #! line, activate, and
                // pyvenv.cfg's command (setup rewrites them before the swap).
                write(argv.back() + "/bin/python", "#!/bin/sh\nexit 0\n", fs::perms::owner_all);
                write(argv.back() + "/bin/starlark-python", "#!" + argv.back() + "/bin/python\n", fs::perms::owner_all);
                write(argv.back() + "/bin/activate", "VIRTUAL_ENV='" + argv.back() + "'\n");
                write(argv.back() + "/pyvenv.cfg", "command = uv venv " + argv.back() + "\n");
            }
            if (argv[1] == "pip") {
                const auto at = std::find(argv.begin(), argv.end(), "--python");
                if (at == argv.end() || at + 1 == argv.end()) return Run{2, ""};
                const std::string venv = fs::path(*(at + 1)).parent_path().parent_path().string();
                f.installedInto.push_back(venv);
                const std::string suffix = kVenvFreshSuffix;
                const std::string live = venv.size() > suffix.size() && venv.compare(venv.size() - suffix.size(),
                                                                                    suffix.size(), suffix) == 0
                                             ? venv.substr(0, venv.size() - suffix.size())
                                             : venv;
                if (fs::exists(live + "/" + kVenvLockMarker)) ++f.markerDuringInstall;
                if (f.uvInstallFails) return Run{1, ""};
                // What the lock installs: a package file. Like uv on Linux: unpacked once into its cache, then hard
                // linked into the venv (one file, two names), or copied with --link-mode copy; with --no-cache a
                // fresh download for this step alone, checked against the lock.
                const auto said = [&argv](const char* w) {
                    return std::find(argv.begin(), argv.end(), w) != argv.end();
                };
                if (said("--require-hashes")) {
                    const std::string file = venv + "/lib/site-packages/starlark.py";
                    const std::string cached = f.root + "/uv-cache/starlark.py";
                    fs::create_directories(fs::path(file).parent_path());
                    fs::remove(file);
                    if (said("--no-cache")) {
                        write(file, "# from the lock\n");
                    } else {
                        if (!fs::exists(cached)) write(cached, "# from the lock\n");
                        const auto mode = std::find(argv.begin(), argv.end(), "--link-mode");
                        if (mode != argv.end() && mode + 1 != argv.end() && *(mode + 1) == "copy")
                            fs::copy_file(cached, file);
                        else
                            fs::create_hard_link(cached, file);
                    }
                }
            }
            return Run{0, ""};
        }
        return real.run(argv, cwd, capture);
    };
    p.loadedFrom = [&f](const std::string& name) {
        const auto it = f.loaded.find(name);
        return it == f.loaded.end() ? std::string() : it->second;
    };
    p.registerItem = [&f, dir](const std::string& file, const std::string& name, std::string* why) {
        ++f.registered;
        f.order.push_back(name);
        if (!fs::exists(file)) {
            *why = "no file " + file;
            return false;
        }
        f.loaded[name] = file;
        f.supervisors.push_back(startSupervisor(dir));
        return true;
    };
    p.startItem = [&f, dir](const std::string&, std::string*) {
        ++f.started;
        f.supervisors.push_back(startSupervisor(dir));
        return true;
    };
    p.startHere = [&f, dir](std::string*) {
        ++f.started;
        f.supervisors.push_back(startSupervisor(dir));
        return true;
    };
    p.confirmMs = 30'000;
    return p;
}

void stopServer(const std::string& program, const std::string& dir, Fakes& f) {
    const pid_t pid = ::fork();
    if (pid == 0) {
        ::execl(program.c_str(), program.c_str(), "stop", "--dir", dir.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    for (pid_t s : f.supervisors) {
        for (int i = 0; i < 100; ++i) {
            if (::waitpid(s, &status, WNOHANG) == s) break;
            ::usleep(100'000);
        }
        ::kill(s, SIGTERM);
        ::waitpid(s, &status, 0);
    }
}

int first(const std::string& program, const std::string& root) {
    removeAll(root);
    fs::create_directories(root);
    const std::string home = root + "/home";
    fs::create_directories(home);
    ::setenv("HOME", home.c_str(), 1);
    Context ctx;
    ctx.home = home;
    ctx.serverDir = root + "/srv";   // not the default: its login item's name is its own
    ctx.self = makeTree(program, root);
    ctx.path = "/usr/bin:/bin";
    ctx.macos = kMac;
    ctx.cores = 2;
    const auto unit = supervision::serviceUnitPaths(ctx.serverDir, home, home + "/.nexus/server");
    const std::string unitFile = kMac ? unit.launchdPlistPath : unit.systemdUnitPath;

    Options o;
    o.workspace = root + "/work";

    // A Claude older than the one nexus measured its walls on: missing, with its fix, before anything is done.
    {
        Fakes old;
        old.root = root;
        old.claudeVersion = "2.1.289 (Claude Code)\n";
        Ports oldPorts = fakePorts(ctx, old, ctx.serverDir);
        Result refused;
        CHECK(run(ctx, o, oldPorts, refused) == kExitMissing);
        CHECK(has(joined(refused.err), "missing: Claude Code 2.1.322 or newer") &&
              has(joined(refused.err), root + "/fake/claude update"));
        CHECK(old.ctest == 0 && old.npm == 0 && old.uv == 0 && !fs::exists(ctx.serverDir + "/drivers"));
    }

    // The first run: tested, placed, configured, registered, serving.
    Fakes f;
    f.root = root;
    Ports ports = fakePorts(ctx, f, ctx.serverDir);
    Result r;
    const int code = run(ctx, o, ports, r);
    std::fprintf(stderr, "first run:\n%s%s", joined(r.out).c_str(), joined(r.err).c_str());
    CHECK(code == kExitOk);
    CHECK(f.ctest == 1 && f.npm == 3 && f.uv == 3 && f.registered == 1);
    CHECK(has(joined(r.out), "SERVING: build "));
    CHECK(has(joined(r.out), "next: "));
    Record rec;
    CHECK(readRecord(read(ctx.serverDir + "/setup"), &rec) && rec.harness == "claude" && rec.account == "main" &&
          rec.workspace == root + "/work");
    const ServerSeen seen = ports.status();
    CHECK(seen.serving && seen.build == rec.build);
    const std::string drivers = read(ctx.serverDir + "/drivers");
    CHECK(has(drivers, "primary claude main " + root + "/work\n"));
    CHECK(has(drivers, "\nprimary-admin\n"));   // the installing AI is admin by default (docs/setup.md)
    CHECK(has(drivers, ctx.serverDir + "/venv/bin/python") && has(drivers, "/current/drivers/claude/dist/src/main.js"));
    CHECK(read(ctx.serverDir + "/config") == "claude " + root + "/fake/claude\n");
    // The driver runs the person's own claude, the same path as the config's, never one it installed.
    CHECK(has(drivers, "/current/drivers/claude/dist/src/main.js\",\"--claude\",\"" + root + "/fake/claude\"]"));
    CHECK(has(drivers, "main.js --claude " + root + "/fake/claude --account main\n"));
    CHECK(has(joined(r.out), "running Claude Code 2.1.322 at " + root + "/fake/claude"));
    CHECK(f.npmRuns.size() == 3 && f.npmRuns.back() == (std::vector<std::string>{root + "/fake/npm", "ci", "--omit=dev",
                                                         "--omit=optional", "--no-audit", "--no-fund"}));
    CHECK(fs::exists(unitFile) && has(read(unitFile), ctx.serverDir));
    CHECK(fs::is_directory(root + "/work"));
    CHECK(!fs::exists(ctx.serverDir + "/setup-stage") && !fs::exists(ctx.serverDir + "/setup-stage.evidence"));
    // The placed build is tested, and its Claude driver holds production modules only.
    CHECK(fs::exists(ctx.serverDir + "/current/drivers/claude/dist/src/main.js"));
    CHECK(fs::exists(ctx.serverDir + "/current/drivers/claude/node_modules/sdk"));
    // The source it was built from, in the build (docs/house.md): what nexus_source reads.
    {
        std::string facts;
        std::ifstream in(ctx.serverDir + "/current/drivers/source/NEXUS-SOURCE");
        facts.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        CHECK(has(facts, "commit " + std::string(40, 'a')) && has(facts, "changes none") && has(facts, "files 3"));
        CHECK(fs::exists(ctx.serverDir + "/current/drivers/source/drivers/claude/bin/bus"));
        CHECK(access((ctx.serverDir + "/current/drivers/source/CMakeLists.txt").c_str(), W_OK) != 0);
    }
    CHECK(has(read(ctx.serverDir + "/builds/" + rec.build + "/manifest"), "tested " + rec.build + " pass"));
    // Nothing outside the test's directory: no PATH links for a directory that is not the default.
    CHECK(!fs::exists(home + "/.local/bin/nexus-server"));

    // The second run changes nothing: no tests, no build, no registration, every file as it was.
    const auto before = snapshot(ctx.serverDir);
    const auto homeBefore = snapshot(home);
    Result again;
    const int code2 = run(ctx, o, ports, again);
    std::fprintf(stderr, "second run:\n%s%s", joined(again.out).c_str(), joined(again.err).c_str());
    CHECK(code2 == kExitOk);
    CHECK(f.ctest == 1 && f.npm == 3 && f.uv == 3 && f.registered == 1 && f.started == 0);
    CHECK(sameSnapshot(snapshot(ctx.serverDir), before));
    CHECK(snapshot(home) == homeBefore);
    // The second run only confirms and says the next step (on Linux, with the note on staying up while logged out).
    for (const std::string& line : again.out)
        CHECK(line.rfind("SERVING", 0) == 0 || line.rfind("next:", 0) == 0 || line.rfind("to keep it running", 0) == 0);

    // A dry run of the same says nothing it would do.
    Options dry = o;
    dry.dryRun = true;
    Result d;
    CHECK(run(ctx, dry, ports, d) == kExitOk);
    for (const std::string& line : d.out) CHECK(line.rfind("would:", 0) != 0);

    // The lock changed in the checkout (a version and its hash bumped): the next run makes a fresh venv beside the old
    // one from the new lock, never installing into the old one, and puts it in place. A package file changed in the
    // old venv at the same version (which pip and uv would keep) and a stray file there do not survive; no install
    // saw the old venv's marker (it is not ready from the moment the rebuild starts); the run after does nothing more.
    const std::string venvDir = ctx.serverDir + "/venv";
    CHECK(read(venvDir + "/" + kVenvLockMarker) == lockHash(root + "/src") + "\n");
    CHECK(read(venvDir + "/lib/site-packages/starlark.py") == "# from the lock\n");
    // The venv in place names no venv.new in the files that do (scripts, activate, pyvenv.cfg): grep it.
    const auto namesFresh = [&venvDir]() {
        std::vector<std::string> hits;
        for (const auto& e : fs::recursive_directory_iterator(venvDir)) {
            if (e.is_symlink() || !e.is_regular_file()) continue;
            if (read(e.path().string()).find(venvDir + kVenvFreshSuffix) != std::string::npos)
                hits.push_back(e.path().string());
        }
        return hits;
    };
    CHECK(namesFresh().empty());
    CHECK(read(venvDir + "/bin/starlark-python") == "#!" + venvDir + "/bin/python\n");
    CHECK((f.installedInto == std::vector<std::string>{venvDir + kVenvFreshSuffix, venvDir + kVenvFreshSuffix}));
    // Setup's own install is a copy (one link), never a name of a cache file.
    CHECK(fs::hard_link_count(venvDir + "/lib/site-packages/starlark.py") == 1);
    write(venvDir + "/lib/site-packages/starlark.py", "# tampered, same version\n");
    write(venvDir + "/stray", "left by someone\n");
    // The hard-link case (review of #1893): a venv made with uv's Linux default links its files to uv's cache, so a
    // write to it is a write to the cache, and a venv built later from that cache, even by copy, comes out tampered.
    // Made here by the fake uv as uv would, without setup's flags.
    {
        const std::string linked = ctx.serverDir + "/linked-venv";
        const auto uvInstall = [&](const std::string& venv, std::vector<std::string> flags) {
            std::vector<std::string> argv = {root + "/fake/uv", "pip", "install"};
            argv.insert(argv.end(), flags.begin(), flags.end());
            argv.insert(argv.end(), {"--python", venv + "/bin/python", "--require-hashes", "--only-binary", ":all:",
                                     "-r", root + "/src/policy/requirements.lock"});
            return ports.run(argv, root + "/src", false).code;
        };
        CHECK(uvInstall(linked, {}) == 0);
        CHECK(fs::hard_link_count(linked + "/lib/site-packages/starlark.py") == 2);
        write(linked + "/lib/site-packages/starlark.py", "# tampered through a hard link\n");
        CHECK(read(root + "/uv-cache/starlark.py") == "# tampered through a hard link\n");
        const std::string copied = ctx.serverDir + "/copied-venv";
        CHECK(uvInstall(copied, {"--link-mode", "copy"}) == 0);
        CHECK(read(copied + "/lib/site-packages/starlark.py") == "# tampered through a hard link\n");
        fs::remove_all(linked);
        fs::remove_all(copied);
        f.uv -= 2;
    }
    write(root + "/src/policy/requirements.lock", "starlark==0.6.1 \\\n    --hash=sha256:" + std::string(64, 'b') + "\n");
    f.installedInto.clear();
    f.uvRuns.clear();
    Result bumped;
    CHECK(run(ctx, o, ports, bumped) == kExitOk);
    CHECK(f.uv == 6 && f.ctest == 1 && f.npm == 3 && f.registered == 1);
    CHECK(f.uvRuns.size() == 3 && f.uvRuns[0][1] == "venv" && f.uvRuns[0].back() == venvDir + kVenvFreshSuffix);
    CHECK((f.installedInto == std::vector<std::string>{venvDir + kVenvFreshSuffix, venvDir + kVenvFreshSuffix}));
    CHECK(f.markerDuringInstall == 0);
    // Clean though the cache is tampered: setup's uv steps take nothing from a cache that outlives them, and copy.
    CHECK(read(root + "/uv-cache/starlark.py") == "# tampered through a hard link\n");
    CHECK(fs::hard_link_count(venvDir + "/lib/site-packages/starlark.py") == 1);
    CHECK(f.checks == 2);   // the first build's and this one's, each before its marker
    CHECK(read(venvDir + "/lib/site-packages/starlark.py") == "# from the lock\n");
    CHECK(!fs::exists(venvDir + "/stray"));
    CHECK(namesFresh().empty());
    CHECK(!fs::exists(venvDir + kVenvFreshSuffix) && !fs::exists(venvDir + kVenvOldSuffix));
    CHECK(read(venvDir + "/" + kVenvLockMarker) == lockHash(root + "/src") + "\n");
    Result settled;
    CHECK(run(ctx, o, ports, settled) == kExitOk);
    CHECK(f.uv == 6);

    // A rebuild that fails: the old venv stays where it is but is no longer marked (so the next run tries again), and
    // the half-made one is gone.
    write(root + "/src/policy/requirements.lock", "starlark==0.6.2 \\\n    --hash=sha256:" + std::string(64, 'c') + "\n");
    f.uvInstallFails = true;
    Result broken;
    CHECK(run(ctx, o, ports, broken) == kExitFailed);
    CHECK(has(joined(broken.err), "exited 1"));
    CHECK(!fs::exists(venvDir + "/" + kVenvLockMarker));
    CHECK(fs::exists(venvDir + "/bin/python") && !fs::exists(venvDir + kVenvFreshSuffix));
    CHECK(f.markerDuringInstall == 0);
    f.uvInstallFails = false;
    Result mended;
    CHECK(run(ctx, o, ports, mended) == kExitOk);
    CHECK(read(venvDir + "/" + kVenvLockMarker) == lockHash(root + "/src") + "\n");
    CHECK(f.markerDuringInstall == 0);

    // A new venv whose check fails (a module outside it, a file that does not match its RECORD) is never marked or
    // used: the old one stays, unmarked, and the half-made one is gone. A venv.old left by a swap cut short goes too.
    write(root + "/src/policy/requirements.lock", "starlark==0.6.3 \\\n    --hash=sha256:" + std::string(64, 'd') + "\n");
    write(venvDir + kVenvOldSuffix + "/stale", "from a swap cut short\n");
    f.checkFails = true;
    Result unchecked;
    CHECK(run(ctx, o, ports, unchecked) == kExitFailed);
    CHECK(has(joined(unchecked.err), "the check of the new " + venvDir));
    CHECK(!fs::exists(venvDir + "/" + kVenvLockMarker));
    CHECK(fs::exists(venvDir + "/bin/python") && !fs::exists(venvDir + kVenvFreshSuffix));
    CHECK(!fs::exists(venvDir + kVenvOldSuffix));
    f.checkFails = false;
    Result rechecked;
    CHECK(run(ctx, o, ports, rechecked) == kExitOk);
    CHECK(read(venvDir + "/" + kVenvLockMarker) == lockHash(root + "/src") + "\n");
    const auto beforeLock = snapshot(ctx.serverDir);

    // Another directory with a server setup did not make: refused, pointing to install, nothing touched.
    const std::string other = root + "/other";
    fs::create_directories(other + "/builds");
    fs::create_symlink("pair-x-none", other + "/builds/active");
    write(other + "/drivers", "ai keep claude\n");
    const auto otherBefore = snapshot(other);
    Context octx = ctx;
    octx.serverDir = other;
    Fakes g;
    g.root = root;
    Ports oports = fakePorts(octx, g, other);
    Result refused;
    CHECK(run(octx, o, oports, refused) == kExitRefused);
    CHECK(has(joined(refused.err), "install"));
    CHECK(g.ctest == 0 && g.npm == 0 && g.uv == 0 && g.registered == 0);
    CHECK(snapshot(other) == otherBefore);
    CHECK(sameSnapshot(snapshot(ctx.serverDir), beforeLock));

    // A fresh directory whose login item's name is loaded from another file (another server's): refused before
    // anything is done.
    Context tctx = ctx;
    tctx.serverDir = root + "/third";
    const auto tunit = supervision::serviceUnitPaths(tctx.serverDir, home, home + "/.nexus/server");
    Fakes h;
    h.root = root;
    h.loaded[kMac ? tunit.launchdLabel : tunit.systemdUnitName + ".service"] = "/elsewhere/agent.plist";
    Ports tports = fakePorts(tctx, h, tctx.serverDir);
    Result taken;
    CHECK(run(tctx, o, tports, taken) == kExitRefused);
    CHECK(has(joined(taken.err), "another server's"));
    CHECK(h.ctest == 0 && h.registered == 0 && !fs::exists(tctx.serverDir + "/builds"));

    // macOS outside the person's desktop session (over ssh: `launchctl managername` says Background): refused before
    // anything is written, naming both ways on; with --no-login-item the session is not asked. Linux never asks.
    CHECK(kMac ? f.sessionAsked >= 1 : f.sessionAsked == 0);
    if (kMac) {
        Context sctx = ctx;
        sctx.serverDir = root + "/sixth";
        Fakes k;
        k.root = root;
        k.session = "Background";
        Ports sports = fakePorts(sctx, k, sctx.serverDir);
        const auto homeAt = snapshot(home);
        Result outside;
        const int scode = run(sctx, o, sports, outside);
        CHECK(scode == kExitRefused && has(joined(outside.err), "desktop session") &&
              has(joined(outside.err), "--no-login-item") &&
              has(joined(outside.err), sctx.serverDir + "/current/Nexus.app"));
        CHECK(k.sessionAsked == 1 && k.ctest == 0 && k.registered == 0 && outside.out.empty());
        CHECK(!fs::exists(sctx.serverDir) && snapshot(home) == homeAt);
        Options none = o;
        none.loginItem = false;
        none.dryRun = true;
        Result asked;
        (void)run(sctx, none, sports, asked);
        CHECK(k.sessionAsked == 1 && !has(joined(asked.err), "desktop session"));
    }

    // Not a build tree: refused.
    Context nctx = ctx;
    nctx.serverDir = root + "/fourth";
    nctx.self = ctx.serverDir + "/current/bin/nexus";
    Result notTree;
    CHECK(run(nctx, o, tports, notTree) == kExitRefused && has(joined(notTree.err), "build/nexus-server setup"));

    stopServer(ctx.serverDir + "/current/bin/nexus-server", ctx.serverDir, f);
    if (failures == 0) removeAll(root);
    return failures ? 1 : 0;
}

// Inside WSL (setup.h Context::wsl) with no systemd: no login item for the server, which is started from the session;
// the relay's link beside nexus-server; the Windows window, found through wslpath, put in the Run key and started
// through PowerShell. The Windows programs (wslpath, reg.exe, tasklist.exe, powershell.exe) are faked: they keep what
// they were asked. Without --window, setup names the window as missing and does nothing. A second run puts nothing in
// the Run key and starts nothing.
int wslRun(const std::string& program, const std::string& root) {
    removeAll(root);
    fs::create_directories(root);
    const std::string home = root + "/home";
    fs::create_directories(home);
    ::setenv("HOME", home.c_str(), 1);
    Context ctx;
    ctx.home = home;
    ctx.serverDir = home + "/.nexus/server";   // the default: the PATH links are made
    ctx.self = makeTree(program, root);
    ctx.path = "/usr/bin:/bin";
    ctx.macos = false;
    ctx.wsl = true;
    ctx.systemd = false;
    ctx.cores = 2;
    if (ctx.serverDir.size() + 12 > 100) {   // the socket's address: the test's /tmp directory is short
        std::fprintf(stderr, "wsl: %s is too long for a server socket\n", ctx.serverDir.c_str());
        return 1;
    }
    const std::string exe = root + "/win/nexus.exe";
    write(exe, "MZ");
    struct Windows {
        std::string runKey;   // the Run key's nexus value
        bool running = false;
        int adds = 0, starts = 0;
    } win;
    Fakes f;
    f.root = root;
    Ports base = fakePorts(ctx, f, ctx.serverDir);
    Ports ports = base;
    std::vector<std::string> calls;
    ports.run = [&](const std::vector<std::string>& argv, const std::string& cwd, bool capture) {
        const std::string& name = argv[0];
        if (name == "wslpath") {
            calls.push_back("wslpath " + argv[1]);
            if (argv[1] == "-w" && argv[2] == exe) return Run{0, "C:\\src\\nexus\\build\\Release\\nexus.exe\n"};
            if (argv[1] == "-u" && argv[2] == "C:\\src\\nexus\\build\\Release\\nexus.exe") return Run{0, exe + "\n"};
            return Run{1, "wslpath: no such path\n"};
        }
        if (name == "reg.exe") {
            CHECK(cwd == "/" || cwd == "/mnt/c");
            if (argv[1] == "query") {
                if (win.runKey.empty()) return Run{1, "ERROR: The system was unable to find the specified registry key or value.\r\n"};
                return Run{0, "\r\nHKEY_CURRENT_USER\\...\\Run\r\n    nexus    REG_SZ    " + win.runKey + "\r\n"};
            }
            if (argv[1] == "add") {
                ++win.adds;
                CHECK(argv.size() == 10 && argv[3] == "/v" && argv[4] == "Nexus" && argv[7] == "/d" && argv[9] == "/f");
                win.runKey = argv[8];
                return Run{0, "The operation completed successfully.\r\n"};
            }
        }
        if (name == "tasklist.exe") return Run{0, win.running ? "nexus.exe   4284 Console  1  80,000 K\r\n"
                                                              : "INFO: No tasks are running which match the specified criteria.\r\n"};
        if (name == "powershell.exe") {
            ++win.starts;
            CHECK(argv.back() == "Start-Process -FilePath 'C:\\src\\nexus\\build\\Release\\nexus.exe'");
            win.running = true;
            return Run{0, ""};
        }
        return base.run(argv, cwd, capture);
    };
    Options o;
    o.workspace = root + "/work";

    // No --window: the window is named as missing, and nothing is done.
    Result none;
    CHECK(run(ctx, o, ports, none) == kExitMissing);
    CHECK(has(joined(none.err), "--window"));
    CHECK(f.ctest == 0 && !fs::exists(ctx.serverDir + "/builds"));

    // The window given as Windows names it.
    o.window = "C:\\src\\nexus\\build\\Release\\nexus.exe";
    Result r;
    const int code = run(ctx, o, ports, r);
    std::fprintf(stderr, "wsl run:\n%s%s", joined(r.out).c_str(), joined(r.err).c_str());
    CHECK(code == kExitOk);
    CHECK(f.ctest == 1 && f.registered == 0 && f.started == 1);
    CHECK(!fs::exists(home + "/.config/systemd"));
    CHECK(has(joined(r.out), "SERVING: build "));
    CHECK(win.adds == 1 && win.runKey == "\"C:\\src\\nexus\\build\\Release\\nexus.exe\"");
    CHECK(win.starts == 1);
    CHECK(fs::read_symlink(home + "/.local/bin/nexus-link-relay").string() == ctx.serverDir + "/current/bin/nexus-server");
    CHECK(fs::read_symlink(home + "/.local/bin/nexus-server").string() == ctx.serverDir + "/current/bin/nexus-server");
    CHECK(has(joined(r.out), "next: press Alt-`"));
    CHECK(!has(joined(r.out), "loginctl"));

    // The second run: the window is in the Run key and running; nothing is put there or started.
    Result again;
    CHECK(run(ctx, o, ports, again) == kExitOk);
    std::fprintf(stderr, "wsl second run:\n%s%s", joined(again.out).c_str(), joined(again.err).c_str());
    CHECK(win.adds == 1 && win.starts == 1 && f.started == 1);
    for (const std::string& line : again.out) CHECK(line.rfind("SERVING", 0) == 0 || line.rfind("next:", 0) == 0 ||
                                                     has(line, "no systemd here"));

    // A window that is not there: a usage error, before anything else.
    Options gone = o;
    gone.window = root + "/nowhere/nexus.exe";
    Result g;
    CHECK(run(ctx, gone, ports, g) == kExitUsage && has(joined(g.err), "no such file"));

    stopServer(ctx.serverDir + "/current/bin/nexus-server", ctx.serverDir, f);
    if (failures == 0) removeAll(root);
    return failures ? 1 : 0;
}

// The Mock provider end to end (docs/mock.md, "The Mock provider"): setup with --harness mock and
// --auto-sign-in, then a client over the real link on loopback, as a window: the primary Mock AI signs in through the
// real path (a claim, the runner starting `nexus server mock-signin`, its URL handed over through nexus-signin-open,
// the receipt, the hub's probe) and answers a prompt; then a second Mock AI, Ada, on a second Mock account (mock2,
// shown as mock2@localhost), signs in and answers in its own session, each reply naming its AI. No account, no
// network past loopback, nothing outside the test's directory.
namespace mock = nexus::mock;
namespace sync = nexus::sync;
using nexus::EntryKind;

const sync::SessionView* sessionOf(mock::Client& c, const std::string& ai) { return c.session->state().first(ai); }

bool replied(mock::Client& c, const std::string& ai, const std::string& text) {
    const sync::SessionView* v = sessionOf(c, ai);
    if (v == nullptr || v->activity != sync::Activity::Idle) return false;
    for (const sync::EntryRef& e : v->entries)
        if (e->kind == EntryKind::AI && e->text.starts_with(text)) return true;
    return false;
}

bool needsSignIn(mock::Client& c, const std::string& ai, const std::string& account) {
    for (const sync::ServerAI& f : c.session->state().ais())
        for (const sync::AccountChoice& a : f.accounts)
            if (f.name == ai && a.name == account) return a.needsSignIn;
    const sync::SessionView* v = sessionOf(c, ai);
    return v == nullptr || !v->info.primaryAccount || v->info.primaryAccount->name != account ||
           v->info.primaryAccount->needsSignIn;
}

// The page's answer to one GET of `url` (http://127.0.0.1:<port>/<path>), as the person's browser fetches it: the
// whole response, or empty when it could not be had.
std::string fetchPage(const std::string& url) {
    const std::string scheme = "http://127.0.0.1:";
    if (!url.starts_with(scheme)) return {};
    const std::size_t slash = url.find('/', scheme.size());
    if (slash == std::string::npos) return {};
    const int port = std::atoi(url.substr(scheme.size(), slash - scheme.size()).c_str());
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return {};
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<std::uint16_t>(port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    std::string answer;
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) == 0) {
        const std::string request = "GET " + url.substr(slash) + " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
        if (::send(fd, request.data(), request.size(), 0) == static_cast<ssize_t>(request.size())) {
            char buf[4096];
            for (ssize_t n; (n = ::read(fd, buf, sizeof buf)) > 0;) answer.append(buf, static_cast<std::size_t>(n));
        }
    }
    ::close(fd);
    return answer;
}

// An account no provider refused counts as signed in (Hub::refused_; the owner, 2026-11-30: "Stop false signing in
// please. That's the bug."), and the Mock's driver never refuses: no card asks. The person signs in all the same by
// choosing the account (the claim names the session and the account), and the hub's receipt says it is enrolled.
// `browse`: this window opens the page the flow hands it, as a window's browser on the server's machine does, and the
// first fetch signs in (--auto); without it nothing fetches the page and the helper signs in by itself after
// kMockAutoMs (an unattended run: setup_functional_mock_unattended).
void signIn(mock::Client& c, const std::string& ai, const std::string& account, const std::string& receipt,
            bool browse) {
    const sync::SessionView* v = sessionOf(c, ai);
    CHECK(v != nullptr && !needsSignIn(c, ai, account));
    if (v == nullptr) return;
    sync::Action claim;
    claim.kind = sync::ActionKind::SignInClaim;
    claim.session = v->id;
    claim.account = account;
    claim.text = "mocktest" + account;
    c.session->add(claim);
    std::string why;
    if (browse) {
        // The flow's URL, handed to this window alone (the claim's), and the page it opens: signed in, as mock2@localhost.
        std::string url;
        std::uint64_t flow = 0;
        const bool offered = c.until([&] {
            for (const sync::SignInOffer& o : c.session->state().offers())
                if (o.account == account && o.opener == claim.text && !o.url.empty()) {
                    url = std::string(o.url.bytes());
                    flow = o.id;
                }
            return !url.empty();
        }, 30, &why);
        if (!offered) std::fprintf(stderr, "mock: no sign-in page offered for %s: %s\n", account.c_str(), why.c_str());
        CHECK(offered);
        CHECK(url.starts_with("http://127.0.0.1:") && has(url, "/nexus-signin/"));
        sync::Action opened;
        opened.kind = sync::ActionKind::SignInOpened;
        opened.request = flow;
        opened.text = claim.text;
        c.session->add(opened);
        const std::string page = fetchPage(url);
        CHECK(page.starts_with("HTTP/1.1 200") && has(page, nexus::accounts::mockAddress(account)));
    }
    const bool in = c.until([&] { return read(receipt) == "mock\n" && !needsSignIn(c, ai, account); }, 30, &why);
    if (!in) std::fprintf(stderr, "mock: %s did not sign in to %s: %s\n", ai.c_str(), account.c_str(), why.c_str());
    CHECK(in);
}

void prompt(mock::Client& c, const std::string& ai, const std::string& text) {
    const sync::SessionView* v = sessionOf(c, ai);
    CHECK(v != nullptr);
    if (v == nullptr) return;
    sync::Action send;
    send.kind = sync::ActionKind::Send;
    send.session = v->id;
    send.text = text;
    c.session->add(send);
}

int mockRun(const std::string& program, const std::string& root, bool browse) {
    const auto began = std::chrono::steady_clock::now();
    // Each phase's time on standard output, so a slow run says where its time went (CI shows a failing test's output).
    const auto mark = [&](const char* phase) {
        std::printf("setup_functional mock: %s at %.2f s\n", phase,
                    std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count());
        std::fflush(stdout);
    };
    removeAll(root);
    fs::create_directories(root);
    const std::string home = root + "/home";
    fs::create_directories(home);
    ::setenv("HOME", home.c_str(), 1);
    Context ctx;
    ctx.home = home;
    ctx.serverDir = root + "/srv";
    ctx.self = makeTree(program, root);
    ctx.path = "/usr/bin:/bin";
    ctx.macos = kMac;
    ctx.cores = 2;
    Fakes f;
    f.root = root;
    Ports ports = fakePorts(ctx, f, ctx.serverDir);
    Options o;
    o.harness = "mock";
    o.account = "mock";
    o.autoSignIn = true;
    o.workspace = root + "/work";
    Result r;
    mark("tree made");
    const int code = run(ctx, o, ports, r);
    mark("setup ran");
    std::fprintf(stderr, "mock run:\n%s%s", joined(r.out).c_str(), joined(r.err).c_str());
    CHECK(code == kExitOk);
    CHECK(has(joined(r.out), "tab: Mock (no name given)"));
    const std::string bin = ctx.serverDir + "/current/bin/nexus-server";
    const std::string drivers = read(ctx.serverDir + "/drivers");
    CHECK(has(drivers, "primary mock mock " + root + "/work\n"));
    CHECK(has(drivers, "signin mock [\"" + bin + "\",\"mock-signin\",\"--auto\"]\n"));
    // The Mock is served only where the server's config turns it on (docs/mock.md): setup writes the line.
    CHECK(has(read(ctx.serverDir + "/config"), "mock-provider on\n"));
    if (code != kExitOk) return 1;

    mock::Client c;
    std::string why;
    const std::string command = "/usr/bin/env HOME=" + home + " " + bin + " new --dir " + ctx.serverDir;
    if (!c.connect(command, "mock-provider-test", &why)) {
        std::fprintf(stderr, "mock: cannot connect: %s\n", why.c_str());
        stopServer(bin, ctx.serverDir, f);
        return 1;
    }
    const std::string primary = "@primary";
    CHECK(c.until([&] { return c.session->state().aisKnown() && sessionOf(c, primary) != nullptr; }, 30, &why));
    mark("connected");
    // The primary Mock AI: no card (its driver has its login), a prompt, its reply naming it and the prompt. A Mock
    // reply streams for about 3 s (mockScript: a word every 20 ms), so the second AI is added, signed in and prompted
    // while it streams, and the two replies are waited for together (until 2026-12-04 one after the other: 6 s).
    CHECK(!needsSignIn(c, primary, "mock"));
    prompt(c, primary, "hello mock");

    // A second Mock account and a second Mock AI on it: its own sign-in, its own session, its own reply.
    const auto act = [&](sync::ActionKind kind, const std::string& ai, const std::string& text, const std::string& account) {
        sync::Action a;
        a.kind = kind;
        a.aiName = ai;
        a.text = text;
        a.account = account;
        c.session->add(a);
    };
    act(sync::ActionKind::AddAccount, "", "mock", "mock2");
    act(sync::ActionKind::AddAI, "Ada", "", "");
    act(sync::ActionKind::LinkAccount, "Ada", "", "mock2");
    act(sync::ActionKind::SetDefault, "Ada", "", "mock2");
    act(sync::ActionKind::Ensure, "Ada", "", "");
    CHECK(c.until([&] { return sessionOf(c, "Ada") != nullptr && sessionOf(c, "Ada")->info.account == "mock2"; }, 30,
                  &why));
    bool shown = false;
    for (const sync::ServerAI& ai : c.session->state().ais())
        for (const sync::AccountChoice& a : ai.accounts)
            shown = shown || (ai.name == "Ada" && a.name == "mock2" && a.email == "mock2@localhost");
    CHECK(shown);
    mark("Ada added");
    signIn(c, "Ada", "mock2", home + "/.nexus/server/harness/mock/mock2/.nexus-enrolled", browse);
    mark("Ada signed in");
    prompt(c, "Ada", "hello Ada");
    CHECK(c.until([&] { return replied(c, primary, "**Mock** (Mock) heard: hello mock\n\n"); }, 30, &why));
    mark("the primary answered");
    CHECK(c.until([&] { return replied(c, "Ada", "**Ada** (Mock) heard: hello Ada\n\n"); }, 30, &why));
    mark("Ada answered");
    // Each reply in its own session alone.
    CHECK(!replied(c, primary, "**Ada**") && !replied(c, "Ada", "**Mock**"));
    // The receipts the hub checks, and nothing more: no credential anywhere.
    CHECK(read(home + "/.nexus/server/harness/mock/mock2/.nexus-enrolled") == "mock\n");
    if (failures != 0) std::fprintf(stderr, "--- server log ---\n%s\n", read(ctx.serverDir + "/server.log").c_str());
    c.close();
    mark("closed");
    stopServer(bin, ctx.serverDir, f);
    mark("stopped");
    if (failures == 0) removeAll(root);
    return failures ? 1 : 0;
}

// The fenced shell blocks of docs/setup.md: every command there exists. A nexus command runs (setup with --dry-run,
// each with --dir an empty directory) from the real program, in a HOME of the test's own; any other command must be one of the
// prerequisites the page installs (so a new command here is a decision, made in this list).
int docs(const std::string& program, const std::string& page, const std::string& root) {
    removeAll(root);
    fs::create_directories(root + "/home");
    ::setenv("HOME", (root + "/home").c_str(), 1);
    static const std::set<std::string> known = {
        "xcode-select", "xcrun", "xcodebuild", "brew", "/bin/bash", "curl", "git", "cd", "cmake", "export", "sudo",
        "mkdir", "source"};
    std::istringstream in(read(page));
    bool inBlock = false, fenced = false;
    int nexusLines = 0, lines = 0;
    for (std::string line; std::getline(in, line);) {
        const auto indent = line.find_first_not_of(' ');
        const std::string bare = indent == std::string::npos ? std::string() : line.substr(indent);
        if (bare.rfind("```", 0) == 0) {
            if (!inBlock) {
                inBlock = true;
                fenced = bare == "```sh" || bare == "```bash";
            } else {
                inBlock = fenced = false;
            }
            continue;
        }
        if (!fenced) continue;
        const auto start = line.find_first_not_of(' ');
        if (start == std::string::npos || line[start] == '#') continue;
        ++lines;
        std::istringstream words(line.substr(start));
        std::vector<std::string> w;
        for (std::string word; words >> word;) {
            if (word == "#") break;
            w.push_back(word);
        }
        if (w.empty()) continue;
        // A nexus command: build/nexus-server <verb> ..., nexus-server <verb> ..., nexus server <verb> ...
        std::size_t verb = 0;
        const std::string tail = "nexus-server";
        if (w[0].size() >= tail.size() && w[0].compare(w[0].size() - tail.size(), tail.size(), tail) == 0) verb = 1;
        else if ((w[0] == "nexus" || w[0] == "build/nexus" || has(w[0], "Nexus.app/Contents/MacOS/Nexus")) &&
                 w.size() > 1 && w[1] == "server")
            verb = 2;
        if (verb != 0 && verb < w.size()) {
            ++nexusLines;
            std::vector<std::string> args(w.begin() + static_cast<long>(verb), w.end());
            const bool setupVerb = args[0] == "setup";
            // --window names the Windows build's nexus.exe, which inside WSL setup requires to exist (a usage error
            // when it does not). The page's path is where a person's Windows build sits, never on a CI runner: a
            // stand-in file of the test's own takes its place, so the command is checked the same on every host. Before
            // 2026-12-04 every linux job that landed on captain (Linux inside WSL2) failed here, exit 2.
            for (std::size_t i = 1; i + 1 < args.size(); ++i) {
                if (args[i] != "--window") continue;
                const std::string standIn = root + "/window/" + fs::path(args[i + 1]).filename().string();
                write(standIn, "a stand-in for the Windows build's nexus.exe\n");
                args[i + 1] = standIn;
            }
            if (setupVerb) args.push_back("--dry-run");
            args.insert(args.end(), {"--dir", root + "/srv"});
            std::string cmd = "'" + program + "' server";
            for (const std::string& a : args) cmd += " '" + a + "'";
            cmd += " 2>&1";
            std::string said;
            int status = -1;
            if (std::FILE* pipe = ::popen(cmd.c_str(), "r")) {
                char buf[4096];
                for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, pipe)) > 0;) said.append(buf, n);
                status = ::pclose(pipe);
            }
            const int exit = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            // setup's dry run may find a prerequisite missing on this machine (4), or this machine's own server
            // loaded under the login item's name (3, "another server's"), or (macOS) a run outside a desktop session
            // (3, "desktop session"), or (Linux) no systemd user manager for the login item (3, a runner started as a
            // service, or a container); never a usage error or another refusal. The --window line's Windows build is
            // the stand-in above on every host, so a usage error about it is a real one.
            const bool ok = setupVerb ? (exit == kExitOk || exit == kExitMissing ||
                                         (exit == kExitRefused && (has(said, "another server's") ||
                                                                   has(said, "desktop session") ||
                                                                   has(said, "no systemd user manager"))))
                                      : exit == 0 || exit == 1;   // a verb that ran (1: no server in that directory)
            if (!ok) std::fprintf(stderr, "%s", said.c_str());
            if (!ok) std::fprintf(stderr, "docs/setup.md: `%s` exited %d\n", line.c_str(), exit);
            CHECK(ok);
            continue;
        }
        std::string first = w[0];
        if (first.find('=') != std::string::npos && first.front() != '/') {   // VAR=value command
            if (w.size() < 2) continue;
            first = w[1];
        }
        if (!known.count(first)) std::fprintf(stderr, "docs/setup.md: `%s`: `%s` is not a known command\n", line.c_str(),
                                              first.c_str());
        CHECK(known.count(first) == 1);
    }
    CHECK(nexusLines >= 2);
    CHECK(lines >= 5);
    // The installing AI is asked its name, from what it knows or by asking its person, and told the default plainly:
    // its harness's product (docs/accounts.md, "An AI's name").
    const std::string text = read(page);
    CHECK(has(text, "#### About you") && has(text, "If you go by a name with this person, pass it with `--name NAME`"));
    CHECK(has(text, "If you do not, pass nothing, and your tab is named for your harness: Claude, ChatGPT,\n  Gemini, "
                    "Grok or Muse."));
    CHECK(has(text, "ask them, then pass the answer"));
    if (failures == 0) removeAll(root);
    return failures ? 1 : 0;
}

// A Linux build with the window, in the default directory under the test's HOME: beside the server's login item, the
// window's unit is written and registered, GNOME's shortcut for Alt-backtick runs `nexus --toggle` (gsettings, faked
// as a small store), GNOME's own use of the key is taken, and the person's step names the key. A second run changes
// nothing and sets nothing. A desktop without GNOME's settings gets the line to bind instead.
int window(const std::string& program, const std::string& root) {
    removeAll(root);
    fs::create_directories(root);
    const std::string home = root + "/home";
    fs::create_directories(home);
    ::setenv("HOME", home.c_str(), 1);
    Context ctx;
    ctx.home = home;
    ctx.serverDir = home + "/.nexus/server";
    ctx.self = makeTree(program, root);
    ctx.path = "/usr/bin:/bin";
    ctx.macos = false;
    ctx.window = true;
    ctx.cores = 2;
    const std::string unitFile = home + "/.config/systemd/user/" + kWindowUnitName;
    const std::string toggle = ctx.serverDir + "/current/bin/nexus --toggle";

    Fakes f;
    f.root = root;
    Ports base = fakePorts(ctx, f, ctx.serverDir);
    Ports ports = base;
    bool gnome = true;
    int sets = 0, windowRegistered = 0;
    std::map<std::string, std::string> settings = {
        {"org.gnome.settings-daemon.plugins.media-keys custom-keybindings", "@as []"},
        {"org.gnome.desktop.wm.keybindings switch-group", "['<Super>Above_Tab', '<Alt>Above_Tab']"},
        {"org.gnome.desktop.wm.keybindings cycle-windows", "['<Alt>Escape']"},
    };
    const std::string gsettings = root + "/fake/gsettings";
    const std::string xdgMime = root + "/fake/xdg-mime";
    bool hasXdgMime = true;
    std::string browser = "firefox.desktop";
    ports.which = [&, base](const std::string& name) {
        if (name == "gsettings") return gnome ? gsettings : std::string();
        if (name == "xdg-mime") return hasXdgMime ? xdgMime : std::string();
        return base.which(name);
    };
    ports.run = [&, base](const std::vector<std::string>& argv, const std::string& cwd, bool capture) {
        if (argv[0] == xdgMime) return Run{0, browser.empty() ? std::string() : browser + "\n"};
        if (argv[0] != gsettings) return base.run(argv, cwd, capture);
        const std::string key = argv[2] + " " + argv[3];
        if (argv[1] == "get") {
            const auto it = settings.find(key);
            return Run{0, (it == settings.end() ? std::string("''") : it->second) + "\n"};
        }
        ++sets;
        settings[key] = argv[4];
        return Run{0, ""};
    };
    ports.registerItem = [&, base](const std::string& file, const std::string& name, std::string* why) {
        if (name != kWindowUnitName) return base.registerItem(file, name, why);
        f.order.push_back(name);
        ++windowRegistered;
        if (!fs::exists(file)) {
            *why = "no file " + file;
            return false;
        }
        f.loaded[name] = file;
        return true;
    };

    Options o;
    o.workspace = root + "/work";
    Result r;
    const int code = run(ctx, o, ports, r);
    std::fprintf(stderr, "first run:\n%s%s", joined(r.out).c_str(), joined(r.err).c_str());
    CHECK(code == kExitOk);
    CHECK(f.registered == 1 && windowRegistered == 1);
    // The server's login item before the window's: one that does not load still leaves a server running.
    CHECK((f.order == std::vector<std::string>{
        supervision::serviceUnitPaths(ctx.serverDir, home, home + "/.nexus/server").systemdUnitName + ".service",
        kWindowUnitName}));
    CHECK(read(unitFile) == windowUnit(ctx.serverDir + "/current/bin/nexus", home, ctx.path));
    CHECK(has(read(unitFile), "ConditionEnvironment=WAYLAND_DISPLAY") &&
          has(read(unitFile), "WantedBy=graphical-session.target"));
    const std::string keySchema = "org.gnome.settings-daemon.plugins.media-keys.custom-keybinding:"
                                  "/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/nexus/";
    CHECK(settings[keySchema + " command"] == "'" + toggle + "'");
    CHECK(settings[keySchema + " binding"] == "'<Alt>grave'");
    CHECK(settings["org.gnome.settings-daemon.plugins.media-keys custom-keybindings"] ==
          "['/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/nexus/']");
    CHECK(settings["org.gnome.desktop.wm.keybindings switch-group"] == "['<Super>Above_Tab']");
    CHECK(settings["org.gnome.desktop.wm.keybindings cycle-windows"] == "@as []");   // Alt-Escape is the stop key
    CHECK(sets == 6);
    CHECK(has(joined(r.out), "next: press Alt-`"));
    // Every desktop binding setup takes prints the line that undoes it (audit 2026-12-04 #5: GNOME's cycle-windows was
    // emptied with none), and each line, run as a shell would split it, gives GNOME back exactly the list it had.
    std::vector<std::string> taken, undos;
    for (const std::string& line : r.out) {
        if (line.rfind("took ", 0) == 0) taken.push_back(line);
        if (line.rfind("hotkey: to give ", 0) == 0 && has(line, " back to GNOME, run: ")) undos.push_back(line);
    }
    CHECK(taken.size() == 2 && undos.size() == taken.size());
    CHECK(has(joined(undos), "to give Alt-` back to GNOME, run: gsettings set org.gnome.desktop.wm.keybindings "
                             "switch-group "));
    CHECK(has(joined(undos), "to give Alt-Escape back to GNOME, run: gsettings set org.gnome.desktop.wm.keybindings "
                             "cycle-windows "));
    {
        auto restored = settings;
        for (const std::string& line : undos) {
            for (const auto& argv : shellCommands(line.substr(line.find(" run: ") + 6))) {
                CHECK(argv.size() == 5 && argv[0] == "gsettings" && argv[1] == "set");
                if (argv.size() == 5) restored[argv[2] + " " + argv[3]] = argv[4];
            }
        }
        CHECK(restored["org.gnome.desktop.wm.keybindings switch-group"] == "['<Super>Above_Tab', '<Alt>Above_Tab']");
        CHECK(restored["org.gnome.desktop.wm.keybindings cycle-windows"] == "['<Alt>Escape']");
    }

    // The second run: nothing registered, nothing set, every file as it was.
    const auto before = snapshot(ctx.serverDir);
    const auto homeBefore = snapshot(home + "/.config");
    Result again;
    CHECK(run(ctx, o, ports, again) == kExitOk);
    std::fprintf(stderr, "second run:\n%s%s", joined(again.out).c_str(), joined(again.err).c_str());
    CHECK(f.registered == 1 && windowRegistered == 1 && sets == 6);
    CHECK(!has(joined(again.out), "back to GNOME"));   // nothing taken, nothing to undo
    CHECK(sameSnapshot(snapshot(ctx.serverDir), before));
    CHECK(snapshot(home + "/.config") == homeBefore);

    // A shortcut list that holds others keeps them.
    settings["org.gnome.settings-daemon.plugins.media-keys custom-keybindings"] = "['/other/']";
    Result third;
    CHECK(run(ctx, o, ports, third) == kExitOk);
    CHECK(settings["org.gnome.settings-daemon.plugins.media-keys custom-keybindings"] ==
          "['/other/', '/org/gnome/settings-daemon/plugins/media-keys/custom-keybindings/nexus/']");

    // Another desktop: no gsettings, so the line to bind, and nothing set.
    gnome = false;
    const int setsBefore = sets;
    Result other;
    CHECK(run(ctx, o, ports, other) == kExitOk);
    CHECK(sets == setsBefore);
    CHECK(has(joined(other.out), "hotkey: bind Alt-`") && has(joined(other.out), toggle));

    // A desktop that names itself gets its own line, and GNOME's settings are left alone even where they answer (sway
    // and GNOME on one machine): sway's bindsym, Hyprland's bind, KDE's settings.
    gnome = true;
    for (const auto& [name, line] : std::vector<std::pair<std::string, std::string>>{
             {"sway", "bindsym Mod1+grave exec " + toggle},
             {"Hyprland", "bind = ALT, grave, exec, " + toggle},
             {"GNOME-like:Hyprland", "bind = ALT, grave, exec, " + toggle},
             {"Hyprland:KDE", "bind = ALT, grave, exec, " + toggle},
             {"sway:GNOME", "bindsym Mod1+grave exec " + toggle},
             {"KDE-like", "your desktop's keyboard shortcuts"},
             {"KDE", "Keyboard, Shortcuts"}}) {
        ctx.desktop = name;
        Result named;
        CHECK(run(ctx, o, ports, named) == kExitOk);
        CHECK(sets == setsBefore);
        if (!has(joined(named.out), line)) std::fprintf(stderr, "%s: no line %s in\n%s", name.c_str(), line.c_str(),
                                                        joined(named.out).c_str());
        CHECK(has(joined(named.out), line));
        // sway's own config copied first where there is none: a file of that one line would be all of sway's config.
        if (name == "sway") CHECK(has(joined(named.out), "cp /etc/sway/config ~/.config/sway/config"));
    }
    // GNOME by name binds as before (Ubuntu says "ubuntu:GNOME").
    ctx.desktop = "ubuntu:GNOME";
    Result ubuntu;
    CHECK(run(ctx, o, ports, ubuntu) == kExitOk);
    CHECK(sets == setsBefore && !has(joined(ubuntu.out), "bindsym") && !has(joined(ubuntu.out), "keyboard shortcuts"));
    CHECK(!has(joined(ubuntu.out), "browser:"));

    // No default browser (a lean desktop: xdg-mime answers nothing): said, with the line that fixes it; no xdg-mime at
    // all: xdg-utils named.
    browser.clear();
    Result noBrowser;
    CHECK(run(ctx, o, ports, noBrowser) == kExitOk);
    CHECK(has(joined(noBrowser.out), "browser: this desktop has no default web browser") &&
          has(joined(noBrowser.out), "xdg-settings set default-web-browser"));
    hasXdgMime = false;
    Result noMime;
    CHECK(run(ctx, o, ports, noMime) == kExitOk);
    CHECK(has(joined(noMime.out), "browser: xdg-open is missing (sudo apt install xdg-utils)"));

    // --no-login-item (no systemd user manager): the window's login item is left out and nothing else. GNOME's
    // shortcut is still bound and the browser still checked, since a window started by hand needs both (the cold
    // Linux run, 2026-12-02: with both inside the login item's block, Alt-` did nothing).
    hasXdgMime = true;
    ctx.desktop.clear();
    settings = {
        {"org.gnome.settings-daemon.plugins.media-keys custom-keybindings", "@as []"},
        {"org.gnome.desktop.wm.keybindings switch-group", "['<Super>Alt_Tab']"},
        {"org.gnome.desktop.wm.keybindings cycle-windows", "@as []"},
    };
    const int registeredBefore = windowRegistered;
    Options manual = o;
    manual.loginItem = false;
    Result noItem;
    CHECK(run(ctx, manual, ports, noItem) == kExitOk);
    std::fprintf(stderr, "--no-login-item:\n%s%s", joined(noItem.out).c_str(), joined(noItem.err).c_str());
    CHECK(windowRegistered == registeredBefore);
    CHECK(settings[keySchema + " command"] == "'" + toggle + "'");
    CHECK(settings[keySchema + " binding"] == "'<Alt>grave'");
    CHECK(has(joined(noItem.out), "browser: this desktop has no default web browser"));
    CHECK(has(joined(noItem.out), "next: run " + ctx.serverDir + "/current/bin/nexus in your desktop session") &&
          has(joined(noItem.out), "press Alt-`"));
    // Another desktop with --no-login-item: its line to bind.
    gnome = false;
    Result noItemOther;
    CHECK(run(ctx, manual, ports, noItemOther) == kExitOk);
    CHECK(has(joined(noItemOther.out), "hotkey: bind Alt-`") && has(joined(noItemOther.out), toggle));

    stopServer(ctx.serverDir + "/current/bin/nexus-server", ctx.serverDir, f);
    return failures ? 1 : 0;
}

// macOS in the default directory under the test's HOME, where the window has a login item of its own: a dry run says
// it registers both (the server's, then the window's); the server's is registered before the window's, so a window's
// that does not load (launchd's 125 outside the desktop session) still leaves a server serving; a second run then
// registers only the window's. launchctl is faked throughout.
int macWindow(const std::string& program, const std::string& root) {
    removeAll(root);
    fs::create_directories(root);
    const std::string home = root + "/home";
    fs::create_directories(home);
    ::setenv("HOME", home.c_str(), 1);
    Context ctx;
    ctx.home = home;
    ctx.serverDir = home + "/.nexus/server";   // the default: the window's login item is setup's
    ctx.self = makeTree(program, root);
    ctx.path = "/usr/bin:/bin";
    ctx.macos = true;
    ctx.cores = 2;
    const std::string clientLabel = "com.robotgamedevelopers.nexus-client";
    const std::string clientFile = home + "/Library/LaunchAgents/" + clientLabel + ".plist";
    const auto unit = supervision::serviceUnitPaths(ctx.serverDir, home, home + "/.nexus/server");

    Fakes f;
    f.root = root;
    Ports base = fakePorts(ctx, f, ctx.serverDir);
    Ports ports = base;
    bool windowLoads = false;
    ports.registerItem = [&, base](const std::string& file, const std::string& name, std::string* why) {
        if (name != clientLabel) return base.registerItem(file, name, why);
        f.order.push_back(name);
        if (!windowLoads) {
            *why = "launchctl bootstrap gui/501 " + file + ": Bootstrap failed: 125: Domain does not support specified "
                   "action";
            return false;
        }
        f.loaded[name] = file;
        return true;
    };

    // The dry run: both registrations said, the server's first; nothing written.
    Options o;
    o.workspace = root + "/work";
    Options dry = o;
    dry.dryRun = true;
    Result d;
    const int dcode = run(ctx, dry, ports, d);
    std::fprintf(stderr, "dry run:\n%s%s", joined(d.out).c_str(), joined(d.err).c_str());
    CHECK(dcode == kExitOk);
    std::size_t serverLine = d.out.size(), windowLine = d.out.size();
    for (std::size_t i = 0; i < d.out.size(); ++i) {
        if (d.out[i] == "would: register " + unit.launchdLabel + " with the service manager and start it") serverLine = i;
        if (d.out[i].rfind("would: register the window's login item " + clientLabel, 0) == 0) windowLine = i;
    }
    CHECK(serverLine < d.out.size() && windowLine < d.out.size() && serverLine < windowLine);
    CHECK(has(joined(d.out), "would: write the window's login item " + clientFile));
    CHECK(f.registered == 0 && f.order.empty() && !fs::exists(clientFile) && !fs::exists(ctx.serverDir + "/builds"));

    // The window's login item does not load: setup fails, saying so, and the server registered before it serves.
    Result r;
    const int code = run(ctx, o, ports, r);
    std::fprintf(stderr, "first run:\n%s%s", joined(r.out).c_str(), joined(r.err).c_str());
    CHECK(code == kExitFailed && has(joined(r.err), "the window's login item did not load"));
    CHECK((f.order == std::vector<std::string>{unit.launchdLabel, clientLabel}));
    CHECK(f.sessionAsked >= 2);
    ServerSeen seen = ports.status();
    for (int i = 0; i < 300 && !seen.serving; ++i) {
        ::usleep(100'000);
        seen = ports.status();
    }
    CHECK(seen.serving);

    // Run again where it loads: only the window's is registered, and setup is done.
    windowLoads = true;
    Result again;
    const int code2 = run(ctx, o, ports, again);
    std::fprintf(stderr, "second run:\n%s%s", joined(again.out).c_str(), joined(again.err).c_str());
    CHECK(code2 == kExitOk);
    CHECK((f.order == std::vector<std::string>{unit.launchdLabel, clientLabel, clientLabel}));
    CHECK(has(joined(again.out), "loaded the window's login item") && has(joined(again.out), "SERVING: build "));
    CHECK(has(read(clientFile), "<key>AssociatedBundleIdentifiers</key>\n    <string>com.robotgamedevelopers.nexus</string>"));

    stopServer(ctx.serverDir + "/current/bin/nexus-server", ctx.serverDir, f);
    if (failures == 0) removeAll(root);
    return failures ? 1 : 0;
}

} // namespace

int main(int argc, char** argv) {
    const std::string which = argc > 1 ? argv[1] : "";
    // The server's socket lives in the test's directory, and a build tree's path can be longer than a Unix socket's
    // address holds, so the test works in a short directory of its own (nexus::socketTempRoot: /tmp, or a CI runner's
    // own short TMPDIR), named after the one it was given.
    const std::string under = nexus::socketTempRoot();
    std::string pattern = under + "/nexus-" + (argc > 1 ? which : std::string("setup")) + "-XXXXXX";
    if (::mkdtemp(pattern.data()) == nullptr) {
        std::fprintf(stderr, "setup_functional: cannot make a directory under %s: %s\n", under.c_str(), std::strerror(errno));
        return 1;
    }
    if (which == "first" && argc == 4) return first(argv[2], pattern);
    if (which == "docs" && argc == 5) return docs(argv[2], argv[3], pattern);
    if (which == "window" && argc == 4) return window(argv[2], pattern);
    if (which == "wsl" && argc == 4) return wslRun(argv[2], pattern);
    if (which == "macwindow" && argc == 4) return macWindow(argv[2], pattern);
    if (which == "mock" && argc == 4) return mockRun(argv[2], pattern, true);
    if (which == "mock_unattended" && argc == 4) return mockRun(argv[2], pattern, false);
    std::fprintf(stderr, "usage: setup_functional first <program> <dir> | window <program> <dir> | wsl <program> <dir> | mock <program> <dir> | "
                         "mock_unattended <program> <dir> | "
                         "macwindow <program> <dir> | docs <program> <setup.md> <dir>\n");
    return 2;
}
