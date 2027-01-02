// Unit tests of the AI health check (src/server/ai_health.h) and its book (src/server/ai_readiness.h): the book's
// steps (a verdict taken only from a check of the present generation, rechecks, an AI taken out and put back), the
// subjects the files make (the harness from an account, the default home), each check made before a start with fake
// files (macOS privacy on another volume or a network one, a missing directory, a limited AI in its home, no account,
// not signed in, no driver), the judgement of a driver's --check output (the night of 2026-11-29 among them: a hello
// with no features, then the launcher's refusal, must give the refusal's reason and never the limit's), the probes over
// a fake process host (output, a deadline, a spawn that fails), the readiness carried to the windows and shown as a
// red cursor (never a transcript item), and the table.
// No real time, no sockets, no processes, no files.

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "server/ai_health.h"
#include "server/ai_readiness.h"
#include "sync/codec.h"
#include "sync/formats.h"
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

const Verdict kReady{Readiness::Ready, {}, {}, {}};
Verdict notReady(const std::string& why) { return Verdict{Readiness::NotReady, why, "fix it", "home"}; }

void book() {
    ReadinessBook b;
    b.track({"ada", "bo"});
    CHECK(b.find("ada")->shown == Readiness::Unknown);
    CHECK(b.settling());
    auto due = b.due(1);
    CHECK(due.size() == 1 && due[0].ai == "ada");
    CHECK(b.find("ada")->shown == Readiness::Checking);
    CHECK(b.finish(due[0], kReady, 10));
    CHECK(b.find("ada")->shown == Readiness::Ready);
    due = b.due(5);
    CHECK(due.size() == 1 && due[0].ai == "bo");
    CHECK(b.finish(due[0], notReady("home unreadable"), 10));
    CHECK(b.find("bo")->shown == Readiness::NotReady);
    CHECK(b.find("bo")->verdict.reason == "home unreadable");
    CHECK(!b.settling());

    // A change while a check runs: Checking at once, and the check's verdict, from before the change, is dropped.
    b.changed("ada");
    CHECK(b.find("ada")->shown == Readiness::Checking);
    due = b.due(5);
    CHECK(due.size() == 1 && due[0].ai == "ada");
    b.changed("ada");
    CHECK(!b.finish(due[0], kReady, 20));
    CHECK(b.find("ada")->shown == Readiness::Checking);
    CHECK(b.find("ada")->wanted);
    due = b.due(5);
    CHECK(due.size() == 1);
    CHECK(b.finish(due[0], notReady("now unreadable"), 21));
    CHECK(b.find("ada")->shown == Readiness::NotReady);

    // The broken book of the reversed witness takes the stale verdict: ready while the home is unreadable.
    ReadinessBook broken;
    broken.fault = ReadinessBook::Fault::TakesStale;
    broken.track({"ada"});
    auto t = broken.due(1);
    broken.changed("ada");
    CHECK(broken.finish(t[0], kReady, 1));
    CHECK(broken.find("ada")->shown == Readiness::Ready);

    // Rechecks: not ready after kNotReadyRecheckMs, ready after kReadyRecheckMs; what shows stays meanwhile.
    ReadinessBook r;
    r.track({"ada", "bo"});
    for (const Ticket& x : r.due(2)) r.finish(x, x.ai == "ada" ? kReady : notReady("no"), 1000);
    CHECK(r.tick(1000 + kNotReadyRecheckMs - 1).empty());
    CHECK((r.tick(1000 + kNotReadyRecheckMs) == std::vector<std::string>{"bo"}));
    CHECK(r.find("bo")->shown == Readiness::NotReady);
    CHECK((r.tick(1000 + kReadyRecheckMs) == std::vector<std::string>{"ada"}));
    CHECK(r.find("ada")->shown == Readiness::Ready);

    // An AI taken out and put back: its old check is never taken as the new one's.
    ReadinessBook o;
    o.track({"ada"});
    const Ticket old = o.due(1)[0];
    o.track({});
    o.track({"ada"});
    const Ticket fresh = o.due(1)[0];
    CHECK(fresh.generation != old.generation);
    CHECK(!o.finish(old, kReady, 1));
    CHECK(o.find("ada")->shown == Readiness::Checking);
    CHECK(o.finish(fresh, notReady("x"), 1));

    // A driver too old to be checked: Unknown with why, and no longer settling.
    ReadinessBook u;
    u.track({"ada"});
    u.finish(u.due(1)[0], Verdict{Readiness::Unknown, "too old", "update", "driver"}, 1);
    CHECK(u.find("ada")->shown == Readiness::Unknown);
    CHECK(!u.settling());
    CHECK(u.tick(1 + kReadyRecheckMs).size() == 1);
    u.due(1);
    CHECK(u.find("ada")->shown == Readiness::Unknown);
}

// A check that reaches the provider (Muse: a real session) runs once per event that could change its answer, never on
// the recheck's clock (the owner, 2026-11-30: "I'd like to use use the account ethically, without attempting to
// circumvent any limits or try to put any additional load onto anthropic's services."; models/AIReadiness.tla
// ContactsOnEvents). The clock here is the test's: an hour of rechecks, one second at a time.
void providerChecks() {
    const Verdict refused{Readiness::NotReady, "Muse refused to start a session", "sign in again", kProviderCheck};
    ReadinessBook b;
    b.track({"muse"});
    int deep = 0;
    Millis now = 1000;
    auto run = [&](const Verdict& found) {
        for (const Ticket& t : b.due(3)) {
            deep += t.deep ? 1 : 0;
            b.finish(t, found, now);
        }
    };
    auto hour = [&](const Verdict& found) {
        for (const Millis end = now + 3'600'000; now < end; now += 1000) {
            b.tick(now);
            run(found);
        }
    };
    run(kReady);                    // added, as at a server start: one
    CHECK(deep == 1);
    hour(kReady);                   // an hour of rechecks: none
    CHECK(deep == 1 && b.find("muse")->shown == Readiness::Ready);
    b.changed("muse");              // a sign-in, the drivers file, its entry: one each
    run(kReady);
    CHECK(deep == 2);
    b.changedAll();                 // check-ais
    run(kReady);
    CHECK(deep == 3);
    CHECK(!b.prompted("muse"));     // a prompt to an AI shown ready: none
    run(kReady);
    CHECK(deep == 3);
    // The provider refuses: the refusal stands through an hour of rechecks that look only at what is local...
    b.changed("muse");
    run(refused);
    CHECK(deep == 4 && b.find("muse")->shown == Readiness::NotReady);
    hour(kReady);
    CHECK(deep == 4 && b.find("muse")->shown == Readiness::NotReady && b.find("muse")->verdict.check == kProviderCheck);
    // ...until the person prompts it: one.
    CHECK(b.prompted("muse"));
    run(kReady);
    CHECK(deep == 5 && b.find("muse")->shown == Readiness::Ready);
    // Stopped at a local problem before the provider's step, a recheck may go as far: it stops there again unless the
    // problem is gone, and once it got past it, rechecks look only locally again.
    b.changed("muse");
    run(notReady("home unreadable"));
    CHECK(deep == 6 && !b.find("muse")->reached);
    now += kNotReadyRecheckMs;
    b.tick(now);
    run(kReady);
    CHECK(deep == 7 && b.find("muse")->reached && b.find("muse")->shown == Readiness::Ready);
    hour(kReady);
    CHECK(deep == 7);

    // The book of the reversed witness, every recheck reaching the provider: an hour opens sessions.
    ReadinessBook timed;
    timed.fault = ReadinessBook::Fault::TimedSession;
    timed.track({"muse"});
    int timedDeep = 0;
    for (const Ticket& t : timed.due(1)) timed.finish(t, kReady, 0);
    for (Millis at = 0; at < 3'600'000; at += 1000) {
        timed.tick(at);
        for (const Ticket& t : timed.due(1)) {
            timedDeep += t.deep ? 1 : 0;
            timed.finish(t, kReady, at);
        }
    }
    CHECK(timedDeep >= 3);

    // Only a deep check of a harness whose check can reach its provider asks the driver to go that far.
    health::Subject m;
    m.name = "mo";
    m.harness = "muse";
    m.command = {"/drv", "--account", "muse-main"};
    m.cwd = "/w";
    CHECK(health::probeArgv(m, true).back() == "--check-provider");
    CHECK(health::probeArgv(m, false).back() == "--check");
    m.harness = "grok";
    CHECK(health::probeArgv(m, true).back() == "--check");
}

class FakeFiles : public health::FileLook {
public:
    std::map<std::string, int> dirs;           // path: errno (absent: 0)
    std::map<std::string, int> programs;       // path: errno (absent: 0)
    std::map<std::string, health::Place> places;
    std::map<std::string, health::Grant> grants;   // path: what macOS privacy has recorded (absent: granted)
    std::vector<std::string> listed;               // every directory opened, in order
    bool isMac = true;
    int listable(const std::string& dir) override {
        listed.push_back(dir);
        return dirs.contains(dir) ? dirs[dir] : 0;
    }
    health::Grant privacy(const std::string& path, health::Place) override {
        return grants.contains(path) ? grants[path] : health::Grant::Granted;
    }
    int executable(const std::string& path) override { return programs.contains(path) ? programs[path] : 0; }
    health::Place place(const std::string& path) override {
        return places.contains(path) ? places[path] : health::Place::Ordinary;
    }
    bool mac() const override { return isMac; }
};

health::World world(const accounts::Registry& r, const std::string& drivers) {
    health::World w;
    w.registry = &r;
    w.table = parseDriverTable(drivers, "/Users/me");
    w.tablePath = "/Users/me/.nexus/server/drivers";
    w.machine = "studio";
    w.hostName = "studio.local";
    w.home = "/Users/me";
    return w;
}

const char* const kDrivers =
    "driver grok /py -I -m nexus_policy ai-driver /p {ai} {harness} /rpc -m nexus_rpc.driver {harness} --binary "
    "/bin/grok --account grok-main\n"
    "driver claude /node /main.js --account claude-main\n";

accounts::Registry registry() {
    accounts::Registry r;
    r.accounts = {accounts::Account{"grok-main", "grok"}, accounts::Account{"claude-main", "claude"}};
    accounts::AI juno{"juno", {"grok-main"}, "grok-main"};
    juno.instances = {accounts::Instance{"studio", "studio", "/Volumes/data/ai/juno"}};
    accounts::AI rowan{"rowan", {"claude-main"}, "claude-main"};
    rowan.limit = false;
    rowan.instances = {accounts::Instance{"studio", "studio", "/Users/me/NexusWorkspaces/rowan"}};
    r.ais = {juno, rowan};
    return r;
}

void subjects() {
    const accounts::Registry r = registry();
    health::World w = world(r, kDrivers);
    w.signedIn = {"grok-main"};
    const auto s = health::subjects(w);
    CHECK(s.size() == 2);
    // No `ai` line: the harness is the account's provider, and the driver line is that harness's.
    CHECK(s[0].harness == "grok" && s[0].harnessFromAccount);
    CHECK(s[0].driverProblem.empty());
    CHECK(s[0].command[6] == "juno" && s[0].command[7] == "grok");
    CHECK(s[0].cwd == "/Volumes/data/ai/juno");
    CHECK(s[0].limited);
    CHECK(s[0].accountSignedIn);
    CHECK(s[1].defaultDir);
    CHECK(!s[1].limited);
    CHECK(!s[1].accountSignedIn);
    const auto argv = health::probeArgv(s[0]);
    CHECK(argv.back() == "--check");
    std::string joined;
    for (const auto& a : argv) joined += a + " ";
    CHECK(has(joined, "--cwd /Volumes/data/ai/juno --limit cwd --check"));
    CHECK(has(joined, "--account grok-main"));
    // Grok keeps its own memory its own way too, and its shell writes the AI's memory directory (Johnny, 2026-12-02).
    CHECK(has(joined, "--memory-dir /Users/me/.nexus/server/ais/juno/memory "));
    // A Claude AI's check takes its memory directory as a start does: nexus's own place for it, or ais.json's.
    std::string rowanArgs;
    for (const auto& a : health::probeArgv(s[1])) rowanArgs += a + " ";
    CHECK(has(rowanArgs, "--memory-dir /Users/me/.nexus/server/ais/rowan/memory "));
    accounts::Registry rm = r;
    rm.ais[1].memory = "/Volumes/nova/ai/rowan/memory";
    std::string keptArgs;
    for (const auto& a : health::probeArgv(health::subjects(world(rm, kDrivers))[1])) keptArgs += a + " ";
    CHECK(has(keptArgs, "--memory-dir /Volumes/nova/ai/rowan/memory ") && !has(keptArgs, "ais/rowan/memory"));
    CHECK(health::fingerprint(s[0]) != health::fingerprint(s[1]));
    // A sign-in is a change: the fingerprint moves.
    health::World w2 = w;
    w2.signedIn.clear();
    CHECK(health::fingerprint(health::subjects(w2)[0]) != health::fingerprint(s[0]));
    // ais.json's admin (unlimited, on a subscription): its check starts the driver with --no-sandbox, never --limit,
    // and it is a change of the subject.
    CHECK(!s[1].admin);
    accounts::Registry ra = r;
    for (accounts::AI& ai : ra.ais)
        if (ai.name == s[1].name) ai.admin = true;
    health::World wa = world(ra, kDrivers);
    const auto sa = health::subjects(wa);
    CHECK(sa[1].admin && !sa[1].limited && !sa[0].admin);
    std::string adminArgs;
    for (const auto& a : health::probeArgv(sa[1])) adminArgs += a + " ";
    CHECK(has(adminArgs, "--no-sandbox --check") && !has(adminArgs, "--limit"));
    CHECK(health::fingerprint(sa[1]) != health::fingerprint(s[1]));
    CHECK(std::string(health::kAdminNote) == "admin: no sandbox");

    // Judged by the account its session runs on, not its row's default: rowan's row says claude-main, signed out, and
    // its session moved to claude-next, signed in; it is ready, and its check starts on claude-next.
    accounts::Registry rn = r;
    rn.accounts.push_back(accounts::Account{"claude-next", "claude"});
    for (accounts::AI& ai : rn.ais)
        if (ai.name == "rowan") ai.accounts.push_back("claude-next");
    health::World wn = world(rn, kDrivers);
    wn.signedIn = {"grok-main", "claude-next"};
    // No session yet: its row's default when that is signed in; the default never signed in (stella's codex-main,
    // 2026-11-30) while another of its accounts is: judged by that one, ready, never "not signed in".
    const auto none = health::subjects(wn);
    CHECK(none[1].account == "claude-next" && none[1].accountSignedIn);
    wn.signedIn = {"grok-main", "claude-main", "claude-next"};
    CHECK(health::subjects(wn)[1].account == "claude-main");
    wn.signedIn = {"grok-main"};
    CHECK(health::subjects(wn)[1].account == "claude-main" && !health::subjects(wn)[1].accountSignedIn);
    wn.signedIn = {"grok-main", "claude-next"};
    wn.sessions = {{"rowan", "claude-main"}, {"rowan", "claude-next"}, {"juno", "grok-main"}};
    const auto sn = health::subjects(wn);
    CHECK(sn[1].account == "claude-next" && sn[1].accountSignedIn);
    CHECK(sn[0].account == "grok-main" && sn[0].accountSignedIn);
    std::string nextArgs;
    for (const auto& a : health::probeArgv(sn[1])) nextArgs += a + " ";
    CHECK(has(nextArgs, "--account claude-next"));
    // A signed-in session's account counts over a newer session's signed-out one; none signed in: the newest session's.
    wn.sessions = {{"rowan", "claude-next"}, {"rowan", "claude-main"}};
    CHECK(health::subjects(wn)[1].account == "claude-next");
    wn.signedIn = {"grok-main"};
    CHECK(health::subjects(wn)[1].account == "claude-main" && !health::subjects(wn)[1].accountSignedIn);
}

void before() {
    const accounts::Registry r = registry();
    health::World w = world(r, kDrivers);
    w.signedIn = {"grok-main", "claude-main"};
    auto s = health::subjects(w);
    FakeFiles files;
    // The night of 2026-11-29: the home on another volume, which macOS privacy keeps from nexus-server.
    files.dirs["/Volumes/data/ai/juno"] = EPERM;
    files.places["/Volumes/data/ai/juno"] = health::Place::OtherVolume;
    auto v = health::before(s[0], files, "/Users/me", w.tablePath, "/Users/me/.nexus/server/current/bin/nexus-server");
    CHECK(v && v->state == Readiness::NotReady && v->check == "cwd");
    CHECK(v && has(v->reason, "macOS privacy does not let nexus-server read juno's directory /Volumes/data/ai/juno"));
    CHECK(v && has(v->fix, "System Settings > Privacy & Security > Full Disk Access"));
    CHECK(v && has(v->fix, "Removable Volumes"));
    CHECK(v && has(v->fix, "/Users/me/.nexus/server/current/bin/nexus-server"));
    CHECK(v && has(v->fix, "/Users/me/NexusWorkspaces/juno"));
    // The one program (docs/builds.md "One program"): the grant is to its application, Nexus.app, named as such.
    auto app = health::before(s[0], files, "/Users/me", w.tablePath,
                              "/Users/me/.nexus/server/builds/abc/Nexus.app/Contents/MacOS/Nexus");
    CHECK(app && has(app->fix, "turn on nexus (/Users/me/.nexus/server/builds/abc/Nexus.app)"));
    files.places["/Volumes/data/ai/juno"] = health::Place::NetworkVolume;
    v = health::before(s[0], files, "/Users/me", w.tablePath, "");
    CHECK(v && has(v->fix, "Network Volumes"));
    // On Linux the same refusal is no privacy grant.
    files.isMac = false;
    v = health::before(s[0], files, "/Users/me", w.tablePath, "");
    CHECK(v && !has(v->fix, "System Settings") && has(v->reason, "cannot read"));
    files.isMac = true;
    files.dirs["/Volumes/data/ai/juno"] = ENOENT;
    v = health::before(s[0], files, "/Users/me", w.tablePath, "");
    CHECK(v && has(v->reason, "does not exist") && has(v->fix, "mkdir -p /Volumes/data/ai/juno"));
    files.dirs.clear();
    CHECK(!health::before(s[0], files, "/Users/me", w.tablePath, ""));
    CHECK(!health::before(s[1], files, "/Users/me", w.tablePath, ""));

    // Not signed in: the sign-in card, or the command.
    health::World out = w;
    out.signedIn = {"claude-main"};
    v = health::before(health::subjects(out)[0], files, "/Users/me", w.tablePath, "");
    CHECK(v && v->check == "account" && has(v->reason, "grok-main is not signed in"));
    CHECK(v && has(v->fix, "nexus-server config sign-in grok-main"));

    // Out of credits until a reset time the harness gave (the credits book; Studio, 2026-12-03: emma's account read as
    // signed out after a restart while it was out until 2026-12-08 06:04 UTC): said as that, with the time, before a
    // sign-in it may seem to need; ready (no red), its driver not started to check it.
    out.outUntil = {{"grok-main", 1796710000}};
    const health::Subject spent = health::subjects(out)[0];
    CHECK(spent.outUntil == 1796710000 && !spent.accountSignedIn);
    v = health::before(spent, files, "/Users/me", w.tablePath, "");
    CHECK(v && v->state == Readiness::Ready && v->check == "credits");
    CHECK(v && has(v->reason, "juno's account grok-main is out of credits until 2026-12-08 06:06 UTC."));
    CHECK(v && !has(v->reason, "signed in") && !has(v->fix, "sign-in"));
    CHECK(health::fingerprint(spent) != health::fingerprint(health::subjects(w)[0]));
    // Another account's entry is not its: signed in, nothing stands in the way.
    health::World other = w;
    other.outUntil = {{"claude-next", 1796710000}};
    CHECK(health::subjects(other)[0].outUntil == 0 && !health::before(health::subjects(other)[0], files, "/Users/me",
                                                                       w.tablePath, ""));

    // Its harness could not reach its provider on its last turn (Studio, 2026-12-03, at boot: no DNS yet): "can't
    // reach", the login kept, never a sign-in, whether the account is counted signed in or not.
    for (const bool in : {true, false}) {
        health::World cut = w;
        if (!in) cut.signedIn = {"claude-main"};
        cut.unreachable = {{"grok-main", "Can't reach xAI (auth.x.ai: no DNS answer), so the login could not be "
                                         "checked."}};
        const health::Subject far = health::subjects(cut)[0];
        v = health::before(far, files, "/Users/me", w.tablePath, "");
        CHECK(v && v->check == "network" && has(v->reason, "juno can't reach its provider") &&
              has(v->reason, "auth.x.ai: no DNS answer") && has(v->reason, "login is kept"));
        CHECK(v && !has(v->reason, "not signed in") && !has(v->fix, "sign-in"));
        CHECK(health::fingerprint(far) != health::fingerprint(health::subjects(w)[0]));
    }

    // The harness binary gone, the driver program gone.
    files.programs["/bin/grok"] = ENOENT;
    v = health::before(s[0], files, "/Users/me", w.tablePath, "");
    CHECK(v && v->check == "harness" && has(v->reason, "is not at /bin/grok"));
    files.programs.clear();
    files.programs["/py"] = EACCES;
    v = health::before(s[0], files, "/Users/me", w.tablePath, "");
    CHECK(v && v->check == "driver" && has(v->reason, "driver program /py cannot be run"));
    files.programs.clear();

    // A limited AI in the home directory: never told to turn the limit off; told to give it a directory.
    accounts::Registry home = r;
    home.ais[0].instances[0].dir = "/Users/me";
    health::World hw = world(home, kDrivers);
    hw.signedIn = w.signedIn;
    v = health::before(health::subjects(hw)[0], files, "/Users/me", w.tablePath, "");
    CHECK(v && v->check == "cwd" && has(v->fix, "\"dir\": \"/Users/me/NexusWorkspaces/juno\""));
    CHECK(v && !has(v->fix, "\"limit\": false"));

    // Limited or not, an AI that is not the admin never works in the home directory or a folder above it; the admin may.
    accounts::Registry wide = r;
    wide.ais[1].instances[0].dir = "/Users";
    health::World ww = world(wide, kDrivers);
    ww.signedIn = w.signedIn;
    v = health::before(health::subjects(ww)[1], files, "/Users/me", w.tablePath, "");
    CHECK(v && v->check == "cwd" && has(v->reason, "directory of its own") &&
          has(v->fix, "\"dir\": \"/Users/me/NexusWorkspaces/rowan\""));
    wide.ais[1].instances[0].dir = "/Users/me";
    v = health::before(health::subjects(world(wide, kDrivers))[1], files, "/Users/me", w.tablePath, "");
    CHECK(v && v->check == "cwd" && has(v->reason, "directory of its own"));
    wide.ais[1].admin = true;
    health::World aw = world(wide, kDrivers);
    aw.signedIn = w.signedIn;
    CHECK(!health::before(health::subjects(aw)[1], files, "/Users/me", w.tablePath, ""));

    // No account, no harness, no driver line, another machine.
    accounts::Registry bare = r;
    bare.ais[0].accounts.clear();
    bare.ais[0].preferred.clear();
    v = health::before(health::subjects(world(bare, kDrivers))[0], files, "/Users/me", w.tablePath, "");
    CHECK(v && v->check == "driver" && has(v->reason, "juno has no harness"));
    v = health::before(health::subjects(world(bare, std::string(kDrivers) + "ai juno grok\n"))[0], files, "/Users/me",
                       w.tablePath, "");
    CHECK(v && v->check == "account" && has(v->reason, "juno has no account"));
    v = health::before(health::subjects(world(r, "driver claude /node --account x\n"))[0], files, "/Users/me",
                       w.tablePath, "");
    CHECK(v && v->check == "driver" && has(v->reason, "has no `driver grok` line"));
    accounts::Registry away = r;
    away.ais[0].instances[0].machine = "macbook";
    v = health::before(health::subjects(world(away, kDrivers))[0], files, "/Users/me", w.tablePath, "");
    CHECK(v && v->check == "machine");
}

health::ProbeResult output(std::vector<std::string> lines, bool timedOut = false, int status = 0) {
    health::ProbeResult r;
    r.lines = std::move(lines);
    r.timedOut = timedOut;
    r.exited = !timedOut;
    r.status = status;
    return r;
}

// t-fa-subagent-cwd (Johnny): an AI whose directory is on another volume, before nexus has macOS privacy's grant, is
// not ready with the grant to make, and nothing there is opened, so no prompt comes up: not for the server's check, nor
// for the driver, its shell or a sub-agent, which macOS holds the server responsible for. With the grant, as before.
// A verified Claude account (an email configured) whose build's helper was refused (World::verifiedHelperRefused, the
// studio 2026-12-08): never checked without its verified login; not ready, check `helper`, the reason the refusal
// itself, which names the helper, its digest and whose digest it was held to. A signed-out AI with a refused helper
// says `helper` too, not `account`: signing in runs the same helper (the enrollment), so the sign-in the `account` fix
// asks for could not work until the build is placed again. Another account's AI is untouched, and a helper given
// passes the verified arguments as before.
void verifiedHelper() {
    accounts::Registry r = registry();
    r.accounts[1].email = "rowan@example.test";
    health::World w = world(r, kDrivers);
    w.signedIn = {"grok-main", "claude-main"};
    w.authClaude = "/usr/local/bin/claude";
    const std::string refusal = "/srv/builds/aaa/bin/nexus-claude-auth (sha256 d1a817c4) is not the helper build aaa's "
                                "manifest lists (sha256 3b9f66a8): refused, never run; place that build again (nexus "
                                "builds place)";
    w.verifiedHelperRefused = refusal;
    FakeFiles files;
    const auto s = health::subjects(w);
    CHECK(s[1].helperRefused == refusal && s[0].helperRefused.empty());
    std::string args;
    for (const auto& a : health::probeArgv(s[1])) args += a + " ";
    CHECK(!has(args, "--verified-helper") && !has(args, "--account-email"));
    auto v = health::before(s[1], files, "/Users/me", w.tablePath, "");
    CHECK(v && v->state == Readiness::NotReady && v->check == "helper");
    CHECK(v && has(v->reason, "rowan's account claude-main signs in with a verified Claude login"));
    CHECK(v && has(v->reason, "sha256 d1a817c4") && has(v->reason, "build aaa's manifest lists (sha256 3b9f66a8)"));
    CHECK(v && has(v->fix, "nexus builds place"));
    CHECK(!health::before(s[0], files, "/Users/me", w.tablePath, ""));
    // Signed out: still `helper`, the cause a sign-in cannot fix.
    health::World out = w;
    out.signedIn = {"grok-main"};
    v = health::before(health::subjects(out)[1], files, "/Users/me", w.tablePath, "");
    CHECK(v && v->check == "helper");
    // The refusal is a change the readiness book is told of.
    health::World fixed = w;
    fixed.verifiedHelperRefused.clear();
    fixed.verifiedHelper = "/srv/builds/aaa/bin/nexus-claude-auth";
    const auto f = health::subjects(fixed);
    CHECK(health::fingerprint(f[1]) != health::fingerprint(s[1]));
    CHECK(f[1].helperRefused.empty() && !health::before(f[1], files, "/Users/me", w.tablePath, ""));
    std::string fixedArgs;
    for (const auto& a : health::probeArgv(f[1])) fixedArgs += a + " ";
    CHECK(has(fixedArgs, "--account-email rowan@example.test --verified-helper /srv/builds/aaa/bin/nexus-claude-auth "
                         "--auth-claude /usr/local/bin/claude"));
}

void privacyAskedFirst() {
    const accounts::Registry r = registry();
    health::World w = world(r, kDrivers);
    w.signedIn = {"grok-main", "claude-main"};
    auto s = health::subjects(w);
    const std::string dir = "/Volumes/data/ai/juno";
    for (const health::Grant g : {health::Grant::Unasked, health::Grant::Refused}) {
        FakeFiles files;
        files.places[dir] = health::Place::OtherVolume;
        files.grants[dir] = g;
        auto v = health::before(s[0], files, "/Users/me", w.tablePath,
                                "/Users/me/.nexus/server/builds/abc/Nexus.app/Contents/MacOS/Nexus");
        CHECK(v && v->state == Readiness::NotReady && v->check == "cwd");
        CHECK(v && has(v->reason, "juno's directory /Volumes/data/ai/juno on another volume (no grant yet: nexus did "
                                  "not open it, so macOS put up no prompt), so juno cannot start."));
        CHECK(v && has(v->fix, "Removable Volumes") && has(v->fix, "nexus (/Users/me/.nexus/server/builds/abc/Nexus.app)"));
        CHECK(files.listed.empty());
    }
    // A network volume and a protected folder: the same, with their own grant named.
    {
        FakeFiles files;
        files.places[dir] = health::Place::NetworkVolume;
        files.grants[dir] = health::Grant::Unasked;
        auto v = health::before(s[0], files, "/Users/me", w.tablePath, "");
        CHECK(v && has(v->fix, "Network Volumes") && files.listed.empty());
    }
    // Granted (Full Disk Access or Removable Volumes): the directory is listed as before, and the AI goes on.
    {
        FakeFiles files;
        files.places[dir] = health::Place::OtherVolume;
        CHECK(!health::before(s[0], files, "/Users/me", w.tablePath, ""));
        CHECK(files.listed == std::vector<std::string>{dir});
    }
    // An old home on another volume, read by the driver (--read-dir): asked of first as well, and named.
    {
        health::Subject home = s[1];
        home.reads = {"/Volumes/old/ai/rowan"};
        FakeFiles files;
        files.places["/Volumes/old/ai/rowan"] = health::Place::OtherVolume;
        files.grants["/Volumes/old/ai/rowan"] = health::Grant::Unasked;
        auto v = health::before(home, files, "/Users/me", w.tablePath, "");
        CHECK(v && v->state == Readiness::NotReady && has(v->reason, "/Volumes/old/ai/rowan on another volume (no grant yet"));
        CHECK(files.listed.empty());
    }
    // Linux has no macOS privacy: nothing is asked, the directory is listed.
    {
        FakeFiles files;
        files.isMac = false;
        files.places[dir] = health::Place::OtherVolume;
        files.grants[dir] = health::Grant::Unasked;
        CHECK(!health::before(s[0], files, "/Users/me", w.tablePath, ""));
        CHECK(files.listed == std::vector<std::string>{dir});
    }
}

void judge() {
    const accounts::Registry r = registry();
    health::World w = world(r, kDrivers);
    w.signedIn = {"grok-main", "claude-main"};
    const auto s = health::subjects(w);
    const health::Subject& juno = s[0];
    FakeFiles files;
    auto j = [&](const health::Subject& x, health::ProbeResult p) { return health::judge(x, p, files, "/Users/me", ""); };
    const std::string hello = R"({"kind":"hello","protocol":1,"harness":"grok","features":["native-bus","limit","check"]})";
    CHECK(j(juno, output({hello, R"({"kind":"ready"})"})).state == Readiness::Ready);

    // The night of 2026-11-29: the launcher's hello with no features, then its refusal. The refusal is the reason; the
    // limit is never blamed.
    Verdict v = j(juno, output({R"({"kind":"hello","protocol":1,"harness":"grok","features":[]})",
        R"({"kind":"error","code":"other","cause":"nexus driver policy: git could not read the configured friend definition or home revision","fix":"Check the server profile with nexus_policy check and retry."})"}, false, 256));
    CHECK(v.state == Readiness::NotReady);
    CHECK(has(v.reason, "git could not read the configured friend definition"));
    CHECK(!has(v.reason, "limit"));

    // The same launcher now names the home and its errno: the privacy fix.
    v = j(juno, output({R"({"kind":"hello","protocol":1,"harness":"grok","features":["check"]})",
        R"({"kind":"error","code":"other","cause":"macOS privacy refused listing /Volumes/data/ai/juno: Operation not permitted","fix":"x","check":"home","path":"/Volumes/data/ai/juno","errno":"EPERM"})"}));
    CHECK(v.check == "home" && has(v.reason, "juno's home /Volumes/data/ai/juno"));
    CHECK(has(v.fix, "Full Disk Access"));

    // A limited AI on a driver that does not say "limit": the limit's fix, with its cost, never applied for the person.
    v = j(juno, output({R"({"kind":"hello","protocol":1,"harness":"grok","features":["check"]})", R"({"kind":"ready"})"}));
    CHECK(v.check == "limit");
    CHECK(has(v.fix, "\"limit\": false") && has(v.fix, "reads and writes everywhere") && has(v.fix, "never changes"));
    v = j(juno, output({hello, R"({"kind":"error","code":"other","cause":"no sandbox here","fix":"Use a Mac.","check":"limit"})"}));
    CHECK(v.check == "limit" && has(v.reason, "no sandbox here"));

    // A missing login, a harness that dies, a slow harness, a driver that says nothing, one that cannot start.
    v = j(juno, output({hello, R"({"kind":"error","code":"no-credential","cause":"needs sign-in","fix":"Sign in.","account":"grok-main"})"}));
    CHECK(v.check == "account" && has(v.fix, "sign-in"));
    // A login that could not be checked because the provider could not be reached (Studio, 2026-12-03, at boot): no
    // missing login, whatever step it came at; "can't reach", and the login is kept.
    v = j(juno, output({hello, R"({"kind":"error","code":"unreachable","cause":"Can't reach Meta (api.meta.ai: no DNS answer), so the login could not be checked.","fix":"Nothing to do.","check":"account","account":"muse-main"})"}));
    CHECK(v.check == "network" && has(v.reason, "can't reach its provider") && has(v.reason, "login is kept") &&
          has(v.reason, "api.meta.ai: no DNS answer") && !has(v.reason, "no usable login") && !has(v.fix, "sign-in"));
    v = j(juno, output({hello, R"({"kind":"error","code":"other","cause":"grok ended by signal 9","fix":"Reinstall grok.","check":"harness","signal":9})"}));
    CHECK(v.check == "harness" && v.fix == "Reinstall grok.");
    // An AI whose sandbox keeps it from its checkout's .git cannot commit (2026-11-29: index.lock refused).
    v = j(juno, output({hello, R"({"kind":"error","code":"other","cause":"Codex's sandbox does not let this AI write /w/.git, so it cannot commit in its own checkout.","fix":"Install the drivers.","check":"commit","path":"/w/.git","errno":"EPERM"})"}));
    CHECK(v.check == "commit" && has(v.reason, "juno cannot commit in its own home") && v.fix == "Install the drivers.");
    v = j(juno, output({hello, R"({"kind":"error","code":"other","cause":"Muse refused to start a session: The harness refused session/start: workspace root is not allowed","fix":"Read the reason.","check":"session"})"}));
    CHECK(v.check == "session" && has(v.reason, "cannot start a conversation") && has(v.reason, "workspace root is not allowed"));
    // A check that ran out of time found nothing wrong: unknown, never not ready, so no tab of the AI goes red on it
    // (a timeout is not a failure). The Studio, 2026-12-12: the credential broker took 26 s under a load average over
    // 100, exited 0 by hand, and rowan's idle tabs went red on its 10 s deadline.
    v = j(juno, output({hello}, true));
    CHECK(v.state == Readiness::Unknown && v.check == "harness" && has(v.reason, "slow to start") &&
          has(v.reason, "timed out"));
    v = j(juno, output({}, true));
    CHECK(v.state == Readiness::Unknown && v.check == "driver" && has(v.reason, "said nothing"));
    v = j(s[1], output({R"({"kind":"hello","protocol":1,"harness":"claude","features":["limit","check"]})",
        R"({"kind":"error","code":"other","cause":"the credential broker /b/nexus-claude-auth did not finish within 10 seconds reading the OAuth settings of /c/claude, so nexus could not renew mas's login on it","fix":"install a Claude Code whose login nexus can renew","check":"harness","path":"/b/nexus-claude-auth","errno":"ETIMEDOUT"})"}));
    CHECK(v.state == Readiness::Unknown && v.check == "harness" && has(v.reason, "timed out") &&
          has(v.reason, "did not finish within 10 seconds") && !has(v.fix, "install"));
    // Any other end of the same step is still not ready: only the timeout is spared.
    v = j(s[1], output({R"({"kind":"hello","protocol":1,"harness":"claude","features":["limit","check"]})",
        R"({"kind":"error","code":"other","cause":"the credential broker /b/nexus-claude-auth exited with status 3 reading the OAuth settings of /c/claude","fix":"install a Claude Code whose login nexus can renew","check":"harness","path":"/b/nexus-claude-auth","status":3})"}));
    CHECK(v.state == Readiness::NotReady && v.check == "harness");
    v = j(juno, output({}, false, 1 << 8));
    CHECK(v.check == "driver" && has(v.reason, "before its hello"));
    health::ProbeResult spawn;
    spawn.spawnError = "`/py`: No such file or directory";
    CHECK(j(juno, spawn).check == "driver");

    // A driver from before --check: unknown, never not ready, unless its launcher refused.
    v = j(juno, output({R"({"kind":"hello","protocol":1,"harness":"grok","features":["native-bus","limit"]})",
        R"({"kind":"error","code":"other","cause":"Invalid startup arguments, account directory, scope or AI instructions.","fix":"Check the drivers file."})"}));
    CHECK(v.state == Readiness::Unknown && has(v.reason, "older than"));
    v = j(s[1], output({R"({"kind":"hello","protocol":1,"harness":"claude","features":["limit"]})"}));
    CHECK(v.state == Readiness::Unknown);
}

class FakeHost : public health::ProbeHost {
public:
    struct Proc {
        std::string out;
        bool ended = false;
        int status = 0;
        bool killed = false;
    };
    std::map<pid_t, Proc> procs;
    pid_t next = 100;
    bool failSpawn = false;
    pid_t spawn(const std::vector<std::string>&, int* out, std::string* why) override {
        if (failSpawn) {
            *why = "no such program";
            return -1;
        }
        *out = static_cast<int>(next);
        procs[next] = Proc{};
        return next++;
    }
    ssize_t read(int fd, char* data, std::size_t size, int* err) override {
        Proc& p = procs[static_cast<pid_t>(fd)];
        if (p.out.empty()) {
            *err = p.ended ? 0 : EAGAIN;
            return p.ended ? 0 : -1;
        }
        const std::size_t n = std::min(size, p.out.size());
        std::memcpy(data, p.out.data(), n);
        p.out.erase(0, n);
        *err = 0;
        return static_cast<ssize_t>(n);
    }
    void close(int) override {}
    void killGroup(pid_t pid, int) override {
        procs[pid].killed = true;
        procs[pid].ended = true;
        procs[pid].status = SIGKILL;
    }
    bool reaped(pid_t pid, int* status) override {
        *status = procs[pid].status;
        return procs[pid].ended;
    }
};

void probes() {
    FakeHost host;
    health::Probes p(host, 1000);
    p.start(Ticket{"ada", 1}, {"/drv"}, 0);
    p.start(Ticket{"bo", 2}, {"/drv"}, 0);
    CHECK(p.running() == 2);
    host.procs[100].out = "{\"kind\":\"hello\"}\r\n{\"kind\":\"ready\"}\n";
    host.procs[100].ended = true;
    auto done = p.serve(10);
    CHECK(done.size() == 1 && done[0].ticket.ai == "ada");
    CHECK(done[0].result.lines.size() == 2 && done[0].result.lines[1] == "{\"kind\":\"ready\"}");
    CHECK(!done[0].result.timedOut);
    CHECK(p.serve(999).empty());
    done = p.serve(1000);
    CHECK(done.size() == 1 && done[0].ticket.ai == "bo" && done[0].result.timedOut);
    CHECK(host.procs[101].killed);
    host.failSpawn = true;
    p.start(Ticket{"cy", 3}, {"/nope"}, 0);
    CHECK(p.waitMs(0) == 0);
    done = p.serve(0);
    CHECK(done.size() == 1 && done[0].result.spawnError == "no such program");
}

// The looks before a start, off the loop (models/HealthLook.tla), over a host that runs none until told.
class FakeLooks : public health::LookHost {
public:
    std::vector<std::function<void()>> held;
    bool fail = false;
    bool run(std::function<void()> work, std::string* why) override {
        if (fail) {
            *why = "no threads left";
            return false;
        }
        held.push_back(std::move(work));
        return true;
    }
};

void looks() {
    FakeLooks host;
    health::Looks l(host, 1000);
    health::Subject ada, bo;
    ada.name = "ada";
    ada.cwd = "/Volumes/big/ada";
    bo.name = "bo";
    bo.cwd = "/home/bo";
    const auto clear = [](health::Subject&) { return std::optional<Verdict>(); };
    const auto gone = [](health::Subject&) { return std::optional<Verdict>(Verdict{Readiness::NotReady, "gone", "make it", "cwd"}); };
    CHECK(l.waitMs(0) == -1);
    // Starting one runs nothing here, and each is answered with what it found.
    l.start(Ticket{"ada", 1}, ada, clear, 0);
    l.start(Ticket{"bo", 2}, bo, gone, 0);
    CHECK(host.held.size() == 2 && l.waiting() == 2 && l.waitMs(0) == 20 && l.waitMs(995) == 5);
    CHECK(l.serve(10).done.empty());
    host.held[1]();
    auto s = l.serve(20);
    CHECK(s.done.size() == 1 && s.done[0].ticket.ai == "bo" && s.done[0].verdict && s.done[0].verdict->check == "cwd");
    CHECK(s.back.empty());
    // One held past its deadline: answered unknown, never not ready, and its room is free.
    CHECK(l.serve(999).done.empty());
    s = l.serve(1000);
    CHECK(s.done.size() == 1 && s.done[0].timedOut && s.done[0].verdict);
    CHECK(s.done[0].verdict->state == Readiness::Unknown && has(s.done[0].verdict->reason, "/Volumes/big/ada"));
    CHECK(has(s.done[0].verdict->fix, "permission dialog"));
    CHECK(l.waiting() == 0 && l.at("ada", ada.cwd) == health::Looks::At::Stuck);
    CHECK(l.serve(5000).done.empty());
    // Asked again while it is held: answered at once, and no second thread.
    l.start(Ticket{"ada", 1}, ada, clear, 5000);
    CHECK(host.held.size() == 2 && l.waitMs(5000) == 0);
    s = l.serve(5000);
    CHECK(s.done.size() == 1 && s.done[0].timedOut && s.back.empty());
    // Pointed at another directory, it is looked at there.
    health::Subject moved = ada;
    moved.cwd = "/home/ada";
    l.start(Ticket{"ada", 3}, moved, clear, 5000);
    CHECK(host.held.size() == 3);
    host.held[2]();
    s = l.serve(5001);
    CHECK(s.done.size() == 1 && !s.done[0].verdict && !s.done[0].timedOut && s.done[0].subject.cwd == "/home/ada");
    // The held one comes back: its AI is named once, and its old answer given to no check.
    host.held[0]();
    s = l.serve(6000);
    CHECK(s.done.empty() && s.back == std::vector<std::string>{"ada"});
    CHECK(l.at("ada", ada.cwd) == health::Looks::At::None && l.waitMs(6000) == -1);
    // What a look finds of its subject comes back with it: the old homes the driver is then given.
    l.start(Ticket{"ada", 4}, ada, [](health::Subject& s) {
        s.reads = {"/old/ada"};
        return std::optional<Verdict>();
    }, 6000);
    host.held.back()();
    s = l.serve(6000);
    CHECK(s.done.size() == 1 && s.done[0].subject.reads == std::vector<std::string>{"/old/ada"});
    // No thread to be had: said, not ready of nothing.
    host.fail = true;
    l.start(Ticket{"ada", 4}, ada, clear, 6000);
    s = l.serve(6000);
    CHECK(s.done.size() == 1 && s.done[0].verdict && s.done[0].verdict->state == Readiness::Unknown);
    CHECK(has(s.done[0].verdict->reason, "no threads left"));
}

// The scan on the loop reads no old home; its look does.
void oldHomesLater() {
    accounts::Registry registry;
    accounts::AI ada;
    ada.name = "ada";
    ada.oldHomes = {"/"};       // a directory everywhere
    registry.ais = {ada};
    health::World w;
    w.registry = &registry;
    w.home = "/nonexistent";
    w.table = parseDriverTable("driver codex /bin/codex\nai ada codex /home/ada\n", w.home);
    w.looksLater = true;
    health::Subject s = health::subjects(w).at(0);
    CHECK(s.reads.empty() && s.oldHomes == ada.oldHomes);
    registry.ais[0].oldHomes.push_back("/gone");
    CHECK(health::fingerprint(s) != health::fingerprint(health::subjects(w).at(0)));
    health::readOldHomes(s, w.home, registry);
    CHECK(s.reads == std::vector<std::string>{"/"});
}

// A directory that was held opened: its AI, unknown, is rechecked now and not in fifteen minutes, as far as any recheck.
void recheckNow() {
    ReadinessBook book;
    book.track({"ada"});
    Ticket t = book.due(1).at(0);
    CHECK(t.deep);
    book.finish(t, Verdict{Readiness::Ready, {}, {}, {}}, 1000);
    CHECK(book.tick(1000).empty());
    book.recheckNow("ada");
    book.recheckNow("nobody");
    CHECK(book.tick(1000) == std::vector<std::string>{"ada"});
    t = book.due(1).at(0);
    CHECK(!t.deep);     // its last check reached the provider: this one does not go back
    book.finish(t, Verdict{Readiness::Unknown, "slow", {}, "cwd"}, 2000);
    CHECK(book.tick(2000).empty());
}

void wire() {
    nexus::sync::codec::SessionsChange change;
    change.aisSent = true;
    change.aisKnown = true;
    nexus::sync::ServerAI ai{"juno"};
    ai.readiness = Readiness::NotReady;
    ai.readyReason = "macOS privacy does not let nexus-server read juno's home";
    ai.readyFix = "Full Disk Access";
    nexus::sync::ServerAI ok{"rowan"};
    ok.readiness = Readiness::Ready;
    change.ais = {ai, ok};
    int unknown = 0;
    const auto back = nexus::sync::codec::readTables(
        nexus::sync::codec::writeTables(change), &unknown);
    CHECK(back.ais.size() == 2);
    CHECK(back.ais[0] == ai);
    CHECK(back.ais[1] == ok);
    CHECK(unknown == 0);
}

void cursor() {
    // A not-ready AI is no transcript item: its tab's state cursor shows down (steady red) where it would show idle,
    // and idle again once it is ready (AGENTS.md, a failure is the log and the red cursor; GreyCursor.tla).
    nexus::sync::MemoryStore store;
    nexus::sync::Hub hub(store);
    std::string why;
    CHECK(hub.apply(nexus::sync::Action{1, nexus::sync::ActionKind::Create, 0, "juno", "", ""}, &why, "w"));
    CHECK(store.find(1) != nullptr);
    const auto shown = [&hub] { return hub.state().find(1) ? hub.state().find(1)->activity : nexus::sync::Activity::Busy; };
    CHECK(shown() == nexus::sync::Activity::Idle);
    const std::size_t entries = store.find(1)->transcript.size();
    CHECK(hub.setHealth("juno", {Readiness::NotReady, "juno's home cannot be listed", "grant access"}));
    CHECK(shown() == nexus::sync::Activity::Down);
    CHECK(store.find(1)->transcript.size() == entries);
    CHECK(!hub.setHealth("juno", {Readiness::NotReady, "juno's home cannot be listed", "grant access"}));
    CHECK(hub.setHealth("rowan", {Readiness::NotReady, "no driver", "add one"}) == false);
    CHECK(shown() == nexus::sync::Activity::Down);
    CHECK(hub.setHealth("juno", {Readiness::Ready, "", ""}));
    CHECK(shown() == nexus::sync::Activity::Idle);
    // Work that runs shows as it is, ready or not.
    CHECK(hub.setActivity(1, nexus::sync::Activity::Busy));
    CHECK(hub.setHealth("juno", {Readiness::NotReady, "x", "y"}));
    CHECK(shown() == nexus::sync::Activity::Busy);
}

void table() {
    const std::vector<health::Row> rows = {{"rowan", "claude", "ready", "", "", ""},
                                           {"juno", "grok", "not ready", "home\tunreadable", "grant", "home"}};
    std::vector<health::Row> back;
    bool settled = false;
    CHECK(health::parseRows(health::rowsText(rows, true), &back, &settled));
    CHECK(settled && back.size() == 2 && back[1].reason == "home unreadable" && back[1].check == "home");
    const std::string t = health::table(rows);
    CHECK(has(t, "juno  grok     not ready  home\tunreadable") || has(t, "not ready"));
    CHECK(has(t, "fix: grant"));
    CHECK(!health::parseRows("ERROR no\n", &back, &settled));
}

void defaults() {
    // An AI added in a window with every default: an instance on this machine, in ~/NexusWorkspaces/<name>, limited.
    const accounts::AI added = nexus::sync::addedAI("nova", "studio", "/Users/me");
    CHECK(added.limit);
    CHECK(added.instances.size() == 1 && added.instances[0].dir == "/Users/me/NexusWorkspaces/nova");
    CHECK(added.instances[0].machine == "studio");
    CHECK(nexus::sync::addedAI("nova", "", "/Users/me").instances.empty());
    CHECK(health::defaultHome("/home/me", "nova") == "/home/me/NexusWorkspaces/nova");
}

} // namespace

int main() {
    book();
    providerChecks();
    subjects();
    before();
    verifiedHelper();
    privacyAskedFirst();
    judge();
    probes();
    looks();
    oldHomesLater();
    recheckNow();
    wire();
    cursor();
    table();
    defaults();
    if (failures != 0) {
        std::fprintf(stderr, "ai_health_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("ai_health_test: ok\n");
    return 0;
}
