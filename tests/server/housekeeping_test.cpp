// nexus keeps house (src/server/housekeeping.h, docs/housekeeping.md): each rule, with every "never" planted and shown
// to survive a run; the judgement made again at the removal; dry runs remove nothing; the timer and the pressure
// trigger; the run's command line; and the real Fs on files inside this test's working directory (an open file is in
// use, a read-only tree is erased, a keep mark holds). Time is an argument: no clock, no sockets, no network.
//
//   housekeeping_test [group]   groups: rules never recheck dry schedule args floor posix policy aiclone gitguard hostroots
//                               (all when none)

#include "server/housekeeping.h"
#include "server/housekeeping_posix.h"
#include "housekeeping_fake.h"
#include "policy/host.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using namespace nexus::housekeeping;

namespace {

int failures = 0;

void check(bool ok, const char* what, const std::string& got = {}) {
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s%s%s\n", what, got.empty() ? "" : ": ", got.c_str());
}

constexpr std::int64_t kNow = 1'800'000'000;
constexpr std::int64_t kDay = 86400;
const std::string kHome = "/Users/u";
const std::string kRoot = "/Users/u/NexusWorkspaces";

Settings settings() {
    Settings s;
    s.home = kHome;
    s.roots = {kRoot};
    s.temps = {"/tmp"};
    s.jobsDir = kHome + "/.nexus-jobs";
    return s;
}

Facts old(Facts f = {}) {
    f.newest = kNow - 3 * kDay;
    f.bytes = 3 * kGiB;
    return f;
}

Facts build(const std::string& source) {
    Facts f = old();
    f.cmakeCache = true;
    f.cmakeHome = source;
    return f;
}

Facts clone(bool clean, bool pushed) {
    Facts f = old();
    f.git = true;
    f.newest = kNow - 30 * kDay;
    f.clean = clean;
    f.pushed = pushed;
    return f;
}

std::vector<Line> runAll(Fs& fs, const Settings& s, bool dry = false) {
    Run run(fs, s, kNow, dry, "test");
    while (run.step()) {}
    return run.lines();
}

const Line* lineOf(const std::vector<Line>& lines, const std::string& path) {
    for (const auto& l : lines)
        if (l.path == path) return &l;
    return nullptr;
}

std::string outcomeOf(const std::vector<Line>& lines, const std::string& path) {
    const Line* l = lineOf(lines, path);
    return l ? outcomeName(l->outcome) : "none";
}

// What each class is, and that each goes when it should.
void rules() {
    FakeFs fs;
    const std::string a = kRoot + "/ada/nexus";
    fs.add(a + "/build", build(a));
    Facts nm = old();
    nm.lockBeside = true;
    fs.add(kRoot + "/ada/web/node_modules", nm);
    Facts big = old();
    big.goCache = true;
    big.bytes = 30 * kGiB;
    fs.add(kRoot + "/ada/gocache", big);
    Facts small = old();
    small.goCache = true;
    small.bytes = 2 * kGiB;
    fs.add(kRoot + "/ada/gocache-small", small);
    fs.add(kRoot + "/ada/model/states/26-11-30-10-00-00", old());
    fs.add(kRoot + "/ada/model/states/not-a-run", old());
    fs.add("/tmp/nx-work-abc", old());
    fs.add("/tmp/someone-elses", old());
    Facts done = old();
    done.collected = true;
    done.collectedAt = kNow - 2 * kDay;
    fs.add(kHome + "/.nexus-jobs/0123456789abcdef", done);
    Facts recent = old();
    recent.collected = true;
    recent.collectedAt = kNow - 3600;
    fs.add(kHome + "/.nexus-jobs/1123456789abcdef", recent);
    fs.add(kHome + "/.nexus-jobs/2123456789abcdef", old());
    // A driver's spilled tool answers, in an AI's work dir that is a clone, and one a driver wrote to an hour ago.
    fs.add(kRoot + "/ada/work", clone(false, false));
    fs.add(kRoot + "/ada/work/.nexus-spill-a1b2c3", old());
    Facts fresh = old();
    fresh.newest = kNow - 3600;
    fs.add(kRoot + "/ada/work/.nexus-spill-d4e5f6", fresh);
    fs.add(kRoot + "/ada/work/nexus-spill-not-ours", old());
    const auto lines = runAll(fs, settings());
    check(outcomeOf(lines, kRoot + "/ada/work/.nexus-spill-a1b2c3") == "removed",
        "a driver's spill folder untouched for 3 days goes, from inside a dirty clone",
        outcomeOf(lines, kRoot + "/ada/work/.nexus-spill-a1b2c3"));
    check(fs.has(kRoot + "/ada/work/.nexus-spill-d4e5f6"), "a spill folder written an hour ago stays");
    check(fs.has(kRoot + "/ada/work/nexus-spill-not-ours"), "a folder without the dot prefix is not a spill");
    check(fs.has(kRoot + "/ada/work"), "the clone stays");
    const Line* spill = lineOf(lines, kRoot + "/ada/work/.nexus-spill-a1b2c3");
    check(spill && std::string(kindName(spill->kind)) == "tool output spill", "the line names the class");
    check(outcomeOf(lines, a + "/build") == "removed", "a build tree untouched for 3 days goes",
        outcomeOf(lines, a + "/build"));
    check(!fs.has(a + "/build"), "and is gone");
    check(fs.has(a), "its source stays");
    check(outcomeOf(lines, kRoot + "/ada/web/node_modules") == "removed", "node_modules beside its lock goes");
    check(outcomeOf(lines, kRoot + "/ada/gocache") == "removed", "a cache past its size goes");
    check(fs.has(kRoot + "/ada/gocache-small"), "a cache within its size stays");
    check(outcomeOf(lines, kRoot + "/ada/model/states/26-11-30-10-00-00") == "removed", "a TLC run's states go");
    check(fs.has(kRoot + "/ada/model/states/not-a-run"), "anything else in states stays");
    check(outcomeOf(lines, "/tmp/nx-work-abc") == "removed", "nexus's own temporary directory goes");
    check(fs.has("/tmp/someone-elses"), "another program's temporary directory stays");
    check(outcomeOf(lines, kHome + "/.nexus-jobs/0123456789abcdef") == "removed",
        "an ssh job whose exit came home two days ago goes");
    check(fs.has(kHome + "/.nexus-jobs/1123456789abcdef"), "one whose exit came home an hour ago stays");
    check(fs.has(kHome + "/.nexus-jobs/2123456789abcdef"), "one whose exit never came home stays");
    const Line* l = lineOf(lines, a + "/build");
    check(l && l->bytes == 3 * kGiB && l->why.find("untouched 3 days") != std::string::npos,
        "the line says its size and why", l ? l->why : "");
    check(lineText(*l, kNow).find("removed " + a + "/build (build output, 3.0 GiB): untouched 3 days") !=
        std::string::npos, "the log line", lineText(*l, kNow));
    check(fs.erased.size() == fs.asides.size(), "each removal is set aside, then erased");
}

// Every "never" of docs/housekeeping.md, planted, survives a run that removes everything it may.
void never() {
    FakeFs fs;
    Settings s = settings();
    s.clones = true;   // even with whole clones on
    s.keep = {kRoot + "/ada/kept"};
    // A source tree, an AI's memory and cairns: no class at all.
    fs.add(kRoot + "/ada/src", old());
    fs.add(kRoot + "/ada/memory", old());
    fs.add(kRoot + "/ada/cairns", old());
    // A clone with uncommitted or stashed work, and one with commits on no remote branch.
    fs.add(kRoot + "/ada/dirty", clone(false, true));
    fs.add(kRoot + "/ada/unpushed", clone(true, false));
    // A build tree in use (a process's working directory or open file in it), and one touched an hour ago.
    Facts busy = build(kRoot + "/ada/x");
    busy.busy = true;
    fs.add(kRoot + "/ada/x/build", busy);
    Facts fresh = build(kRoot + "/ada/y");
    fresh.newest = kNow - 3600;
    fs.add(kRoot + "/ada/y/build", fresh);
    // An in-source build: its CMakeCache.txt beside the source.
    fs.add(kRoot + "/ada/insource", build(kRoot + "/ada/insource"));
    // A build tree holding the keep mark, and one under the settings' keep list.
    Facts marked = build(kRoot + "/ada/z");
    marked.keepMark = true;
    fs.add(kRoot + "/ada/z/build", marked);
    fs.add(kRoot + "/ada/kept/build", build(kRoot + "/ada/kept"));
    // Outside every managed root, and the server's own directory (never a root, whatever the settings say).
    fs.add("/Users/u/Documents/build", build("/Users/u/Documents"));
    fs.add(kHome + "/.nexus/server/store", build("/elsewhere"));
    s.roots.push_back(kHome + "/.nexus");
    s.roots.push_back(kHome);
    s.roots.push_back("/");
    s = floored(s);
    const auto lines = runAll(fs, s);
    for (const std::string p : {"/ada/src", "/ada/memory", "/ada/cairns", "/ada/dirty", "/ada/unpushed", "/ada/x/build",
             "/ada/y/build", "/ada/insource", "/ada/z/build", "/ada/kept/build"}) {
        check(fs.has(kRoot + p), "survives", p);
        check(outcomeOf(lines, kRoot + p) != "removed", "is not said removed", p);
    }
    check(fs.has("/Users/u/Documents/build"), "outside the managed roots survives");
    check(fs.has(kHome + "/.nexus/server/store"), "the server's store survives");
    check(s.roots == std::vector<std::string>{kRoot}, "no root is the home directory, ~/.nexus or /",
        s.roots.empty() ? "" : s.roots.back());
    check(fs.asides.empty() && fs.erased.empty(), "nothing was set aside or erased");
    // The scan never walks outside a root; the judgement refuses it again on its own (its second guard).
    Facts elsewhere = build("/elsewhere");
    elsewhere.exists = true;
    const Judgement outside = judge(Kind::Build, elsewhere, s, kNow, false);
    check(!outside.eligible && outside.why == "it is outside the directories nexus manages",
        "judged outside the managed directories: never", outside.why);

    // A clean, pushed clone under a host root is listed and stays, by default.
    FakeFs listed;
    listed.add(kRoot + "/ada/old-clone", clone(true, true));
    Settings hosted = settings();
    hosted.hostRoots = {kRoot};
    const auto byDefault = runAll(listed, hosted);
    check(outcomeOf(byDefault, kRoot + "/ada/old-clone") == "listed", "a clean, pushed clone is listed",
        outcomeOf(byDefault, kRoot + "/ada/old-clone"));
    check(listed.has(kRoot + "/ada/old-clone"), "and stays");
    Settings on = hosted;
    on.clones = true;
    check(outcomeOf(runAll(listed, on), kRoot + "/ada/old-clone") == "removed",
        "removed only when housekeeping.remove.clones is on");
}

// Each candidate is judged again when its turn comes: what changed since the scan holds.
void recheck() {
    FakeFs fs;
    const std::string a = kRoot + "/ada/a/build", b = kRoot + "/ada/b/build", c = kRoot + "/ada/c";
    fs.add(a, build(kRoot + "/ada/a"));
    fs.add(b, build(kRoot + "/ada/b"));
    fs.add(c, clone(true, true));
    Settings s = settings();
    s.clones = true;
    s.hostRoots = {kRoot};
    Run run(fs, s, kNow, false, "test");
    check(run.step() && run.phase() == Run::Phase::Claim, "the scan is one step");
    check(run.pending().size() == 3, "it lists all three", std::to_string(run.pending().size()));
    // After the scan: a build starts in a, b is touched, c gets a commit nobody pushed.
    fs.nodes[a].busy = true;
    fs.nodes[b].newest = kNow;
    fs.nodes[c].pushed = false;
    while (run.step()) {}
    check(fs.has(a) && fs.has(b) && fs.has(c), "none of them goes");
    for (const auto& l : run.lines()) check(l.outcome == Outcome::Kept, "each is kept, saying why", l.why);
    check(run.phase() == Run::Phase::Done, "the run ends");

    // A removal that fails is said, and the next run finishes what was set aside.
    FakeFs failing;
    failing.add(a, build(kRoot + "/ada/a"));
    failing.failAside = true;
    const auto lines = runAll(failing, settings());
    check(outcomeOf(lines, a) == "failed" && failing.has(a), "a refused rename fails loudly and keeps it");
    FakeFs left;
    const std::string leftover = kRoot + "/ada/a/" + std::string(kAsidePrefix) + "1-1-build";
    left.add(leftover, old());
    const auto finished = runAll(left, settings());
    check(!left.has(leftover) && outcomeOf(finished, leftover) == "removed", "an earlier run's leftover is erased");
    check(left.asides.empty(), "without being set aside again");
}

void dry() {
    FakeFs fs;
    fs.add(kRoot + "/ada/a/build", build(kRoot + "/ada/a"));
    fs.add("/tmp/nx-work-1", old());
    const auto before = fs.nodes;
    const auto lines = runAll(fs, settings(), true);
    check(fs.nodes == before, "a dry run changes nothing");
    check(fs.asides.empty() && fs.erased.empty(), "and sets nothing aside");
    check(lines.size() == 2 && lines[0].outcome == Outcome::Would && lines[1].outcome == Outcome::Would,
        "it says what would go", std::to_string(lines.size()));
    Run run(fs, settings(), kNow, true, "asked");
    while (run.step()) {}
    check(run.summary().find("dry run") == 0 && run.summary().find("would remove 2 (6.0 GiB)") != std::string::npos,
        "its summary", run.summary());
    Settings s = settings();
    s.dryRun = true;
    check(runArgs(s, true, "asked", {}).back() == "asked", "the run's arguments end with the reason");
}

void schedule() {
    Settings s = settings();
    const std::int64_t start = kNow;
    Schedule sch(start);
    const Space roomy{"/Volumes/nova", 900 * kGiB, 1800 * kGiB};
    const Space full{"/Volumes/nova", 8 * kGiB, 1800 * kGiB};
    check(!sch.due(start, {roomy}, s), "nothing is due at the start");
    check(sch.due(start + s.firstSeconds, {roomy}, s) == std::optional<std::string>("timer"), "the first run");
    // Low space: a run at once, saying why.
    const auto p = sch.due(start + 1, {full}, s);
    check(p && p->rfind("pressure: /Volumes/nova has 8.0 GiB free of 1800.0 GiB", 0) == 0, "low space runs at once",
        p ? *p : "none");
    check(low(full, s) && !low(roomy, s), "low is under the larger of 10% and 50 GiB");
    Space small{"/x", 6 * kGiB, 50 * kGiB};
    check(low(small, s), "a small volume is low under 50 GiB");
    sch.started(start + 1, true);
    check(!sch.due(start + 2, {full}, s) && sch.running(), "never while one runs");
    sch.ended();
    check(!sch.due(start + 60, {full}, s), "no second pressure run within the repeat time");
    check(sch.due(start + 1 + s.pressureRepeatSeconds, {full}, s).has_value(), "then again while it stays low");
    check(sch.due(start + 1 + s.everySeconds, {roomy}, s) == std::optional<std::string>("timer"), "the timer after a run");
    check(!sch.due(start + s.everySeconds, {roomy}, s), "not before");
    Settings off = s;
    off.enabled = false;
    check(!sch.due(start + 10 * s.everySeconds, {full}, off), "off: never");
    // A test harness's server (NEXUS_HOUSEKEEPING=off): no run on the timer or for space, however low; the space is not
    // even looked at, and the poll waits for the next look only. Any other value leaves it scheduled.
    Settings harness = s;
    harness.scheduled = scheduledFromEnvironment("off");
    check(!harness.scheduled, "NEXUS_HOUSEKEEPING=off: not scheduled");
    check(scheduledFromEnvironment(nullptr) && scheduledFromEnvironment("") && scheduledFromEnvironment("on") &&
        scheduledFromEnvironment("OFF"), "unset or any other value: scheduled");
    Schedule test(start);
    check(!test.due(start + 1, {full}, harness), "a harness's server: no pressure run");
    check(!test.due(start + 10 * s.everySeconds, {full}, harness), "a harness's server: no timer run");
    check(!test.lookDue(start, harness), "a harness's server never looks at the space");
    test.looked(start);   // as the server's pass marks it (Server::houseServe), so its poll never spins
    check(test.waitSeconds(start, harness) == s.pressureCheckSeconds, "a harness's server waits for the next look",
        std::to_string(test.waitSeconds(start, harness)));
    Schedule look(start);
    check(look.lookDue(start, s), "free space is looked at first thing");
    look.looked(start);
    check(!look.lookDue(start + 10, s) && look.lookDue(start + s.pressureCheckSeconds, s), "then each check time");
    check(look.waitSeconds(start, s) == s.pressureCheckSeconds, "the poll waits for the next look",
        std::to_string(look.waitSeconds(start, s)));
    // At most one run at a time, across swaps (2026-12-05: four runs at once on the Studio, one left by each swap of
    // the day, three of them for aurora's low disk): the image swapped to adopts the run its image before started, as
    // its status names it, rather than start a second beside it. While the adopted run goes nothing is due, however
    // low the disk; after it, the pressure repeat and the timer count from its start. Plant: make Schedule::adopt do
    // nothing; the swapped-to schedule starts a second pressure run at once.
    const Running going{4242, start - 600, "pressure: /Volumes/nova has 8.0 GiB free of 1800.0 GiB"};
    check(runningFrom(runningText(going, false)) == std::optional<Running>(going), "the status names the run going");
    check(!runningFrom("housekeeping: running since 2026-12-05 14:35:16 UTC (timer)\n"),
          "a run from before names no process: nothing to adopt");
    check(!runningFrom(runningText(going, false).substr(0, 20)) && !runningFrom("housekeeping: last run ..."),
          "an ended run's status, or garbage, names none");
    Schedule swapped(start);                        // the image swapped to: a schedule of its own, from now
    check(swapped.due(start, {full}, s).has_value(), "with nothing adopted a low disk starts a run at once");
    swapped.adopt(going);
    check(swapped.running() && !swapped.due(start, {full}, s) && !swapped.due(start + s.everySeconds, {full}, s),
          "an adopted run: nothing is due while it goes");
    swapped.ended();
    check(!swapped.due(start + 60, {full}, s), "after it, no pressure run within the repeat of its start");
    check(swapped.due(going.started + s.pressureRepeatSeconds, {full}, s).has_value(), "then again while it stays low");
    Schedule timed(start);
    timed.adopt({4243, start - 60, "timer"});
    timed.ended();
    check(!timed.due(start + s.firstSeconds, {roomy}, s), "an adopted timer run: the next timer counts from it");
    check(timed.due(start - 60 + s.everySeconds, {roomy}, s) == std::optional<std::string>("timer"), "then the timer");
}

void args() {
    Settings s = settings();
    s.keep = {"/k"};
    s.hostRoots = {kRoot + "/mirrors"};
    s.aiRoots = {kRoot + "/ada"};
    s.cache = false;
    s.spill = false;
    s.clones = true;
    s.quietSeconds = 7200;
    const auto a = runArgs(s, true, "pressure: x", {"/busy"});
    Settings back;
    bool dryRun = false;
    std::string reason, why;
    std::vector<std::string> busy;
    check(parseArgs(a, &back, &dryRun, &reason, &busy, &why), "the arguments read back", why);
    back.enabled = s.enabled;
    back.dryRun = s.dryRun;
    check(back.roots == s.roots && back.temps == s.temps && back.jobsDir == s.jobsDir && back.keep == s.keep &&
        back.tempPrefixes == s.tempPrefixes && back.hostRoots == s.hostRoots && back.aiRoots == s.aiRoots && !back.cache && !back.spill && back.build && back.clones && back.quietSeconds == 7200,
        "the same settings");
    check(dryRun && reason == "pressure: x" && busy == std::vector<std::string>{"/busy"}, "dry run, reason, busy");
    check(!parseArgs({"--home", "/h", "--quiet", "-1"}, &back, &dryRun, &reason, &busy, &why) &&
        why.find("whole number") != std::string::npos, "a bad number is refused", why);
    check(!parseArgs({"--home", "/h", "--off", "src"}, &back, &dryRun, &reason, &busy, &why) &&
        why.find("no class src") != std::string::npos, "an unknown class is refused", why);
    check(!parseArgs({"--root", "/r"}, &back, &dryRun, &reason, &busy, &why), "the home is needed");
}

void rootFloors() {
    std::vector<std::string> dropped;
    const auto kept = rootFloor({"/", kHome, "/Users", kHome + "/.nexus", kHome + "/.nexus/server", kHome + "/.ssh",
        kHome + "/.config/nova-bus", kHome + "/Library/Caches", "relative", kRoot + "/../x", kRoot, kRoot + "/ada",
        "/Volumes/nova/ai"}, kHome, &dropped);
    check(kept == std::vector<std::string>{kRoot, "/Volumes/nova/ai"}, "only work roots stay; one inside another is covered");
    check(dropped.size() == 10, "each refused path is said", std::to_string(dropped.size()));
    // A person's own folders, and anything in them, are refused as roots, temps and the jobs directory alike.
    for (const char* personal : {"/Documents", "/Documents/proj", "/Desktop", "/Downloads/x", "/Pictures", "/Movies",
             "/Music", "/Public", "/Applications", "/.Trash", "/.gnupg", "/.aws/sso", "/.kube", "/.docker"}) {
        std::vector<std::string> refused;
        check(rootFloor({kHome + personal}, kHome, &refused).empty() && refused.size() == 1,
            "a person's folder is never a root", personal);
    }
    // A name that only starts like one is not one.
    check(rootFloor({kHome + "/DocumentsBuild"}, kHome) == std::vector<std::string>{kHome + "/DocumentsBuild"},
        "the floor matches whole folder names");
    Settings personal = settings();
    personal.roots = {kHome + "/Documents", kRoot};
    personal.temps = {kHome + "/Downloads"};
    personal.jobsDir = kHome + "/Desktop/jobs";
    std::vector<std::string> personalDropped;
    personal = floored(personal, &personalDropped);
    check(personal.roots == std::vector<std::string>{kRoot} && personal.temps.empty() && personal.jobsDir.empty() &&
            personalDropped.size() == 3, "floored drops a person's folders from every place it names");
    check(!managed(kHome + "/Documents/proj/build", personal), "nothing in a person's folder is managed");
    check(!managed(kRoot, settings()), "a root itself is never removed");
    check(managed(kRoot + "/a", settings()) && !managed("/Users/u/Desktop/a", settings()), "strictly inside a root");
}

// The real Fs, on files planted inside this test's working directory.
void posix() {
    namespace fs = std::filesystem;
    char fixture[] = "housekeeping-posix-XXXXXX";
    if (!::mkdtemp(fixture)) {
        check(false, "create a private housekeeping fixture", std::strerror(errno));
        return;
    }
    const fs::path base = fs::absolute(fixture);
    std::ofstream(base / ".metadata_never_index");
    fs::create_directories(base / "root/ada/proj/build/sub");
    fs::create_directories(base / "root/ada/proj/src");
    fs::create_directories(base / "root/ada/busy/build");
    fs::create_directories(base / "root/ada/kept/build");
    fs::create_directories(base / "root/ada/ro/build/mod/pkg");
    auto write = [](const fs::path& p, const std::string& text) { std::ofstream(p) << text; };
    const std::string root = (base / "root").string();
    for (const char* proj : {"proj", "busy", "kept", "ro"}) {
        const fs::path b = base / "root/ada" / proj / "build";
        write(b / "CMakeCache.txt", "# cache\nCMAKE_HOME_DIRECTORY:INTERNAL=" + (base / "root/ada" / proj).string() +
            "\n");
        write(b / "big.o", std::string(8192, 'x'));
    }
    write(base / "root/ada/proj/build/sub/a.o", "x");
    write(base / "root/ada/proj/src/main.cpp", "int main() {}\n");
    write(base / "root/ada/kept/build" / std::string(kKeepMark), "");
    write(base / "root/ada/ro/build/mod/pkg/f.go", "package pkg\n");
    // Every file dated a week before kNow.
    for (const auto& e : fs::recursive_directory_iterator(base)) {
        const timespec times[2] = {{kNow - 7 * kDay, 0}, {kNow - 7 * kDay, 0}};
        ::utimensat(AT_FDCWD, e.path().c_str(), times, AT_SYMLINK_NOFOLLOW);
    }
    // A read-only tree, as Go's module cache leaves one.
    ::chmod((base / "root/ada/ro/build/mod/pkg").c_str(), 0555);
    ::chmod((base / "root/ada/ro/build/mod").c_str(), 0555);
    // This process holds a file open in one build tree: it is in use.
    const int held = ::open((base / "root/ada/busy/build/big.o").c_str(), O_RDONLY);
    check(held >= 0, "the test holds a file open");

    Settings s;
    s.home = "/nonexistent-home";
    s.roots = {root};
    const auto real = makePosixFs({}, {root});
    Run run(*real, s, kNow, false, "test");
    while (run.step()) {}
    for (const auto& l : run.lines()) std::fprintf(stderr, "  %s\n", lineText(l, kNow).c_str());
    check(!fs::exists(base / "root/ada/proj/build"), "the build tree is erased");
    check(fs::exists(base / "root/ada/proj/src/main.cpp"), "its source stays");
    check(fs::exists(base / "root/ada/busy/build/big.o"), "a build tree with a file open in it stays");
    check(fs::exists(base / "root/ada/kept/build"), "a build tree holding the keep mark stays");
    check(!fs::exists(base / "root/ada/ro/build"), "a read-only tree is erased too");

    // SEC-06: symlinks at the target or along intermediate workspace components are never traversed, chmod'd, or erased.
    const fs::path victim = base / "victim";
    fs::create_directories(victim);
    write(victim / "secret.txt", "keep me");
    ::chmod(victim.c_str(), 0555);
    fs::create_directories(base / "root/ada/evil");
    fs::create_directory_symlink(victim, base / "root/ada/evil/build");
    fs::create_directory_symlink(victim, base / "root/ada/evil_dir");
    const std::string evilBuild = root + "/ada/evil/build";
    const std::string evilNested = root + "/ada/evil_dir/.nexus-housekeeping-aside-1";
    const auto dirsListed = real->dirs(root + "/ada");
    check(std::find(dirsListed.begin(), dirsListed.end(), "evil_dir") == dirsListed.end(),
          "symlink directories are excluded from dirs()");
    check(!real->facts(evilBuild, true, false).exists, "facts refuses a symlink leaf");
    check(!real->facts(evilNested, true, false).exists, "facts refuses traversal through an intermediate symlink");
    std::string why;
    check(!real->setAside(evilBuild, root + "/ada/evil/aside", &why), "setAside refuses a symlink leaf");
    check(!real->erase(evilBuild, &why), "erase refuses a symlink leaf");
    check(!real->erase(evilNested, &why), "erase refuses traversal through an intermediate symlink");
    check(fs::exists(victim / "secret.txt"), "victim outside managed root is untouched");
    struct stat victimSt{};
    check(::lstat(victim.c_str(), &victimSt) == 0 && (victimSt.st_mode & 0777) == 0555,
          "victim permissions were not modified through symlink");
    ::chmod(victim.c_str(), 0755);

    // Even when makePosixFs is constructed without roots, unpinned symlinks at parent or target are still refused.
    const auto unrooted = makePosixFs({});
    check(!unrooted->facts(evilBuild, false, false).exists && !unrooted->erase(evilNested, &why),
          "unrooted PosixFs also refuses symlink parent or leaf");
    // In use at the scan, it was never listed; the real Fs sees the open file, and the judgement says so.
    check(!lineOf(run.lines(), root + "/ada/busy/build"), "the busy one is not listed");
    const Facts busyFacts = real->facts(root + "/ada/busy/build", true, false);
    check(busyFacts.busy, "an open file makes a tree busy");
    check(judge(Kind::Build, busyFacts, s, kNow, true).why == "a process works in it", "and the judgement says why",
        judge(Kind::Build, busyFacts, s, kNow, true).why);
    // A process working in it (this one, for a moment) is busy too; its parent is not in it.
    const auto here = fs::current_path();
    fs::current_path(base / "root/ada/kept");
    check(real->facts(root + "/ada/kept", false, false).busy, "a working directory inside makes it busy");
    fs::current_path(here);
    check(!real->facts(root + "/ada/kept", false, false).busy, "and not once it leaves");
    const Line* proj = lineOf(run.lines(), root + "/ada/proj/build");
    check(proj && proj->bytes >= 8192 && proj->outcome == Outcome::Removed, "its size is counted");
    // Nothing set aside is left behind.
    for (const auto& e : fs::directory_iterator(base / "root/ada/proj"))
        check(e.path().filename().string().rfind(std::string(kAsidePrefix), 0) != 0, "no leftover",
            e.path().string());
    ::close(held);
    ::chmod((base / "root/ada/ro/build/mod").c_str(), 0755);
    ::chmod((base / "root/ada/ro/build/mod/pkg").c_str(), 0755);
    std::error_code ec;
    fs::remove_all(base, ec);
    check(!ec, "remove the private housekeeping fixture", ec.message());
}

// A clone an AI may write: housekeeping runs no git in it, keeps it whatever, and says why (2026-12-12: a filter
// driver planted in an AI clone's .git/config ran as the person on housekeeping's `git status`). Only a clone under a
// host root, whose .git the Fs finds this user's alone, is asked of git.
void aiClones() {
    FakeFs fs;
    Settings s = settings();
    s.clones = true;   // even with whole clones on
    const std::string host = "/srv/mirrors";
    s.roots.push_back(host);
    s.hostRoots = {host};
    fs.add(kRoot + "/ada/old", clone(true, true));
    fs.add(kRoot + "/ada/old/build", build(kRoot + "/ada/old"));
    fs.add(host + "/mirror", clone(true, true));
    Facts shared = clone(true, true);
    shared.gitRefused = ".git/config may be written by group or others";
    fs.add(host + "/shared", shared);
    const auto lines = runAll(fs, floored(s));
    const Line* ai = lineOf(lines, kRoot + "/ada/old");
    check(fs.has(kRoot + "/ada/old") && ai && ai->outcome == Outcome::Kept, "a clone in an AI's work root is kept",
        ai ? outcomeName(ai->outcome) : "no line");
    check(ai && ai->why == "housekeeping runs no git in it: " + std::string(kNotHostRoot), "and the log says why",
        ai ? ai->why : "");
    check(std::find(fs.gitAsked.begin(), fs.gitAsked.end(), kRoot + "/ada/old") == fs.gitAsked.end(),
        "git is never asked of it");
    check(outcomeOf(lines, kRoot + "/ada/old/build") == "removed", "a build tree inside it still goes",
        outcomeOf(lines, kRoot + "/ada/old/build"));
    check(outcomeOf(lines, host + "/mirror") == "removed", "a clean, pushed clone under a host root can go");
    const Line* sh = lineOf(lines, host + "/shared");
    check(fs.has(host + "/shared") && sh && sh->outcome == Outcome::Kept &&
        sh->why == "housekeeping runs no git in it: .git/config may be written by group or others",
        "one whose .git the Fs refuses is kept, saying why", sh ? sh->why : "no line");
    // The judgement itself refuses it, whatever else holds.
    Facts lying = clone(true, true);
    lying.gitRefused = "x";
    check(!judge(Kind::Clone, lying, s, kNow, true).eligible, "judged: never eligible");
    // A host root outside every root is dropped.
    Settings f = settings();
    f.hostRoots = {"/elsewhere", kRoot + "/mirrors"};
    std::vector<std::string> dropped;
    f = floored(f, &dropped);
    check(f.hostRoots == std::vector<std::string>{kRoot + "/mirrors"} &&
        std::find(dropped.begin(), dropped.end(), "/elsewhere") != dropped.end(), "a host root must be inside a root");
}

// A host root is checked against the AIs' directories and the temporary directories, resolved and case-folded: one that
// is, holds or sits in any of them is dropped, however it is spelt or linked (2026-12-12 review of #2009).
void hostRoots() {
    const std::map<std::string, std::string> links = {{"/srv/link", "/w/ada/x"}, {"/srv/ok", "/srv/ok"}};
    auto real = [&](const std::string& p) {
        const auto it = links.find(p);
        return it == links.end() ? std::string() : it->second;
    };
    std::vector<std::string> dropped;
    const auto kept = hostRootsApart({"/SRV/Work/ada", "/srv/link", "/tmp/m", "/srv", "/srv/ok", "/srv/work-other"},
        {"/srv/work", "/w/ada", "/tmp"}, real, &dropped);
    check(kept == std::vector<std::string>{"/srv/ok", "/srv/work-other"}, "only host roots apart from them all stay",
        kept.empty() ? "none" : kept.front());
    check(dropped == std::vector<std::string>{"/SRV/Work/ada", "/srv/link", "/tmp/m", "/srv"},
        "one in an AI's directory by another case, one linked into one, one in a temporary directory, one holding one",
        std::to_string(dropped.size()));
    // On the real file system: a host root that is a link into an AI's directory, and one inside a temporary directory.
    namespace fs = std::filesystem;
    char fixture[] = "housekeeping-hostroots-XXXXXX";
    if (!::mkdtemp(fixture)) {
        check(false, "create a private housekeeping fixture", std::strerror(errno));
        return;
    }
    const fs::path base = fs::absolute(fixture);
    fs::create_directories(base / "work/ada");
    fs::create_directories(base / "tmp/m");
    fs::create_directories(base / "mirrors");
    fs::create_directory_symlink(base / "work/ada", base / "linked");
    Settings s;
    s.home = "/nonexistent-home";
    s.aiRoots = {(base / "work").string()};
    s.temps = {(base / "tmp").string()};
    s.hostRoots = {(base / "linked").string(), (base / "tmp/m").string(), (base / "mirrors").string()};
    std::vector<std::string> out;
    keepHostRootsApart(&s, {}, {}, &out);
    check(s.hostRoots == std::vector<std::string>{(base / "mirrors").string()} && out.size() == 2,
        "the real check drops the link into an AI's directory and the temporary one", std::to_string(out.size()));
    Settings fromServer;
    fromServer.home = s.home;
    fromServer.hostRoots = {(base / "work/ada").string(), (base / "mirrors").string()};
    keepHostRootsApart(&fromServer, {(base / "work/ada").string()}, {}, nullptr);
    check(fromServer.hostRoots == std::vector<std::string>{(base / "mirrors").string()},
        "the server's AI directories count too");
    std::error_code ec;
    fs::remove_all(base, ec);
    check(!ec, "remove the private housekeeping fixture", ec.message());
}

// The real Fs and real git: a clone with a filter driver planted in its .git/config (what an AI can write) is kept and
// no git runs in it, so the filter never runs; under a host root, one whose .git group or others may write is kept the
// same; a host clone whose .git is this user's alone is asked of git; a plain build tree beside them still goes.
void gitGuard() {
    namespace fs = std::filesystem;
    ::umask(022);
    char fixture[] = "housekeeping-git-XXXXXX";
    if (!::mkdtemp(fixture)) {
        check(false, "create a private housekeeping fixture", std::strerror(errno));
        return;
    }
    const fs::path base = fs::absolute(fixture);
    std::ofstream(base / ".metadata_never_index");
    const fs::path marker = base / "FILTER-RAN";
    auto sh = [](const std::string& cmd) { return std::system(cmd.c_str()) == 0; };
    auto q = [](const fs::path& p) { return "'" + p.string() + "'"; };
    // A clean, pushed clone: a bare remote, one commit pushed, then the filter planted after (git add would run it).
    auto makeClone = [&](const fs::path& dir, bool plant) {
        fs::create_directories(dir.parent_path());
        const fs::path remote = base / ("remote-" + dir.filename().string() + ".git");
        bool ok = sh("git init -q --bare " + q(remote)) && sh("git init -q " + q(dir)) &&
            sh("printf 'hello\\n' > " + q(dir / "a")) && sh("printf '* filter=x\\n' > " + q(dir / ".gitattributes")) &&
            sh("git -C " + q(dir) + " add a .gitattributes") &&
            sh("git -C " + q(dir) + " -c user.name=t -c user.email=t@t commit -q -m one") &&
            sh("git -C " + q(dir) + " remote add origin " + q(remote)) &&
            sh("git -C " + q(dir) + " push -q origin HEAD:refs/heads/main") &&
            sh("git -C " + q(dir) + " fetch -q origin");
        if (plant) ok = ok && sh("git -C " + q(dir) + " config filter.x.clean " + q("touch " + marker.string() + "; cat"));
        check(ok, "make the clone", dir.string());
    };
    const fs::path aiRoot = base / "work", hostRoot = base / "host";
    makeClone(aiRoot / "ada/planted", true);
    makeClone(hostRoot / "shared", true);
    makeClone(hostRoot / "mine", false);
    ::chmod((hostRoot / "shared/.git/config").c_str(), 0664);
    // Under the host root, each with its .git this user's alone, but git told to read from outside the walk:
    // include.path, includeIf and commondir, each naming config with a filter that would leave its own marker.
    auto outsideFilter = [&](const std::string& name) {
        const fs::path cfg = base / ("outside-" + name + ".cfg");
        std::ofstream(cfg) << "[filter \"x\"]\n\tclean = touch " << (base / ("RAN-" + name)).string() << "; cat\n";
        return cfg;
    };
    makeClone(hostRoot / "inc", false);
    check(sh("git -C " + q(hostRoot / "inc") + " config include.path " + q(outsideFilter("inc"))), "plant include.path");
    makeClone(hostRoot / "incif", false);
    std::ofstream(hostRoot / "incif/.git/config", std::ios::app) << "[IncludeIf \"gitdir:/\"]\n\tpath = " <<
        outsideFilter("incif").string() << "\n";
    makeClone(hostRoot / "common", false);
    const fs::path other = base / "other.git";
    check(sh("cp -R " + q(hostRoot / "common/.git") + " " + q(other)), "copy a common directory");
    {
        const fs::path cfg = outsideFilter("common");
        check(sh("git --git-dir=" + q(other) + " config include.path " + q(cfg)), "the common directory's filter");
    }
    std::ofstream(hostRoot / "common/.git/commondir") << other.string() << "\n";
    // A stash whose commit carries a signature, in a clone whose own config asks for signatures shown and names a gpg
    // that leaves a marker: the stash list must never run it.
    makeClone(hostRoot / "signed", false);
    const fs::path gpg = base / "fake-gpg";
    std::ofstream(gpg) << "#!/bin/sh\ntouch " << (base / "RAN-gpg").string() << "\nexit 1\n";
    ::chmod(gpg.c_str(), 0755);
    const fs::path mk = base / "mk-signed.sh";
    std::ofstream(mk) << "set -e\nd=\"$1\"\nT=$(git -C \"$d\" rev-parse 'HEAD^{tree}')\nP=$(git -C \"$d\" rev-parse HEAD)\n"
        "C=$(printf 'tree %s\\nparent %s\\nauthor t <t@t> 1700000000 +0000\\ncommitter t <t@t> 1700000000 +0000\\n"
        "gpgsig -----BEGIN PGP SIGNATURE-----\\n \\n iQ==\\n -----END PGP SIGNATURE-----\\n\\nWIP on main\\n' \"$T\" \"$P\" | "
        "git -C \"$d\" hash-object -t commit -w --stdin)\n"
        "git -C \"$d\" update-ref --create-reflog -m WIP refs/stash \"$C\"\n"
        "git -C \"$d\" config log.showSignature true\ngit -C \"$d\" config gpg.program \"$2\"\n";
    check(sh("sh " + q(mk) + " " + q(hostRoot / "signed") + " " + q(gpg)), "make the signed stash");
    fs::create_directories(aiRoot / "ada/proj/build");
    fs::create_directories(aiRoot / "ada/proj/src");
    std::ofstream(aiRoot / "ada/proj/build/CMakeCache.txt") << "CMAKE_HOME_DIRECTORY:INTERNAL=" +
        (aiRoot / "ada/proj").string() + "\n";
    // Everything a month before kNow: each tracked file's time no longer matches the index, so a `git status` in a
    // clone hashes it again, through its clean filter.
    for (const auto& e : fs::recursive_directory_iterator(base)) {
        const timespec times[2] = {{kNow - 30 * kDay, 0}, {kNow - 30 * kDay, 0}};
        ::utimensat(AT_FDCWD, e.path().c_str(), times, AT_SYMLINK_NOFOLLOW);
    }
    Settings s;
    s.home = "/nonexistent-home";
    s.roots = {aiRoot.string(), hostRoot.string()};
    s.hostRoots = {hostRoot.string()};
    const auto real = makePosixFs({}, s.roots);
    Run run(*real, s, kNow, false, "test");
    while (run.step()) {}
    for (const auto& l : run.lines()) std::fprintf(stderr, "  %s\n", lineText(l, kNow).c_str());
    check(!fs::exists(marker), "the planted filter never ran");
    const Line* planted = lineOf(run.lines(), (aiRoot / "ada/planted").string());
    check(fs::exists(aiRoot / "ada/planted/.git") && planted && planted->outcome == Outcome::Kept &&
        planted->why == "housekeeping runs no git in it: " + std::string(kNotHostRoot),
        "the AI's clone is kept, and the log says why", planted ? planted->why : "no line");
    const Line* shared = lineOf(run.lines(), (hostRoot / "shared").string());
    check(fs::exists(hostRoot / "shared/.git") && shared && shared->outcome == Outcome::Kept &&
        shared->why == "housekeeping runs no git in it: .git/config may be written by group or others",
        "a host clone whose .git others may write is kept, saying why", shared ? shared->why : "no line");
    const Line* mine = lineOf(run.lines(), (hostRoot / "mine").string());
    check(fs::exists(hostRoot / "mine") && mine && mine->outcome == Outcome::Listed,
        "a host clone that is this user's alone is asked of git: clean and pushed, listed",
        mine ? std::string(outcomeName(mine->outcome)) + ": " + mine->why : "no line");
    check(!fs::exists(aiRoot / "ada/proj/build") && fs::exists(aiRoot / "ada/proj/src"),
        "a plain build tree is still erased, its source kept");
    // The real Fs alone refuses a .git that is a link or a file, even asked for git.
    fs::create_directories(hostRoot / "linked");
    fs::create_directory_symlink(hostRoot / "mine/.git", hostRoot / "linked/.git");
    fs::create_directories(hostRoot / "gitfile");
    std::ofstream(hostRoot / "gitfile/.git") << "gitdir: " << (hostRoot / "mine/.git").string() << "\n";
    const Facts linked = real->facts((hostRoot / "linked").string(), false, true);
    check(!linked.git || linked.gitRefused == "its .git is a symbolic link", "a linked .git is refused",
        linked.gitRefused);
    const Facts gitfile = real->facts((hostRoot / "gitfile").string(), false, true);
    check(gitfile.gitRefused == "its .git is a file naming another repository, not a directory of its own",
        "a gitfile is refused", gitfile.gitRefused);
    check(!fs::exists(marker), "and still no filter ran");
    for (const char* name : {"inc", "incif", "common", "gpg"})
        check(!fs::exists(base / (std::string("RAN-") + name)), "no planted command ran", name);
    const std::pair<const char*, const char*> refused[] = {
        {"inc", "its .git/config includes another file (include.path or includeIf)"},
        {"incif", "its .git/config includes another file (include.path or includeIf)"},
        {"common", "its .git/commondir names a common directory elsewhere"}};
    for (const auto& [name, why] : refused) {
        const Line* l = lineOf(run.lines(), (hostRoot / name).string());
        check(fs::exists(hostRoot / name) && l && l->outcome == Outcome::Kept &&
            l->why == "housekeeping runs no git in it: " + std::string(why), "kept, saying why", l ? l->why : name);
    }
    const Line* sig = lineOf(run.lines(), (hostRoot / "signed").string());
    check(fs::exists(hostRoot / "signed") && !sig, "the signed stash's clone is asked of git, found stashed, and kept",
        sig ? sig->why : "");
    check(real->facts((hostRoot / "signed").string(), false, true).gitRefused.empty() &&
        !real->facts((hostRoot / "signed").string(), false, true).clean, "it was asked, and is not clean");
    check(!fs::exists(base / "RAN-gpg"), "and its gpg never ran");
    std::error_code ec;
    fs::remove_all(base, ec);
    check(!ec, "remove the private housekeeping fixture", ec.message());
}

// The packaged server rules' answer (policy/rules/server/housekeeping.star), read into settings.
void policy() {
    nexus::policy::Host host("server");
    PolicyContext context;
    context.home = kHome;
    context.aiDirs = {kRoot + "/emma", "/Volumes/nova/ai/johnny", kHome};
    context.temp = {"/tmp", "/private/tmp"};
    std::string why;
    const std::string answer = host.decide("no-such-bundle.json", "housekeeping", policyContext(context), why);
    check(why.empty(), "the packaged rules answer housekeeping", why);
    Settings s;
    check(fromPolicy(answer, kHome, &s, &why), "the answer reads", why + " " + answer);
    std::vector<std::string> dropped;
    s = floored(s, &dropped);
    check(s.roots == std::vector<std::string>{kRoot, "/Volumes/nova/ai/johnny"},
        "the roots: the work root (holding emma's) and johnny's; never the home directory", s.roots.empty() ? "" :
        s.roots.back());
    check(dropped == std::vector<std::string>{kHome}, "the home directory is dropped, and said");
    check(s.temps == context.temp && s.jobsDir == kHome + "/.nexus-jobs", "the temporary and jobs directories");
    const Settings d;
    check(s.enabled && !s.dryRun && s.everySeconds == d.everySeconds && s.quietSeconds == d.quietSeconds &&
        s.cacheMaxBytes == d.cacheMaxBytes && s.lowFreeBytes == d.lowFreeBytes && s.lowFreePercent == d.lowFreePercent &&
        s.cloneQuietSeconds == d.cloneQuietSeconds && s.jobKeepSeconds == d.jobKeepSeconds,
        "the defaults are the code's");
    check(s.build && s.nodeModules && s.cache && s.temp && s.tlc && s.spill && s.jobs && !s.clones,
        "on for what is made again; clones listed only");
    check(!fromPolicy("[1]", kHome, &s, &why), "an answer that is not an object is refused");
    check(!fromPolicy("{\"quiet_hours\": -1}", kHome, &s, &why) && why.find("quiet_hours") != std::string::npos,
        "a negative quiet time is refused", why);
    check(!fromPolicy("{\"remove\": {\"build\": 1}}", kHome, &s, &why), "a class that is not true or false is refused");
    check(fromPolicy("{\"remove\": {\"clones\": true}, \"every_hours\": 0}", kHome, &s, &why) && s.clones &&
        s.everySeconds == 60, "clones can be turned on; the timer is at least a minute");
    check(fromPolicy("{\"remove\": {\"spill\": false}}", kHome, &s, &why) && !s.spill && s.temp,
        "spilled tool answers can be listed only", why);
    check(s.hostRoots.empty(), "no host roots by default: housekeeping runs git in no clone");
    check(fromPolicy("{\"roots\": [\"/srv/m\"], \"host_roots\": [\"/srv/m\"], \"ai_roots\": [\"/w\"]}", kHome, &s,
        &why) && s.hostRoots == std::vector<std::string>{"/srv/m"} && s.aiRoots == std::vector<std::string>{"/w"},
        "host roots and AI roots read, now their guards are in", why);
    check(!fromPolicy("{\"host_roots\": \"/srv/m\"}", kHome, &s, &why), "host roots must be a list");
}

} // namespace

int main(int argc, char** argv) {
    const std::string only = argc > 1 ? argv[1] : "";
    const std::pair<const char*, void (*)()> groups[] = {{"rules", rules}, {"never", never}, {"recheck", recheck},
        {"dry", dry}, {"schedule", schedule}, {"args", args}, {"floor", rootFloors}, {"posix", posix}, {"policy", policy},
        {"aiclone", aiClones}, {"gitguard", gitGuard}, {"hostroots", hostRoots}};
    bool ran = false;
    for (const auto& [name, fn] : groups) {
        if (!only.empty() && only != name) continue;
        fn();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "housekeeping_test: no group %s\n", only.c_str());
        return 2;
    }
    if (failures) std::fprintf(stderr, "%d failed\n", failures);
    return failures ? 1 : 0;
}
