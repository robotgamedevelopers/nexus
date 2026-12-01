// The per-AI choice of driver (`ai-driver` in the drivers file, src/server/driver_table.h; Supervisor::choiceMoved,
// Drivers::retireStale; docs/driver-protocol.md "Choosing an AI's driver"; models/DriverChoice.tla), through the real
// Drivers, Hub and store, two AIs on one harness, each with its own driver: a change of one AI's choice cuts no turn,
// ends no kept host, takes effect at that AI's next start, goes back the same way, never touches the other AI, and
// survives a swap; a chosen driver that cannot start shows its failure and never runs the other line.
//
// In memory only: the store on store::MemFs, the drivers fake processes behind Drivers::Host, the time a constant.
//
//   driver_choice_test                                 runs every group
//   driver_choice_test <group>                         runs one: turn idle back other swap kept claude broken
//   driver_choice_test <seed> <steps> <out.tla> [--faulty-shared | --faulty-ignored]
//                                                      the trace walk, checked against DriverChoice.tla by
//                                                      DriverChoiceTrace.tla: a seeded random walk of prompts, hellos,
//                                                      turns ending, child agents, exits, flips of each AI's choice and
//                                                      swaps, recording each AI's state after every step.
// --faulty-shared flips an AI's choice the only way there was before ai-driver, by editing the harness's own driver
// line (so every AI of the harness moves); --faulty-ignored writes no ai-driver line at all. TLC must reject both.

#include <errno.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "server/swap_record.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/hub.h"

namespace {

using namespace nexus;
using namespace nexus::server;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr Millis kNow = 5000;
constexpr Millis kFar = 1000000000;

bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

// Driver processes in memory. A closed input does not end one: the test says when it exits (exit()), so a driver
// being ended is seen ending. Frozen, closes and kills change nothing (an exec runs no destructor).
class FakeHost : public Drivers::Host {
public:
    struct Proc {
        std::vector<std::string> argv;
        bool alive = true;
        bool inOpen = true;
        driver::ServerReader reader;
        std::string out;
        std::vector<driver::ServerMessage> got;
    };

    bool frozen = false;
    std::set<std::string> broken;   // programs that cannot be started
    std::vector<std::string> spawned;   // each start's program, in order
    std::vector<pid_t> killed;

    pid_t spawn(const std::vector<std::string>& argv, int* in, int* out, std::string* why) override {
        if (argv.empty() || broken.contains(argv[0])) {
            *why = argv.empty() ? "no program" : argv[0] + ": no such file";
            return -1;
        }
        const pid_t pid = next_++;
        *in = fd_++;
        *out = fd_++;
        fds_[*in] = {pid, true};
        fds_[*out] = {pid, false};
        procs_[pid] = Proc{};
        procs_[pid].argv = argv;
        spawned.push_back(argv[0]);
        return pid;
    }

    ssize_t write(int fd, const char* data, std::size_t size, int* err) override {
        auto it = fds_.find(fd);
        if (it == fds_.end() || !it->second.second) {
            *err = EBADF;
            return -1;
        }
        Proc& p = procs_.at(it->second.first);
        if (!p.alive || !p.inOpen) {
            *err = EPIPE;
            return -1;
        }
        std::vector<driver::ServerReader::Item> items;
        p.reader.feed(std::string_view(data, size), items);
        for (const auto& item : items)
            if (item.message) p.got.push_back(*item.message);
        *err = 0;
        return static_cast<ssize_t>(size);
    }

    ssize_t read(int fd, char* data, std::size_t size, int* err) override {
        auto it = fds_.find(fd);
        if (it == fds_.end() || it->second.second) {
            *err = EBADF;
            return -1;
        }
        Proc& p = procs_.at(it->second.first);
        if (!p.out.empty()) {
            const std::size_t n = std::min(size, p.out.size());
            std::memcpy(data, p.out.data(), n);
            p.out.erase(0, n);
            *err = 0;
            return static_cast<ssize_t>(n);
        }
        if (p.alive) {
            *err = EAGAIN;
            return -1;
        }
        *err = 0;
        return 0;
    }

    void close(int fd) override {
        if (frozen) return;
        auto it = fds_.find(fd);
        if (it == fds_.end()) return;
        if (it->second.second) procs_.at(it->second.first).inOpen = false;
        fds_.erase(it);
    }

    void killGroup(pid_t pid, int) override {
        if (frozen) return;
        auto it = procs_.find(pid);
        if (it != procs_.end()) {
            it->second.alive = false;
            killed.push_back(pid);
        }
    }

    bool exited(pid_t pid) override {
        auto it = procs_.find(pid);
        return it != procs_.end() && !it->second.alive;
    }

    std::string reap(pid_t) override { return "exited with status 0"; }

    Proc* find(pid_t pid) {
        auto it = procs_.find(pid);
        return it == procs_.end() ? nullptr : &it->second;
    }
    // The driver processes alive for an AI (its name is the driver's first argument: `{ai}`).
    int alive(const std::string& ai) const {
        int n = 0;
        for (const auto& [pid, p] : procs_) n += p.alive && p.argv.size() > 1 && p.argv[1] == ai ? 1 : 0;
        return n;
    }

private:
    pid_t next_ = 100;
    int fd_ = 10;
    std::map<pid_t, Proc> procs_;
    std::map<int, std::pair<pid_t, bool>> fds_;
};

const std::vector<std::string> kAIs{"ada", "bo"};

// One server image over a filesystem, a host and a drivers file that outlive it.
struct Image {
    std::unique_ptr<DurableStore> store;
    std::unique_ptr<Drivers> drivers;
    std::unique_ptr<sync::Hub> hub;
    std::vector<std::string> logged;
    std::set<std::string> retireAtIdle{"codex"};
    std::set<std::string> held;   // AIs whose ais.json says retire_at_idle false

    bool open(store::MemFs& fs, FakeHost& host, const std::string* table, const std::vector<SwapSession>* adopt,
              std::string* why) {
        store = std::make_unique<DurableStore>();
        if (!store->open(fs, "/store", why)) return false;
        Drivers::Options o;
        o.table = "/drivers";
        o.home = "/home";
        o.timing = Timing{kFar, kFar, kFar, kFar};
        o.clock = [] { return kNow; };
        o.machine = "box";
        o.host = &host;
        o.readTable = [table](std::string* text, std::string*) {
            *text = *table;
            return true;
        };
        o.quiet = true;
        o.logged = [this](const std::string& line) { logged.push_back(line); };
        o.retireAtIdle = retireAtIdle;
        drivers = std::make_unique<Drivers>(*store, std::move(o));
        hub = std::make_unique<sync::Hub>(*store, sync::Limits{}, drivers.get());
        drivers->attach(*hub);
        accounts::Registry r;
        for (const std::string& ai : kAIs) {
            accounts::AI a{ai, {}, std::string()};
            a.retireAtIdle = !held.contains(ai);
            r.ais.push_back(a);
        }
        hub->useAccounts(r, nullptr);
        if (adopt != nullptr) return drivers->adopt(*adopt, why, std::string(64, 'a'));
        if (!drivers->start(kNow)) {
            *why = "drivers start failed";
            return false;
        }
        return true;
    }

    void vanish(FakeHost& host) {
        host.frozen = true;
        drivers.reset();
        hub.reset();
        store.reset();
        host.frozen = false;
    }
};

// Two AIs, ada and bo, on one harness with two driver lines: its own and a named one.
struct Run {
    store::MemFs fs;
    FakeHost host;
    Image image;
    std::string harness = "codex";
    std::map<std::string, std::string> choice;   // ai: its ai-driver line's driver, or none
    bool sharedFlips = false;                    // --faulty-shared: a flip edits the harness's own line
    bool ignored = false;                        // --faulty-ignored: no ai-driver line written
    std::string table;
    std::map<std::string, sync::SessionId> ids;
    std::uint64_t num = 0;

    std::string own() const { return harness; }
    std::string alt() const { return harness + ":alt"; }

    void write() {
        const bool anyAlt = std::any_of(choice.begin(), choice.end(), [&](const auto& c) { return c.second == alt(); });
        table = "driver " + own() + " " + (sharedFlips && anyAlt ? "/bin/alt" : "/bin/own") + " {ai}\n";
        table += "driver " + alt() + " /bin/alt {ai}\n";
        for (const std::string& ai : kAIs) table += "ai " + ai + " " + harness + " /w/" + ai + "\n";
        if (!ignored && !sharedFlips)
            for (const auto& [ai, line] : choice) table += "ai-driver " + ai + " " + line + "\n";
    }

    bool serve() {
        bool changed = false;
        return image.drivers->serve(kNow, &changed);
    }

    bool begin(std::string* why) {
        write();
        if (!image.open(fs, host, &table, nullptr, why)) return false;
        for (const std::string& ai : kAIs) {
            sync::Action ensure;
            ensure.num = ++num;
            ensure.kind = sync::ActionKind::Ensure;
            ensure.aiName = ai;
            if (!image.hub->apply(ensure, why, "window")) return false;
        }
        CHECK(serve());
        for (sync::SessionId id : image.store->ids()) ids[image.store->find(id)->info.aiName] = id;
        return ids.size() == kAIs.size();
    }

    void flip(const std::string& ai, const std::string& line) {
        if (line.empty()) choice.erase(ai);
        else choice[ai] = line;
        write();
    }

    const Supervisor* sup(const std::string& ai) const { return image.drivers->supervisor(ids.at(ai)); }
    pid_t pid(const std::string& ai) const { return image.drivers->pid(ids.at(ai)); }
    FakeHost::Proc* proc(const std::string& ai) { return host.find(pid(ai)); }

    void send(const std::string& ai, const std::string& text) {
        sync::Action a;
        a.num = ++num;
        a.kind = sync::ActionKind::Send;
        a.session = ids.at(ai);
        a.text = text;
        std::string why;
        CHECK(image.hub->apply(a, &why, "window"));
    }
    void say(const std::string& ai, const driver::DriverMessage& m) {
        if (FakeHost::Proc* p = proc(ai)) p->out += driver::encode(m).line;
    }
    void hello(const std::string& ai) { say(ai, driver::Hello{1, harness, {"limit"}}); }
    void done(const std::string& ai) { say(ai, driver::Done{sup(ai)->state().openTurn, driver::Outcome::Ok, {}, {}}); }
    // The driver alive ends (a driver whose input was closed exits).
    void exit(const std::string& ai) {
        if (FakeHost::Proc* p = proc(ai)) p->alive = false;
    }

    // A prompt answered to its end on whatever driver the AI starts: the driver's program.
    std::string turn(const std::string& ai, const std::string& text) {
        send(ai, text);
        CHECK(serve());
        if (sup(ai)->phase() == Phase::Ending) {
            exit(ai);
            CHECK(serve());
        }
        if (sup(ai)->phase() == Phase::Starting) {
            hello(ai);
            CHECK(serve());
        }
        CHECK(sup(ai)->phase() == Phase::Working);
        const std::string program = proc(ai) != nullptr ? proc(ai)->argv[0] : std::string();
        done(ai);
        CHECK(serve());
        return program;
    }

    bool logs(const std::string& part) const {
        return std::any_of(image.logged.begin(), image.logged.end(),
                           [&](const std::string& l) { return contains(l, part); });
    }
};

std::vector<SwapSession> throughText(const std::vector<SwapSession>& sessions) {
    SwapRecord r;
    r.from = std::string(64, 'a');
    r.binary = "/s/builds/a/bin/nexus-server";
    r.storeLock = 3;
    r.dir = 4;
    r.sessions = sessions;
    SwapRecord back;
    std::string why;
    if (!decodeSwapRecord(encodeSwapRecord(r), &back, &why)) {
        std::fprintf(stderr, "driver_choice_test: the record does not read back: %s\n", why.c_str());
        ++failures;
        return {};
    }
    return back.sessions;
}

bool swap(Run& r, std::string* why) {
    if (!r.image.drivers->swappable(why)) return false;
    const std::vector<SwapSession> sessions = throughText(r.image.drivers->swapSessions());
    r.image.vanish(r.host);
    r.image.logged.clear();
    return r.image.open(r.fs, r.host, &r.table, &sessions, why);
}

// A flip during a turn cuts nothing: the turn runs to its done on the driver it began on, which is then ended only at
// the next prompt, which starts the chosen line.
void testTurn() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    r.send("ada", "first");
    CHECK(r.serve());
    r.hello("ada");
    CHECK(r.serve());
    const pid_t first = r.pid("ada");
    CHECK(r.sup("ada")->phase() == Phase::Working && r.sup("ada")->driverLine() == "codex");
    CHECK(r.logs("driver " + std::to_string(first) + " started on codex: /bin/own"));
    r.flip("ada", r.alt());
    CHECK(r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Working && r.proc("ada")->inOpen);
    r.say("ada", driver::Text{r.sup("ada")->state().openTurn, "still here"});
    r.done("ada");
    CHECK(r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle);   // nothing read the choice yet
    CHECK(r.host.killed.empty());
    CHECK(r.turn("ada", "second") == "/bin/alt");
    CHECK(r.pid("ada") != first && r.sup("ada")->driverLine() == "codex:alt");
    CHECK(r.logs("retired at idle: it runs codex, and ada has chosen codex:alt since"));
    CHECK(r.logs("started on codex:alt: /bin/alt"));
    // Every prompt was written once, the first to the first driver, the second to the second.
    const auto sends = [](const FakeHost::Proc* p) {
        return std::count_if(p->got.begin(), p->got.end(),
                             [](const driver::ServerMessage& m) { return std::holds_alternative<driver::Send>(m); });
    };
    CHECK(sends(r.host.find(first)) == 1 && sends(r.proc("ada")) == 1);
}

// A flip while idle: the next prompt ends the idle driver quietly and starts the chosen one; with no prompt, nothing.
void testIdle() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    CHECK(r.turn("ada", "one") == "/bin/own");
    const pid_t first = r.pid("ada");
    r.flip("ada", r.alt());
    CHECK(r.serve() && r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle);
    r.send("ada", "two");
    CHECK(r.serve());
    CHECK(r.sup("ada")->phase() == Phase::Ending && !r.proc("ada")->inOpen);
    CHECK(r.host.alive("ada") == 1);   // the chosen line waits for the old driver to exit: never two
    r.exit("ada");
    CHECK(r.serve());
    CHECK(r.sup("ada")->phase() == Phase::Starting && r.proc("ada")->argv[0] == "/bin/alt");
    CHECK(r.host.alive("ada") == 1);
}

// Going back is the same change: naming the harness's own line, or removing the ai-driver line.
void testBack() {
    for (const std::string& back : {std::string("codex"), std::string()}) {
        Run r;
        std::string why;
        CHECK(r.begin(&why));
        r.flip("ada", r.alt());
        CHECK(r.turn("ada", "one") == "/bin/alt");
        r.flip("ada", back);
        CHECK(r.turn("ada", "two") == "/bin/own");
        CHECK(r.sup("ada")->driverLine() == "codex");
        r.flip("ada", r.alt());
        CHECK(r.turn("ada", "three") == "/bin/alt");
    }
}

// Another AI is never touched: bo's driver runs on through ada's moves, and bo's prompts go to it.
void testOther() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    CHECK(r.turn("bo", "bo one") == "/bin/own");
    const pid_t bo = r.pid("bo");
    CHECK(r.turn("ada", "ada one") == "/bin/own");
    r.flip("ada", r.alt());
    CHECK(r.turn("ada", "ada two") == "/bin/alt");
    CHECK(r.pid("bo") == bo && r.sup("bo")->phase() == Phase::Idle && r.proc("bo")->inOpen);
    CHECK(r.turn("bo", "bo two") == "/bin/own");
    CHECK(r.pid("bo") == bo && r.sup("bo")->driverLine() == "codex");
    CHECK(std::count(r.host.spawned.begin(), r.host.spawned.end(), "/bin/own") == 2);   // ada's first, bo's one
}

// A swap keeps the choice: it is the file's. The adopted driver (its line unknown, stale by build) is retired at its
// quiet point, and the next start runs the line chosen.
void testSwap() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    r.flip("ada", r.alt());
    CHECK(r.turn("ada", "one") == "/bin/alt");
    r.send("ada", "two");
    CHECK(r.serve());
    CHECK(r.sup("ada")->phase() == Phase::Working);
    CHECK(swap(r, &why));
    CHECK(r.sup("ada")->phase() == Phase::Working && r.sup("ada")->staleBuild());
    CHECK(r.sup("ada")->line() == "codex:alt" && r.sup("ada")->driverLine().empty());
    r.done("ada");
    CHECK(r.serve());
    CHECK(r.sup("ada")->phase() == Phase::Ending);   // retired at idle, as any adopted driver
    r.exit("ada");
    CHECK(r.serve());
    CHECK(r.turn("ada", "three") == "/bin/alt");
}

// A kept host (child agents running past the turn) is never ended for a choice: it is retired once they end.
// `nexus-server stale` names it and why.
void testKept() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    r.send("ada", "one");
    CHECK(r.serve());
    r.hello("ada");
    CHECK(r.serve());
    r.say("ada", driver::ChildAgents{2});
    r.done("ada");
    CHECK(r.serve());
    const pid_t first = r.pid("ada");
    r.flip("ada", r.alt());
    r.send("ada", "two");
    CHECK(r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Working);   // the kept host takes the prompt
    r.done("ada");
    CHECK(r.serve());
    CHECK(r.sup("ada")->phase() == Phase::Idle && r.sup("ada")->choiceMoved());
    const std::vector<std::string> report = r.image.drivers->staleReport();
    CHECK(report.size() == 1 && !report.empty() &&
          contains(report[0], "ada (codex): driver " + std::to_string(first) + " runs driver codex, chosen now "
                   "codex:alt, kept: 2 child agents or background programs run"));
    r.say("ada", driver::ChildAgents{0});
    CHECK(r.serve());
    CHECK(r.sup("ada")->phase() == Phase::Ending);
    r.exit("ada");
    CHECK(r.serve());
    CHECK(r.image.drivers->staleReport().empty());
    CHECK(r.turn("ada", "three") == "/bin/alt");
}

// A harness whose driver does not report all its work (Claude), or an AI held by retire_at_idle false, keeps its
// driver until its next natural start, as a stale driver is kept; the choice applies then.
void testClaude() {
    for (bool held : {false, true}) {
        Run r;
        r.harness = held ? "codex" : "claude";
        if (held) r.image.held.insert("ada");
        std::string why;
        CHECK(r.begin(&why));
        CHECK(r.turn("ada", "one") == "/bin/own");
        const pid_t first = r.pid("ada");
        r.flip("ada", r.alt());
        r.send("ada", "two");
        CHECK(r.serve());
        CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Working);
        r.done("ada");
        CHECK(r.serve());
        const std::vector<std::string> report = r.image.drivers->staleReport();
        CHECK(report.size() == 1 && !report.empty() &&
              contains(report[0], held ? "kept: its AI says retire_at_idle false in ais.json"
                                       : "kept: its harness runs work between turns its driver does not report"));
        // Its next start (here, the driver's own exit) runs the chosen line.
        r.exit("ada");
        CHECK(r.serve());
        CHECK(r.turn("ada", "three") == "/bin/alt");
    }
}

// A chosen driver that cannot start shows the failure, as any driver's does; the other line never runs in its place.
void testBroken() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    r.host.broken.insert("/bin/alt");
    r.flip("ada", r.alt());
    r.send("ada", "one");
    CHECK(r.serve());
    CHECK(r.pid("ada") < 0 && r.host.spawned.empty());
    // The failure is the chosen driver's, shown as any driver's is (starts held after three, the fix named).
    CHECK(r.sup("ada")->held() && r.sup("ada")->failedStarts() == 3);
    CHECK(r.logs("nexus stopped starting ada's driver after 3 failed starts in a row. The last: ada's driver could "
                 "not be started: /bin/alt: no such file"));
    // A choice that does not read refuses ada's prompt with the fix, and bo is untouched.
    r.host.broken.clear();
    r.choice["ada"] = "codex:nope";
    r.write();
    r.send("ada", "two");
    CHECK(r.serve());
    CHECK(r.host.spawned.empty());
    CHECK(r.turn("bo", "bo") == "/bin/own");
}

// ---- The trace walk (models/DriverChoiceTrace.tla) ----

struct Rng {
    std::uint64_t s;
    std::uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    unsigned below(unsigned n) { return static_cast<unsigned>(next() % n); }
};

const char* flag(bool b) { return b ? "TRUE" : "FALSE"; }

struct Walk {
    Run run;
    std::map<std::string, std::string> harnessOf;   // each AI's harness: codex, or grok for bo on odd seeds
    std::map<std::string, std::string> modelChoice; // the choice the walk recorded ("plain" or "alt")
    std::ostringstream trace;
    std::size_t records = 0;

    std::string phaseOf(const std::string& ai) const {
        const Supervisor* s = run.image.drivers->supervisor(run.ids.at(ai));
        if (s == nullptr) return "none";
        switch (s->phase()) {
            case Phase::None: return "none";
            case Phase::Starting: return "starting";
            case Phase::Idle: return "idle";
            case Phase::Working: return "working";
            case Phase::Stopping: return "stopping";
            case Phase::Ending: return "ending";
        }
        return "?";
    }
    std::string lineOf(const std::string& line) const { return line.find(':') == std::string::npos ? "plain" : "alt"; }

    void record(const std::string& ended) {
        auto tuple = [&](auto f) {
            std::string out = "<<";
            for (std::size_t i = 0; i < kAIs.size(); ++i) {
                out += i ? ", " : "";
                out += std::string(f(kAIs[i]));
            }
            return out + ">>";
        };
        auto quote = [](const std::string& s) { return "\"" + s + "\""; };
        const auto& d = *run.image.drivers;
        trace << (records++ ? ",\n" : "") << "  [choice |-> " << tuple([&](const std::string& a) {
            return quote(modelChoice.at(a));
        }) << ", conf |-> " << tuple([&](const std::string& a) {
            const Supervisor* s = d.supervisor(run.ids.at(a));
            return quote(s == nullptr || !s->alive() || s->line().empty() ? "plain" : lineOf(s->line()));
        }) << ", drv |-> " << tuple([&](const std::string& a) {
            const Supervisor* s = d.supervisor(run.ids.at(a));
            if (s == nullptr || !s->alive()) return quote("none");
            return quote(s->driverLine().empty() ? "old" : lineOf(s->driverLine()));
        }) << ", phase |-> " << tuple([&](const std::string& a) { return quote(phaseOf(a)); })
              << ", procs |-> " << tuple([&](const std::string& a) { return std::to_string(run.host.alive(a)); })
              << ", kept |-> " << tuple([&](const std::string& a) {
            const Supervisor* s = d.supervisor(run.ids.at(a));
            return flag(s != nullptr && s->activeAgents() > (s->state().openTurn != 0 ? 1u : 0u));
        }) << ", waiting |-> " << tuple([&](const std::string& a) {
            const Supervisor* s = d.supervisor(run.ids.at(a));
            return flag(s != nullptr && !s->state().waiting.empty());
        }) << ", reports |-> " << tuple([&](const std::string& a) {
            return flag(run.image.retireAtIdle.contains(harnessOf.at(a)));
        }) << ", hold |-> " << tuple([&](const std::string& a) { return flag(run.image.held.contains(a)); })
              << ", ended |-> " << quote(ended) << "]";
    }
};

int walk(int argc, char** argv) {
    bool faultyShared = false, faultyIgnored = false;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-shared") == 0) faultyShared = true;
        else if (std::strcmp(argv[i], "--faulty-ignored") == 0) faultyIgnored = true;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr,
                     "usage: driver_choice_test <seed> <steps> <out.tla> [--faulty-shared | --faulty-ignored]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    Rng rng{seed * 2654435761u + 1};
    const long steps = std::strtol(args[1], nullptr, 10);
    Walk w;
    // One harness for both AIs (so that --faulty-shared moves both); whether it reports its work and whether each AI
    // is held vary by seed.
    for (const std::string& ai : kAIs) w.harnessOf[ai] = "codex";
    if (seed % 3 == 1) w.run.image.retireAtIdle.clear();
    if (seed % 4 == 2) w.run.image.held.insert("bo");
    w.run.sharedFlips = faultyShared;
    w.run.ignored = faultyIgnored;
    for (const std::string& ai : kAIs) w.modelChoice[ai] = "plain";
    std::string why;
    if (!w.run.begin(&why)) {
        std::fprintf(stderr, "driver_choice_test: the walk could not start: %s\n", why.c_str());
        return 1;
    }
    Run& r = w.run;
    w.record("none");
    for (long step = 1; step < steps; ++step) {
        const std::string& ai = kAIs[rng.below(static_cast<unsigned>(kAIs.size()))];
        const std::string phase = w.phaseOf(ai);
        const Supervisor* s = r.sup(ai);
        const bool waiting = s != nullptr && !s->state().waiting.empty();
        const bool kept = s != nullptr && s->activeAgents() > (s->state().openTurn != 0 ? 1u : 0u);
        std::string ended = "none";
        switch (rng.below(8)) {
            case 0:
            case 1:
                if ((phase != "none" && phase != "idle" && phase != "ending") || waiting) continue;
                r.send(ai, "prompt " + std::to_string(step));
                w.record("none");   // the hub's step: the choice read, and a moved idle driver retired
                CHECK(r.serve());
                break;
            case 2:
                if (phase != "starting") continue;
                r.hello(ai);
                CHECK(r.serve());
                break;
            case 3:
                if (phase != "working") continue;
                r.done(ai);
                CHECK(r.serve());
                ended = ai == kAIs[0] ? "a" : "b";
                break;
            case 4:
                if (phase != "idle" && phase != "working") continue;
                r.say(ai, driver::ChildAgents{kept ? 0u : 1u});
                CHECK(r.serve());
                break;
            case 5:
                if (phase != "ending") continue;
                r.exit(ai);
                CHECK(r.serve());
                break;
            case 6: {
                const std::string to = w.modelChoice.at(ai) == "plain" ? "alt" : "plain";
                w.modelChoice[ai] = to;
                r.flip(ai, to == "alt" ? r.alt() : r.own());
                CHECK(r.serve());
                break;
            }
            default: {
                bool settled = true;
                for (const std::string& a : kAIs) {
                    const std::string p = w.phaseOf(a);
                    settled = settled && p != "starting" && p != "ending";
                }
                std::string refused;
                if (!settled || !r.image.drivers->swappable(&refused)) continue;
                if (!swap(r, &why)) {
                    std::fprintf(stderr, "driver_choice_test: the swap failed: %s\n", why.c_str());
                    return 1;
                }
                break;
            }
        }
        w.record(ended);
    }
    std::ofstream out(args[2]);
    std::string module = args[2];
    const auto slash = module.find_last_of('/');
    if (slash != std::string::npos) module = module.substr(slash + 1);
    if (module.size() > 4 && module.ends_with(".tla")) module.resize(module.size() - 4);
    out << "---- MODULE " << module << " ----\n"
        << "\\* Written by tests/server/driver_choice_test (seed " << seed << ", " << steps << " steps"
        << (faultyShared ? ", --faulty-shared" : "") << (faultyIgnored ? ", --faulty-ignored" : "") << ").\n"
        << "EXTENDS Sequences\nTrace == <<\n" << w.trace.str() << "\n>>\n====\n";
    if (!out) {
        std::fprintf(stderr, "driver_choice_test: cannot write %s\n", args[2]);
        return 1;
    }
    if (failures != 0) {
        std::fprintf(stderr, "driver_choice_test: the walk's own checks failed %d time(s)\n", failures);
        return 1;
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 4) return walk(argc, argv);
    const std::vector<std::pair<std::string, void (*)()>> groups{
        {"turn", testTurn}, {"idle", testIdle}, {"back", testBack}, {"other", testOther},
        {"swap", testSwap}, {"kept", testKept}, {"claude", testClaude}, {"broken", testBroken}};
    bool ran = false;
    for (const auto& [name, test] : groups) {
        if (argc == 2 && name != argv[1]) continue;
        test();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "driver_choice_test: no group %s\n", argv[1]);
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "driver_choice_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("driver_choice_test: ok\n");
    return 0;
}
