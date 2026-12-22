// Unit tests of the server's half of the vendor CLI updater (app/drivers/vendor_update_service.h): which step a tick
// takes and when, the order of the loop's part of a step (the pin set and the book saved before the job is
// submitted), the start gate while a step runs and after a stop, the book that does not read, the narrowed run port,
// and one step at a time. Jobs run on a thread of their own, as a coordinator's worker would (the service refuses
// steps on its loop); the fake machine is in memory. No real time, no processes, no files, no sockets.
//
//   app_drivers_vendor_update_service_test           runs every group
//   app_drivers_vendor_update_service_test <group>   runs one: cycle gate unended book narrow

#include "vendor_update_service.h"

#include <cstdio>
#include <deque>
#include <functional>
#include <map>
#include <stdexcept>
#include <set>
#include <string>
#include <thread>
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

std::vector<Updater> table() {
    return {
        {"claude", "claude", {"/usr/bin/curl", "latest"}, "", {"{program}", "install", "{version}"}, "", true, ""},
        {"antigravity", "agy", {}, "", {"{program}", "update"}, "", false, ""},
    };
}

// The machine: links and files holding a version; claude is /h/bin/claude -> /h/versions/<v>, agy one file /h/agy.
struct Machine {
    std::map<std::string, std::string> links;
    std::map<std::string, std::string> files;   // path: version (a kept copy is a file too)
    std::string latest = "2.1.355";
    std::string agy_next = "1.5.0";
    std::vector<std::vector<std::string>> ran;
    bool throw_after_install = false;   // the work ends part way (it throws) once the install has switched the link

    std::string end(std::string p) const {
        for (int i = 0; i < 8; ++i) {
            const auto l = links.find(p);
            if (l == links.end()) break;
            p = l->second;
        }
        return p;
    }
    Ports ports() {
        Ports p;
        p.run = [this](const std::vector<std::string>& argv, int) {
            ran.push_back(argv);
            Run r;
            if (argv.size() == 2 && argv[1] == "--version") {
                const auto f = files.find(end(argv[0]));
                if (f == files.end()) r.end = Run::End::NotFound;
                else r.out = f->second + " (fake)\n";
            } else if (argv[0] == "/usr/bin/curl") {
                r.out = latest + "\n";
            } else if (argv.size() == 3 && argv[1] == "install") {
                files["/h/versions/" + argv[2]] = argv[2];
                links["/h/bin/claude"] = "/h/versions/" + argv[2];
                if (throw_after_install) throw std::runtime_error("the worker ended part way");
            } else if (argv.size() == 2 && argv[1] == "update") {
                files["/h/agy"] = agy_next;
            }
            return r;
        };
        p.chain = [this](const std::string& path) {
            std::vector<Link> out;
            std::string at = path;
            for (int i = 0; i < 8; ++i) {
                const auto l = links.find(at);
                if (l == links.end()) break;
                out.push_back(Link{at, l->second});
                at = l->second;
            }
            return out;
        };
        p.real = [this](const std::string& path) {
            const std::string e = end(path);
            return files.count(e) != 0 ? e : std::string();
        };
        p.exists = [this](const std::string& path) { return files.count(path) != 0 || links.count(path) != 0; };
        p.relink = [this](const std::string& link, const std::string& target, std::string*) {
            links[link] = target;
            return true;
        };
        p.keep = [this](const std::string& what, const std::string& dir, const std::string& name, std::string* kept,
                        std::string* detail) {
            const auto f = files.find(what);
            if (f == files.end()) {
                *detail = "nothing to keep";
                return false;
            }
            *kept = dir + "/" + name;
            files[*kept] = f->second;
            return true;
        };
        p.restore = [this](const std::string& kept, const std::string& at, std::string* detail) {
            const auto f = files.find(kept);
            if (f == files.end()) {
                *detail = "no kept copy";
                return false;
            }
            files[at] = f->second;
            return true;
        };
        p.prune = [](const std::string&, const std::string&) {};
        p.entries = [this](const std::string& dir) {
            std::vector<std::string> out;
            for (const auto& [path, v] : files) {
                (void)v;
                if (starts(path, dir + "/")) out.push_back(path.substr(dir.size() + 1));
            }
            return out;
        };
        p.canary = [](const std::string&, std::vector<Ready>* ais, Note*) {
            ais->push_back(Ready{"ai1", true, ""});
            return true;
        };
        return p;
    }
};

// The service with its hooks: jobs queue until run() runs each on a thread of its own and hands it back.
struct Rig {
    Machine m;
    std::deque<std::pair<std::function<void()>, std::function<void()>>> jobs;
    std::vector<std::string> saved;                  // each book saved, in order
    std::vector<std::pair<std::string, Note>> said;  // each log line
    std::string stored;                              // the book as the store has it
    bool present = false;
    bool load_fails = false;
    bool save_fails = false;
    bool submit_fails = false;
    int saved_before_submit = -1;                    // how many saves the last submit came after
    std::unique_ptr<Service> svc;

    Rig() {
        m.links["/h/bin/claude"] = "/h/versions/2.1.289";
        m.files["/h/versions/2.1.289"] = "2.1.289";
        m.files["/h/agy"] = "1.4.0";
    }
    void make() {
        Service::Hooks h;
        h.submit = [this](const std::string&, std::function<void()> work, std::function<void()> done, Note* why) {
            if (submit_fails) {
                why->kind = "job-refused";
                return false;
            }
            saved_before_submit = static_cast<int>(saved.size());
            jobs.emplace_back(std::move(work), std::move(done));
            return true;
        };
        h.ports = [this](const std::string&, const std::string&, const std::vector<std::string>&) { return m.ports(); };
        h.load = [this](std::string* text, bool* p, Note* why) {
            if (load_fails) {
                why->kind = "no-store";
                return false;
            }
            *text = stored;
            *p = present;
            return true;
        };
        h.save = [this](const std::string& text, Note* why) {
            if (save_fails) {
                why->kind = "store-refused";
                return false;
            }
            saved.push_back(text);
            stored = text;
            present = true;
            return true;
        };
        h.log = [this](const std::string& harness, const Note& n) { said.emplace_back(harness, n); };
        svc = std::make_unique<Service>(std::move(h), "/keep", std::string(), Engine(table()));
    }
    // Runs the oldest job's work off this thread, then its done here (the loop).
    bool run() {
        if (jobs.empty()) return false;
        auto [work, done] = std::move(jobs.front());
        jobs.pop_front();
        // As the coordinator's worker: work that throws ends there, and its end still comes back to the loop.
        std::thread t([&work] {
            try {
                work();
            } catch (const std::exception&) {
            }
        });
        t.join();
        done();
        return true;
    }
    bool said_kind(const std::string& kind) const {
        for (const auto& [h, n] : said) {
            (void)h;
            if (n.kind == kind) return true;
        }
        return false;
    }
};

std::vector<InUse> claude(bool quiet) { return {InUse{"claude", "/h/bin/claude", {"ai1"}, quiet}}; }
std::vector<InUse> agy(bool quiet) { return {InUse{"antigravity", "/h/agy", {"ai2"}, quiet}}; }

// Ticks until the book reaches a step of `kind` that is submitted (each probe and look run on the way).
bool tick_to(Rig& r, std::uint64_t now, const std::vector<InUse>& u, const Policy& p) {
    for (int i = 0; i < 8; ++i) {
        r.svc->tick(now, u, p);
        if (r.jobs.empty()) return false;
        const Book* b = r.svc->engine().book(u.front().harness);
        if (b != nullptr && b->phase == Phase::Updating) return true;
        r.run();
    }
    return false;
}

// Ticks (and runs each job) until the book waits to install; the update's tick is the caller's.
bool to_waiting(Rig& r, const std::vector<InUse>& u, const Policy& p) {
    for (int i = 0; i < 8; ++i) {
        const Book* b = r.svc->engine().book(u.front().harness);
        if (b != nullptr && b->phase == Phase::Waiting) return true;
        r.svc->tick(0, u, p);
        (void)r.run();
    }
    return false;
}

// ---- the cycle -----------------------------------------------------------------------------------------------------

void testCycle() {
    Policy daily;
    // A busy fleet on a harness installed beside its old version, through a link: the probe, the first look, the
    // check, then the update while a turn runs; starts run the old file meanwhile; then they move.
    {
        Rig r;
        r.make();
        CHECK(r.svc->open(nullptr));
        r.svc->tick(0, claude(false), daily);
        CHECK(r.jobs.size() == 1);                       // a probe first: nothing of the program is known yet
        r.svc->tick(0, claude(false), daily);
        CHECK(r.jobs.size() == 1);                       // one at a time
        CHECK(tick_to(r, 0, claude(false), daily));
        const Book* b = r.svc->engine().book("claude");
        CHECK(b->from == "2.1.289" && b->target == "2.1.355");
        // The loop's part, in one tick: the pin set and the book saved as in the step, before the job was submitted.
        CHECK(r.saved_before_submit == static_cast<int>(r.saved.size()));
        CHECK(r.stored.find("updating 2.1.289") != std::string::npos);
        CHECK(r.stored.find("kept-program /keep/claude/2.1.289/2.1.289") != std::string::npos);
        const StartGate g = r.svc->start("claude", "/h/bin/claude");
        CHECK(g.held.empty() && g.program == "/h/versions/2.1.289");   // the old file, which the install never writes
        CHECK(r.svc->start("claude", "/other/claude").program == "/other/claude");   // another program: as it is
        CHECK(r.run());
        CHECK(r.svc->engine().book("claude")->installed == "2.1.355");
        CHECK(r.said_kind("updated"));
        CHECK(r.svc->start("claude", "/h/bin/claude").program == "/h/bin/claude");   // the pin lifted
        CHECK(r.stored.find("updating") == std::string::npos);
    }
    // A program that is its own file (no link to switch) waits for a quiet moment, and its starts are then held.
    {
        Rig r;
        r.m.links.clear();
        r.m.files["/h/bin/claude"] = "2.1.289";
        r.make();
        CHECK(r.svc->open(nullptr));
        CHECK(to_waiting(r, claude(false), daily));
        r.svc->tick(0, claude(false), daily);
        CHECK(r.jobs.empty());
        r.svc->tick(1, claude(true), daily);
        CHECK(r.jobs.size() == 1 && r.svc->engine().book("claude")->phase == Phase::Updating);
        CHECK(!r.svc->start("claude", "/h/bin/claude").held.empty());
        r.run();
        CHECK(r.svc->start("claude", "/h/bin/claude").held.empty());
    }
    // Antigravity, updated in place: never under a running turn; its starts are held while it installs.
    {
        Rig r;
        r.make();
        CHECK(r.svc->open(nullptr));
        CHECK(to_waiting(r, agy(false), daily));
        r.svc->tick(1, agy(false), daily);
        CHECK(r.jobs.empty());                           // an AI works: wait (NeverCut)
        r.svc->tick(2, agy(true), daily);
        CHECK(r.jobs.size() == 1);
        const StartGate g = r.svc->start("antigravity", "/h/agy");
        CHECK(g.program.empty() && g.held.kind == "start-held-updating");
        r.run();
        CHECK(r.svc->engine().book("antigravity")->installed == "1.5.0");
        CHECK(r.svc->start("antigravity", "/h/agy").program == "/h/agy");
    }
    // The book not saved as in the step: nothing is submitted, the step ends failed, starts are not pinned.
    {
        Rig r;
        r.make();
        CHECK(r.svc->open(nullptr));
        CHECK(to_waiting(r, claude(true), daily));
        r.save_fails = true;
        r.svc->tick(1, claude(true), daily);
        CHECK(r.jobs.empty());
        CHECK(r.said_kind("book-not-saved") && r.said_kind("failed"));
        CHECK(r.svc->engine().book("claude")->installed == "2.1.289");
        CHECK(r.svc->start("claude", "/h/bin/claude").program == "/h/bin/claude");
    }
    // A job the coordinator refuses: the step ends failed, said, nothing pinned.
    {
        Rig r;
        r.make();
        CHECK(r.svc->open(nullptr));
        CHECK(to_waiting(r, claude(true), daily));
        r.submit_fails = true;
        r.svc->tick(1, claude(true), daily);
        CHECK(!r.said.empty() && r.said.back().second.kind == "failed" &&
              r.said.back().second.get("why") == "job-not-submitted" &&
              r.said.back().second.get("why.why") == "job-refused");
        CHECK(r.svc->engine().book("claude")->phase == Phase::Idle && !r.svc->running());
        CHECK(r.svc->start("claude", "/h/bin/claude").program == "/h/bin/claude");
    }
    // One step at a time over every harness.
    {
        Rig r;
        r.make();
        CHECK(r.svc->open(nullptr));
        std::vector<InUse> both = claude(true);
        both.push_back(agy(true)[0]);
        r.svc->tick(0, both, daily);
        r.svc->tick(0, both, daily);
        CHECK(r.jobs.size() == 1);
    }
}

// ---- the gate after a stop -----------------------------------------------------------------------------------------

void testGate() {
    Policy daily;
    // Read back in the middle of an update: until it has gone back, a start runs the copy the book names (found whole
    // by the probe), then the recovery runs at a quiet moment.
    {
        Rig r;
        r.m.files["/keep/claude/2.1.289/2.1.289"] = "2.1.289";
        r.m.files["/h/versions/2.1.355"] = "2.1.355";
        r.m.links["/h/bin/claude"] = "/h/versions/2.1.355";   // the version under trial is installed
        r.stored = "nexus-harness-updates 1\nharness claude\nprogram /h/bin/claude\ninstalled 2.1.289\n"
                   "updating 2.1.289\nkept-unit /keep/claude/2.1.289/2.1.289\n"
                   "kept-program /keep/claude/2.1.289/2.1.289\nend\n";
        r.present = true;
        r.make();
        Note why;
        const bool opened = r.svc->open(&why);
        CHECK(opened);
        if (!opened) std::fprintf(stderr, "open: %s\n", why.kind.c_str());
        // Before the probe: nothing whole is known, so the start waits.
        r.svc->tick(0, claude(false), daily);
        CHECK(r.svc->start("claude", "/h/bin/claude").held.kind == "start-held-going-back");
        r.run();
        CHECK(r.svc->start("claude", "/h/bin/claude").program == "/keep/claude/2.1.289/2.1.289");
        r.svc->tick(1, claude(false), daily);
        CHECK(r.jobs.empty());                           // a turn runs: no going back under it
        r.svc->tick(2, claude(true), daily);
        CHECK(r.jobs.size() == 1);
        CHECK(r.svc->start("claude", "/h/bin/claude").program == "/keep/claude/2.1.289/2.1.289");
        r.run();
        CHECK(r.m.end("/h/bin/claude") == "/h/versions/2.1.289" || r.m.files["/h/versions/2.1.355"] == "2.1.289");
        CHECK(!r.svc->engine().book("claude")->interrupted);
        CHECK(r.svc->start("claude", "/h/bin/claude").program == "/h/bin/claude");
    }
}

// ---- a step that does not end ---------------------------------------------------------------------------------------

void testUnended() {
    Policy daily;
    // An update whose work ends part way after its install switched the link: the machine holds the version tried, so
    // the book is read back as after a stop (VendorUpdateService.tla StartsOnGood; before, it ended "failed, nothing
    // changed", lifted the pin, and starts ran the version under trial).
    {
        Rig r;
        r.make();
        CHECK(r.svc->open(nullptr));
        CHECK(tick_to(r, 0, claude(true), daily));
        r.m.throw_after_install = true;
        CHECK(r.run());
        r.m.throw_after_install = false;
        CHECK(r.m.end("/h/bin/claude") == "/h/versions/2.1.355");          // the version tried is installed
        const Book* b = r.svc->engine().book("claude");
        CHECK(b->interrupted && b->phase == Phase::Idle && b->from == "2.1.289");
        CHECK(r.stored.find("updating 2.1.289") != std::string::npos);    // a stop now reads it back the same
        CHECK(r.said_kind("will-go-back") && !r.said_kind("failed"));
        CHECK(r.svc->start("claude", "/h/bin/claude").held.kind == "start-held-going-back");
        r.svc->tick(1, claude(false), daily);                               // the probe: the copy is found whole
        CHECK(r.run());
        CHECK(r.svc->start("claude", "/h/bin/claude").program == "/keep/claude/2.1.289/2.1.289");
        r.svc->tick(2, claude(true), daily);                                // the way back at a quiet moment
        CHECK(r.jobs.size() == 1);
        CHECK(r.run());
        CHECK(r.m.files[r.m.end("/h/bin/claude")] == "2.1.289");
        CHECK(!r.svc->engine().book("claude")->interrupted);
        CHECK(r.svc->start("claude", "/h/bin/claude").program == "/h/bin/claude");
    }
    // A way back whose job is refused: it never ran, so the book stays read back in the middle of the step, and starts
    // stay on the copy (before, it ended failed and starts ran the version under trial).
    {
        Rig r;
        r.m.files["/keep/claude/2.1.289/2.1.289"] = "2.1.289";
        r.m.files["/h/versions/2.1.355"] = "2.1.355";
        r.m.links["/h/bin/claude"] = "/h/versions/2.1.355";
        r.stored = "nexus-harness-updates 1\nharness claude\nprogram /h/bin/claude\ninstalled 2.1.289\n"
                   "updating 2.1.289\nkept-unit /keep/claude/2.1.289/2.1.289\n"
                   "kept-program /keep/claude/2.1.289/2.1.289\nend\n";
        r.present = true;
        r.make();
        CHECK(r.svc->open(nullptr));
        r.svc->tick(0, claude(true), daily);
        CHECK(r.run());
        r.submit_fails = true;
        r.svc->tick(1, claude(true), daily);
        r.submit_fails = false;
        CHECK(r.jobs.empty() && !r.svc->running());
        CHECK(r.svc->engine().book("claude")->interrupted);
        CHECK(r.stored.find("updating 2.1.289") != std::string::npos);
        CHECK(r.said_kind("will-go-back"));
        CHECK(r.svc->start("claude", "/h/bin/claude").held.kind == "start-held-going-back");
        r.svc->tick(2, claude(true), daily);                                // probed again, then the way back
        CHECK(r.run());
        CHECK(r.svc->start("claude", "/h/bin/claude").program == "/keep/claude/2.1.289/2.1.289");
        r.svc->tick(3, claude(true), daily);
        CHECK(r.run());
        CHECK(r.m.files[r.m.end("/h/bin/claude")] == "2.1.289");
        CHECK(!r.svc->engine().book("claude")->interrupted);
    }
}

// ---- the book that does not read -----------------------------------------------------------------------------------

void testBook() {
    Policy daily;
    for (int how = 0; how < 2; ++how) {
        Rig r;
        if (how == 0) {
            r.stored = "not a book\n";
            r.present = true;
        } else {
            r.load_fails = true;
        }
        r.make();
        Note why;
        CHECK(!r.svc->open(&why));
        CHECK(why.kind == "book-unreadable" && !why.get("why").empty());
        CHECK(r.svc->broken());
        r.svc->tick(0, claude(true), daily);
        r.svc->tick(1, claude(true), daily);
        CHECK(r.jobs.empty() && r.saved.empty());        // never a new book over the one that does not read
        int told = 0;
        for (const auto& [h, n] : r.said) told += n.kind == "book-unreadable" ? 1 : 0;
        CHECK(told == 1);                                // said once, loudly
        CHECK(r.stored == (how == 0 ? "not a book\n" : ""));
    }
    // No book yet: a fresh one, saved at its first change.
    {
        Rig r;
        r.make();
        CHECK(r.svc->open(nullptr));
        CHECK(!r.svc->broken());
    }
}

// ---- the narrowed run port -----------------------------------------------------------------------------------------

void testNarrow() {
    Machine m;
    m.links["/h/bin/claude"] = "/h/versions/2.1.289";
    m.files["/h/versions/2.1.289"] = "2.1.289";
    const std::thread::id loop = std::this_thread::get_id();
    Ports p = Service::narrowed(m.ports(), "/h/bin/claude", loop);
    // On the loop: nothing runs.
    CHECK(p.run({"/h/bin/claude", "--version"}, 1).end == Run::End::NotStarted);
    std::vector<Run> got;
    std::thread t([&] {
        got.push_back(p.run({"/h/bin/claude", "--version"}, 1));
        got.push_back(p.run({"/usr/bin/curl", "-fsS", "x"}, 1));
        got.push_back(p.run({"/bin/sh", "-c", "true"}, 1));
        got.push_back(p.run({"/h/versions/2.1.289", "--version"}, 1));   // the file, not the book's program
        got.push_back(p.run({}, 1));
    });
    t.join();
    CHECK(got.size() == 5);
    CHECK(got[0].end == Run::End::Exited && got[0].out == "2.1.289 (fake)\n");
    CHECK(got[1].end == Run::End::Exited);
    CHECK(got[2].end == Run::End::NotStarted && got[3].end == Run::End::NotStarted && got[4].end == Run::End::NotStarted);
    CHECK(m.ran.size() == 2);                            // only the two allowed reached the machine
    std::vector<Ready> ais;
    Note why;
    CHECK(!p.canary("claude", &ais, &why) && why.kind == "on-loop");
}

} // namespace

int main(int argc, char** argv) {
    const std::map<std::string, std::function<void()>> groups = {
        {"cycle", testCycle}, {"gate", testGate}, {"unended", testUnended}, {"book", testBook}, {"narrow", testNarrow}};
    if (argc > 1) {
        const auto it = groups.find(argv[1]);
        if (it == groups.end()) {
            std::fprintf(stderr, "no group %s\n", argv[1]);
            return 2;
        }
        it->second();
    } else {
        for (const auto& [name, fn] : groups) fn();
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::puts("vendor_update_service_test: ok");
    return 0;
}
