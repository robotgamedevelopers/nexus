// Functional tests of install's canary with real drivers and real helpers (server/ai_check.h canaryAt, the whole of
// server.cpp canaryReadiness but reading the config, through install::Engine): two builds placed under a server directory of the test's own (in its working directory; never
// ~/.nexus), each with its own verified Claude helper (bin/nexus-claude-auth, a small script) and its own Claude driver
// (drivers/fake-claude, a script that does what drivers/claude/src/check.ts does with --verified-helper: it runs the
// helper's `settings` read, and with no helper falls back to the account's legacy token, as account.ts readAccount
// does). The engine's other ports (the service manager, the process table, the control socket, the handover) are fakes
// that swap in place, as install_test's. Real processes, so functional; no network, no outside service, no socket.
//
// The studio, 2026-12-08: an install run by the target's own program held the build before's helper to the target's
// digest, refused it, and checked that build's Claude AIs without their verified login; run by the build before's
// program it would have done the same to the target's, and a target whose helper cannot read Claude's settings would
// have been kept.
//
// Usage: install_canary_functional <group>   (differs, broken, refused, before_refused, program_helper)

#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "driver/protocol.h"
#include "server/ai_check.h"
#include "accounts/registry.h"
#include "server/build_manifest.h"
#include "server/install.h"
#include "server/sha256.h"

namespace fs = std::filesystem;
using namespace nexus;
using namespace nexus::server;
using namespace nexus::server::install;

namespace {

int gChecks = 0;

#define CHECK(cond)                                                                                       \
    do {                                                                                                  \
        ++gChecks;                                                                                        \
        if (!(cond)) {                                                                                    \
            std::fprintf(stderr, "install_canary_functional FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                                 \
        }                                                                                                 \
    } while (0)

bool has(const std::vector<std::string>& lines, const std::string& part) {
    for (const std::string& l : lines)
        if (l.find(part) != std::string::npos) return true;
    return false;
}

std::string readAll(const std::string& path) {
    std::ifstream in(path);
    std::ostringstream all;
    all << in.rdbuf();
    return all.str();
}

std::vector<std::string> linesOf(const std::string& path) {
    std::vector<std::string> out;
    std::istringstream in(readAll(path));
    for (std::string l; std::getline(in, l);) out.push_back(l);
    return out;
}

void dump(const char* what, const std::vector<std::string>& lines) {
    for (const std::string& l : lines) std::fprintf(stderr, "  %s: %s\n", what, l.c_str());
}

// A helper script: logs `<verb> <label>` to <work>/helper.log; its `settings` read exits `settingsExit`.
std::string helperScript(const std::string& work, const std::string& label, int settingsExit) {
    return "#!/bin/sh\necho \"$1 " + label + "\" >> '" + work + "/helper.log'\n"
           "if [ \"$1\" = settings ]; then exit " + std::to_string(settingsExit) + "; fi\nexit 0\n";
}

// The Claude driver's --check as check.ts does it, as a script: its arguments logged to <work>/driver.log, then with
// --verified-helper the helper's `settings --claude <cli>` read (0 ready; 17 the settings unread; else the helper
// failed), and without it the account's legacy token (<work>/accounts/<account>/oauth-token) or no login.
std::string driverScript(const std::string& work) {
    const std::string hello = "{\"kind\":\"hello\",\"protocol\":" + std::to_string(driver::kProtocolVersion) +
                              ",\"harness\":\"claude\",\"features\":[\"limit\",\"check\"]}";
    return "#!/bin/sh\n"
           "echo \"$*\" >> '" + work + "/driver.log'\n"
           "helper=; claude=; account=\n"
           "while [ $# -gt 0 ]; do\n"
           "  case \"$1\" in\n"
           "    --verified-helper) helper=\"$2\"; shift ;;\n"
           "    --auth-claude) claude=\"$2\"; shift ;;\n"
           "    --account) account=\"$2\"; shift ;;\n"
           "  esac\n"
           "  shift\n"
           "done\n"
           "echo '" + hello + "'\n"
           "if [ -n \"$helper\" ]; then\n"
           "  \"$helper\" settings --claude \"$claude\"\n"
           "  st=$?\n"
           "  if [ $st -eq 0 ]; then echo '{\"kind\":\"ready\"}'; exit 0; fi\n"
           "  if [ $st -eq 17 ]; then\n"
           "    echo \"{\\\"kind\\\":\\\"error\\\",\\\"cause\\\":\\\"the Claude executable $claude's OAuth settings could "
           "not be read, so nexus could not renew $account's login on it\\\",\\\"fix\\\":\\\"install a Claude Code whose "
           "login nexus can renew\\\",\\\"code\\\":\\\"other\\\",\\\"check\\\":\\\"harness\\\"}\"\n"
           "    exit 0\n"
           "  fi\n"
           "  echo \"{\\\"kind\\\":\\\"error\\\",\\\"cause\\\":\\\"the credential broker $helper exited with status "
           "$st\\\",\\\"fix\\\":\\\"update nexus\\\",\\\"code\\\":\\\"other\\\",\\\"check\\\":\\\"harness\\\"}\"\n"
           "  exit 0\n"
           "fi\n"
           "if [ -f '" + work + "/accounts/'\"$account\"'/oauth-token' ]; then echo '{\"kind\":\"ready\"}'; exit 0; fi\n"
           "echo \"{\\\"kind\\\":\\\"error\\\",\\\"cause\\\":\\\"the account $account is not logged in\\\",\\\"fix\\\":"
           "\\\"sign in\\\",\\\"code\\\":\\\"no-credential\\\"}\"\n";
}

// Places a build under <work>/builds: its program, its helper (`helperBytes`, as placed) and its driver, the manifest
// listing `listedHelper` for the helper (its bytes as built); the build's name its tree's hash. Returns the hash.
std::string place(const std::string& work, const std::string& helperBytes, const std::string& listedHelper) {
    auto fileEntry = [](const std::string& path, const std::string& bytes) {
        builds::Entry e;
        e.kind = builds::EntryKind::File;
        e.path = path;
        e.exec = true;
        e.size = bytes.size();
        e.sha = sha256Hex(bytes);
        return e;
    };
    auto dirEntry = [](const std::string& path) {
        builds::Entry e;
        e.kind = builds::EntryKind::Dir;
        e.path = path;
        return e;
    };
    const std::string program = "#!/bin/sh\nexit 0\n";
    const std::string driver = driverScript(work);
    std::vector<builds::Entry> entries{dirEntry("bin"), fileEntry("bin/nexus-claude-auth", listedHelper),
                                       fileEntry("bin/nexus-server", program), dirEntry("drivers"),
                                       fileEntry("drivers/fake-claude", driver)};
    builds::Manifest m;
    m.tree = builds::treeHash(entries);
    m.entries = entries;
    const std::string root = work + "/builds/" + m.tree;
    fs::create_directories(root + "/bin");
    fs::create_directories(root + "/drivers");
    std::ofstream(root + "/manifest", std::ios::binary) << builds::manifestText(m);
    auto write = [](const std::string& path, const std::string& bytes) {
        std::ofstream(path, std::ios::binary | std::ios::trunc) << bytes;
        ::chmod(path.c_str(), 0755);
    };
    write(root + "/bin/nexus-server", program);
    write(root + "/bin/nexus-claude-auth", helperBytes);
    write(root + "/drivers/fake-claude", driver);
    return m.tree;
}

// The files as they are, but every place ordinary to macOS privacy: the test's working directory may be on any volume,
// and the privacy check is not what is tested here (ai_health_test's is).
struct OrdinaryFiles final : health::FileLook {
    int listable(const std::string& dir) override { return health::realFiles().listable(dir); }
    int executable(const std::string& path) override { return health::realFiles().executable(path); }
    health::Place place(const std::string&) override { return health::Place::Ordinary; }
    health::Grant privacy(const std::string&, health::Place) override { return health::Grant::Granted; }
    bool mac() const override { return false; }
};

// The server directory, as `nexus-server install` reads it (canaryAt, server.cpp canaryReadiness's one call): its
// nexus-config (accounts.json, ais.json), its drivers file, and the logins: one AI, stella, on a verified Claude
// account (an email configured) signed in with a verified grant of test values (accounts/claude-main, 0700, its
// verified-claude.json 0600).
struct Server {
    std::string work;
    health::CheckPlace place;
    ServerSettings settings;
    OrdinaryFiles look;

    explicit Server(const std::string& name) {
        work = fs::absolute(name).lexically_normal().string();
        fs::remove_all(work);
        fs::create_directories(work + "/builds");
        fs::create_directories(work + "/stella");
        fs::create_directories(work + "/nexus-config");
        fs::create_directories(work + "/accounts/claude-main");
        ::chmod((work + "/accounts").c_str(), 0700);
        ::chmod((work + "/accounts/claude-main").c_str(), 0700);
        accounts::Registry registry;
        accounts::Account account;
        account.name = "claude-main";
        account.provider = "claude";
        account.email = "stella@example.test";
        registry.accounts = {account};
        accounts::AI ai;
        ai.name = "stella";
        ai.accounts = {"claude-main"};
        ai.preferred = "claude-main";
        registry.ais = {ai};
        std::ofstream(work + "/nexus-config/accounts.json") << accounts::accountsText(registry);
        std::ofstream(work + "/nexus-config/ais.json") << accounts::aisText(registry);
        std::ofstream(work + "/drivers") << "driver claude " + work + "/current/drivers/fake-claude --account "
                                            "claude-main\nai stella claude " + work + "/stella\n";
        const std::string grant = work + "/accounts/claude-main/verified-claude.json";
        std::ofstream(grant) << "{\"version\":1,\"email\":\"stella@example.test\",\"credential\":{\"accessToken\":"
                                "\"test-access\",\"refreshToken\":\"test-refresh\",\"expiresAt\":4102444800000}}\n";
        ::chmod(grant.c_str(), 0600);
        place = health::CheckPlace{work, work, work + "/drivers", work + "/accounts"};
        settings.machine = "test";
        settings.claude = work + "/claude";
    }
    ~Server() { fs::remove_all(work); }
};

// ---- the engine's other ports: a server under the job that swaps in place ----

constexpr pid_t kJobPid = 10;

struct World {
    std::string build;
    pid_t pid = 100;
    std::vector<std::string> handovers;
};

struct FakeManager final : Manager {
    std::optional<Job> find(std::string*) override {
        return Job{"launchd", "gui/501/com.robotgamedevelopers.nexus-server", true, true, kJobPid, true};
    }
    bool start(std::string*) override { return true; }
};

struct FakeOs final : Os {
    World& w;
    explicit FakeOs(World& world) : w(world) {}
    pid_t parent(pid_t pid) override { return pid == w.pid ? kJobPid : 0; }
    bool alive(pid_t pid) override { return pid == w.pid || pid == kJobPid; }
    std::vector<std::string> args(pid_t pid) override {
        if (pid == kJobPid) return {"/h/.local/bin/nexus-server", "supervise", "--launchd", "--dir", "/srv"};
        return {};
    }
    bool signal(pid_t, int) override { return false; }
};

struct FakeControl final : Control {
    World& w;
    explicit FakeControl(World& world) : w(world) {}
    store::Status status(ServerSeen* out) override {
        *out = ServerSeen{};
        out->serving = true;
        out->build = w.build;
        out->pid = w.pid;
        return store::Status::ok();
    }
    bool processes(Processes* out, bool* known, std::string*) override {
        *known = true;
        out->pid = w.pid;
        out->session = "login";
        return true;
    }
};

// Installs `target` over `before` with the real canary (canaryAt, as `nexus-server install` runs it) on `server`.
Result install(Server& server, const std::string& before, const std::string& target) {
    World w;
    w.build = before;
    FakeManager manager;
    FakeOs os(w);
    FakeControl control(w);
    Options o;
    std::uint64_t t = 0;
    o.now_ms = [t]() mutable { return t += 100; };
    o.sleep_ms = [](std::uint64_t) {};
    o.build_states = [](const std::string&, const char*, std::uint32_t) { return true; };
    o.canary = [&server](const std::string& build, std::vector<AIReady>* ais, std::string* why) {
        return health::canaryAt(server.place, server.settings, build, ais, why, &server.look);
    };
    Engine engine(server.work, server.work, manager, os, control,
                  [&w](const std::string& hash, bool, bool, std::vector<std::string>* out, std::vector<std::string>*) {
                      w.handovers.push_back(hash);
                      w.build = hash;   // a swap: the same process
                      out->push_back("serving " + hash);
                      return 0;
                  },
                  o);
    Result r;
    engine.run(target, r);
    dump("out", r.out);
    dump("err", r.err);
    return r;
}

// The target's helper differs from the build before's (as #1158's did): each build's check runs with its own helper,
// the build before's held to its manifest and the target's to its, and the verified check runs on both. The code before
// held both to the program's own digest: one of them refused, its Claude AI checked without its verified login.
void differs() {
    Server s("install-canary-differs");
    const std::string beforeHelper = helperScript(s.work, "before", 0);
    const std::string targetHelper = helperScript(s.work, "target", 0);
    const std::string before = place(s.work, beforeHelper, beforeHelper);
    const std::string target = place(s.work, targetHelper, targetHelper);
    CHECK(before != target);
    const Result r = install(s, before, target);
    CHECK(r.exit == kExitOk);
    CHECK(has(r.out, "canary: every AI ready before is ready on " + target + " (1 checked"));
    // The driver of each build was given that build's own helper, and each helper read Claude's settings.
    const std::vector<std::string> driverLog = linesOf(s.work + "/driver.log");
    dump("driver", driverLog);
    CHECK(driverLog.size() == 2);
    CHECK(has({driverLog[0]}, "--verified-helper " + s.work + "/builds/" + before + "/bin/nexus-claude-auth"));
    CHECK(has({driverLog[1]}, "--verified-helper " + s.work + "/builds/" + target + "/bin/nexus-claude-auth"));
    CHECK(has({driverLog[1]}, "--account-email stella@example.test"));
    CHECK((linesOf(s.work + "/helper.log") == std::vector<std::string>{"settings before", "settings target"}));
}

// The target's helper cannot read Claude's settings (its `settings` exits 17): the canary's verified check on the
// target fails, and the install rolls back naming stella. The account also has a legacy token, so a check that left
// the verified arguments out (the code before, run by the build before's program) found stella ready and kept it.
void broken() {
    Server s("install-canary-broken");
    std::ofstream(s.work + "/accounts/claude-main/oauth-token") << "legacy\n";
    const std::string beforeHelper = helperScript(s.work, "before", 0);
    const std::string targetHelper = helperScript(s.work, "target", 17);
    const std::string before = place(s.work, beforeHelper, beforeHelper);
    const std::string target = place(s.work, targetHelper, targetHelper);
    const Result r = install(s, before, target);
    CHECK(r.exit == kExitRolledBack);
    CHECK(has(r.err, "not kept: the target stops stella: "));
    CHECK(has(r.err, "OAuth settings could not be read"));
    CHECK((linesOf(s.work + "/helper.log") == std::vector<std::string>{"settings before", "settings target"}));
}

// The target's helper is not the one its manifest lists (changed after placing): refused, never run, and stella is not
// ready on the target, the refusal naming the helper and the build whose manifest it was held to; the install rolls
// back. Never a check without the verified login.
void refused() {
    Server s("install-canary-refused");
    std::ofstream(s.work + "/accounts/claude-main/oauth-token") << "legacy\n";
    const std::string beforeHelper = helperScript(s.work, "before", 0);
    const std::string built = helperScript(s.work, "target", 0);
    const std::string before = place(s.work, beforeHelper, beforeHelper);
    const std::string target = place(s.work, helperScript(s.work, "changed", 0), built);
    const Result r = install(s, before, target);
    CHECK(r.exit == kExitRolledBack);
    CHECK(has(r.err, "not kept: the target stops stella: "));
    CHECK(has(r.err, s.work + "/builds/" + target + "/bin/nexus-claude-auth (sha256 "));
    CHECK(has(r.err, "is not the helper build " + target + "'s manifest lists (sha256 " + sha256Hex(built) + ")"));
    // The refused helper never ran, and the target's driver was never started without its verified login.
    CHECK((linesOf(s.work + "/helper.log") == std::vector<std::string>{"settings before"}));
    CHECK(linesOf(s.work + "/driver.log").size() == 1);
}

// The build before's helper is not the one its manifest lists: its Claude AIs cannot be checked there, and so count as
// not ready before (the target is not held to them). Said, never dropped silently: one line naming the AI, the build
// and why ("not checked before"); the target is still checked with its own helper, and kept.
void beforeRefused() {
    Server s("install-canary-before-refused");
    const std::string built = helperScript(s.work, "before", 0);
    const std::string targetHelper = helperScript(s.work, "target", 0);
    const std::string before = place(s.work, helperScript(s.work, "changed", 0), built);
    const std::string target = place(s.work, targetHelper, targetHelper);
    const Result r = install(s, before, target);
    CHECK(r.exit == kExitOk);
    CHECK(has(r.err, "canary: stella not checked before on " + before + ": " + s.work + "/builds/" + before +
                     "/bin/nexus-claude-auth (sha256 "));
    CHECK(has(r.err, "is not the helper build " + before + "'s manifest lists (sha256 " + sha256Hex(built) + ")"));
    int lines = 0;
    for (const std::string& l : r.err) lines += l.find("not checked before") != std::string::npos ? 1 : 0;
    CHECK(lines == 1);
    CHECK((linesOf(s.work + "/helper.log") == std::vector<std::string>{"settings target"}));
}

// The helper of a running program (helperOfProgram: the server's own, and the check around a harness update). The
// studio, 2026-12-21: the program ran inside Nexus.app, its helper was looked for there and not in the build's bin/, so
// the check around a Claude update called every verified Claude AI not ready before it, and kept a Claude whose login
// nexus could not renew.
void programHelper() {
    Server s("install-canary-program-helper");
    const std::string build = s.work + "/builds/app";
    fs::create_directories(build + "/bin");
    fs::create_directories(build + "/Nexus.app/Contents/MacOS");
    const std::string script = helperScript(s.work, "app", 0);
    std::ofstream(build + "/bin/nexus-claude-auth") << script;
    for (const char* program : {"/Nexus.app/Contents/MacOS/Nexus", "/bin/nexus-server"}) {
        const health::Helper found = health::helperOfProgram(build + program, sha256Hex(script));
        CHECK(found.path == build + "/bin/nexus-claude-auth");
        CHECK(found.refused.empty());
        CHECK(fs::exists(found.path));
        const health::Helper other = health::helperOfProgram(build + program, sha256Hex("another"));
        CHECK(other.path.empty());
        CHECK(other.refused.find(build + "/bin/nexus-claude-auth (sha256 ") != std::string::npos);
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::map<std::string, void (*)()> groups{{"differs", differs}, {"broken", broken},
                                                   {"refused", refused}, {"before_refused", beforeRefused},
                                                   {"program_helper", programHelper}};
    if (argc != 2 || groups.count(argv[1]) == 0) {
        std::fprintf(stderr, "usage: install_canary_functional differs|broken|refused|before_refused|program_helper\n");
        return 2;
    }
    groups.at(argv[1])();
    std::printf("install_canary_functional %s: %d checks passed\n", argv[1], gChecks);
    return 0;
}
