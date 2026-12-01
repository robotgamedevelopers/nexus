// The per-AI choice of driver (`ai-driver` in the drivers file, src/server/driver_table.h; Supervisor::choiceMoved,
// Drivers::retireStale; docs/driver-protocol.md "Choosing an AI's driver"; models/DriverChoice.tla), through the real
// Drivers, Hub and store, two AIs on one harness, each with its own driver: a change of one AI's choice cuts no turn,
// ends no kept host, takes effect at that AI's next start, goes back the same way, never touches the other AI, and
// survives a swap; a chosen driver that cannot start shows its failure and never runs the other line.
//
// In memory only: the store on store::MemFs, the drivers fake processes behind Drivers::Host, the time an argument
// (Image::now), moved by a test.
//
//   driver_choice_test                                 runs every group
//   driver_choice_test <group>                         runs one: turn idle back other swap kept claude broken harness
//                                                      restart unreadable routes retired adopted
//   driver_choice_test <seed> <steps> <out.tla> [--faulty-shared | --faulty-ignored | --faulty-no-reread |
//                      --faulty-file-harness]
//                                                      the trace walk, checked against DriverChoice.tla by
//                                                      DriverChoiceTrace.tla: a seeded random walk of prompts in any
//                                                      phase, hellos, turns ending, child agents, exits, crashes and
//                                                      their recoveries, failed starts, reloads, changes of each AI's
//                                                      line (ai-driver, its ai line's harness, a line that does not
//                                                      read, one whose program does not exist) and swaps, recording
//                                                      each AI's state and the program each step started.
// --faulty-shared flips an AI's choice the only way there was before ai-driver, by editing the harness's own driver
// line (so every AI of the harness moves); --faulty-ignored writes no ai-driver line at all. --faulty-no-reread and
// --faulty-file-harness put back two faults of the server itself (Drivers::Options::ChoiceFault): a start that runs
// the line read last, and a moved driver judged by the harness the file gives its AI now. TLC must reject all four.

#include <errno.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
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
    std::vector<std::pair<std::string, std::string>> starts;   // each start's program and AI (its first argument)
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
        starts.emplace_back(argv[0], argv.size() > 1 ? argv[1] : std::string());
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
    Millis now = kNow;            // the clock: moved by a test, never real time
    std::map<std::string, std::pair<std::string, std::string>> accountOf;   // ai: its one account and its provider
    Drivers::Options::ChoiceFault fault = Drivers::Options::ChoiceFault::None;   // the walk's reversed fault

    // ais.json as the image holds it: each AI, its account, and whether it is held (retire_at_idle false).
    accounts::Registry registry() const {
        accounts::Registry r;
        for (const auto& [ai, account] : accountOf) r.accounts.push_back(accounts::Account{account.first, account.second});
        for (const std::string& ai : kAIs) {
            accounts::AI a{ai, {}, std::string()};
            if (const auto it = accountOf.find(ai); it != accountOf.end()) {
                a.accounts = {it->second.first};
                a.preferred = it->second.first;
            }
            a.retireAtIdle = !held.contains(ai);
            r.ais.push_back(a);
        }
        return r;
    }

    bool open(store::MemFs& fs, FakeHost& host, const std::string* table, const std::vector<SwapSession>* adopt,
              std::string* why) {
        store = std::make_unique<DurableStore>();
        if (!store->open(fs, "/store", why)) return false;
        Drivers::Options o;
        o.table = "/drivers";
        o.home = "/home";
        o.timing = Timing{kFar, kFar, kFar, kFar};
        o.clock = [this] { return now; };
        o.machine = "box";
        o.host = &host;
        o.readTable = [table](std::string* text, std::string*) {
            *text = *table;
            return true;
        };
        o.quiet = true;
        o.logged = [this](const std::string& line) { logged.push_back(line); };
        o.retireAtIdle = retireAtIdle;
        o.choiceFault = fault;
        drivers = std::make_unique<Drivers>(*store, std::move(o));
        hub = std::make_unique<sync::Hub>(*store, sync::Limits{}, drivers.get());
        drivers->attach(*hub);
        hub->useAccounts(registry(), nullptr);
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
    std::map<std::string, std::string> aiHarness;   // an AI whose ai line names another harness (its driver /bin/<harness>)
    bool gone = false;                           // the walk's: a line codex:gone whose program, /bin/gone, does not exist
    std::string table;
    std::map<std::string, sync::SessionId> ids;
    std::uint64_t num = 0;

    std::string own() const { return harness; }
    std::string harnessFor(const std::string& ai) const {
        const auto h = aiHarness.find(ai);
        return h == aiHarness.end() ? harness : h->second;
    }
    std::string alt() const { return harness + ":alt"; }

    void write() {
        const bool anyAlt = std::any_of(choice.begin(), choice.end(), [&](const auto& c) { return c.second == alt(); });
        table = "driver " + own() + " " + (sharedFlips && anyAlt ? "/bin/alt" : "/bin/own") + " {ai}\n";
        table += "driver " + alt() + " /bin/alt {ai}\n";
        if (gone) table += "driver " + harness + ":gone /bin/gone {ai}\n";
        std::set<std::string> others;
        for (const auto& [ai, h] : aiHarness) if (h != harness) others.insert(h);
        for (const std::string& h : others) table += "driver " + h + " /bin/" + h + " {ai}\n";
        for (const std::string& ai : kAIs) table += "ai " + ai + " " + harnessFor(ai) + " /w/" + ai + "\n";
        if (!ignored && !sharedFlips)
            for (const auto& [ai, line] : choice) table += "ai-driver " + ai + " " + line + "\n";
    }

    bool serve() {
        bool changed = false;
        return image.drivers->serve(image.now, &changed);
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
    // The hello of the harness the driver runs (the line it was started on), whatever the file says of its AI now.
    void hello(const std::string& ai) {
        const std::string line = sup(ai) != nullptr ? sup(ai)->driverLine() : std::string();
        say(ai, driver::Hello{1, line.empty() ? harnessFor(ai) : harnessOfLine(line), {"limit"}});
    }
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

// The notice a prompt refused for want of a driver left in the AI's conversation, or "".
std::string lastNotice(Run& r, const std::string& ai) {
    const sync::StoredSession* s = r.image.store->find(r.ids.at(ai));
    if (s == nullptr) return {};
    for (auto e = s->transcript.rbegin(); e != s->transcript.rend(); ++e)
        if ((*e)->kind == EntryKind::Notice) return (*e)->text;
    return {};
}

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
    CHECK(contains(lastNotice(r, "ada"), "ada's choice of driver in /drivers does not read, so the prompt was not "
                   "sent: line 5: `ai-driver ada codex:nope` names no driver line; add `driver codex:nope <program> "
                   "[<argument>...]` or remove the ai-driver line"));
    CHECK(r.serve());
    CHECK(r.host.spawned.empty());
    CHECK(r.turn("bo", "bo") == "/bin/own");
}


// A driver is judged by the line it runs, never by what the file says of its AI now: an AI moved from a harness that
// does not report all its work (Claude) to one that does keeps the driver it has until its next natural start; one
// moved the other way has its idle driver retired, as that driver's harness reports its work.
void testHarness() {
    for (bool toReporting : {true, false}) {
        Run r;
        r.harness = toReporting ? "claude" : "codex";
        std::string why;
        CHECK(r.begin(&why));
        CHECK(r.turn("ada", "one") == "/bin/own");
        const pid_t first = r.pid("ada");
        const std::string to = toReporting ? "codex" : "claude";
        r.aiHarness["ada"] = to;
        r.write();
        r.send("ada", "two");
        CHECK(r.serve());
        if (toReporting) {
            CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Working);   // never cut, never retired
            r.done("ada");
            CHECK(r.serve());
            CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle);
            const std::vector<std::string> report = r.image.drivers->staleReport();
            CHECK(report.size() == 1 && !report.empty() &&
                  contains(report[0], "ada (claude): driver " + std::to_string(first) + " runs driver claude, chosen "
                           "now codex, kept: its harness runs work between turns its driver does not report"));
        } else {
            CHECK(r.sup("ada")->phase() == Phase::Ending);   // retired at idle: codex reports all its work
            r.exit("ada");
            CHECK(r.serve());
            CHECK(r.sup("ada")->phase() == Phase::Starting && r.proc("ada") != nullptr &&
                  r.proc("ada")->argv[0] == "/bin/claude");
        }
    }
}

// The choice is read at every start, not only at a prompt: a driver lost mid-turn and started again for its recovery
// starts the line chosen since, as does a start after a failed one.
void testRestart() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    r.send("ada", "one");
    CHECK(r.serve());
    r.hello("ada");
    CHECK(r.serve());
    CHECK(r.sup("ada")->phase() == Phase::Working && r.proc("ada")->argv[0] == "/bin/own");
    r.flip("ada", r.alt());
    CHECK(r.serve());
    r.exit("ada");   // lost mid-turn: no prompt, no reload reads the file again
    CHECK(r.serve());
    for (int i = 0; i < 4 && r.sup("ada")->phase() == Phase::None; ++i) {
        r.image.now += 5000;
        CHECK(r.serve());
    }
    CHECK(r.sup("ada")->phase() == Phase::Starting && r.proc("ada") != nullptr && r.proc("ada")->argv[0] == "/bin/alt");
    CHECK(r.sup("ada")->driverLine() == "codex:alt");
    CHECK(r.host.alive("ada") == 1);
}

// A choice that stops reading under a running driver: `stale` names that driver, and it is retired at its quiet point
// as one on a line no longer chosen is; nothing starts in its place, and the AI's prompts are refused with the fix.
// A driver adopted while its AI's choice does not read keeps the AI's directory: its harness's unreported work is never
// cut at the turn's end by a move to "no directory" (the trace walk's seed 3 found the supervisor built from a resolve
// with a problem holding an empty directory, which ended any driver at its next idle point, hold and kept work aside).
void testAdoptedUnreadable() {
    Run r;
    r.image.retireAtIdle.clear();   // no harness reports its work: no adopted driver is retired at idle
    std::string why;
    CHECK(r.begin(&why));
    CHECK(r.turn("ada", "one") == "/bin/own");
    const pid_t first = r.pid("ada");
    r.send("ada", "two");
    CHECK(r.serve());
    CHECK(r.sup("ada")->phase() == Phase::Working);
    r.choice["ada"] = r.harness + ":nope";
    r.write();
    CHECK(swap(r, &why));
    CHECK(r.sup("ada")->line() == kNoDriverLine && r.sup("ada")->cwd() == "/w/ada");
    r.done("ada");
    CHECK(r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle);
    CHECK(r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle);   // kept: its harness does not report
}

// Starts held because the AI's choice does not read name the fix in the file, never a program to run by hand (the
// walk found "run (no program) by hand" after a recovery's start found the choice broken).
void testHeldUnreadable() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    CHECK(r.turn("ada", "one") == "/bin/own");
    r.send("ada", "two");
    CHECK(r.serve());
    CHECK(r.sup("ada")->phase() == Phase::Working);
    r.choice["ada"] = r.harness + ":nope";
    r.write();
    r.exit("ada");   // a crash in the turn: a recovery is owed, run at its time
    CHECK(r.serve());
    CHECK(r.sup("ada")->owed());
    r.image.now += 200000;
    CHECK(r.serve());
    CHECK(r.sup("ada")->held());
    std::string notice;   // the failure the session shows, as the server logs it
    for (const std::string& line : r.image.logged)
        if (contains(line, "stopped starting ada's driver")) notice = line;
    CHECK(contains(notice, "stopped starting ada's driver"));
    CHECK(contains(notice, "`ai-driver ada codex:nope` names no driver line"));
    CHECK(!contains(notice, "(no program)") && !contains(notice, "by hand"));
}

void testUnreadable() {
    for (const char* name : {"codex", "claude"}) {
        const std::string harness = name;
        Run r;
        r.harness = harness;
        std::string why;
        CHECK(r.begin(&why));
        CHECK(r.turn("ada", "one") == "/bin/own");
        const pid_t first = r.pid("ada");
        r.choice["ada"] = harness + ":nope";
        r.write();
        r.send("ada", "two");
        CHECK(contains(lastNotice(r, "ada"), "`ai-driver ada " + harness + ":nope` names no driver line"));
        const std::vector<std::string> report = r.image.drivers->staleReport();
        CHECK(report.size() == 1 && !report.empty() &&
              contains(report[0], "driver " + std::to_string(first) + " runs driver " + harness + ", and its AI's "
                       "choice does not read now"));
        CHECK(report.empty() || contains(report[0], harness == "codex" ? "kept: it is being retired"
                                                : "kept: its harness runs work between turns its driver does not report"));
        CHECK(r.serve());
        if (harness == "codex") {
            CHECK(r.sup("ada")->phase() == Phase::Ending);
            r.exit("ada");
            CHECK(r.serve());
            CHECK(r.pid("ada") < 0 && r.host.spawned.size() == 1);
        } else {
            CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle);   // kept, as any Claude driver
        }
        CHECK(r.turn("bo", "bo") == "/bin/own");
    }
}

// A driver adopted at a swap is judged by the harness it runs, its account's provider, never by what the file says of
// its AI now: a Claude driver whose AI the file has since moved to codex is kept until its next natural start.
void testAdoptedHarness() {
    Run r;
    r.harness = "claude";
    r.image.accountOf["ada"] = {"cla", "claude"};
    std::string why;
    CHECK(r.begin(&why));
    CHECK(r.turn("ada", "one") == "/bin/own");
    const pid_t first = r.pid("ada");
    CHECK(r.sup("ada")->driverAccount() == "cla");
    r.aiHarness["ada"] = "codex";
    r.write();
    CHECK(swap(r, &why));
    CHECK(r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle && r.sup("ada")->staleBuild());
    const std::vector<std::string> report = r.image.drivers->staleReport();
    CHECK(report.size() == 1 && !report.empty() &&
          contains(report[0], "kept: its harness runs work between turns its driver does not report"));
}

// What the server says of an AI's account and bus inbox follows its chosen line: the account routes.
void testRoutes() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    r.table = "driver codex /bin/own {ai}\ndriver codex:alt /bin/alt {ai} --account main\n"
              "ai ada codex /w/ada\nai bo codex /w/bo\nai-driver ada codex:alt\n";
    const std::optional<sync::AccountRoutes> routes = r.image.drivers->accountRoutes();
    CHECK(routes && routes->contains("ada") && !routes->contains("bo"));
}

// A retirement for a moved choice is an at-idle retirement as a stale build's is (Output::staleRetired), so that what
// counts the drivers a server retired on purpose (an install's confirm) counts it; choiceRetired says why.
void testRetiredFlag() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    CHECK(r.turn("ada", "one") == "/bin/own");
    r.flip("ada", r.alt());
    Supervisor sup = *r.sup("ada");
    // The line chosen now, as a reload would bring it, and the retirement at the quiet point.
    (void)sup.configure({"/bin/alt", "ada"}, "/w/ada", "/drivers", r.image.now, "codex:alt");
    sup.setReportsWork(true);
    CHECK(sup.staleQuiet());
    const Output out = sup.retireStale(r.image.now);
    CHECK(out.staleRetired && out.choiceRetired);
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

// The walk's lines and their labels in models/DriverChoiceTrace.cfg: codex's own (/bin/own) "plain", codex:alt
// (/bin/alt) "alt", codex:gone (/bin/gone, which does not exist) "gone", claude's own (/bin/claude) "other"; a choice
// that does not read (an ai-driver line naming a line the file has not) "broken".
std::string labelOfLine(const std::string& line) {
    if (line == kNoDriverLine) return "broken";
    if (line == "codex") return "plain";
    if (line == "codex:alt") return "alt";
    if (line == "codex:gone") return "gone";
    if (line == "claude") return "other";
    return "unknown line " + line;
}
std::string labelOfProgram(const std::string& program) {
    if (program == "/bin/own") return "plain";
    if (program == "/bin/alt") return "alt";
    if (program == "/bin/gone") return "gone";
    if (program == "/bin/claude") return "other";
    return "unknown program " + program;
}
// The model's harness of a label: claude's line is the second harness's.
std::string harnessOfLabel(const std::string& label) { return label == "other" ? "second" : "first"; }

struct Walk {
    Run run;
    std::map<std::string, std::string> modelChoice;   // each AI's line in the file, as a label
    std::map<std::string, std::string> oldH;          // the harness an adopted driver ran at its swap
    std::size_t startsSeen = 0;                       // the host's starts already recorded
    std::ostringstream trace;
    std::size_t records = 0;

    const Supervisor* sup(const std::string& ai) const { return run.image.drivers->supervisor(run.ids.at(ai)); }
    std::string phaseOf(const std::string& ai) const {
        const Supervisor* s = sup(ai);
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
    std::string drvOf(const std::string& ai) const {
        const Supervisor* s = sup(ai);
        if (s == nullptr || !s->alive()) return "none";
        return s->driverLine().empty() ? "old" : labelOfLine(s->driverLine());
    }
    std::string confOf(const std::string& ai) const {
        const Supervisor* s = sup(ai);
        return s == nullptr ? "plain" : labelOfLine(s->line());
    }
    std::size_t waitingOf(const std::string& ai) const {
        const Supervisor* s = sup(ai);
        return s == nullptr ? 0 : s->state().waiting.size();
    }
    bool keptOf(const std::string& ai) const {
        const Supervisor* s = sup(ai);
        return s != nullptr && s->activeAgents() > (s->state().openTurn != 0 ? 1u : 0u);
    }
    bool owedOf(const std::string& ai) const { return sup(ai) != nullptr && sup(ai)->owed(); }
    // The harness the file gives the AI now (its ai line): claude for "other", else codex.
    std::string fileHarness(const std::string& ai) const { return harnessOfLabel(modelChoice.at(ai)); }
    // The harness the driver alive runs, as the model's RunH.
    std::string runHarness(const std::string& ai) const {
        const std::string d = drvOf(ai);
        return d == "old" ? oldH.at(ai) : harnessOfLabel(d);
    }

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
        // What the host started for each AI since the last record: the program it ran, never a label the server holds.
        std::map<std::string, std::string> spawned;
        for (; startsSeen < run.host.starts.size(); ++startsSeen) {
            const auto& [program, ai] = run.host.starts[startsSeen];
            spawned[ai] = spawned.contains(ai) ? "started twice in one step" : labelOfProgram(program);
        }

        trace << (records++ ? ",\n" : "") << "  [choice |-> "
              << tuple([&](const std::string& a) { return quote(modelChoice.at(a)); })
              << ", conf |-> " << tuple([&](const std::string& a) { return quote(confOf(a)); })
              << ", slot |-> " << tuple([&](const std::string& a) { return flag(sup(a) != nullptr); })
              << ", drv |-> " << tuple([&](const std::string& a) { return quote(drvOf(a)); })
              << ", oldH |-> " << tuple([&](const std::string& a) { return quote(oldH.at(a)); })
              << ", phase |-> " << tuple([&](const std::string& a) { return quote(phaseOf(a)); })
              << ", procs |-> " << tuple([&](const std::string& a) { return std::to_string(run.host.alive(a)); })
              << ", kept |-> " << tuple([&](const std::string& a) { return flag(keptOf(a)); })
              << ", waiting |-> " << tuple([&](const std::string& a) { return std::to_string(waitingOf(a)); })
              << ", owed |-> " << tuple([&](const std::string& a) { return flag(owedOf(a)); })
              << ", stuck |-> " << tuple([&](const std::string& a) { return flag(sup(a) != nullptr && sup(a)->held()); })
              << ", reports |-> [first |-> " << flag(run.image.retireAtIdle.contains("codex")) << ", second |-> "
              << flag(run.image.retireAtIdle.contains("claude")) << "]"
              << ", hold |-> " << tuple([&](const std::string& a) { return flag(run.image.held.contains(a)); })
              << ", spawned |-> " << tuple([&](const std::string& a) {
                     return quote(spawned.contains(a) ? spawned.at(a) : "none");
                 })
              << ", ended |-> " << quote(ended) << "]";
    }

    // Write the AI's line in the file as the label says.
    void flip(const std::string& ai, const std::string& to) {
        modelChoice[ai] = to;
        Run& r = run;
        if (to == "other") {
            r.aiHarness[ai] = "claude";
            r.choice.erase(ai);
        } else {
            r.aiHarness.erase(ai);
            if (to == "plain") r.choice.erase(ai);
            else if (to == "alt") r.choice[ai] = r.alt();
            else if (to == "gone") r.choice[ai] = r.harness + ":gone";
            else r.choice[ai] = r.harness + ":nosuch";   // broken: names no driver line
        }
        r.write();
    }
};

int walk(int argc, char** argv) {
    bool faultyShared = false, faultyIgnored = false;
    auto fault = Drivers::Options::ChoiceFault::None;
    std::vector<const char*> args;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--faulty-shared") == 0) faultyShared = true;
        else if (std::strcmp(argv[i], "--faulty-ignored") == 0) faultyIgnored = true;
        else if (std::strcmp(argv[i], "--faulty-no-reread") == 0) fault = Drivers::Options::ChoiceFault::NoReread;
        else if (std::strcmp(argv[i], "--faulty-file-harness") == 0) fault = Drivers::Options::ChoiceFault::FileHarness;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: driver_choice_test <seed> <steps> <out.tla> [--faulty-shared | --faulty-ignored | "
                             "--faulty-no-reread | --faulty-file-harness]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(args[0], nullptr, 10);
    Rng rng{seed * 2654435761u + 1};
    const long steps = std::strtol(args[1], nullptr, 10);
    Walk w;
    Run& r = w.run;
    // Which harnesses report their work and whether each AI is held vary by seed; a swap may change the first.
    const std::vector<std::set<std::string>> reporting{{"codex"}, {"claude"}, {"codex", "claude"}, {}};
    r.image.retireAtIdle = reporting[seed % reporting.size()];
    if (seed % 5 == 2) r.image.held.insert("bo");
    r.image.fault = fault;
    r.sharedFlips = faultyShared;
    r.ignored = faultyIgnored;
    // The file-writing faults move the codex:alt choice only, as they did before ai-driver; the others walk every line.
    const bool everyLine = !faultyShared && !faultyIgnored;
    r.gone = everyLine;
    if (r.gone) r.host.broken.insert("/bin/gone");
    for (const std::string& ai : kAIs) {
        w.modelChoice[ai] = "plain";
        w.oldH[ai] = "first";
    }
    std::string why;
    if (!r.begin(&why)) {
        std::fprintf(stderr, "driver_choice_test: the walk could not start: %s\n", why.c_str());
        return 1;
    }
    w.startsSeen = r.host.starts.size();
    w.record("none");
    auto settle = [&] {   // the step recorded, then the server's round, which may retire a moved driver now quiet
        w.record("none");
        CHECK(r.serve());
        w.record("none");
    };
    for (long step = 1; step < steps; ++step) {
        const std::string& ai = kAIs[rng.below(static_cast<unsigned>(kAIs.size()))];
        const sync::SessionId id = r.ids.at(ai);
        const std::string phase = w.phaseOf(ai);
        const std::size_t waiting = w.waitingOf(ai);
        std::string ended = "none";
        // An AI on a line that cannot run is moved off it more often than the others are moved, so the walk spends its
        // steps on drivers that run rather than on refusals.
        const bool cannotRun = w.modelChoice.at(ai) == "gone" || w.modelChoice.at(ai) == "broken";
        const unsigned pick = cannotRun && rng.below(3) == 0 ? 10 : rng.below(16);
        switch (pick) {
            case 0:
            case 1:
            case 2:   // a prompt, in any phase
                if (waiting >= 2) continue;
                r.send(ai, "prompt " + std::to_string(step));
                w.record("none");   // the hub's step: the line read, a moved idle driver retired, a start
                CHECK(r.serve());
                break;
            case 3:
            case 4:
                if (phase != "starting") continue;
                r.hello(ai);
                CHECK(r.serve());
                break;
            case 5:
            case 6:
                if (phase != "working") continue;
                r.done(ai);
                CHECK(r.serve());
                ended = ai == kAIs[0] ? "a" : "b";
                break;
            case 7:
                if (phase != "idle" && phase != "working") continue;
                r.say(ai, driver::ChildAgents{w.keptOf(ai) ? 0u : 1u});
                CHECK(r.serve());
                break;
            case 8:
            case 9:
                if (phase != "ending") continue;
                r.exit(ai);
                CHECK(r.serve());
                break;
            case 10: {   // the file changes the AI's line: recorded before the server's round
                std::vector<std::string> to{"plain", "alt"};
                if (everyLine) {
                    // The lines that run three times as often as the two that cannot.
                    to.insert(to.end(), {"plain", "alt", "plain", "alt", "gone", "broken"});
                    // Not to or from claude's line while the AI's driver is adopted: an account-less adopted driver is
                    // judged by the harness the file gives its AI now (Drivers::adoptedHarness; roadmap
                    // t-dep-l0-swap-line), which the model does not follow.
                    if (w.drvOf(ai) != "old") to.insert(to.end(), {"other", "other", "other"});
                }
                std::erase(to, w.modelChoice.at(ai));
                if (w.drvOf(ai) == "old" && w.modelChoice.at(ai) == "other") continue;
                if (to.empty()) continue;
                w.flip(ai, to[rng.below(static_cast<unsigned>(to.size()))]);
                w.record("none");
                CHECK(r.serve());
                break;
            }
            case 11: {   // the AI's supervisor reconfigured (an account, settings or instance change: syncSlot)
                if (w.sup(ai) == nullptr) continue;
                r.image.drivers->configured(id, r.image.store->find(id)->info);
                settle();
                continue;
            }
            case 12: {   // ais.json's retire_at_idle for the AI changes, and the AIs are reloaded
                if (r.image.held.contains(ai)) r.image.held.erase(ai);
                else r.image.held.insert(ai);
                r.image.hub->useAccounts(r.image.registry(), nullptr);
                settle();
                continue;
            }
            case 13: {   // the driver dies on its own: a start before its hello, or a crash idle or in a turn
                if (phase == "starting") {
                    r.exit(ai);
                    CHECK(r.serve());
                    break;
                }
                if ((phase != "idle" && phase != "working") || waiting != 0) continue;
                // One recovery owed at a time, so that the time that runs it runs no other.
                if (std::any_of(kAIs.begin(), kAIs.end(), [&](const std::string& a) { return w.owedOf(a); })) continue;
                r.exit(ai);
                CHECK(r.serve());
                break;
            }
            case 14: {   // time passes: a recovery owed runs at its time
                if (!w.owedOf(ai)) continue;
                // A supervisor whose line reads again is read first, by the server's own resolve round, as its own
                // step: the round the time brings would read it in the same step as the recovery.
                bool readAgain = false;
                for (const std::string& a : kAIs)
                    readAgain = readAgain || (w.sup(a) != nullptr && w.confOf(a) == "broken" && w.modelChoice.at(a) != "broken");
                if (readAgain) continue;
                r.image.now += 200000;
                CHECK(r.serve());
                break;
            }
            default: {   // a swap to a new image, whose harnesses may report differently
                std::string refused;
                if (!r.image.drivers->swappable(&refused)) continue;
                bool same = true;   // every driver alive runs the harness the file gives its AI (t-dep-l0-swap-line)
                for (const std::string& a : kAIs)
                    same = same && (w.drvOf(a) == "none" || w.runHarness(a) == w.fileHarness(a));
                if (!same) continue;
                for (const std::string& a : kAIs)
                    if (w.drvOf(a) != "none") w.oldH[a] = w.runHarness(a);
                r.image.retireAtIdle = reporting[rng.below(static_cast<unsigned>(reporting.size()))];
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
    const char* faultName = fault == Drivers::Options::ChoiceFault::NoReread ? ", --faulty-no-reread"
        : fault == Drivers::Options::ChoiceFault::FileHarness ? ", --faulty-file-harness" : "";
    out << "---- MODULE " << module << " ----\n"
        << "\\* Written by tests/server/driver_choice_test (seed " << seed << ", " << steps << " steps"
        << (faultyShared ? ", --faulty-shared" : "") << (faultyIgnored ? ", --faulty-ignored" : "") << faultName
        << ").\n"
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
        {"swap", testSwap}, {"kept", testKept}, {"claude", testClaude}, {"broken", testBroken},
        {"harness", testHarness}, {"restart", testRestart}, {"unreadable", testUnreadable}, {"routes", testRoutes},
        {"retired", testRetiredFlag}, {"adopted", testAdoptedHarness}, {"adopted-unreadable", testAdoptedUnreadable},
        {"held-unreadable", testHeldUnreadable}};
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
