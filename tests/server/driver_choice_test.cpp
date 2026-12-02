// The per-AI choice of driver (`ai-uses` in the drivers file, src/server/driver_table.h; Supervisor::choiceMoved,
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
//                                                      adopted-unreadable identity instance-dir reread-dir
//                                                      adopted-unknown removed-line start-waits
//   driver_choice_test <seed> <steps> <out.tla> [--faulty-shared | --faulty-ignored | --faulty-no-reread |
//                      --faulty-file-harness | --faulty-problem-acts | --faulty-adopted-guess]
//                                                      the trace walk, checked against DriverChoice.tla by
//                                                      DriverChoiceTrace.tla: a seeded random walk of prompts in any
//                                                      phase, hellos, turns ending, child agents, exits, crashes and
//                                                      their recoveries, failed starts, reloads, changes of each AI's
//                                                      line (ai-uses, its ai line's harness, a line that does not
//                                                      read, one whose program does not exist) and swaps, recording
//                                                      each AI's state and the program each step started.
// --faulty-shared flips an AI's choice the only way there was before ai-uses, by editing the harness's own driver
// line (so every AI of the harness moves); --faulty-ignored writes no ai-uses line at all. --faulty-no-reread and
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
    std::map<std::string, std::string> emailOf;      // account: its verified email (a Claude account's identity)
    std::map<std::string, std::string> instanceDir;  // ai: its one instance's directory, on this machine
    bool signInHelper = false;                       // the Claude sign-in helper configured (an email is then checked)
    bool unreadable = false;                         // the drivers file does not read now (a half-written edit)
    Drivers::Options::ChoiceFault fault = Drivers::Options::ChoiceFault::None;   // the walk's reversed fault

    // ais.json as the image holds it: each AI, its account, its instance, and whether it is held (retire_at_idle false).
    accounts::Registry registry() const {
        accounts::Registry r;
        for (const auto& [ai, account] : accountOf) {
            accounts::Account a{account.first, account.second};
            if (const auto e = emailOf.find(account.first); e != emailOf.end()) a.email = e->second;
            r.accounts.push_back(a);
        }
        for (const std::string& ai : kAIs) {
            accounts::AI a{ai, {}, std::string()};
            if (const auto it = accountOf.find(ai); it != accountOf.end()) {
                a.accounts = {it->second.first};
                a.preferred = it->second.first;
            }
            if (const auto d = instanceDir.find(ai); d != instanceDir.end())
                a.instances = {accounts::Instance{"box", "box", d->second}};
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
        o.readTable = [this, table](std::string* text, std::string* why) {
            if (unreadable) {
                *why = "a read of /drivers failed: the file is being written";
                return false;
            }
            *text = *table;
            return true;
        };
        if (signInHelper) {
            o.verifiedHelper = "/bin/verify";
            o.authClaude = "/bin/claude-auth";
        }
        o.quiet = true;
        o.logged = [this](const std::string& line) { logged.push_back(line); };
        o.retireAtIdle = retireAtIdle;
        o.choiceFault = fault;
        drivers = std::make_unique<Drivers>(*store, std::move(o));
        hub = std::make_unique<sync::Hub>(*store, sync::Limits{}, drivers.get());
        drivers->attach(*hub);
        hub->probeSignInWith([](const accounts::Account&) { return true; });   // a verified login, as the helper says
        hub->useAccounts(registry(), nullptr);
        for (const auto& [account, email] : emailOf) hub->reportSignedIn(account, true);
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
    std::map<std::string, std::string> choice;   // ai: its ai-uses line's driver, or none
    bool sharedFlips = false;                    // --faulty-shared: a flip edits the harness's own line
    bool ignored = false;                        // --faulty-ignored: no ai-uses line written
    std::map<std::string, std::string> aiHarness;   // an AI whose ai line names another harness (its driver /bin/<harness>)
    bool gone = false;                           // the walk's: a line codex:gone whose program, /bin/gone, does not exist
    bool noOwn = false;                          // the harness's own driver line removed from the file
    std::string args;                            // after {ai} on every driver line (` --account x`: takes an account)
    std::map<std::string, std::string> dirOf;    // ai: its ai line's directory, if not /w/<ai>
    std::string extra;                           // more driver lines, written after the others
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
        table = noOwn ? std::string()
                      : "driver " + own() + " " + (sharedFlips && anyAlt ? "/bin/alt" : "/bin/own") + " {ai}" + args + "\n";
        table += "driver " + alt() + " /bin/alt {ai}" + args + "\n";
        if (gone) table += "driver " + harness + ":gone /bin/gone {ai}" + args + "\n";
        std::set<std::string> others;
        for (const auto& [ai, h] : aiHarness) if (h != harness) others.insert(h);
        for (const std::string& h : others) table += "driver " + h + " /bin/" + h + " {ai}" + args + "\n";
        table += extra;
        for (const std::string& ai : kAIs)
            table += "ai " + ai + " " + harnessFor(ai) + " " + (dirOf.contains(ai) ? dirOf.at(ai) : "/w/" + ai) + "\n";
        if (!ignored && !sharedFlips)
            for (const auto& [ai, line] : choice) table += "ai-uses " + ai + " " + line + "\n";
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
        if (!why.empty()) std::fprintf(stderr, "  send to %s: %s\n", ai.c_str(), why.c_str());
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

// The sessions through the record's text; `v1`: as a build before the record carried each driver's line wrote it.
std::vector<SwapSession> throughText(const std::vector<SwapSession>& sessions, bool v1 = false) {
    SwapRecord r;
    r.from = std::string(64, 'a');
    r.binary = "/s/builds/a/bin/nexus-server";
    r.storeLock = 3;
    r.dir = 4;
    r.sessions = sessions;
    std::string text = encodeSwapRecord(r);
    if (v1) {
        text.replace(0, text.find('\n'), "nexus-swap 1");
        for (std::size_t at; (at = text.find("\ndriver-line ")) != std::string::npos;)
            text.erase(at + 1, text.find('\n', at + 1) - at);
    }
    SwapRecord back;
    std::string why;
    if (!decodeSwapRecord(text, &back, &why)) {
        std::fprintf(stderr, "driver_choice_test: the record does not read back: %s\n", why.c_str());
        ++failures;
        return {};
    }
    return back.sessions;
}

bool swap(Run& r, std::string* why, bool v1 = false) {
    if (!r.image.drivers->swappable(why)) return false;
    const std::vector<SwapSession> sessions = throughText(r.image.drivers->swapSessions(), v1);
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

// Going back is the same change: naming the harness's own line, or removing the ai-uses line.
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

// A swap keeps the choice: it is the file's. The adopted driver (its line carried in the record, stale by build, its
// harness that line's) is retired at its quiet point, and the next start runs the line chosen.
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
    CHECK(r.sup("ada")->line() == "codex:alt" && r.sup("ada")->driverLine() == "codex:alt");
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
                   "sent: line 5: `ai-uses ada codex:nope` names no driver line; add `driver codex:nope <program> "
                   "[<argument>...]` or remove the ai-uses line"));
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
    CHECK(!r.sup("ada")->configProblem().empty() && r.sup("ada")->cwd() == "/w/ada");
    r.done("ada");
    CHECK(r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle);
    CHECK(r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle);   // kept: its harness does not report
}

// A choice that stops reading under a running driver: the driver runs on whatever its harness (it is not moved: nothing
// could start in its place, models/DriverChoice.tla ProblemEndsNothing), `stale` names it, the AI's prompts are
// refused with the fix, and bo is untouched.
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
        CHECK(contains(lastNotice(r, "ada"), "`ai-uses ada " + harness + ":nope` names no driver line"));
        const std::vector<std::string> report = r.image.drivers->staleReport();
        CHECK(report.size() == 1 && !report.empty() &&
              contains(report[0], "driver " + std::to_string(first) + " runs driver " + harness + ", and its AI's "
                       "driver does not read now, kept: nothing can start in its place until it reads"));
        CHECK(r.serve());
        CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle && r.proc("ada")->inOpen);
        CHECK(r.host.spawned.size() == 1);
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
    // Judged by its account's provider, Claude, which does not report its work: never by the file's codex, which does.
    CHECK(!r.sup("ada")->staleReportsWork());
    // Its account is Claude's and its ai line now codex's, so ada's driver does not read either: kept for that too.
    CHECK(!r.sup("ada")->configProblem().empty());
    const std::vector<std::string> report = r.image.drivers->staleReport();
    CHECK(report.size() == 1 && !report.empty() &&
          contains(report[0], "kept: nothing can start in its place until it reads"));
}

// What the server says of an AI's account and bus inbox follows its chosen line: the account routes.
void testRoutes() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    r.table = "driver codex /bin/own {ai}\ndriver codex:alt /bin/alt {ai} --account main\n"
              "ai ada codex /w/ada\nai bo codex /w/bo\nai-uses ada codex:alt\n";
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

// The Stops written to a driver: a turn the server cut.
long stops(const FakeHost::Proc* p) {
    return p == nullptr ? 0 : std::count_if(p->got.begin(), p->got.end(), [](const driver::ServerMessage& m) {
        return std::holds_alternative<driver::Stop>(m);
    });
}

bool hasArgs(const FakeHost::Proc* p, const std::string& flag, const std::string& value) {
    if (p == nullptr) return false;
    for (std::size_t i = 0; i + 1 < p->argv.size(); ++i)
        if (p->argv[i] == flag && p->argv[i + 1] == value) return true;
    return false;
}

// THE RULE (the second cold read, 2026-12-01; models/DriverChoice.tla FieldsKept, ProblemEndsNothing): a read of the
// AI's driver that gives none changes nothing about the driver running or its open turn; it only refuses the next
// start. A Claude AI whose driver carries its account's verified email: its choice stops reading (a line that is not
// there) during a turn, and a prompt (refused with the fix), a reload of its settings, or a swap reads it. The turn is
// never stopped, the driver never ended at idle; once the line reads again the same driver takes the next prompt.
void testIdentity() {
    for (const std::string path : {"prompt", "reload", "swap"}) {
        Run r;
        r.harness = "claude";
        r.args = " --account cla";
        r.image.accountOf["ada"] = {"cla", "claude"};
        r.image.emailOf["cla"] = "ada@example.com";
        r.image.signInHelper = true;
        r.image.retireAtIdle = {"claude"};   // as if Claude reported all its work: only the rule keeps the driver
        std::string why;
        CHECK(r.begin(&why));
        CHECK(r.turn("ada", "one") == "/bin/own");
        const pid_t first = r.pid("ada");
        CHECK(hasArgs(r.proc("ada"), "--account-email", "ada@example.com"));
        r.send("ada", "two");
        CHECK(r.serve());
        CHECK(r.sup("ada")->phase() == Phase::Working);
        r.flip("ada", "claude:native");   // no such line
        if (path == "prompt") {
            r.send("ada", "three");
            CHECK(contains(lastNotice(r, "ada"), "`ai-uses ada claude:native` names no driver line"));
        } else if (path == "reload") {
            r.image.drivers->configured(r.ids.at("ada"), r.image.store->find(r.ids.at("ada"))->info);
        } else {
            CHECK(swap(r, &why));
        }
        CHECK(r.serve());
        CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Working && stops(r.proc("ada")) == 0);
        CHECK(!r.sup("ada")->configProblem().empty());
        r.done("ada");
        CHECK(r.serve() && r.serve());
        CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle && r.proc("ada")->inOpen);
        r.image.now += 5000;   // the server's rounds read it again, and again it gives no driver
        CHECK(r.serve());
        CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle && r.proc("ada")->inOpen);
        r.flip("ada", "");
        if (path != "swap") {   // the swap's driver is of the build before: retired at idle once a read gives a driver
            CHECK(r.turn("ada", "four") == "/bin/own");
            CHECK(r.pid("ada") == first);
        }
    }
}

// An AI whose instance works in another directory than its ai line says: a swap while its choice does not read keeps
// that directory (Drivers::resolve gives it with the problem), and its adopted driver is not ended at idle as moved.
void testInstanceDir() {
    Run r;
    r.image.instanceDir["ada"] = "/inst/ada";
    r.image.retireAtIdle.clear();   // no harness reports its work: only a change of its fields would end it
    std::string why;
    CHECK(r.begin(&why));
    CHECK(r.turn("ada", "one") == "/bin/own");
    const pid_t first = r.pid("ada");
    CHECK(hasArgs(r.proc("ada"), "--cwd", "/inst/ada"));
    r.send("ada", "two");
    CHECK(r.serve());
    r.flip("ada", "codex:nope");
    CHECK(swap(r, &why));
    CHECK(r.sup("ada")->cwd() == "/inst/ada");
    r.done("ada");
    CHECK(r.serve() && r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle);
}

// A start reads the whole configuration again, at once: the directory too, not only the command and line.
void testRereadDir() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    r.send("ada", "one");
    CHECK(r.serve());
    r.hello("ada");
    CHECK(r.serve());
    CHECK(hasArgs(r.proc("ada"), "--cwd", "/w/ada"));
    r.dirOf["ada"] = "/w/ada2";
    r.write();
    r.exit("ada");   // lost mid-turn: nothing but its recovery's start reads the file
    CHECK(r.serve());
    for (int i = 0; i < 4 && r.sup("ada")->phase() == Phase::None; ++i) {
        r.image.now += 5000;
        CHECK(r.serve());
    }
    CHECK(r.sup("ada")->phase() == Phase::Starting && hasArgs(r.proc("ada"), "--cwd", "/w/ada2"));
    CHECK(r.sup("ada")->cwd() == "/w/ada2");
}

// A driver adopted at a swap from a version 1 record (no line carried) whose harness the server cannot know (its AI has
// no account) is judged as not reporting its work: kept until its next start, never retired at idle by the harness
// the file gives its AI now. From a version 2 record the same driver is judged by its line's harness, Claude: kept too.
void testAdoptedUnknown() {
    Run r;
    r.harness = "claude";
    std::string why;
    CHECK(r.begin(&why));
    CHECK(r.turn("ada", "one") == "/bin/own");
    const pid_t first = r.pid("ada");
    r.aiHarness["ada"] = "codex";   // the file moves ada to codex, which reports its work
    r.write();
    CHECK(swap(r, &why, true));
    CHECK(r.sup("ada")->driverLine().empty());
    CHECK(r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle && r.sup("ada")->staleBuild());
    const std::vector<std::string> report = r.image.drivers->staleReport();
    CHECK(report.size() == 1 && !report.empty() &&
          contains(report[0], "kept: its harness is not known (its AI has no account), so its work may not be reported"));
    // From a version 2 record: the line it runs, Claude's, judges it.
    Run v2;
    v2.harness = "claude";
    CHECK(v2.begin(&why));
    CHECK(v2.turn("ada", "one") == "/bin/own");
    const pid_t second = v2.pid("ada");
    v2.aiHarness["ada"] = "codex";
    v2.write();
    CHECK(swap(v2, &why));
    CHECK(v2.sup("ada")->driverLine() == "claude" && !v2.sup("ada")->staleReportsWork());
    CHECK(v2.serve());
    CHECK(v2.pid("ada") == second && v2.sup("ada")->phase() == Phase::Idle);
    const std::vector<std::string> said = v2.image.drivers->staleReport();
    CHECK(said.size() == 1 && !said.empty() && !contains(said[0], "its harness is not known"));
}

// A driver line removed under a running driver, on an install with no ai-uses line at all: the driver runs on (it is
// not moved: nothing could start in its place), `stale` names it, and once the line is back it takes the next prompt.
void testRemovedLine() {
    Run r;
    std::string why;
    CHECK(r.begin(&why));
    CHECK(r.turn("ada", "one") == "/bin/own");
    const pid_t first = r.pid("ada");
    r.noOwn = true;
    r.write();
    r.send("ada", "two");   // refused with the fix
    CHECK(r.serve() && r.serve());
    CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Idle && r.proc("ada")->inOpen);
    const std::vector<std::string> report = r.image.drivers->staleReport();
    CHECK(report.size() == 1 && !report.empty() &&
          contains(report[0], "driver " + std::to_string(first) + " runs driver codex, and its AI's driver does not "
                   "read now, kept: nothing can start in its place until it reads"));
    r.noOwn = false;
    r.write();
    CHECK(r.turn("ada", "three") == "/bin/own" && r.pid("ada") == first);
}

// A file that does not read at a start (half written during an edit, or a choice that names no line): the start waits,
// with the reason said once in the log (the conversation shows nothing: a person's prompt is refused with it, and the AI
// shows down), and is no failed start; the server reads the file each second, and the start runs once it
// reads. The turn open when the file stopped reading was never cut. Prompted: a prompt read the problem first (refused
// with it), so the recovery waits for a read that gives a driver and nothing tries to start before; not prompted: the
// recovery's own start reads it, and waits.
void testStartWaits() {
    for (bool unreadable : {true, false}) {
        for (bool prompted : {true, false}) {
            Run r;
            std::string why;
            CHECK(r.begin(&why));
            CHECK(r.turn("ada", "zero") == "/bin/own");
            r.send("ada", "one");
            CHECK(r.serve());
            CHECK(r.sup("ada")->phase() == Phase::Working);
            const pid_t first = r.pid("ada");
            if (unreadable) r.image.unreadable = true;
            else r.flip("ada", "codex:nope");
            if (prompted) {
                r.send("ada", "two");   // refused with the reason; read
                CHECK(r.serve());
                CHECK(r.pid("ada") == first && r.sup("ada")->phase() == Phase::Working && stops(r.proc("ada")) == 0);
                CHECK(r.sup("ada")->unresolved());
            }
            r.exit("ada");   // lost mid-turn: its recovery is owed
            CHECK(r.serve());
            for (int i = 0; i < 6; ++i) {
                r.image.now += 50000;
                CHECK(r.serve());
            }
            CHECK(r.sup("ada")->phase() == Phase::None && !r.sup("ada")->held() && r.sup("ada")->failedStarts() == 0);
            CHECK(r.sup("ada")->unresolved() && r.host.spawned.size() == 1);
            long said = 0;   // in the log, once; nothing in ada's conversation (the person's prompt was refused with why)
            for (const std::string& line : r.image.logged) said += contains(line, "ada's driver waits to start: ") ? 1 : 0;
            CHECK(said == (prompted ? 0 : 1));
            for (const auto& e : r.image.store->find(r.ids.at("ada"))->transcript)
                CHECK(!contains(e->text, "waits to start"));
            if (unreadable) r.image.unreadable = false;
            else r.flip("ada", "");
            r.image.now += 1000;
            CHECK(r.serve());
            CHECK(r.sup("ada")->phase() == Phase::Starting && r.proc("ada") != nullptr &&
                  r.proc("ada")->argv[0] == "/bin/own");
        }
    }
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

// The walk's lines and their labels in models/DriverChoiceTrace.cfg. ada is a codex AI with no account (an adopted
// driver of hers is of a harness the server cannot know): codex's own (/bin/own) "plain", codex:alt (/bin/alt) "alt",
// codex:gone (/bin/gone, which does not exist) "gone", claude's own (/bin/claude) "other". bo is a Claude AI whose
// account carries its verified email, so its driver's command carries its identity: claude:acct (/bin/claudea) is its
// own, "otheracct", and claude:alt (/bin/claudealt) "otheralt". A line that gives the AI no driver is "broken" (under
// the walk's ProblemActs fault the supervisor holds the line "(none)" for it, as before the second cold read).
std::string labelOfLine(const std::string& line) {
    if (line == "(none)") return "broken";
    if (line == "codex") return "plain";
    if (line == "codex:alt") return "alt";
    if (line == "codex:gone") return "gone";
    if (line == "claude") return "other";
    if (line == "claude:acct") return "otheracct";
    if (line == "claude:alt") return "otheralt";
    return "unknown line " + line;
}
std::string labelOfProgram(const std::string& program) {
    if (program == "/bin/own") return "plain";
    if (program == "/bin/alt") return "alt";
    if (program == "/bin/gone") return "gone";
    if (program == "/bin/claude") return "other";
    if (program == "/bin/claudea") return "otheracct";
    if (program == "/bin/claudealt") return "otheralt";
    return "unknown program " + program;
}
// The model's harness of a label: claude's lines are the second harness's.
std::string harnessOfLabel(const std::string& label) { return label.starts_with("other") ? "second" : "first"; }
// Each AI's own line (the model's Home), and the lines it may be moved to: ada has no account, so no line that takes one;
// bo's account is Claude's with an email, so only a line that takes one.
std::string homeOf(const std::string& ai) { return ai == "bo" ? "otheracct" : "plain"; }

struct Walk {
    Run run;
    std::map<std::string, std::string> modelChoice;   // each AI's line in the file, as a label
    std::map<std::string, std::string> oldH;          // the harness the server knows an adopted driver runs
    std::map<std::string, std::string> runH;          // the harness the driver alive really runs (its program's)
    std::map<pid_t, long> stopsSeen;                  // the Stops each driver was written, at the last record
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
        return s->staleBuild() ? "old" : labelOfLine(s->driverLine());   // adopted at a swap: the model's "old"
    }
    // The line the supervisor holds. One adopted at a swap while its AI's driver did not read holds none (its config is
    // built again at the swap, from a read that gave none): nothing compares it while the problem stands, and the
    // model's conf is then the line read last, which the walk keeps (lastConf).
    std::map<std::string, std::string> lastConf;
    std::string confOf(const std::string& ai) {
        const Supervisor* s = sup(ai);
        if (s != nullptr && s->line().empty() && s->unresolved() && lastConf.contains(ai)) return lastConf.at(ai);
        const std::string c = s == nullptr || s->line().empty() ? homeOf(ai) : labelOfLine(s->line());
        lastConf[ai] = c;
        return c;
    }
    bool unresOf(const std::string& ai) const { return sup(ai) != nullptr && sup(ai)->unresolved(); }
    std::size_t waitingOf(const std::string& ai) const {
        const Supervisor* s = sup(ai);
        return s == nullptr ? 0 : s->state().waiting.size();
    }
    bool keptOf(const std::string& ai) const {
        const Supervisor* s = sup(ai);
        return s != nullptr && s->activeAgents() > (s->state().openTurn != 0 ? 1u : 0u);
    }
    bool owedOf(const std::string& ai) const { return sup(ai) != nullptr && sup(ai)->owed(); }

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
            runH[ai] = harnessOfLabel(labelOfProgram(program));
        }
        // The AIs whose open turn the server stopped since the last record: a Stop written to their driver.
        std::set<std::string> cut;
        for (const std::string& a : kAIs) {
            const pid_t p = run.image.drivers->pid(run.ids.at(a));
            const FakeHost::Proc* proc = run.host.find(p);
            if (proc == nullptr) continue;
            const long now = stops(proc);
            if (now > stopsSeen[p]) cut.insert(a == kAIs[0] ? "\"a\"" : "\"b\"");
            stopsSeen[p] = now;
        }
        std::string cutSet = "{";
        for (const std::string& c : cut) cutSet += (cutSet.size() > 1 ? ", " : "") + c;
        cutSet += "}";

        trace << (records++ ? ",\n" : "") << "  [choice |-> "
              << tuple([&](const std::string& a) { return quote(modelChoice.at(a)); })
              << ", conf |-> " << tuple([&](const std::string& a) { return quote(confOf(a)); })
              << ", unres |-> " << tuple([&](const std::string& a) { return flag(unresOf(a)); })
              << ", intact |-> " << tuple([&](const std::string& a) {
                     return flag(sup(a) == nullptr || sup(a)->fieldsKept());
                 })
              << ", slot |-> " << tuple([&](const std::string& a) { return flag(sup(a) != nullptr); })
              << ", drv |-> " << tuple([&](const std::string& a) { return quote(drvOf(a)); })
              << ", runH |-> " << tuple([&](const std::string& a) { return quote(runH.at(a)); })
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
              << ", ended |-> " << quote(ended) << ", cut |-> " << cutSet << "]";
    }

    // Write the AI's line in the file as the label says.
    void flip(const std::string& ai, const std::string& to) {
        modelChoice[ai] = to;
        Run& r = run;
        if (ai == "bo") {
            if (to == "otheracct") r.choice[ai] = "claude:acct";
            else if (to == "otheralt") r.choice[ai] = "claude:alt";
            else r.choice[ai] = "claude:nosuch";   // broken: names no driver line
        } else if (to == "other") {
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
        else if (std::strcmp(argv[i], "--faulty-problem-acts") == 0) fault = Drivers::Options::ChoiceFault::ProblemActs;
        else if (std::strcmp(argv[i], "--faulty-adopted-guess") == 0) fault = Drivers::Options::ChoiceFault::AdoptedGuess;
        else args.push_back(argv[i]);
    }
    if (args.size() != 3) {
        std::fprintf(stderr, "usage: driver_choice_test <seed> <steps> <out.tla> [--faulty-shared | --faulty-ignored | "
                             "--faulty-no-reread | --faulty-file-harness | --faulty-problem-acts | "
                             "--faulty-adopted-guess]\n");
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
    // bo runs Claude on an account whose verified email its driver's command carries (its identity), on its own named
    // line; the sign-in helper is configured, so the email is checked at every start.
    r.image.accountOf["bo"] = {"cla", "claude"};
    r.image.emailOf["cla"] = "bo@example.com";
    r.image.signInHelper = true;
    r.aiHarness["bo"] = "claude";
    r.extra = "driver claude:acct /bin/claudea {ai} --account cla\ndriver claude:alt /bin/claudealt {ai} --account cla\n";
    r.choice["bo"] = "claude:acct";
    // The file-writing faults move ada's codex:alt choice only, as they did before ai-uses; the others walk every
    // line, and bo's.
    const bool everyLine = !faultyShared && !faultyIgnored;
    r.gone = everyLine;
    if (r.gone) r.host.broken.insert("/bin/gone");
    for (const std::string& ai : kAIs) {
        w.modelChoice[ai] = homeOf(ai);
        w.oldH[ai] = harnessOfLabel(homeOf(ai));
        w.runH[ai] = harnessOfLabel(homeOf(ai));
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
    // A supervisor that holds a problem whose AI's line reads now: the server's next round, or any read, starts or
    // clears it, a step of its own.
    auto readPending = [&] {
        for (const std::string& a : kAIs)
            if (w.unresOf(a) && w.modelChoice.at(a) != "broken") return true;
        return false;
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
                std::vector<std::string> to;
                if (ai == "bo") {
                    to = {"otheracct", "otheralt"};
                    if (everyLine) to.insert(to.end(), {"otheracct", "otheralt", "broken"});
                } else {
                    to = {"plain", "alt"};
                    // The lines that run three times as often as the two that cannot.
                    if (everyLine) to.insert(to.end(), {"plain", "alt", "plain", "alt", "gone", "broken", "other",
                                                        "other", "other"});
                }
                std::erase(to, w.modelChoice.at(ai));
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
                if (readPending()) continue;   // the reload's reads would be steps of their own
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
            case 14: {   // time passes: the server's round reads a problem again, or a recovery owed runs at its time

                if (readPending()) {
                    r.image.now += 1000;   // only the round that reads it (kResolveMs), as its own step
                    CHECK(r.serve());
                    break;
                }
                if (!w.owedOf(ai)) continue;
                r.image.now += 200000;
                CHECK(r.serve());
                break;
            }
            default: {   // a swap to a new image, whose harnesses may report differently
                std::string refused;
                if (!r.image.drivers->swappable(&refused)) continue;
                // The server knows an adopted driver's harness by the line the swap record carries for it.
                for (const std::string& a : kAIs)
                    if (w.drvOf(a) != "none") w.oldH[a] = w.runH.at(a);   // the record carries its line
                r.image.retireAtIdle = reporting[rng.below(static_cast<unsigned>(reporting.size()))];
                if (!swap(r, &why)) {
                    std::fprintf(stderr, "driver_choice_test: the swap failed: %s\n", why.c_str());
                    return 1;
                }
                // The new image's first round, a step of its own: a recovery the swap's reads let go (its AI's driver
                // reads again) runs at the time it was due.
                w.record("none");
                CHECK(r.serve());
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
        : fault == Drivers::Options::ChoiceFault::FileHarness ? ", --faulty-file-harness"
        : fault == Drivers::Options::ChoiceFault::ProblemActs ? ", --faulty-problem-acts"
        : fault == Drivers::Options::ChoiceFault::AdoptedGuess ? ", --faulty-adopted-guess" : "";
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
        {"identity", testIdentity}, {"instance-dir", testInstanceDir}, {"reread-dir", testRereadDir},
        {"adopted-unknown", testAdoptedUnknown}, {"removed-line", testRemovedLine}, {"start-waits", testStartWaits}};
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
