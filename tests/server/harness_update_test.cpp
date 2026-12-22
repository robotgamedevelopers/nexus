// Unit tests of keeping each harness up to date (src/server/harness_update.h; docs/harness-updates.md;
// models/HarnessUpdate.tla): the book (Engine: when a check is due, the interval, a too-old start checked once a
// version, the policy's pins, a harness held after a refusal, a ceiling, the book's text), and the steps (check,
// update, recover) over a fake machine: a fake updater per harness that flips links or replaces a file in memory, a
// fake canary, nothing run; which installs may run beside running turns, and a Codex in nexus's own folder fetched
// beside and its link switched. No real time (the clock is an argument), no processes, no files, no sockets, no network;
// no vendor is asked and no updater runs.
//
//   harness_update_test           runs every group
//   harness_update_test <group>   runs one: versions engine steps text program

#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "server/harness_update.h"

namespace {

using namespace nexus;
using namespace nexus::server::harness;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

constexpr std::uint64_t kHour = 3'600'000;

// A table like the real one, with the checks and installs pointing nowhere real.
std::vector<Updater> table(const std::string& claudeCeiling = {}) {
    return {
        {"claude", "claude", {"fake-check", "claude"}, "", {"{program}", "install", "{version}"}, claudeCeiling,
         "`claude update`"},
        {"grok", "grok", {}, "", {"{program}", "update"}, "", "`grok update`"},
        {"muse", "muse", {}, "", {}, "", "by hand"},
    };
}

// ---- the fake machine ----------------------------------------------------------------------------------------------

// Links (whole paths only), files holding a version, the copies kept, the newest a vendor offers, and which versions
// keep each AI ready. Its updater is a function of the fake: it changes links and files as the real ones do.
struct Machine {
    std::map<std::string, std::string> links;   // path: what it names (absolute)
    std::map<std::string, std::string> files;   // path: the version the file is
    std::map<std::string, std::string> kept;    // kept path: the version
    std::string latest;
    bool checkFails = false;
    std::set<std::string> breaks;               // versions on which ai1 is not ready
    bool canaryFails = false;
    bool keepFails = false;
    bool relinkFails = false;
    int installs = 0, checks = 0, canaries = 0;
    std::vector<std::string> installArgs;
    std::vector<std::string> installProgram;    // the updater's argv, its program first
    std::string installOut;                     // what the updater prints (nexus's fetcher: the file it placed)
    std::function<void(Machine&, const std::vector<std::string>&)> updater;

    std::string end(std::string p) const {
        for (int i = 0; i < 16; ++i) {
            const auto l = links.find(p);
            if (l == links.end()) break;
            p = l->second;
        }
        return p;
    }
    std::string version(const std::string& program) const {
        const auto f = files.find(end(program));
        return f == files.end() ? std::string() : f->second;
    }

    Ports ports() {
        Ports p;
        p.run = [this](const Command& c, int) {
            CommandResult r;
            if (c.arguments.size() == 1 && c.arguments[0] == "--version") {
                const std::string v = version(c.program);
                if (v.empty()) {
                    r.end = CommandResult::End::NotFound;
                    return r;
                }
                r.end = CommandResult::End::Exited;
                r.out = v + " (fake)\n";
                return r;
            }
            if (c.program == "fake-check") {
                ++checks;
                r.end = CommandResult::End::Exited;
                r.code = checkFails ? 7 : 0;
                r.out = checkFails ? "" : latest + "\n";
                if (checkFails) r.err = "could not resolve host";
                return r;
            }
            ++installs;
            installArgs = c.arguments;
            installProgram = {c.program};
            installProgram.insert(installProgram.end(), c.arguments.begin(), c.arguments.end());
            if (updater) updater(*this, c.arguments);
            r.end = CommandResult::End::Exited;
            r.out = installOut;
            return r;
        };
        p.chain = [this](const std::string& path) {
            std::vector<Link> out;
            std::string at = path;
            for (int i = 0; i < 16; ++i) {
                const auto l = links.find(at);
                if (l == links.end()) break;
                out.push_back(Link{at, l->second});
                at = l->second;
            }
            return out;
        };
        p.real = [this](const std::string& path) {
            const std::string e = end(path);
            return files.contains(e) ? e : std::string();
        };
        p.exists = [this](const std::string& path) { return files.contains(path) || links.contains(path); };
        p.relink = [this](const std::string& link, const std::string& target, std::string* why) {
            if (relinkFails) {
                *why = "read-only";
                return false;
            }
            links[link] = target;
            return true;
        };
        p.keep = [this](const std::string& what, const std::string& dir, const std::string& name, std::string* k,
                        std::string* why) {
            if (keepFails || !files.contains(what)) {
                *why = "no space";
                return false;
            }
            *k = dir + "/" + name;
            kept[*k] = files[what];
            return true;
        };
        p.restore = [this](const std::string& k, const std::string& at, std::string* why) {
            const auto it = kept.find(k);
            if (it == kept.end()) {
                *why = "no kept copy";
                return false;
            }
            links.erase(at);   // one rename: whatever was at `at`, a link among them, is replaced
            files[at] = it->second;
            return true;
        };
        p.prune = [this](const std::string& dir, const std::string& name) {
            for (auto it = kept.begin(); it != kept.end();) {
                const bool under = it->first.starts_with(dir + "/");
                const bool spared = it->first.starts_with(dir + "/" + name + "/");
                it = under && !spared ? kept.erase(it) : std::next(it);
            }
        };
        p.entries = [this](const std::string& dir) {
            std::vector<std::string> out;
            for (const auto& [path, v] : kept) {
                if (path.starts_with(dir + "/") && path.find('/', dir.size() + 1) == std::string::npos)
                    out.push_back(path.substr(dir.size() + 1));
            }
            return out;
        };
        p.canary = [this](const std::string&, std::vector<Ready>* ais, std::string* why) {
            ++canaries;
            if (canaryFails) {
                *why = "the drivers file could not be read";
                return false;
            }
            const std::string v = version("/home/bin/claude");
            ais->clear();
            ais->push_back(Ready{"ai1", !breaks.contains(v), breaks.contains(v) ? "its tools step failed" : ""});
            ais->push_back(Ready{"ai2", true, ""});
            return true;
        };
        return p;
    }
};

// Claude's native install: /home/bin/claude links to /home/versions/<version>; its updater adds a version and flips
// the link, as `claude install <version>` does.
Machine claudeMachine(const std::string& installed) {
    Machine m;
    m.links["/home/bin/claude"] = "/home/versions/" + installed;
    m.files["/home/versions/" + installed] = installed;
    m.updater = [](Machine& self, const std::vector<std::string>& args) {
        const std::string v = args.size() >= 2 && args[0] == "install" ? args[1] : self.latest;
        self.files["/home/versions/" + v] = v;
        self.links["/home/bin/claude"] = "/home/versions/" + v;
    };
    return m;
}

// ---- versions ------------------------------------------------------------------------------------------------------

void testVersions() {
    CHECK(versionIn("2.1.333 (Claude Code)\n") == "2.1.333");
    CHECK(versionIn("codex-cli 0.153.4\n") == "0.153.4");
    CHECK(versionIn("grok 1.0.92 (abc)") == "1.0.92");
    CHECK(versionIn("no version here").empty());
    CHECK(versionIn("1.2 and 3.4.5") == "3.4.5");          // two parts is not a version
    CHECK(versionIn("1.2.3.4").empty());                     // nor four
    CHECK(versionIn("v10.20.30") == "10.20.30");
    CHECK(versionIn("{\"name\":\"9.9.9\",\"tag_name\": \"rust-v0.154.0\"}", "\"tag_name\"") == "0.154.0");
    CHECK(versionIn("{\"name\":\"9.9.9\"}", "\"tag_name\"").empty());
    CHECK(compareVersions("2.1.322", "2.1.289") > 0);
    CHECK(compareVersions("2.1.289", "2.1.322") < 0);
    CHECK(compareVersions("2.10.0", "2.9.99") > 0);         // numbers, not text
    CHECK(compareVersions("1.0.0", "1.0.0") == 0);
    CHECK(compareVersions("", "1.0.0") < 0);
    CHECK(compareVersions("1.0.0", "") > 0);
    CHECK(saysTooOld("claude-a: /x/claude is Claude Code 2.1.289, older than 2.1.322, the version nexus measured"));
    CHECK(!saysTooOld("not signed in"));
    // The real table: every harness has a line for a person; the ones with an updater never run one with a shell.
    for (const Updater& u : updaters()) {
        CHECK(!u.manual.empty());
        for (const std::string& w : u.install) CHECK(w != "sh" && w != "bash");
    }
    CHECK(Engine().updater("claude") != nullptr && Engine().updater("claude")->named());
    CHECK(Engine().updater("muse") != nullptr && !Engine().updater("muse")->automatic());
    // Which updaters install beside running turns: Claude, Codex and Grok place a new file and switch a link;
    // Antigravity's replaces its file, and Muse has none. None is nexus's own fetcher until ownCopy makes it one.
    for (const char* h : {"claude", "codex", "grok"}) CHECK(Engine().updater(h)->beside && !Engine().updater(h)->places);
    for (const char* h : {"antigravity", "muse"}) CHECK(!Engine().updater(h)->beside && !Engine().updater(h)->places);
    CHECK(Engine().updater("nobody") == nullptr);
}

// ---- the book ------------------------------------------------------------------------------------------------------

CheckResult answer(const std::string& installed, const std::string& latest) {
    return CheckResult{true, installed, latest, ""};
}

// A harness named, and its first step: its version read (a look, no vendor asked), which moves no timer.
void begin(Engine& e, const std::string& harness, const std::string& program, const std::string& version) {
    e.use(harness, program);
    const auto s = e.next(harness, 0, Policy{}, true);
    CHECK(s && s->kind == StepKind::Look);
    CHECK(contains(e.checked(harness, 0, answer(version, "")), "looked: version " + version));
    CHECK(!e.book(harness)->lastCheck);
}

void testEngine() {
    Policy daily;
    // A check is due at once, then not again until the interval has passed (NotEarly).
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        auto s = e.next("claude", 1000, daily, true);
        CHECK(s && s->kind == StepKind::Check);
        CHECK(!e.next("claude", 1000, daily, true));          // running: nothing more
        CHECK(contains(e.checked("claude", 1001, answer("2.1.333", "2.1.333")), "up to date at 2.1.333"));
        CHECK(!e.next("claude", 1000 + 23 * kHour, daily, true));
        Engine manual = e;
        CHECK(!manual.next("claude", 1001, Policy{0, {{"claude", "pinned"}}}, true, true));
        const auto forced = manual.next("claude", 1001, daily, false, true);
        CHECK(forced && forced->kind == StepKind::Check);
        CHECK(!manual.next("claude", 1001, daily, false, true)); // same check in flight
        manual.checked("claude", 1002, {true, "1.0.0", "2.0.0", {}});
        CHECK(!manual.next("claude", 1003, daily, false, true)); // a manual check cannot cut a turn
        s = e.next("claude", 1000 + 24 * kHour, daily, true);
        CHECK(s && s->kind == StepKind::Check);
        e.checked("claude", 0, answer("2.1.333", "2.1.333"));
        // Interval 0: never on the timer.
        Policy never;
        never.everyMs = 0;
        CHECK(!e.next("claude", 1000 + 1000 * kHour, never, true));
        // A pin: never a step, whatever is due.
        Policy pinned;
        pinned.pins["claude"] = "2.1.333";
        CHECK(!e.next("claude", 1000 + 1000 * kHour, pinned, true));
    }
    // A newer version waits for a safe moment (NeverCut), then is the update's target.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        CHECK(e.next("claude", 0, daily, true));
        CHECK(contains(e.checked("claude", 0, answer("2.1.289", "2.1.333")), "2.1.333 is newer than 2.1.289"));
        CHECK(e.book("claude")->phase == Phase::Waiting);
        CHECK(!e.next("claude", 1, daily, false));            // an AI works: wait
        CHECK(e.book("claude")->phase == Phase::Waiting);
        const auto s = e.next("claude", 2, daily, true);
        CHECK(s && s->kind == StepKind::Update && s->target == "2.1.333");
        CHECK(e.book("claude")->from == "2.1.289");
        CHECK(contains(e.updated("claude", 3, Result{Result::End::Kept, "2.1.289", "2.1.333", "", false}),
                       "updated from 2.1.289 to 2.1.333"));
        CHECK(e.book("claude")->installed == "2.1.333" && e.book("claude")->phase == Phase::Idle);
    }
    // A harness that installs beside running turns says so: it does not wait for a moment no AI works.
    {
        std::vector<Updater> t = table();
        t[0].beside = true;
        Engine e(t);
        begin(e, "claude", "/home/bin/claude", "2.1.354");
        CHECK(e.next("claude", 0, daily, true));
        const std::string line = e.checked("claude", 0, answer("2.1.354", "2.1.355"));
        CHECK(contains(line, "2.1.355 is newer than 2.1.354; it is installed beside the version the AIs on claude run"));
        CHECK(!contains(line, "when no AI on claude works"));
    }
    // Refused once, never again (BrokenOnce): a check that finds it again stays.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, true);
        e.checked("claude", 0, answer("2.1.289", "2.1.333"));
        e.next("claude", 0, daily, true);
        const std::string line =
            e.updated("claude", 1, Result{Result::End::RolledBack, "2.1.289", "2.1.333", "ai1 is not ready", false});
        CHECK(contains(line, "refused 2.1.333 and went back to 2.1.289"));
        CHECK(e.book("claude")->refused.contains("2.1.333"));
        CHECK(e.book("claude")->installed == "2.1.289");
        e.next("claude", kDayMs, daily, true);
        CHECK(contains(e.checked("claude", kDayMs, answer("2.1.289", "2.1.333")), "was refused before"));
        CHECK(e.book("claude")->phase == Phase::Idle);
        // A newer one still may be.
        e.next("claude", 2 * kDayMs, daily, true);
        e.checked("claude", 2 * kDayMs, answer("2.1.289", "2.1.340"));
        CHECK(e.book("claude")->phase == Phase::Waiting && e.book("claude")->target == "2.1.340");
    }
    // A too-old start asks a check before the interval, once for each version installed.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, true);
        e.checked("claude", 0, answer("2.1.289", "2.1.289"));
        e.refusedStart("claude");
        auto s = e.next("claude", 10, daily, true);
        CHECK(s && s->kind == StepKind::Check);
        e.checked("claude", 10, answer("2.1.289", "2.1.289"));
        e.refusedStart("claude");                              // again, the same version: no check
        CHECK(!e.next("claude", 20, daily, true));
        CHECK(e.book("claude")->lastCheck == 0u);              // the too-old check did not move the timer
    }
    // A ceiling: a newer version past it is never the target.
    {
        Engine e(table("2.1.330"));
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, true);
        CHECK(contains(e.checked("claude", 0, answer("2.1.289", "2.1.333")), "is past 2.1.330"));
        CHECK(e.book("claude")->phase == Phase::Idle);
    }
    // A harness that cannot check: its updater is its check, run at a safe moment; refused, it is held on the version
    // it went back to until that version changes by other hands.
    {
        Engine e(table());
        begin(e, "grok", "/home/bin/grok", "1.0.92");
        CHECK(!e.next("grok", 0, daily, true));                // no check to run: straight to waiting
        CHECK(e.book("grok")->phase == Phase::Waiting);
        auto s = e.next("grok", 0, daily, true);
        CHECK(s && s->kind == StepKind::Update && s->target.empty());
        e.updated("grok", 1, Result{Result::End::RolledBack, "1.0.92", "1.0.93", "ai1 is not ready", false});
        CHECK(e.book("grok")->held == "1.0.92");
        s = e.next("grok", kDayMs, daily, true);
        CHECK(s && s->kind == StepKind::Look);                 // held: only its version is read
        e.checked("grok", kDayMs, answer("1.0.92", ""));
        CHECK(!e.next("grok", kDayMs, daily, true));
        s = e.next("grok", 2 * kDayMs, daily, true);
        CHECK(s && s->kind == StepKind::Look);
        e.checked("grok", 2 * kDayMs, answer("1.0.95", ""));   // the person updated it
        CHECK(e.book("grok")->held.empty());
        CHECK(!e.next("grok", 3 * kDayMs, daily, true));
        CHECK(e.book("grok")->phase == Phase::Waiting);
    }
    // No updater: its version is read on the timer, nothing more.
    {
        Engine e(table());
        begin(e, "muse", "/home/bin/muse", "0.4.0");
        auto s = e.next("muse", 0, daily, true);
        CHECK(s && s->kind == StepKind::Look);
        CHECK(contains(e.checked("muse", 0, answer("0.4.1", "")), "looked: version 0.4.1"));
        e.refusedStart("muse");
        CHECK(!e.next("muse", 1, daily, true));
        const auto rows = e.rows(daily);
        CHECK(rows.size() == 1 && contains(rows[0], "update by hand") && contains(rows[0], "0.4.1"));
    }
    // A failed check: logged, nothing installed, the next on the timer.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, true);
        CHECK(contains(e.checked("claude", 0, CheckResult{false, "2.1.289", "", "offline"}), "the check failed: offline"));
        CHECK(e.book("claude")->phase == Phase::Idle);
        CHECK(!e.next("claude", 1, daily, true));
    }
    // Another program is another install: the version read of the one before is dropped, but not mid-update.
    {
        Engine e(table());
        e.use("claude", "/a/claude");
        e.next("claude", 0, daily, true);
        e.checked("claude", 0, answer("2.1.289", "2.1.289"));
        e.use("claude", "/b/claude");
        CHECK(e.book("claude")->program == "/b/claude" && e.book("claude")->installed.empty());
    }
    // Going back failed: the line says so loudly and how to update it by hand.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, true);
        e.checked("claude", 0, answer("2.1.289", "2.1.333"));
        e.next("claude", 0, daily, true);
        const std::string line =
            e.updated("claude", 1, Result{Result::End::RolledBack, "2.1.289", "2.1.333", "ai1 broke", true});
        CHECK(contains(line, "could not go back") && contains(line, "`claude update`"));
        CHECK(e.book("claude")->installed == "2.1.333");
    }
}

// ---- the steps -----------------------------------------------------------------------------------------------------

void testSteps() {
    const Engine e(table());
    const Updater& claude = *e.updater("claude");
    const Updater& grok = *e.updater("grok");
    // A check: installed and newest, nothing installed.
    {
        Machine m = claudeMachine("2.1.289");
        m.latest = "2.1.333";
        Ports p = m.ports();
        const CheckResult r = check(claude, "/home/bin/claude", p);
        CHECK(r.ok && r.installed == "2.1.289" && r.latest == "2.1.333");
        CHECK(m.installs == 0 && m.checks == 1);
        m.checkFails = true;
        const CheckResult bad = check(claude, "/home/bin/claude", p);
        CHECK(!bad.ok && contains(bad.why, "could not resolve host"));
        const CheckResult l = look("/home/bin/claude", p);
        CHECK(l.ok && l.installed == "2.1.289" && m.checks == 2);   // a look asks no vendor
    }
    // A good version is kept; the copy kept of the one before is pruned only of older ones.
    {
        Machine m = claudeMachine("2.1.289");
        m.latest = "2.1.333";
        m.kept["/keep/2.1.220/2.1.220"] = "2.1.220";
        Ports p = m.ports();
        const Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::Kept && r.from == "2.1.289" && r.to == "2.1.333");
        CHECK(m.installArgs == (std::vector<std::string>{"install", "2.1.333"}));
        CHECK(m.version("/home/bin/claude") == "2.1.333");
        CHECK(m.canaries == 2);
        CHECK(m.kept.contains("/keep/2.1.289/2.1.289") && !m.kept.contains("/keep/2.1.220/2.1.220"));
    }
    // A version that stops an AI that was ready goes back: the link flipped back (NoBreakerKept).
    {
        Machine m = claudeMachine("2.1.289");
        m.breaks = {"2.1.333"};
        Ports p = m.ports();
        const Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && !r.backFailed);
        CHECK(contains(r.why, "ai1 was ready on 2.1.289 and is not on 2.1.333"));
        CHECK(m.version("/home/bin/claude") == "2.1.289");
        CHECK(m.links["/home/bin/claude"] == "/home/versions/2.1.289");
    }
    // Claude Code 2.1.339 (2026-12-07): the helper could not read the CLI's OAuth settings, so no verified login could
    // be renewed on it, and the check before and after passed because the driver's --check never read them; it kept
    // the version and the login ran out. The driver's --check reads them now (drivers/claude/src/check.ts
    // checkRenewal), and a verified AI it finds unable to renew sends the version back, refused for good.
    {
        Machine m = claudeMachine("2.1.337");
        Ports p = m.ports();
        const std::string unread = "the Claude executable /home/bin/claude's OAuth settings could not be read, so nexus "
                                   "could not renew main's login on it";
        p.canary = [&](const std::string&, std::vector<Ready>* ais, std::string*) {
            const bool renewable = m.version("/home/bin/claude") != "2.1.339";
            *ais = {Ready{"rowan", renewable, renewable ? "" : unread}, Ready{"ai2", true, ""}};
            return true;
        };
        const Result r = update(claude, "/home/bin/claude", "2.1.339", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && !r.backFailed);
        CHECK(contains(r.why, "rowan was ready on 2.1.337 and is not on 2.1.339: " + unread));
        CHECK(m.version("/home/bin/claude") == "2.1.337");
        Engine book(table());
        book.use("claude", "/home/bin/claude");
        book.checked("claude", 0, CheckResult{true, "2.1.337", "", ""});
        book.updated("claude", 0, r);
        CHECK(book.book("claude")->refused.contains("2.1.339"));   // BrokenOnce: never installed again
    }
    // An AI not ready before is no reason to go back.
    {
        Machine m = claudeMachine("2.1.289");
        m.breaks = {"2.1.289", "2.1.333"};
        Ports p = m.ports();
        CHECK(update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p).end == Result::End::Kept);
    }
    // A refused version an updater installs anyway, and one past the ceiling, go back before any canary.
    {
        Machine m = claudeMachine("2.1.289");
        m.updater = [](Machine& self, const std::vector<std::string>&) {
            self.files["/home/versions/2.1.333"] = "2.1.333";
            self.links["/home/bin/claude"] = "/home/versions/2.1.333";
        };
        Ports p = m.ports();
        Result r = update(grok, "/home/bin/claude", "", "/keep", {"2.1.333"}, p);
        CHECK(r.end == Result::End::RolledBack && contains(r.why, "refused before"));
        CHECK(m.version("/home/bin/claude") == "2.1.289" && m.canaries == 1);
        Updater capped = claude;
        capped.ceiling = "2.1.300";
        r = update(capped, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && contains(r.why, "past 2.1.300"));
        CHECK(m.version("/home/bin/claude") == "2.1.289");
    }
    // A plain file replaced in place (agy's way): the kept copy goes back over it.
    {
        Machine m;
        m.files["/opt/agy"] = "1.4.0";
        m.updater = [](Machine& self, const std::vector<std::string>&) { self.files["/opt/agy"] = "1.5.0"; };
        m.breaks = {};
        Ports p = m.ports();
        p.canary = [&](const std::string&, std::vector<Ready>* ais, std::string*) {
            *ais = {Ready{"ai3", m.files["/opt/agy"] != "1.5.0", "it does not start"}};
            return true;
        };
        const Result r = update(grok, "/opt/agy", "", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && !r.backFailed);
        CHECK(m.files["/opt/agy"] == "1.4.0");
    }
    // An updater that deletes the version before and leaves nothing that answers: back from the kept copy.
    {
        Machine m = claudeMachine("2.1.289");
        m.updater = [](Machine& self, const std::vector<std::string>&) {
            self.files.erase("/home/versions/2.1.289");
            self.links["/home/bin/claude"] = "/home/versions/broken";
        };
        Ports p = m.ports();
        const Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && !r.backFailed && contains(r.why, "answers no version"));
        CHECK(m.version("/home/bin/claude") == "2.1.289");
        Engine book(table());
        book.use("claude", "/home/bin/claude");
        book.updated("claude", 0, r);
        CHECK(book.book("claude")->refused.empty());          // "(no version)" is never a refused version
    }
    // Nothing newer: nothing changes, and the canary ran only before.
    {
        Machine m = claudeMachine("1.0.92");
        m.updater = [](Machine&, const std::vector<std::string>&) {};
        Ports p = m.ports();
        const Result r = update(grok, "/home/bin/claude", "", "/keep", {}, p);
        CHECK(r.end == Result::End::Nothing && r.from == "1.0.92");
    }
    // No copy could be kept, or the AIs could not be checked: nothing is installed.
    {
        Machine m = claudeMachine("2.1.289");
        m.keepFails = true;
        Ports p = m.ports();
        Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::Failed && m.installs == 0);
        m.keepFails = false;
        m.canaryFails = true;
        r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::Failed && m.installs == 0);
    }
    // Going back that fails is said.
    {
        Machine m = claudeMachine("2.1.289");
        m.breaks = {"2.1.333"};
        m.relinkFails = true;
        Ports p = m.ports();
        const Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && r.backFailed && contains(r.why, "going back failed"));
    }
    // Which installs may run beside running turns (besideInstall, HarnessUpdate.tla BeginBeside): an updater that
    // places beside where a link names the program; never one that rewrites its file, nor a program that is its own
    // file under a vendor's updater (the vendor's would write it); nexus's own fetcher always (it writes no file that
    // exists).
    {
        const std::vector<Link> linked = {Link{"/home/bin/claude", "/home/versions/2.1.354"}};
        Updater beside = claude;
        beside.beside = true;
        CHECK(besideInstall(beside, linked));
        CHECK(!besideInstall(beside, {}));
        CHECK(!besideInstall(claude, linked));                 // not declared beside: waits for a quiet moment
        Updater agy = grok;                                    // agy update: replaces its file
        agy.harness = "antigravity";
        CHECK(!besideInstall(agy, linked));
        Updater fetcher = beside;
        fetcher.places = true;
        CHECK(besideInstall(fetcher, {}) && besideInstall(fetcher, linked));
        Updater none;                                          // no updater at all: nothing to install
        none.beside = true;
        CHECK(!besideInstall(none, linked));
    }
    // An install beside: the turns running keep the file they started from, untouched (TurnBinaryUnchanged), and the
    // link alone moves; going back moves it back, the file of the version tried left for no one.
    {
        Machine m = claudeMachine("2.1.354");
        Updater beside = claude;
        beside.beside = true;
        const std::string running = m.end("/home/bin/claude");   // a turn started before the update runs this file
        Ports p = m.ports();
        Result r = update(beside, "/home/bin/claude", "2.1.355", "/keep", {}, p);
        CHECK(r.end == Result::End::Kept && m.version("/home/bin/claude") == "2.1.355");
        CHECK(running == "/home/versions/2.1.354" && m.files[running] == "2.1.354");
        Machine back = claudeMachine("2.1.354");
        back.breaks = {"2.1.355"};
        Ports q = back.ports();
        r = update(beside, "/home/bin/claude", "2.1.355", "/keep", {}, q);
        CHECK(r.end == Result::End::RolledBack && back.links["/home/bin/claude"] == running);
        CHECK(back.files[running] == "2.1.354" && back.files["/home/versions/2.1.355"] == "2.1.355");
    }
    // Codex in nexus's own folder (12-18: `codex update` exited 1, "Could not detect the Codex installation method",
    // every day): updated as nexus placed it, fetched by nexus's fetcher with the drivers' Python, the version the
    // check found, beside the one before; anywhere else Codex's own updater, and no other harness changes.
    {
        const Updater codex = *Engine().updater("codex");   // a copy: the Engine is a temporary
        const std::string dir = "/srv/nexus";
        const Updater own = ownCopy(codex, dir + "/harness-binaries/codex-0.167.2/codex", dir);
        CHECK(own.places && own.beside && own.named());
        CHECK(own.install == (std::vector<std::string>{dir + "/venv/bin/python", "-I", "-m", "nexus_rpc.harness_fetch",
                                                       "codex", dir + "/harness-binaries", "{version}"}));
        CHECK(own.check == codex.check && contains(own.manual, "harness_fetch codex"));
        CHECK(!ownCopy(codex, "/home/.codex/packages/standalone/releases/0.167.2-x/codex", dir).places);
        CHECK(ownCopy(codex, "/home/.codex/packages/standalone/releases/0.167.2-x/codex", dir).install ==
              codex.install);
        CHECK(!ownCopy(codex, dir + "/harness-binaries-old/codex", dir).places);   // a neighbour, not the folder
        CHECK(!ownCopy(codex, dir + "/harness-binaries/codex", "").places);
        CHECK(!ownCopy(*Engine().updater("grok"), dir + "/harness-binaries/grok-1.0.88-macos-aarch64/grok", dir)
                   .places);
        CHECK(!ownCopy(claude, dir + "/harness-binaries/claude", dir).places);
    }
    // The fetch and the switch: harness-binaries/codex links to codex-0.167.2/codex; the fetcher places 0.179.0 in a
    // directory of its own and prints its path, the link is switched to it, and the file before is never written.
    {
        const std::string hb = "/srv/nexus/harness-binaries";
        const std::string before = hb + "/codex-0.167.2/codex";
        const std::string placed = hb + "/codex-0.179.0-macos-aarch64/codex";
        auto machine = [&](bool linked) {
            Machine m;
            if (linked) m.links[hb + "/codex"] = before;
            m.files[before] = "0.167.2";
            m.installOut = "fetching\n" + placed + "\n";
            m.updater = [placed](Machine& self, const std::vector<std::string>& args) {
                self.files[placed] = args.back();
            };
            return m;
        };
        const Updater own = ownCopy(*Engine().updater("codex"), before, "/srv/nexus");
        auto canary = [](Machine& m, const std::string& program, Ports& p) {
            p.canary = [&m, program](const std::string&, std::vector<Ready>* ais, std::string*) {
                const std::string v = m.version(program);
                *ais = {Ready{"bo", !m.breaks.contains(v), "it does not start"}};
                return true;
            };
        };
        Machine m = machine(true);
        Ports p = m.ports();
        canary(m, hb + "/codex", p);
        Result r = update(own, hb + "/codex", "0.179.0", "/keep", {}, p);
        CHECK(r.end == Result::End::Kept && r.from == "0.167.2" && r.to == "0.179.0");
        CHECK(m.installProgram == (std::vector<std::string>{"/srv/nexus/venv/bin/python", "-I", "-m",
                                                            "nexus_rpc.harness_fetch", "codex", hb, "0.179.0"}));
        CHECK(m.links[hb + "/codex"] == placed && m.files[before] == "0.167.2");
        // A version that stops an AI: the link back to the file before.
        Machine b = machine(true);
        b.breaks = {"0.179.0"};
        Ports q = b.ports();
        canary(b, hb + "/codex", q);
        r = update(own, hb + "/codex", "0.179.0", "/keep", {}, q);
        CHECK(r.end == Result::End::RolledBack && !r.backFailed && b.links[hb + "/codex"] == before);
        CHECK(b.version(hb + "/codex") == "0.167.2" && b.files[before] == "0.167.2");
        // The drivers name the file itself: the program becomes a link to the version placed (its file held for the
        // starts by the server's hard link, holdFile); going back puts the copy kept over the name.
        Machine f = machine(false);
        Ports fp = f.ports();
        canary(f, before, fp);
        r = update(own, before, "0.179.0", "/keep", {}, fp);
        CHECK(r.end == Result::End::Kept && f.links[before] == placed && f.version(before) == "0.179.0");
        Machine fb = machine(false);
        fb.breaks = {"0.179.0"};
        Ports fbp = fb.ports();
        canary(fb, before, fbp);
        r = update(own, before, "0.179.0", "/keep", {}, fbp);
        CHECK(r.end == Result::End::RolledBack && !r.backFailed && !fb.links.contains(before));
        CHECK(fb.version(before) == "0.167.2");
        // The fetcher names no file, or the switch fails: nothing switched, the version before stays.
        Machine silent = machine(true);
        silent.installOut = "";
        Ports sp = silent.ports();
        canary(silent, hb + "/codex", sp);
        r = update(own, hb + "/codex", "0.179.0", "/keep", {}, sp);
        CHECK(r.end == Result::End::Failed && contains(r.why, "named no file") && silent.version(hb + "/codex") ==
              "0.167.2");
        Machine stuck = machine(true);
        stuck.relinkFails = true;
        Ports kp = stuck.ports();
        canary(stuck, hb + "/codex", kp);
        r = update(own, hb + "/codex", "0.179.0", "/keep", {}, kp);
        CHECK(r.end == Result::End::Failed && contains(r.why, "could not be switched") &&
              stuck.version(hb + "/codex") == "0.167.2");
        // A program whose last link names a directory, not its file: not one nexus placed; nothing fetched.
        Machine dirLink;
        dirLink.links[hb + "/current"] = hb + "/codex-0.167.2";
        dirLink.links[hb + "/codex"] = hb + "/current/codex";
        dirLink.files[before] = "0.167.2";
        dirLink.files[hb + "/current/codex"] = "0.167.2";   // the fake resolves whole paths only: what realpath reads
        Ports dp = dirLink.ports();
        dp.real = [before](const std::string&) { return before; };
        canary(dirLink, hb + "/codex", dp);
        r = update(own, hb + "/codex", "0.179.0", "/keep", {}, dp);
        CHECK(r.end == Result::End::Failed && contains(r.why, "does not name its file") && dirLink.installs == 0);
    }
    // After a stop in the middle: back to the version before from the kept copy; already there, nothing.
    {
        Machine m = claudeMachine("2.1.333");
        m.kept["/keep/2.1.289/2.1.289"] = "2.1.289";
        Ports p = m.ports();
        Result r = recover(claude, "/home/bin/claude", "2.1.289", "/keep", p);
        CHECK(r.end == Result::End::RolledBack && !r.backFailed);
        CHECK(m.version("/home/bin/claude") == "2.1.289");
        r = recover(claude, "/home/bin/claude", "2.1.289", "/keep", p);
        CHECK(r.end == Result::End::Nothing);
        Machine none = claudeMachine("2.1.333");
        Ports q = none.ports();
        r = recover(claude, "/home/bin/claude", "2.1.289", "/keep", q);
        CHECK(r.backFailed && contains(r.why, "no copy of 2.1.289"));
    }
}

// ---- the book's text -----------------------------------------------------------------------------------------------

void testText() {
    store::MemFs fs;
    std::string marker;
    CHECK(requestRefresh(fs, "catalogs", marker).is_ok() && marker == "1");
    fs.crash({});
    marker.clear();
    CHECK(requestRefresh(fs, "catalogs", marker).is_ok() && marker == "2");
    store::Bytes bytes;
    CHECK(fs.read_all("catalogs/refresh-generation", bytes).is_ok());
    CHECK((bytes == store::Bytes{'2', '\n'}));
    CHECK(fs.write_new("catalogs/refresh-generation.new", bytes).is_ok());
    CHECK(requestRefresh(fs, "catalogs", marker).is_ok() && marker == "3");
    CHECK(fs.truncate("catalogs/refresh-generation", 0).is_ok());
    CHECK(!requestRefresh(fs, "catalogs", marker).is_ok() && marker == "3");

    Policy daily;
    Engine e(table());
    begin(e, "claude", "/home/bin/claude", "2.1.289");
    e.next("claude", 5, daily, true);
    e.checked("claude", 5, answer("2.1.289", "2.1.333"));
    e.next("claude", 6, daily, true);   // updating from 2.1.289
    e.use("grok", "/home/bin/grok");
    e.book("claude")->refreshGeneration = marker;
    e.book("grok")->refused = {"1.0.93"};
    e.book("grok")->held = "1.0.92";
    e.book("grok")->installed = "1.0.92";
    e.book("grok")->updateLine = "refused 1.0.93\tand went back";
    const std::string t = e.text();
    Engine back(table());
    std::string why;
    CHECK(back.read(t, &why));
    const Book* c = back.book("claude");
    CHECK(c != nullptr && c->interrupted && c->from == "2.1.289" && c->lastCheck == 5u);
    CHECK(c->refreshGeneration == "3");
    CHECK(c->installed == "2.1.289" && c->program == "/home/bin/claude");
    const Book* g = back.book("grok");
    CHECK(g && g->refreshGeneration.empty());
    CHECK(g != nullptr && g->refused.contains("1.0.93") && g->held == "1.0.92" && !g->interrupted);
    CHECK(g->updateLine == "refused 1.0.93 and went back");
    // Read back mid-update: the next safe moment goes back, and only then.
    CHECK(!back.next("claude", 7, daily, false));
    const auto s = back.next("claude", 7, daily, true);
    CHECK(s && s->kind == StepKind::Recover && s->target == "2.1.289");
    back.updated("claude", 8, Result{Result::End::RolledBack, "2.1.289", "2.1.333", "", false});
    CHECK(!back.book("claude")->refused.contains("2.1.333"));   // never judged: not refused
    CHECK(back.book("claude")->installed == "2.1.289");
    // Refusals.
    CHECK(!back.read("something else\n", &why) && contains(why, "first line"));
    CHECK(!back.read("nexus-harness-updates 1\nharness claude\n", &why) && contains(why, "end"));
    CHECK(!back.read("nexus-harness-updates 1\nprogram x\nend\n", &why) && contains(why, "before the first harness"));
    CHECK(back.book("grok") != nullptr);   // a refused read leaves the book as it was
}

// ---- the program a harness runs ------------------------------------------------------------------------------------

void testProgram() {
    auto which = [](const std::string& p) { return "/usr/local/bin/" + p; };
    std::map<std::string, std::vector<std::string>> drivers, primary;
    CHECK(programOf("claude", drivers, primary, "", which) == "/usr/local/bin/claude");
    CHECK(programOf("claude", drivers, primary, "/cfg/claude", which) == "/cfg/claude");
    drivers["claude"] = {"node", "/d/claude.js", "--claude", "/x/claude"};
    CHECK(programOf("claude", drivers, primary, "/cfg/claude", which) == "/x/claude");
    primary["grok"] = {"python3", "/d/rpc.py", "--binary", "/y/grok"};
    CHECK(programOf("grok", drivers, primary, "", which) == "/y/grok");
    drivers["codex"] = {"python3", "/d/rpc.py", "--binary", "codex"};   // not a full path: the PATH's
    CHECK(programOf("codex", drivers, primary, "", which) == "/usr/local/bin/codex");
    CHECK(programOf("antigravity", drivers, primary, "", which) == "/usr/local/bin/agy");
    CHECK(programOf("nobody", drivers, primary, "", which).empty());
    // The pin holds only where every line of the harness names the program; a line that finds its own cannot be held.
    CHECK(pinHolds("claude", "/x/claude", drivers, primary));
    CHECK(pinHolds("grok", "/y/grok", drivers, primary));
    // A Claude line from before setup wrote --claude names none: Drivers::resolve names the pinned file at each start
    // while the update runs, so it is held (a live install's Claude update no longer waits for a hand edit)...
    primary["claude"] = {"node", "/d/claude.js"};
    CHECK(pinHolds("claude", "/x/claude", drivers, primary));
    // ...but a Claude line that names another claude is not, and neither is a line of any other harness that names no
    // program.
    primary["claude"] = {"node", "/d/claude.js", "--claude", "/other/claude"};
    CHECK(!pinHolds("claude", "/x/claude", drivers, primary));
    primary.erase("claude");
    drivers["claude"] = {"node", "/d/claude.js"};
    CHECK(pinHolds("claude", "/x/claude", drivers, primary));
    drivers["claude"] = {"node", "/d/claude.js", "--claude", "/x/claude"};
    primary["grok"] = {"python3", "/d/rpc.py"};
    CHECK(!pinHolds("grok", "/y/grok", drivers, primary));
    primary["grok"] = {"python3", "/d/rpc.py", "--binary", "/y/grok"};
    CHECK(!pinHolds("codex", "/usr/local/bin/codex", drivers, primary));
    CHECK(!pinHolds("muse", "/m/muse", drivers, primary));
}

} // namespace

int main(int argc, char** argv) {
    const std::map<std::string, void (*)()> groups = {
        {"versions", testVersions}, {"engine", testEngine}, {"steps", testSteps},
        {"text", testText},         {"program", testProgram},
    };
    if (argc > 1) {
        const auto g = groups.find(argv[1]);
        if (g == groups.end()) {
            std::fprintf(stderr, "harness_update_test: no group %s\n", argv[1]);
            return 2;
        }
        g->second();
    } else {
        for (const auto& [name, run] : groups) run();
    }
    if (failures > 0) std::fprintf(stderr, "harness_update_test: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
