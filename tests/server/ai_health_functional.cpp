// Functional tests of the AI health check (src/server/ai_health.h) with real processes and real files, for each harness
// nexus runs (claude, codex, antigravity, grok, muse): a fake driver per harness, a shell script that answers --check as
// that harness's driver does (docs/driver-protocol.md, "Checking that a driver can start"), started through the same
// drivers line, subjects, checks before a start and probes the server uses. For each harness: a good start; its hello's
// features against a limited AI; a home that cannot be read; a missing account; a harness that dies; a slow one past
// the probe's deadline (the slow resume a person would otherwise wait on). And an AI added with every default (its home
// made in ~/NexusWorkspaces/<name> under a temporary home) is ready, on macOS and Linux alike.
//
// The real drivers' own --check is tested in drivers/rpc/test_check.py and drivers/claude/test/unit/check.test.ts.

#include "socket_temp.h"

#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "server/ai_health.h"
#include "sync/hub.h"

namespace {

using namespace nexus::server;
using nexus::sync::Readiness;
namespace health = nexus::server::health;
namespace accounts = nexus::accounts;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

Millis now() {
    return static_cast<Millis>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string root;

void write(const std::string& path, const std::string& text, mode_t mode = 0600) {
    std::ofstream(path) << text;
    ::chmod(path.c_str(), mode);
}

// The fake driver: what it says on --check comes from the mode file beside it, as the harness's driver would say it.
std::string fakeDriver(const std::string& harness) {
    const std::string path = root + "/driver-" + harness;
    const bool canLimit = harness == "claude" || harness == "muse" || harness == "codex" || harness == "antigravity" ||
        harness == "grok";
    write(path,
          "#!/bin/sh\n"
          "mode=$(cat \"$(dirname \"$0\")/mode-" + harness + "\")\n"
          "cwd=''\nwhile [ $# -gt 0 ]; do [ \"$1\" = --cwd ] && cwd=$2; shift; done\n"
          "if [ \"$mode\" = nolimit ]; then\n"
          "  echo '{\"kind\":\"hello\",\"protocol\":1,\"harness\":\"" + harness + "\",\"features\":[\"check\"]}'\n"
          "else\n"
          "  echo '{\"kind\":\"hello\",\"protocol\":1,\"harness\":\"" + harness + "\",\"features\":[" +
              (canLimit ? "\"limit\"," : "") + "\"check\"]}'\n"
          "fi\n"
          "if ! ls \"$cwd\" >/dev/null 2>&1; then\n"
          "  echo \"{\\\"kind\\\":\\\"error\\\",\\\"code\\\":\\\"other\\\",\\\"cause\\\":\\\"cannot list $cwd\\\",\\\"fix\\\":\\\"Let this user read it.\\\",\\\"check\\\":\\\"cwd\\\",\\\"path\\\":\\\"$cwd\\\",\\\"errno\\\":\\\"EACCES\\\"}\"\n"
          "  exit 1\nfi\n"
          "case \"$mode\" in\n"
          "  account) echo '{\"kind\":\"error\",\"code\":\"no-credential\",\"cause\":\"The named account needs a provider sign-in.\",\"fix\":\"Sign in.\"}'; exit 1;;\n"
          "  dies) echo '{\"kind\":\"error\",\"code\":\"other\",\"cause\":\"the harness ended by signal 9\",\"fix\":\"Reinstall it.\",\"check\":\"harness\",\"signal\":9}'; exit 1;;\n"
          "  crash) kill -9 $$;;\n"
          "  slow) : > \"$(dirname \"$0\")/slow-begun-" + harness + "\"; sleep 5;;\n"
          "esac\n"
          "echo '{\"kind\":\"ready\"}'\n",
          0700);
    return path;
}

struct Case {
    accounts::Registry registry;
    health::World world;
};

Case caseFor(const std::string& harness, const std::string& dir, bool limited) {
    Case c;
    c.registry.accounts = {accounts::Account{harness + "-main", harness}};
    accounts::AI ai{"nova", {harness + "-main"}, harness + "-main"};
    ai.limit = limited;
    ai.instances = {accounts::Instance{"here", "here", dir}};
    c.registry.ais = {ai};
    c.world.registry = &c.registry;
    c.world.table = parseDriverTable("driver " + harness + " " + fakeDriver(harness) + " " + harness +
                                     " --account x\n", root);
    c.world.tablePath = root + "/drivers";
    c.world.signedIn = {harness + "-main"};
    c.world.machine = "here";
    c.world.home = root;
    return c;
}

// The whole check of the one AI, as the server makes it: before a start, then the probe. With `begun`, the probe's clock
// stands at its start until begun() holds, so its deadline can pass only after that: a case about what the driver says
// before its deadline waits for the driver to have said it, however slowly this machine starts a shell.
Verdict check(Case& c, Millis deadline = health::kProbeMs, const std::function<bool()>& begun = nullptr) {
    c.world.registry = &c.registry;
    const auto subjects = health::subjects(c.world);
    if (subjects.size() != 1) return {};
    const health::Subject& s = subjects[0];
    if (auto v = health::before(s, health::realFiles(), root, c.world.tablePath, "")) return *v;
    health::Probes probes(health::posixProbes(), deadline);
    const Millis start = now();
    probes.start(Ticket{s.name, 1}, health::probeArgv(s), start);
    const auto clock = [&] { return begun && !begun() ? start : now(); };
    for (;;) {
        std::vector<pollfd> fds = probes.fds();
        const int wait = probes.waitMs(clock());
        ::poll(fds.data(), static_cast<nfds_t>(fds.size()), wait < 0 ? 50 : wait);
        for (health::Probes::Done& d : probes.serve(clock())) return health::judge(s, d.result, health::realFiles(), root, "");
    }
}

void mode(const std::string& harness, const std::string& m) { write(root + "/mode-" + harness, m + "\n"); }

void harness(const std::string& h) {
    const std::string home = root + "/work-" + h;
    ::mkdir(home.c_str(), 0700);
    std::fprintf(stderr, "ai_health_functional: %s\n", h.c_str());

    mode(h, "ok");
    Case c = caseFor(h, home, true);
    Verdict v = check(c);
    CHECK(v.state == Readiness::Ready);

    // Its hello's features: a limited AI on a driver that does not say "limit" is not ready, with the limit's fix.
    mode(h, "nolimit");
    v = check(c);
    CHECK(v.state == Readiness::NotReady && v.check == "limit");
    CHECK(has(v.fix, "\"limit\": false"));
    Case open = caseFor(h, home, false);
    CHECK(check(open).state == Readiness::Ready);

    // A home that cannot be read: by nexus-server itself before any start; as root, where modes do not stop a read,
    // by a home that is not there.
    mode(h, "ok");
    const std::string locked = root + "/locked-" + h;
    ::mkdir(locked.c_str(), 0700);
    ::chmod(locked.c_str(), 0);
    Case l = caseFor(h, ::geteuid() == 0 ? root + "/missing-" + h : locked, true);
    v = check(l);
    CHECK(v.state == Readiness::NotReady && v.check == "cwd");
    CHECK(has(v.reason, ::geteuid() == 0 ? "does not exist" : "cannot read"));
    ::chmod(locked.c_str(), 0700);

    // A missing account: not signed in, found before a start; and a login the driver finds missing.
    Case a = caseFor(h, home, true);
    a.world.signedIn.clear();
    v = check(a);
    CHECK(v.check == "account" && has(v.reason, "is not signed in"));
    mode(h, "account");
    v = check(c);
    CHECK(v.check == "account" && has(v.fix, "sign-in"));

    // A harness that dies: the driver says so; a driver that dies itself.
    mode(h, "dies");
    v = check(c);
    CHECK(v.check == "harness" && v.fix == "Reinstall it.");
    mode(h, "crash");
    v = check(c);
    CHECK(v.state == Readiness::NotReady && has(v.reason, "without saying it can start"));

    // A slow one: past the deadline it is ended, and named slow. Its hello is written before it begins to hang, and the
    // deadline passes only once it has begun (the marker): on a loaded machine a shell can take longer than the deadline
    // to say hello, and the probe then judges a driver that said nothing (macOS CI run 47236170933, antigravity).
    mode(h, "slow");
    const std::string begun = root + "/slow-begun-" + h;
    ::unlink(begun.c_str());
    const Millis started = now();
    v = check(c, 300, [&] { return ::access(begun.c_str(), F_OK) == 0; });
    if (!(v.check == "harness" && has(v.reason, "slow to start")))
        std::fprintf(stderr, "ai_health_functional: %s slow: %s: %s\n", h.c_str(), v.check.c_str(), v.reason.c_str());
    CHECK(v.check == "harness" && has(v.reason, "slow to start"));
    CHECK(now() - started < 4000);
}

void defaults() {
    // An AI added in a window with every default, then given an account: ready as added, its home made for it.
    const std::string h = "grok";
    mode(h, "ok");
    Case c = caseFor(h, "", true);
    accounts::AI added = nexus::sync::addedAI("nova", "here", root);
    added.accounts = {"grok-main"};
    added.preferred = "grok-main";
    c.registry.ais = {added};
    c.world.registry = &c.registry;
    const auto subjects = health::subjects(c.world);
    CHECK(subjects.size() == 1 && subjects[0].defaultDir && subjects[0].limited);
    CHECK(health::makeDefaultHome(subjects[0]));
    struct stat st;
    CHECK(::stat((root + "/NexusWorkspaces/nova").c_str(), &st) == 0 && (st.st_mode & 0777) == 0700);
    CHECK(check(c).state == Readiness::Ready);
}

} // namespace

int main() {
    std::string dir = nexus::socketTempRoot() + "/nexus-ai-health-XXXXXX";
    if (::mkdtemp(dir.data()) == nullptr) {
        std::fprintf(stderr, "ai_health_functional: cannot make a directory under %s\n", nexus::socketTempRoot().c_str());
        return 2;
    }
    root = dir;
    for (const char* h : {"claude", "codex", "antigravity", "grok", "muse"}) harness(h);
    defaults();
    std::system(("chmod -R u+rwx '" + root + "' && rm -rf '" + root + "'").c_str());
    if (failures != 0) {
        std::fprintf(stderr, "ai_health_functional: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("ai_health_functional: ok\n");
    return 0;
}
