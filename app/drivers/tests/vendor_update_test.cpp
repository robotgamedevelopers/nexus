// Unit tests of keeping each vendor's command-line program up to date (app/drivers/vendor_update.h;
// models/VendorUpdate.tla), ported from v1.0.80's tests/server/harness_update_test.cpp: the book (when a check is due,
// the interval, a too-old start checked once a version, the policy's pins, a harness held after a refusal, a ceiling,
// the cycle the person sees, the book's text, a v1.0.80 book read), and the steps (check, update, recover) over a fake
// machine: a fake vendor per harness whose updater flips links or replaces a file in memory, a fake canary, nothing
// run. No real time (the clock is an argument), no processes, no files, no sockets, no network.
//
//   app_drivers_vendor_update_test           runs every group
//   app_drivers_vendor_update_test <group>   runs one: versions engine cycle steps text places

#include "vendor_update.h"

#include <algorithm>
#include <cstdio>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers::vendor_update;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

bool starts(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }

constexpr std::uint64_t kHour = 3'600'000;

// A table like the real one, with the checks and installs pointing nowhere real.
std::vector<Updater> table(const std::string& claudeCeiling = {}) {
    return {
        {"claude", "claude", {"fake-check", "claude"}, "", {"{program}", "install", "{version}"}, claudeCeiling, true,
         ""},
        {"grok", "grok", {}, "", {"{program}", "update"}, "", true, ""},
        {"antigravity", "agy", {}, "", {"{program}", "update"}, "", false, ""},
        {"muse", "muse", {}, "", {}, "", false, ""},
    };
}

// ---- the fake machine ----------------------------------------------------------------------------------------------

// Each link met resolving `path`, component by component, as realpath meets them (a link in the middle of a path, as
// Codex's `current`, included); and the path it ends at. Targets are absolute here.
std::vector<Link> chainIn(const std::map<std::string, std::string>& links, const std::string& path, std::string* end) {
    std::vector<Link> out;
    std::string cur = path;
    for (std::size_t hop = 0; hop <= links.size(); ++hop) {
        bool met = false;
        for (std::size_t at = 1; at <= cur.size();) {
            const std::size_t slash = cur.find('/', at);
            const std::string prefix = cur.substr(0, slash);
            if (const auto l = links.find(prefix); l != links.end()) {
                out.push_back(Link{prefix, l->second});
                cur = l->second + (slash == std::string::npos ? std::string() : cur.substr(slash));
                met = true;
                break;
            }
            if (slash == std::string::npos) break;
            at = slash + 1;
        }
        if (!met) break;
    }
    if (end != nullptr) *end = cur;
    return out;
}

// Files under `at` (it, or inside it as a directory), as paths relative to it ("" for `at` itself).
std::vector<std::string> under(const std::map<std::string, std::string>& files, const std::string& at) {
    std::vector<std::string> out;
    for (const auto& [path, v] : files) {
        (void)v;
        if (path == at) out.push_back("");
        else if (starts(path, at + "/")) out.push_back(path.substr(at.size()));
    }
    return out;
}

// Links (absolute targets), files holding a version, the copies kept (files too), the newest a vendor offers, and
// which versions keep each AI ready. Its updater is a function of the fake: it changes links and files as the real
// ones do.
struct Machine {
    std::map<std::string, std::string> links;   // path: what it names (absolute)
    std::map<std::string, std::string> files;   // path: the version the file is
    std::map<std::string, std::string> kept;    // kept file path: the version
    std::string latest;
    bool checkFails = false;
    bool installFails = false;
    std::set<std::string> breaks;               // versions on which ai1 is not ready
    bool canaryFails = false;
    bool keepFails = false;
    bool relinkFails = false;
    // nexus's own fetch (Ports::fetch): each version it can place, and where; what it was asked.
    std::map<std::string, std::string> fetchable;
    std::string newest;                         // the version a fetch with none places
    Note fetchWhy;                              // non-empty: the fetch fails with it
    std::vector<std::string> fetched;           // "<harness> <version>" each call
    int installs = 0, checks = 0, canaries = 0;
    std::vector<std::string> installArgs;
    std::function<void(Machine&, const std::vector<std::string>&)> updater;

    std::string end(const std::string& p) const {
        std::string out;
        chainIn(links, p, &out);
        return out;
    }
    std::string version(const std::string& program) const {
        const std::string e = end(program);
        if (const auto f = files.find(e); f != files.end()) return f->second;
        const auto k = kept.find(e);   // a start pinned to a kept copy runs it
        return k == kept.end() ? std::string() : k->second;
    }

    Ports ports() {
        Ports p;
        p.run = [this](const std::vector<std::string>& argv, int) {
            Run r;
            if (argv.size() == 2 && argv[1] == "--version") {
                const std::string v = version(argv[0]);
                if (v.empty()) {
                    r.end = Run::End::NotFound;
                    return r;
                }
                r.out = v + " (fake)\n";
                return r;
            }
            if (argv[0] == "fake-check") {
                ++checks;
                r.code = checkFails ? 7 : 0;
                r.out = checkFails ? "" : latest + "\n";
                if (checkFails) r.err = "could not resolve host";
                return r;
            }
            ++installs;
            installArgs.assign(argv.begin() + 1, argv.end());
            if (installFails) {
                r.code = 1;
                r.err = "download failed\nmore";
                return r;
            }
            if (updater) updater(*this, installArgs);
            return r;
        };
        p.chain = [this](const std::string& path) { return chainIn(links, path, nullptr); };
        p.real = [this](const std::string& path) {
            const std::string e = end(path);
            return under(files, e).empty() ? std::string() : e;
        };
        p.exists = [this](const std::string& path) {
            return !under(files, path).empty() || !under(kept, path).empty() || links.count(path) != 0;
        };
        p.relink = [this](const std::string& link, const std::string& target, std::string* detail) {
            if (relinkFails) {
                *detail = "read-only";
                return false;
            }
            files.erase(link);   // a program that was a file becomes a link
            links[link] = target;
            return true;
        };
        p.fetch = [this](const std::string& harness, const std::string& version, std::string* placed, Note* why) {
            fetched.push_back(harness + " " + version);
            if (!fetchWhy.empty()) {
                *why = fetchWhy;
                return false;
            }
            const std::string v = version.empty() ? newest : version;
            const auto at = fetchable.find(v);
            if (at == fetchable.end()) {
                *why = Note{"fetch-no-release", {{"where", v}}};
                return false;
            }
            files[at->second] = v;
            *placed = at->second;
            return true;
        };
        p.keep = [this](const std::string& what, const std::string& dir, const std::string& name, std::string* k,
                        std::string* detail) {
            const std::vector<std::string> inside = under(files, what);
            if (keepFails || inside.empty()) {
                *detail = "no space";
                return false;
            }
            *k = dir + "/" + name;
            for (const std::string& rel : inside) kept[*k + rel] = files[what + rel];
            return true;
        };
        p.restore = [this](const std::string& k, const std::string& at, std::string* detail) {
            const std::vector<std::string> inside = under(kept, k);
            if (inside.empty()) {
                *detail = "no kept copy";
                return false;
            }
            links.erase(at);   // renamed over `at`: a link there is gone
            for (const std::string& rel : inside) files[at + rel] = kept[k + rel];   // copied: the kept copy stays
            return true;
        };
        p.prune = [this](const std::string& dir, const std::string& name) {
            for (auto it = kept.begin(); it != kept.end();) {
                const bool under_dir = starts(it->first, dir + "/");
                const bool spared = starts(it->first, dir + "/" + name + "/");
                it = under_dir && !spared ? kept.erase(it) : std::next(it);
            }
        };
        p.entries = [this](const std::string& dir) {
            std::vector<std::string> out;
            for (const auto& [path, v] : kept) {
                (void)v;
                if (!starts(path, dir + "/")) continue;
                const std::string rest = path.substr(dir.size() + 1);
                const std::string name = rest.substr(0, rest.find('/'));
                if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
            }
            return out;
        };
        p.canary = [this](const std::string&, std::vector<Ready>* ais, Note* why) {
            ++canaries;
            if (canaryFails) {
                *why = Note{"detail", {{"text", "the sessions could not be read"}}};
                return false;
            }
            const std::string v = version("/home/bin/claude");
            ais->clear();
            const bool broken = breaks.count(v) != 0;
            ais->push_back(Ready{"ai1", !broken, broken ? "its tools step failed" : ""});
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
    CHECK(version_in("2.1.333 (Claude Code)\n") == "2.1.333");
    CHECK(version_in("codex-cli 0.153.4\n") == "0.153.4");
    CHECK(version_in("grok 1.0.92 (abc)") == "1.0.92");
    CHECK(version_in("no version here").empty());
    CHECK(version_in("1.2 and 3.4.5") == "3.4.5");          // two parts is not a version
    CHECK(version_in("1.2.3.4").empty());                     // nor four
    CHECK(version_in("v10.20.30") == "10.20.30");
    CHECK(version_in("{\"name\":\"9.9.9\",\"tag_name\": \"rust-v0.154.0\"}", "\"tag_name\"") == "0.154.0");
    CHECK(version_in("{\"name\":\"9.9.9\"}", "\"tag_name\"").empty());
    CHECK(compare_versions("2.1.322", "2.1.289") > 0);
    CHECK(compare_versions("2.1.289", "2.1.322") < 0);
    CHECK(compare_versions("2.10.0", "2.9.99") > 0);         // numbers, not text
    CHECK(compare_versions("1.0.0", "1.0.0") == 0);
    CHECK(compare_versions("", "1.0.0") < 0);
    CHECK(compare_versions("1.0.0", "") > 0);
    CHECK(says_too_old("ai-a: /x/claude is Claude Code 2.1.289, older than 2.1.322, the version nexus measured"));
    CHECK(!says_too_old("not signed in"));
    // The real table: v1.0.80's five harnesses; the ones with an updater never run one with a shell.
    std::set<std::string> names;
    for (const Updater& u : updaters()) {
        names.insert(u.harness);
        for (const std::string& w : u.install) CHECK(w != "sh" && w != "bash");
        for (const std::string& w : u.check) CHECK(w != "sh" && w != "bash");
    }
    CHECK((names == std::set<std::string>{"antigravity", "claude", "codex", "grok", "muse"}));
    CHECK(Engine().updater("claude") != nullptr && Engine().updater("claude")->named());
    CHECK(Engine().updater("claude")->can_check() && Engine().updater("codex")->can_check());
    CHECK(!Engine().updater("grok")->can_check() && Engine().updater("grok")->automatic());
    CHECK(Engine().updater("muse") != nullptr && !Engine().updater("muse")->automatic());
    // Updated beside the old version (a new file, a link switched): Claude Code, Codex, Grok; in place: Antigravity.
    CHECK(Engine().updater("claude")->beside && Engine().updater("codex")->beside && Engine().updater("grok")->beside);
    CHECK(!Engine().updater("antigravity")->beside);
    CHECK(Engine().updater("codex")->installed_by == "/.codex/packages/standalone/");
    CHECK(Engine().updater("nobody") == nullptr);
    // A reason inside a note, and back out.
    Note outer{"refused", {{"from", "1"}}};
    outer.with_why(Note{"no-answer-after", {{"program", "p"}}}.with_why(Note{"command", {{"end", "not-found"}}}));
    CHECK(outer.get("why") == "no-answer-after" && outer.get("why.why") == "command");
    CHECK((outer.sub("why").sub("why") == Note{"command", {{"end", "not-found"}}}));
    CHECK(outer.sub("nothing").empty());
}

// ---- the book ------------------------------------------------------------------------------------------------------

CheckResult answer(const std::string& installed, const std::string& latest) {
    return CheckResult{true, installed, latest, {}};
}

// A harness named, and its first step: its version read (a look, no vendor asked), which moves no timer.
void begin(Engine& e, const std::string& harness, const std::string& program, const std::string& version) {
    e.use(harness, program);
    CHECK(e.cycle(harness) == Cycle::Unknown);
    const auto s = e.next(harness, 0, Policy{}, true);
    CHECK(s && s->kind == StepKind::Look);
    CHECK((e.checked(harness, 0, answer(version, "")) == Note{"looked", {{"version", version}}}));
    CHECK(!e.book(harness)->last_check);
    CHECK(e.cycle(harness) == Cycle::Current);
}

void testEngine() {
    Policy daily;
    // Before its version is read, nothing is checked: the first step is a look, whatever the policy.
    {
        Engine e(table());
        e.use("claude", "/home/bin/claude");
        Policy pinned;
        pinned.pins["claude"] = "2.1.289";
        const auto s = e.next("claude", 0, pinned, false);
        CHECK(s && s->kind == StepKind::Look);
    }
    // A check is due at once, then not again until the interval has passed (NotEarly).
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        auto s = e.next("claude", 1000, daily, true);
        CHECK(s && s->kind == StepKind::Check);
        CHECK(e.cycle("claude") == Cycle::Checking);
        CHECK(!e.next("claude", 1000, daily, true));          // running: nothing more
        CHECK(e.checked("claude", 1001, answer("2.1.333", "2.1.333")).kind == "up-to-date");
        CHECK(!e.next("claude", 1000 + 23 * kHour, daily, true));
        Engine manual = e;
        CHECK(!manual.next("claude", 1001, Policy{0, {{"claude", "pinned"}}}, true, true));
        const auto forced = manual.next("claude", 1001, daily, false, true);
        CHECK(forced && forced->kind == StepKind::Check);
        CHECK(!manual.next("claude", 1001, daily, false, true)); // same check in flight
        manual.checked("claude", 1002, {true, "1.0.0", "2.0.0", {}});
        CHECK(!manual.next("claude", 1003, daily, false, true)); // a check the person asked for cannot cut a turn
        s = e.next("claude", 1000 + 24 * kHour, daily, true);
        CHECK(s && s->kind == StepKind::Check);
        e.checked("claude", 0, answer("2.1.333", "2.1.333"));
        Policy never;                                          // interval 0: never on the timer
        never.every_ms = 0;
        CHECK(!e.next("claude", 1000 + 1000 * kHour, never, true));
        Policy pinned;                                         // a pin: never a step, whatever is due
        pinned.pins["claude"] = "2.1.333";
        CHECK(!e.next("claude", 1000 + 1000 * kHour, pinned, true));
    }
    // A newer version waits for a safe moment (NeverCut), then is the update's target.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        CHECK(e.next("claude", 0, daily, true));
        const Note n = e.checked("claude", 0, answer("2.1.289", "2.1.333"));
        CHECK(n.kind == "newer" && n.get("latest") == "2.1.333" && n.get("installed") == "2.1.289");
        CHECK(e.book("claude")->phase == Phase::Waiting && e.cycle("claude") == Cycle::Available);
        CHECK(!e.next("claude", 1, daily, false));            // an AI works: wait
        CHECK(e.book("claude")->phase == Phase::Waiting);
        const auto s = e.next("claude", 2, daily, true);
        CHECK(s && s->kind == StepKind::Update && s->target == "2.1.333");
        CHECK(e.book("claude")->from == "2.1.289" && e.cycle("claude") == Cycle::Applying);
        const Note u = e.updated("claude", 3, Result{Result::End::Kept, "2.1.289", "2.1.333", {}, false, {}});
        CHECK((u == Note{"updated", {{"from", "2.1.289"}, {"to", "2.1.333"}}}));
        CHECK(e.book("claude")->installed == "2.1.333" && e.book("claude")->phase == Phase::Idle);
        CHECK(e.cycle("claude") == Cycle::Applied);
    }
    // A busy fleet: a harness updated beside its old version, through the link its updater switches, begins while
    // turns run (NeverCut holds: no running turn's file changes); one updated in place, or a program that is its own
    // file (no link to switch, v1's besideInstall), waits for no turn.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, false);
        e.checked("claude", 0, answer("2.1.289", "2.1.333"));
        CHECK(!e.next("claude", 1, daily, false));             // its own file: wait
        CHECK(e.book("claude")->phase == Phase::Waiting);
        e.use("claude", "/home/bin/claude", true);              // through a link
        const auto s = e.next("claude", 1, daily, false);
        CHECK(s && s->kind == StepKind::Update && s->target == "2.1.333");
        begin(e, "antigravity", "/opt/agy", "1.4.0");
        e.use("antigravity", "/opt/agy", true);                 // a link does not make an in-place updater beside
        CHECK(!e.next("antigravity", 0, daily, false));        // straight to waiting (its updater is its check)
        CHECK(e.book("antigravity")->phase == Phase::Waiting);
        CHECK(!e.next("antigravity", 1, daily, false));        // an AI works: wait
        const auto a = e.next("antigravity", 2, daily, true);
        CHECK(a && a->kind == StepKind::Update);
    }
    // Refused once, never again (BrokenOnce): a check that finds it again stays.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, true);
        e.checked("claude", 0, answer("2.1.289", "2.1.333"));
        e.next("claude", 0, daily, true);
        const Note line = e.updated("claude", 1, Result{Result::End::RolledBack, "2.1.289", "2.1.333",
                                                        Note{"not-ready-after", {{"ai", "ai1"}}}, false, {}});
        CHECK(line.kind == "refused" && line.get("why") == "not-ready-after" && line.get("why.ai") == "ai1");
        CHECK(e.book("claude")->refused.count("2.1.333") == 1);
        CHECK(e.book("claude")->installed == "2.1.289" && e.cycle("claude") == Cycle::Failed);
        e.next("claude", kDayMs, daily, true);
        CHECK(e.checked("claude", kDayMs, answer("2.1.289", "2.1.333")).kind == "stays-refused");
        CHECK(e.book("claude")->phase == Phase::Idle && e.cycle("claude") == Cycle::Current);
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
        e.refused_start("claude");
        auto s = e.next("claude", 10, daily, true);
        CHECK(s && s->kind == StepKind::Check);
        e.checked("claude", 10, answer("2.1.289", "2.1.289"));
        e.refused_start("claude");                              // again, the same version: no check
        CHECK(!e.next("claude", 20, daily, true));
        CHECK(e.book("claude")->last_check == 0u);              // the too-old check did not move the timer
    }
    // A ceiling: a newer version past it is never the target.
    {
        Engine e(table("2.1.330"));
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, true);
        const Note n = e.checked("claude", 0, answer("2.1.289", "2.1.333"));
        CHECK(n.kind == "stays-under-ceiling" && n.get("ceiling") == "2.1.330");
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
        e.updated("grok", 1, Result{Result::End::RolledBack, "1.0.92", "1.0.93", Note{"detail", {}}, false, {}});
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
        CHECK((e.checked("muse", 0, answer("0.4.1", "")) == Note{"looked", {{"version", "0.4.1"}}}));
        e.refused_start("muse");
        CHECK(!e.next("muse", 1, daily, true));
        const auto rows = e.rows(daily);
        CHECK(rows.size() == 1 && rows[0].state.kind == "by-hand" && rows[0].installed == "0.4.1");
    }
    // A failed check: said, nothing installed, the next on the timer.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, true);
        const Note n = e.checked("claude", 0, CheckResult{false, "2.1.289", "", Note{"detail", {{"text", "offline"}}}});
        CHECK(n.kind == "check-failed" && n.get("why.text") == "offline");
        CHECK(e.book("claude")->phase == Phase::Idle);
        CHECK(!e.next("claude", 1, daily, true));
    }
    // Another program is another install: the version read of the one before is dropped, but not mid-step.
    {
        Engine e(table());
        e.use("claude", "/a/claude");
        e.next("claude", 0, daily, true);
        e.checked("claude", 0, answer("2.1.289", "2.1.289"));
        e.use("claude", "/b/claude");
        CHECK(e.book("claude")->program == "/b/claude" && e.book("claude")->installed.empty());
        auto s = e.next("claude", 0, daily, true);
        CHECK(s && s->kind == StepKind::Look);
        e.checked("claude", 0, answer("2.1.289", ""));
        s = e.next("claude", 0, daily, true);
        CHECK(s && s->kind == StepKind::Check);
        e.checked("claude", 0, answer("2.1.289", "2.1.333"));
        s = e.next("claude", 0, daily, true);
        CHECK(s && s->kind == StepKind::Update && e.book("claude")->phase == Phase::Updating);
        e.use("claude", "/c/claude");
        CHECK(e.book("claude")->program == "/b/claude");
    }
    // Going back failed: said loudly, with why, and the version tried stays installed.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, true);
        e.checked("claude", 0, answer("2.1.289", "2.1.333"));
        e.next("claude", 0, daily, true);
        const Note line = e.updated("claude", 1, Result{Result::End::RolledBack, "2.1.289", "2.1.333",
                                                        Note{"detail", {}}, true,
                                                        Note{"back-detail", {{"detail", "read-only"}}}});
        CHECK(line.kind == "back-failed" && line.get("harness") == "claude" && line.get("back") == "back-detail" &&
              line.get("back.detail") == "read-only");
        CHECK(e.book("claude")->installed == "2.1.333" && e.cycle("claude") == Cycle::Failed);
    }
    // The rows: pinned, off, held, waiting to install.
    {
        Engine e(table());
        begin(e, "claude", "/home/bin/claude", "2.1.289");
        e.next("claude", 0, daily, true);
        e.checked("claude", 0, answer("2.1.289", "2.1.333"));
        Policy pinned;
        pinned.pins["claude"] = "2.1.289";
        CHECK(e.rows(pinned)[0].state.kind == "pinned" && e.rows(pinned)[0].state.get("version") == "2.1.289");
        Policy off;
        off.every_ms = 0;
        CHECK(e.rows(off)[0].state.kind == "off");
        const Row r = e.rows(daily)[0];
        CHECK(r.state.kind == "phase" && r.state.get("phase") == "waiting" && r.state.get("target") == "2.1.333");
        CHECK(r.cycle == Cycle::Available && r.check_note.kind == "newer");
    }
}

// ---- the steps -----------------------------------------------------------------------------------------------------

void testSteps() {
    const Engine e(table());
    const Updater& claude = *e.updater("claude");
    const Updater& grok = *e.updater("grok");
    // A check: installed and newest, nothing installed; a look asks no vendor.
    {
        Machine m = claudeMachine("2.1.289");
        m.latest = "2.1.333";
        Ports p = m.ports();
        const CheckResult r = check(claude, "/home/bin/claude", p);
        CHECK(r.ok && r.installed == "2.1.289" && r.latest == "2.1.333");
        CHECK(m.installs == 0 && m.checks == 1);
        m.checkFails = true;
        const CheckResult bad = check(claude, "/home/bin/claude", p);
        CHECK(!bad.ok && bad.why.kind == "command" && bad.why.get("end") == "exited" && bad.why.get("code") == "7" &&
              bad.why.get("said") == "could not resolve host" && bad.why.get("command") == "fake-check claude");
        const CheckResult l = look("/home/bin/claude", p);
        CHECK(l.ok && l.installed == "2.1.289" && m.checks == 2);
        const CheckResult none = look("/nowhere/claude", p);
        CHECK(!none.ok && none.why.kind == "command" && none.why.get("end") == "not-found");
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
        CHECK(m.kept.count("/keep/2.1.289/2.1.289") == 1 && m.kept.count("/keep/2.1.220/2.1.220") == 0);
    }
    // A version that stops an AI that was ready goes back: the link flipped back (NoBreakerKept).
    {
        Machine m = claudeMachine("2.1.289");
        m.breaks = {"2.1.333"};
        Ports p = m.ports();
        const Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && !r.back_failed);
        CHECK(r.why.kind == "not-ready-after" && r.why.get("ai") == "ai1" && r.why.get("from") == "2.1.289" &&
              r.why.get("to") == "2.1.333" && r.why.get("reason") == "its tools step failed");
        CHECK(m.version("/home/bin/claude") == "2.1.289");
        CHECK(m.links["/home/bin/claude"] == "/home/versions/2.1.289");
    }
    // An AI the second check does not list is not ready.
    {
        Machine m = claudeMachine("2.1.289");
        Ports p = m.ports();
        int calls = 0;
        p.canary = [&](const std::string&, std::vector<Ready>* ais, Note*) {
            *ais = {Ready{"ai1", true, ""}};
            if (++calls == 2) ais->clear();
            return true;
        };
        const Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && r.why.get("missing") == "yes");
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
        CHECK(r.end == Result::End::RolledBack && r.why.kind == "refused-before");
        CHECK(m.version("/home/bin/claude") == "2.1.289" && m.canaries == 1);
        Updater capped = claude;
        capped.ceiling = "2.1.300";
        r = update(capped, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && r.why.kind == "past-ceiling" && r.why.get("ceiling") == "2.1.300");
        CHECK(m.version("/home/bin/claude") == "2.1.289");
    }
    // A plain file replaced in place (agy's way): the kept copy goes back over it.
    {
        Machine m;
        m.files["/opt/agy"] = "1.4.0";
        m.updater = [](Machine& self, const std::vector<std::string>&) { self.files["/opt/agy"] = "1.5.0"; };
        Ports p = m.ports();
        p.canary = [&](const std::string&, std::vector<Ready>* ais, Note*) {
            *ais = {Ready{"ai3", m.files["/opt/agy"] != "1.5.0", "it does not start"}};
            return true;
        };
        const Result r = update(grok, "/opt/agy", "", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && !r.back_failed);
        CHECK(m.files["/opt/agy"] == "1.4.0");
    }
    // An updater that deletes the version before and leaves nothing that answers: back from the kept copy
    // (AlwaysAVersion), and "no version" is never a refused version.
    {
        Machine m = claudeMachine("2.1.289");
        m.updater = [](Machine& self, const std::vector<std::string>&) {
            self.files.erase("/home/versions/2.1.289");
            self.links["/home/bin/claude"] = "/home/versions/broken";
        };
        Ports p = m.ports();
        const Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && !r.back_failed && r.why.kind == "no-answer-after");
        CHECK(r.why.get("why") == "command" && r.why.get("why.end") == "not-found");
        CHECK(m.version("/home/bin/claude") == "2.1.289");
        Engine book(table());
        book.use("claude", "/home/bin/claude");
        book.updated("claude", 0, r);
        CHECK(book.book("claude")->refused.empty());
        CHECK(book.book("claude")->installed == "2.1.289");
    }
    // Nothing newer: nothing changes, and the canary ran only before.
    {
        Machine m = claudeMachine("1.0.92");
        m.updater = [](Machine&, const std::vector<std::string>&) {};
        Ports p = m.ports();
        const Result r = update(grok, "/home/bin/claude", "", "/keep", {}, p);
        CHECK(r.end == Result::End::Nothing && r.from == "1.0.92" && m.canaries == 1);
    }
    // An install that fails with nothing changed: a failure, with its command and the first line it said.
    {
        Machine m = claudeMachine("2.1.289");
        m.installFails = true;
        Ports p = m.ports();
        const Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::Failed && r.why.kind == "command" && r.why.get("said") == "download failed");
        CHECK(r.why.get("command") == "/home/bin/claude install 2.1.333");
        CHECK(m.version("/home/bin/claude") == "2.1.289");
    }
    // No copy could be kept, or the AIs could not be checked: nothing is installed.
    {
        Machine m = claudeMachine("2.1.289");
        m.keepFails = true;
        Ports p = m.ports();
        Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::Failed && r.why.kind == "no-keep" && m.installs == 0);
        m.keepFails = false;
        m.canaryFails = true;
        r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::Failed && r.why.kind == "canary-before" && m.installs == 0);
    }
    // Going back that fails is said.
    {
        Machine m = claudeMachine("2.1.289");
        m.breaks = {"2.1.333"};
        m.relinkFails = true;
        Ports p = m.ports();
        const Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && r.back_failed && r.back_why.kind == "back-detail" &&
              r.back_why.get("detail") == "read-only");
    }
    // After a stop in the middle: back to the version before from the copy the book names; already there, nothing.
    // Meanwhile a start runs that copy (VendorUpdate.tla fault crashpin: v1.0.80 ran the version under trial).
    {
        Machine m = claudeMachine("2.1.333");
        m.kept["/keep/2.1.289/2.1.289"] = "2.1.289";
        Ports p = m.ports();
        Book b;
        b.from = "2.1.289";
        b.interrupted = true;
        b.kept_unit = b.kept_program = "/keep/2.1.289/2.1.289";
        const std::string pin = pin_for(b, "/keep", p);
        CHECK(pin == "/keep/2.1.289/2.1.289" && m.version(pin) == "2.1.289");
        Result r = recover("/home/bin/claude", "2.1.289", b.kept_unit, "/keep", p);
        CHECK(r.end == Result::End::RolledBack && !r.back_failed);
        CHECK(m.version("/home/bin/claude") == "2.1.289");
        CHECK(m.kept.count("/keep/2.1.289/2.1.289") == 1);   // restore copies: the kept copy stays until prune
        r = recover("/home/bin/claude", "2.1.289", b.kept_unit, "/keep", p);
        CHECK(r.end == Result::End::Nothing);
        Machine none = claudeMachine("2.1.333");
        Ports q = none.ports();
        CHECK(pin_for(b, "/keep", q).empty());
        r = recover("/home/bin/claude", "2.1.289", b.kept_unit, "/keep", q);
        CHECK(r.back_failed && r.back_why.kind == "no-copy" && r.back_why.get("version") == "2.1.289");
        // A v1.0.80 book names no copy: the one whole copy in keep/<from> is it.
        Machine v1 = claudeMachine("2.1.333");
        v1.kept["/keep/2.1.289/2.1.289"] = "2.1.289";
        Ports v1p = v1.ports();
        r = recover("/home/bin/claude", "2.1.289", "", "/keep", v1p);
        CHECK(r.end == Result::End::RolledBack && !r.back_failed && v1.version("/home/bin/claude") == "2.1.289");
    }
    // A copy half written when the server stopped (its temporary name) is never a copy: no pin, no going back from it.
    {
        Machine m = claudeMachine("2.1.333");
        m.kept["/keep/2.1.289/2.1.289.nexus-keep"] = "2.1.289";
        Ports p = m.ports();
        Book b;
        b.from = "2.1.289";
        b.interrupted = true;
        b.kept_unit = b.kept_program = "/keep/2.1.289/2.1.289.nexus-keep";
        CHECK(pin_for(b, "/keep", p).empty());
        Result r = recover("/home/bin/claude", "2.1.289", b.kept_unit, "/keep", p);
        CHECK(r.back_failed && r.back_why.kind == "no-copy");
        r = recover("/home/bin/claude", "2.1.289", "", "/keep", p);              // a v1 book: the temp is skipped
        CHECK(r.back_failed && r.back_why.kind == "no-copy");
        b.kept_unit = b.kept_program = "/keep/2.1.289/2.1.289";                  // named, but never made whole
        CHECK(pin_for(b, "/keep", p).empty());
        CHECK(m.version("/home/bin/claude") == "2.1.333");
    }
    // A book that names a copy outside keep/<from> is not followed: no pin, nothing put back over the program.
    {
        Machine m = claudeMachine("2.1.333");
        m.files["/etc/other"] = "9.9.9";
        Ports p = m.ports();
        Book b;
        b.from = "2.1.289";
        b.interrupted = true;
        b.kept_unit = b.kept_program = "/etc/other";
        CHECK(pin_for(b, "/keep", p).empty());
        const Result r = recover("/home/bin/claude", "2.1.289", b.kept_unit, "/keep", p);
        CHECK(r.back_failed && r.back_why.kind == "no-copy" && m.version("/home/bin/claude") == "2.1.333");
        b.kept_unit = b.kept_program = "/keep/2.1.289/../../etc/other";
        CHECK(pin_for(b, "/keep", p).empty());
    }
    // Codex's shape: the program links to current/bin/codex, and current links to a release directory. What is kept is
    // the whole directory; starts are pinned to the program inside the copy; going back flips current back.
    {
        Machine m;
        const std::string program = "/home/.local/bin/codex";
        m.links[program] = "/home/.codex/packages/standalone/current/bin/codex";
        m.links["/home/.codex/packages/standalone/current"] = "/home/.codex/packages/standalone/releases/0.153.4-x";
        m.files["/home/.codex/packages/standalone/releases/0.153.4-x/bin/codex"] = "0.153.4";
        m.files["/home/.codex/packages/standalone/releases/0.153.4-x/lib/helper"] = "0.153.4";
        m.latest = "0.154.0";
        m.updater = [](Machine& self, const std::vector<std::string>&) {
            const std::string dir = "/home/.codex/packages/standalone/releases/" + self.latest + "-x";
            self.files[dir + "/bin/codex"] = self.latest;
            self.files[dir + "/lib/helper"] = self.latest;
            self.links["/home/.codex/packages/standalone/current"] = dir;
        };
        const Updater codex = *Engine().updater("codex");
        Ports p = m.ports();
        const Kept k = kept_paths(program, "0.153.4", "/keep", p);
        CHECK(k.unit == "/keep/0.153.4/0.153.4-x" && k.program == "/keep/0.153.4/0.153.4-x/bin/codex");
        p.canary = [&](const std::string&, std::vector<Ready>* ais, Note*) {
            const bool ok = m.version(program) != "0.154.0";
            *ais = {Ready{"ai1", ok, ok ? "" : "it does not start"}};
            return true;
        };
        const Result r = update(codex, program, "", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && !r.back_failed && r.to == "0.154.0");
        CHECK(m.links["/home/.codex/packages/standalone/current"] == "/home/.codex/packages/standalone/releases/0.153.4-x" && m.version(program) == "0.153.4");
        CHECK(m.kept.count(k.program) == 1 && m.kept.count(k.unit + "/lib/helper") == 1);
        // The server stopped after the install: the release before is gone, the book names the copy.
        m.updater(m, {});
        m.files.erase("/home/.codex/packages/standalone/releases/0.153.4-x/bin/codex");
        m.files.erase("/home/.codex/packages/standalone/releases/0.153.4-x/lib/helper");
        Book b;
        b.from = "0.153.4";
        b.interrupted = true;
        b.kept_unit = k.unit;
        b.kept_program = k.program;
        const std::string pin = pin_for(b, "/keep", p);
        CHECK(pin == k.program && m.version(pin) == "0.153.4");
        const Result back = recover(program, "0.153.4", b.kept_unit, "/keep", p);
        CHECK(back.end == Result::End::RolledBack && !back.back_failed && m.version(program) == "0.153.4");
        CHECK(m.files.count("/home/.codex/packages/standalone/releases/0.153.4-x/lib/helper") == 1);
    }
    // Codex placed by hand (not its standalone install): `codex update` would refuse it ("Could not detect the Codex
    // installation method"), every day. Nothing runs; the book reads its version only, until other hands change it.
    {
        Machine m;
        m.files["/srv/harness-binaries/codex"] = "0.153.4";
        Ports p = m.ports();
        p.canary = [](const std::string&, std::vector<Ready>* ais, Note*) {
            *ais = {Ready{"ai1", true, ""}};
            return true;
        };
        const Updater codex = *Engine().updater("codex");
        const Result r = update(codex, "/srv/harness-binaries/codex", "0.154.0", "/keep", {}, p);
        CHECK(r.end == Result::End::Failed && r.why.kind == "foreign-install" && m.installs == 0 && m.kept.empty());
        Engine book;
        Policy daily;
        book.use("codex", "/srv/harness-binaries/codex");
        book.next("codex", 0, daily, true);
        book.checked("codex", 0, answer("0.153.4", ""));
        book.next("codex", 0, daily, true);
        book.checked("codex", 0, answer("0.153.4", "0.154.0"));
        CHECK(book.next("codex", 1, daily, true));
        book.updated("codex", 2, r);
        CHECK(book.book("codex")->foreign == "0.153.4" && book.rows(daily)[0].state.kind == "foreign");
        CHECK(!book.next("codex", 3, daily, true));            // not due: nothing
        const auto look_step = book.next("codex", 2 + kDayMs, daily, true);
        CHECK(look_step && look_step->kind == StepKind::Look); // due: its version read, nothing installed
        book.checked("codex", 2 + kDayMs, answer("0.155.0", ""));
        CHECK(book.book("codex")->foreign.empty());            // other hands changed it: lifted
        Engine again;
        Note why;
        book.book("codex")->foreign = "0.155.0";
        CHECK(again.read(book.text(), &why) && again.book("codex")->foreign == "0.155.0");
    }
    // No AI ready before the install: nothing is installed (the check after could catch nothing), unless each was
    // refused only for a version too old, which is what the update is for.
    {
        Machine m = claudeMachine("2.1.289");
        Ports p = m.ports();
        p.canary = [](const std::string&, std::vector<Ready>* ais, Note*) {
            *ais = {Ready{"ai1", false, "not signed in"}, Ready{"ai2", false, "not signed in"}};
            return true;
        };
        Result r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::Failed && r.why.kind == "none-ready" && r.why.get("ai") == "ai1" && m.installs == 0);
        p.canary = [](const std::string&, std::vector<Ready>* ais, Note*) {
            ais->clear();
            return true;
        };
        r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::Failed && r.why.kind == "none-ready" && r.why.get("ai").empty() &&
              m.installs == 0);
        p.canary = [&](const std::string&, std::vector<Ready>* ais, Note*) {
            const bool old = m.version("/home/bin/claude") == "2.1.289";
            *ais = {Ready{"ai1", !old, old ? "ai1: /x/claude is Claude Code 2.1.289, older than 2.1.322" : ""}};
            return true;
        };
        r = update(claude, "/home/bin/claude", "2.1.333", "/keep", {}, p);
        CHECK(r.end == Result::End::Kept && m.version("/home/bin/claude") == "2.1.333");
    }
}

// ---- the book's text -----------------------------------------------------------------------------------------------

void testText() {
    Policy daily;
    Engine e(table());
    begin(e, "claude", "/home/bin/claude", "2.1.289");
    e.next("claude", 5, daily, true);
    e.checked("claude", 5, answer("2.1.289", "2.1.333"));
    e.next("claude", 6, daily, true);   // updating from 2.1.289
    e.use("grok", "/home/bin/grok");
    e.book("grok")->refused = {"1.0.93"};
    e.book("grok")->held = "1.0.92";
    e.book("grok")->installed = "1.0.92";
    e.book("grok")->outcome = Outcome::Back;
    e.book("grok")->update_note = Note{"refused", {{"from", "1.0.92"}, {"to", "1.0.93"}, {"why", "detail"},
                                                   {"why.text", "tab\there=x"}}};
    const std::string t = e.text();
    Engine back(table());
    Note why;
    CHECK(back.read(t, &why));
    const Book* c = back.book("claude");
    CHECK(c != nullptr && c->interrupted && c->from == "2.1.289" && c->last_check == 5u);
    CHECK(c->installed == "2.1.289" && c->program == "/home/bin/claude");
    CHECK(c->check_note.kind == "newer" && c->check_note.get("latest") == "2.1.333");
    CHECK(back.cycle("claude") == Cycle::Applying);
    const Book* g = back.book("grok");
    CHECK(g != nullptr && g->refused.count("1.0.93") == 1 && g->held == "1.0.92" && !g->interrupted);
    CHECK(g->outcome == Outcome::Back && g->update_note.get("why.text") == "tab here=x");
    CHECK(g->update_note.kind == "refused" && g->update_note.get("to") == "1.0.93");
    // Read back mid-step: the next safe moment goes back, and only then; the program is not changed meanwhile.
    CHECK(back.use("claude", "/other/claude").kind == "stranded");
    CHECK(back.book("claude")->program == "/home/bin/claude");
    CHECK(!back.next("claude", 7, daily, true));
    CHECK(back.use("claude", "/home/bin/claude").empty());
    CHECK(!back.next("claude", 7, daily, false));
    const auto s = back.next("claude", 7, daily, true);
    CHECK(s && s->kind == StepKind::Recover && s->target == "2.1.289");
    const Note n = back.updated("claude", 8, Result{Result::End::RolledBack, "2.1.289", "2.1.333", {}, false, {}});
    CHECK(n.kind == "recovered-back");
    CHECK(back.book("claude")->refused.count("2.1.333") == 0);   // never judged: not refused
    CHECK(back.book("claude")->installed == "2.1.289" && !back.book("claude")->interrupted);
    // v1.0.80's own book reads: its keys kept, its English lines and its refresh skipped.
    const std::string v1 = "nexus-harness-updates 1\nharness claude\nprogram /home/bin/claude\ninstalled 2.1.289\n"
                           "refresh 3\nchecked 5\nrefused 2.1.300\ncheck-line up to date at 2.1.289\n"
                           "update-line refused 2.1.300 and went back to 2.1.289: ai1 broke\nupdated 4\nend\n";
    Engine old(table());
    CHECK(old.read(v1, &why));
    CHECK(old.book("claude")->installed == "2.1.289" && old.book("claude")->last_check == 5u &&
          old.book("claude")->refused.count("2.1.300") == 1 && old.book("claude")->updated_at == 4u &&
          old.book("claude")->check_note.empty());
    // The file is not trusted: a value that is not a version, a path that is not clean, a harness the table does not
    // know, are left out; a step whose version is not one is no step.
    const std::string hostile = "nexus-harness-updates 1\nharness claude\nprogram /home/bin/claude\n"
                                "installed 2.1.289; rm\nrefused ../x\nheld x\ntoo-old 1.2\nupdating ../../x\n"
                                "kept-unit /keep/../etc\nkept-program relative/path\n"
                                "harness evil\nprogram /bin/sh\nupdating 1.0.0\n"
                                "harness grok\nprogram ../grok\nupdating 1.0.92\nend\n";
    Engine strict(table());
    CHECK(strict.read(hostile, &why));
    const Book* hc = strict.book("claude");
    CHECK(hc != nullptr && hc->installed.empty() && hc->refused.empty() && hc->held.empty() &&
          hc->too_old_seen.empty() && !hc->interrupted && hc->from.empty() && hc->kept_unit.empty() &&
          hc->kept_program.empty());
    CHECK(strict.book("evil") == nullptr);
    CHECK(strict.book("grok") != nullptr && strict.book("grok")->program.empty() && strict.book("grok")->interrupted);
    // Read back mid-step for another program than its sessions now run: stranded, said loudly; nothing goes back and
    // no start is pinned, until its sessions run the book's program again.
    {
        Engine mid(table());
        CHECK(mid.read(t, &why));
        const Note loud = mid.use("claude", "/other/claude");
        CHECK(loud.kind == "stranded" && loud.get("book_program") == "/home/bin/claude" &&
              loud.get("program") == "/other/claude" && loud.get("from") == "2.1.289");
        CHECK(mid.use("claude", "/other/claude").empty());              // once a change
        CHECK(mid.book("claude")->stranded && mid.book("claude")->program == "/home/bin/claude");
        CHECK(!mid.next("claude", 7, daily, true));
        CHECK(mid.cycle("claude") == Cycle::Failed && mid.rows(daily)[0].state.kind == "stranded");
        Machine m = claudeMachine("2.1.333");
        m.kept["/keep/2.1.289/2.1.289"] = "2.1.289";
        Ports p = m.ports();
        mid.book("claude")->kept_unit = mid.book("claude")->kept_program = "/keep/2.1.289/2.1.289";
        CHECK(pin_for(*mid.book("claude"), "/keep", p).empty());
        CHECK(mid.use("claude", "/home/bin/claude").empty());
        CHECK(!mid.book("claude")->stranded && pin_for(*mid.book("claude"), "/keep", p) == "/keep/2.1.289/2.1.289");
        const auto s2 = mid.next("claude", 7, daily, true);
        CHECK(s2 && s2->kind == StepKind::Recover);
    }
    // The step's copy is named when it begins, and kept across a stop.
    {
        Engine e2(table());
        begin(e2, "claude", "/home/bin/claude", "2.1.289");
        e2.next("claude", 0, daily, true);
        e2.checked("claude", 0, answer("2.1.289", "2.1.333"));
        e2.next("claude", 0, daily, true);
        e2.begin_step("claude", "/keep/2.1.289/2.1.289", "/keep/2.1.289/2.1.289");
        Engine again(table());
        CHECK(again.read(e2.text(), &why));
        CHECK(again.book("claude")->kept_program == "/keep/2.1.289/2.1.289" && again.book("claude")->interrupted);
        again.next("claude", 1, daily, true);
        again.updated("claude", 2, Result{Result::End::Nothing, "2.1.289", "", {}, false, {}});
        CHECK(again.book("claude")->kept_unit.empty() && again.book("claude")->kept_program.empty());
    }
    // Refusals.
    CHECK(!back.read("something else\n", &why) && why.kind == "book-header");
    CHECK(!back.read("nexus-harness-updates 1\nharness claude\n", &why) && why.kind == "book-unended");
    CHECK(!back.read("nexus-harness-updates 1\nprogram x\nend\n", &why) && why.kind == "book-orphan-line");
    CHECK(back.book("grok") != nullptr);   // a refused read leaves the book as it was
}

// ---- nexus's own copy (Updater::places, own_copy) -----------------------------------------------------------------

const std::string kServer = "/srv/nexus";
const std::string kOwn = "/srv/nexus/harness-binaries";
std::string ownFile(const std::string& v) { return kOwn + "/codex-" + v + "-linux-x86_64/codex"; }

// A Codex nexus placed: the program links to its own file (`linked`), or is that file itself; 0.154.0 can be fetched.
Machine ownMachine(bool linked, const std::string& program) {
    Machine m;
    if (linked) {
        m.links[program] = ownFile("0.153.4");
        m.files[ownFile("0.153.4")] = "0.153.4";
    } else {
        m.files[program] = "0.153.4";
    }
    m.fetchable["0.154.0"] = ownFile("0.154.0");
    m.newest = "0.154.0";
    return m;
}

void readyUnless(Ports& p, Machine& m, const std::string& program, const std::string& broken) {
    p.canary = [&m, program, broken](const std::string&, std::vector<Ready>* ais, Note*) {
        const bool ok = m.version(program) != broken;
        *ais = {Ready{"ai1", ok, ok ? "" : "it does not start"}};
        return true;
    };
}

void testPlaces() {
    const Updater codex = *Engine().updater("codex");
    // own_copy: only a Codex whose real file is under <server>/harness-binaries/ is nexus's own.
    {
        const Updater own = own_copy(codex, ownFile("0.153.4"), kServer);
        CHECK(own.places && own.beside && own.install.empty() && own.installed_by.empty());
        CHECK(own.automatic() && own.named() && own.can_check() && own.check == codex.check);
        CHECK(harness_binaries(kServer) == kOwn);
        for (const std::string& real : {std::string("/srv/nexus/harness-binaries-old/codex"),
                                        std::string("/srv/nexus/other/codex"), std::string("/srv/nexus/harness-binaries"),
                                        std::string("/srv/nexus/harness-binaries/../codex"),
                                        std::string("/home/.codex/packages/standalone/releases/0.153.4-x/bin/codex"),
                                        std::string("")}) {
            const Updater same = own_copy(codex, real, kServer);
            CHECK(!same.places && same.install == codex.install && same.installed_by == codex.installed_by);
        }
        CHECK(!own_copy(codex, ownFile("0.153.4"), "srv/nexus").places);           // the server directory is absolute
        CHECK(!own_copy(codex, ownFile("0.153.4"), "").places);
        const Updater grok = *Engine().updater("grok");
        CHECK(!own_copy(grok, kOwn + "/grok-1.0.92-linux-x86_64/grok", kServer).places);   // Codex only
        CHECK(!Engine().updater("codex")->places);                                     // the table's never places
    }
    // The program links to the file nexus placed: the version fetched is placed beside it and the link switched; no
    // program runs but `--version`; the copy kept is let go once it is kept.
    {
        const std::string program = "/home/bin/codex";
        Machine m = ownMachine(true, program);
        Ports p = m.ports();
        readyUnless(p, m, program, "");
        const Updater own = own_copy(codex, ownFile("0.153.4"), kServer);
        const Result r = update(own, program, "0.154.0", "/keep", {}, p);
        CHECK(r.end == Result::End::Kept && r.from == "0.153.4" && r.to == "0.154.0" && !r.back_failed);
        CHECK(m.links[program] == ownFile("0.154.0") && m.version(program) == "0.154.0");
        CHECK(m.files[ownFile("0.153.4")] == "0.153.4");              // the version before is not touched
        CHECK(m.installs == 0 && m.fetched == std::vector<std::string>{"codex 0.154.0"});
        CHECK(m.kept.count("/keep/0.153.4/codex") == 1);              // kept until the next step prunes it
        // A placing update with no version named fetches the newest.
        Machine n = ownMachine(true, program);
        Ports q = n.ports();
        readyUnless(q, n, program, "");
        CHECK(update(own, program, "", "/keep", {}, q).end == Result::End::Kept && n.fetched == std::vector<std::string>{"codex "});
    }
    // The program is the file nexus placed itself (no link): it is made a link to the version fetched; a version that
    // stops an AI goes back: the copy kept is put back over the program, a file again.
    {
        const std::string program = ownFile("0.153.4");
        Machine m = ownMachine(false, program);
        Ports p = m.ports();
        readyUnless(p, m, program, "");
        const Updater own = own_copy(codex, program, kServer);
        const Result r = update(own, program, "0.154.0", "/keep", {}, p);
        CHECK(r.end == Result::End::Kept && m.links[program] == ownFile("0.154.0") && m.version(program) == "0.154.0");
        Machine b = ownMachine(false, program);
        Ports q = b.ports();
        readyUnless(q, b, program, "0.154.0");
        const Result back = update(own, program, "0.154.0", "/keep", {}, q);
        CHECK(back.end == Result::End::RolledBack && !back.back_failed && back.to == "0.154.0");
        CHECK(back.why.kind == "not-ready-after" && b.links.count(program) == 0 && b.version(program) == "0.153.4");
        // The book refuses the version: never fetched again.
        Engine e;
        begin(e, "codex", program, "0.153.4");
        e.next("codex", 0, Policy{}, true);
        e.checked("codex", 0, answer("0.153.4", "0.154.0"));
        e.next("codex", 0, Policy{}, true);
        CHECK(e.updated("codex", 1, back).kind == "refused" && e.book("codex")->refused.count("0.154.0") == 1);
    }
    // A linked own copy that stops an AI: the link goes back to the file before (never rewritten).
    {
        const std::string program = "/home/bin/codex";
        Machine m = ownMachine(true, program);
        Ports p = m.ports();
        readyUnless(p, m, program, "0.154.0");
        const Result r = update(own_copy(codex, ownFile("0.153.4"), kServer), program, "0.154.0", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && !r.back_failed && m.links[program] == ownFile("0.153.4"));
        CHECK(m.version(program) == "0.153.4" && m.files[ownFile("0.154.0")] == "0.154.0");
    }
    // A fetched file that answers no version: back to the version before, said as the fetch's.
    {
        const std::string program = "/home/bin/codex";
        Machine m = ownMachine(true, program);
        m.fetchable["0.154.0"] = kOwn + "/codex-0.154.0-linux-x86_64/broken";
        Ports p = m.ports();
        readyUnless(p, m, program, "");
        p.fetch = [&m](const std::string&, const std::string&, std::string* placed, Note*) {
            *placed = kOwn + "/codex-0.154.0-linux-x86_64/codex";   // placed nothing there: the program answers nothing
            (void)m;
            return true;
        };
        const Result r = update(own_copy(codex, ownFile("0.153.4"), kServer), program, "0.154.0", "/keep", {}, p);
        CHECK(r.end == Result::End::RolledBack && r.to == "(no version)" && r.why.kind == "no-answer-after-fetch");
        CHECK(!r.back_failed && m.version(program) == "0.153.4");
    }
    // Refusals: each leaves the program as it was, nothing switched.
    {
        const std::string program = "/home/bin/codex";
        const Updater own = own_copy(codex, ownFile("0.153.4"), kServer);
        // The fetch fails (a refusal of vendor_fetch.h): Failed with its reason inside.
        Machine m = ownMachine(true, program);
        m.fetchWhy = Note{"fetch-digest", {{"url", "https://x"}, {"got", "ab"}, {"expected", "cd"}}};
        Ports p = m.ports();
        readyUnless(p, m, program, "");
        Result r = update(own, program, "0.154.0", "/keep", {}, p);
        CHECK(r.end == Result::End::Failed && r.why.kind == "fetch-failed" && r.why.get("version") == "0.154.0");
        CHECK(r.why.sub("why").kind == "fetch-digest" && m.links[program] == ownFile("0.153.4"));
        // No fetch port: nothing installed.
        Machine n = ownMachine(true, program);
        Ports q = n.ports();
        readyUnless(q, n, program, "");
        q.fetch = nullptr;
        r = update(own, program, "0.154.0", "/keep", {}, q);
        CHECK(r.end == Result::End::Failed && r.why.kind == "no-fetch" && n.version(program) == "0.153.4");
        // The switch fails.
        Machine s = ownMachine(true, program);
        s.relinkFails = true;
        Ports t = s.ports();
        readyUnless(t, s, program, "");
        r = update(own, program, "0.154.0", "/keep", {}, t);
        CHECK(r.end == Result::End::Failed && r.why.kind == "switch-failed" && r.why.get("detail") == "read-only");
        CHECK(r.why.get("placed") == ownFile("0.154.0") && s.version(program) == "0.153.4");
        // The fetch names no absolute file.
        Machine u = ownMachine(true, program);
        Ports v = u.ports();
        readyUnless(v, u, program, "");
        v.fetch = [](const std::string&, const std::string&, std::string* placed, Note*) {
            *placed = "codex";
            return true;
        };
        r = update(own, program, "0.154.0", "/keep", {}, v);
        CHECK(r.end == Result::End::Failed && r.why.kind == "fetch-placed-nothing" && u.version(program) == "0.153.4");
        // A chain whose last link names a directory (Codex's standalone shape) is not one nexus placed.
        Machine w;
        w.links[program] = "/srv/nexus/harness-binaries/current/bin/codex";
        w.links["/srv/nexus/harness-binaries/current"] = "/srv/nexus/harness-binaries/r1";
        w.files["/srv/nexus/harness-binaries/r1/bin/codex"] = "0.153.4";
        Ports x = w.ports();
        readyUnless(x, w, program, "");
        r = update(own, program, "0.154.0", "/keep", {}, x);
        CHECK(r.end == Result::End::Failed && r.why.kind == "places-not-file" && w.fetched.empty() && w.kept.empty());
    }
    // After a stop past the switch: the version before goes back to its own file, which the book names (kept_was);
    // every own copy is named `codex`, so without it the copy would go over the version tried: never, said loudly.
    {
        const std::string program = "/home/bin/codex";
        Machine m = ownMachine(true, program);
        Ports p = m.ports();
        const Kept k = kept_paths(program, "0.153.4", "/keep", p);
        CHECK(k.unit == "/keep/0.153.4/codex" && k.program == k.unit && k.was == ownFile("0.153.4"));
        std::string kept, detail;
        CHECK(p.keep(k.was, "/keep/0.153.4", "codex", &kept, &detail) && kept == k.unit);
        m.files[ownFile("0.154.0")] = "0.154.0";
        m.links[program] = ownFile("0.154.0");
        Machine again = m;
        Ports q = again.ports();
        const Result lost = recover(program, "0.153.4", k.unit, "/keep", q);
        CHECK(lost.back_failed && lost.back_why.kind == "back-onto-tried" && lost.back_why.get("path") == ownFile("0.154.0"));
        CHECK(again.files[ownFile("0.154.0")] == "0.154.0" && again.version(program) == "0.154.0");
        const Result back = recover(program, "0.153.4", k.unit, "/keep", p, k.was);
        CHECK(back.end == Result::End::RolledBack && !back.back_failed && m.links[program] == ownFile("0.153.4"));
        // The original file gone as well: the copy is put back there first.
        Machine gone = again;
        gone.files.erase(ownFile("0.153.4"));
        Ports g = gone.ports();
        const Result put = recover(program, "0.153.4", k.unit, "/keep", g, k.was);
        CHECK(!put.back_failed && gone.files[ownFile("0.153.4")] == "0.153.4" && gone.version(program) == "0.153.4");
        // A book's kept_was that is not beside what the program names now is not taken (the file is not trusted).
        Machine far = again;
        Ports f = far.ports();
        const Result hostile = recover(program, "0.153.4", k.unit, "/keep", f, "/etc/codex");
        CHECK(hostile.back_failed && far.files.count("/etc/codex") == 0);
        // The program was the placed file itself: the copy goes back over it (a link now), a file again.
        const std::string self = ownFile("0.153.4");
        Machine own = ownMachine(false, self);
        Ports o = own.ports();
        const Kept ks = kept_paths(self, "0.153.4", "/keep", o);
        CHECK(ks.was == self && o.keep(ks.was, "/keep/0.153.4", "codex", &kept, &detail));
        own.files.erase(self);
        own.files[ownFile("0.154.0")] = "0.154.0";
        own.links[self] = ownFile("0.154.0");
        const Result selfBack = recover(self, "0.153.4", ks.unit, "/keep", o, ks.was);
        CHECK(!selfBack.back_failed && own.links.count(self) == 0 && own.version(self) == "0.153.4");
    }
    // The book: nexus's own copy begins while turns run, link or not (v1's besideInstall: places alone suffices); the
    // same program under the table's updater waits for a quiet moment. Its `foreign` mark is lifted.
    {
        Policy daily;
        for (const bool own : {false, true}) {
            Engine e;
            begin(e, "codex", ownFile("0.153.4"), "0.153.4");
            e.book("codex")->foreign = "0.153.4";
            e.use("codex", ownFile("0.153.4"), false, own);
            CHECK(e.book("codex")->foreign.empty() == own);
            if (!own) {
                CHECK(e.next("codex", 0, daily, false) && e.book("codex")->phase == Phase::Idle);   // a look, foreign
                continue;
            }
            const auto c = e.next("codex", 0, daily, false);
            CHECK(c && c->kind == StepKind::Check);
            e.checked("codex", 0, answer("0.153.4", "0.154.0"));
            const auto s = e.next("codex", 0, daily, false);   // turns running
            CHECK(s && s->kind == StepKind::Update && s->target == "0.154.0");
        }
        Engine e;
        begin(e, "codex", ownFile("0.153.4"), "0.153.4");
        e.next("codex", 0, daily, true);
        e.checked("codex", 0, answer("0.153.4", "0.154.0"));
        CHECK(!e.next("codex", 0, daily, false));                  // not own, not linked: waits
        CHECK(e.next("codex", 0, daily, true));                    // a quiet moment
        // The copy's origin is kept across a stop, and read back.
        e.begin_step("codex", "/keep/0.153.4/codex", "/keep/0.153.4/codex", ownFile("0.153.4"));
        Engine back;
        Note why;
        CHECK(back.read(e.text(), &why) && back.book("codex")->kept_was == ownFile("0.153.4"));
        CHECK(back.book("codex")->interrupted);
        back.next("codex", 1, daily, true);
        back.updated("codex", 2, Result{Result::End::Nothing, "0.153.4", "", {}, false, {}});
        CHECK(back.book("codex")->kept_was.empty());
        Engine hostile;
        CHECK(hostile.read("nexus-harness-updates 1\nharness codex\nprogram /h/codex\nkept-was ../etc\nend\n", &why));
        CHECK(hostile.book("codex")->kept_was.empty());
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::map<std::string, void (*)()> groups = {
        {"versions", testVersions}, {"engine", testEngine}, {"steps", testSteps}, {"text", testText},
        {"places", testPlaces},
    };
    if (argc > 1) {
        const auto g = groups.find(argv[1]);
        if (g == groups.end()) {
            std::fprintf(stderr, "vendor_update_test: no group %s\n", argv[1]);
            return 2;
        }
        g->second();
    } else {
        for (const auto& [name, run] : groups) {
            (void)name;
            run();
        }
    }
    if (failures > 0) std::fprintf(stderr, "vendor_update_test: %d failures\n", failures);
    else std::printf("vendor_update_test: every check passed\n");
    return failures == 0 ? 0 : 1;
}
