// The drivers' side of the swap (src/server/drivers.h swappable, swapSessions, adopt; docs/builds.md "The swap";
// models/handover/Handover.tla SrvSwap, SwapKeepsWork, PromptOnce): a turn is cut in the middle, with a line of the
// driver's output half read, and handed to a new Drivers over the same store and the same driver process, through the
// swap record's text (encodeSwapRecord, decodeSwapRecord). The new image writes nothing to the driver (no prompt sent
// again, no stop), cuts nothing (no interrupted prompt), shows what the old one showed, and reads on from the half
// line; then the run goes on exactly as a run with no swap does: the same sends, the same sessions shown.
//
// In memory only: the store on store::MemFs, the driver a fake process behind Drivers::Host, the time a constant.
// The exec is stood in for by destroying the old Drivers, Hub and store with the host frozen (an exec runs no
// destructor: the driver is never closed, killed or reaped by the image before).
//
// And a native send to an AI outside Nexus (src/server/bus_relay.h, models/BusRelay.tla): read from the driver,
// refused or handed to a fake nova-bus that records its words, and answered once nova-bus has finished; never sent
// twice, and no swap while it runs.
//
//   drivers_swap_test           runs every group
//   drivers_swap_test <group>   runs one: midturn refusals relay

#include <errno.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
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

// Driver processes in memory: what the server writes is read back as driver messages; what a test puts in a
// process's `out` is what the server reads. Frozen, closes, kills and reaps change nothing (an exec runs no
// destructor).
class FakeHost : public Drivers::Host {
public:
    struct Proc {
        bool alive = true;
        bool inOpen = true;
        driver::ServerReader reader;
        std::string out;
        std::vector<driver::ServerMessage> got;  // every message, for the tests that read their fields
    };

    bool frozen = false;
    // Every line the drivers were told, in order: a send or a stop by its turn (and prompt), any other line by its
    // kind, so a line a swap adds or drops shows in the comparisons below.
    std::vector<std::string> events;
    std::vector<std::vector<std::string>> spawned;   // the command of each driver started, in order

    pid_t spawn(const std::vector<std::string>& argv, int* in, int* out, std::string* why) override {
        if (argv.empty()) {
            *why = "no program";
            return -1;
        }
        spawned.push_back(argv);
        const pid_t pid = next_++;
        *in = fd_++;
        *out = fd_++;
        fds_[*in] = {pid, true};
        fds_[*out] = {pid, false};
        procs_[pid] = Proc{};
        events.push_back("spawn " + std::to_string(pid));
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
        for (const auto& item : items) {
            if (!item.message) {
                events.push_back("invalid " + item.error);
                continue;
            }
            p.got.push_back(*item.message);
            if (const auto* s = std::get_if<driver::Send>(&*item.message))
                events.push_back("send " + std::to_string(s->turn) + " " + s->prompt);
            else if (const auto* st = std::get_if<driver::Stop>(&*item.message))
                events.push_back("stop " + std::to_string(st->turn));
            else
                events.push_back("line " + std::to_string(item.message->index()));
        }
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
        Proc& p = procs_.at(it->second.first);
        if (it->second.second) {
            p.inOpen = false;
            p.alive = false;
        }
        fds_.erase(it);
    }

    void killGroup(pid_t pid, int) override {
        if (frozen) return;
        auto it = procs_.find(pid);
        if (it != procs_.end()) {
            it->second.alive = false;
            events.push_back("kill " + std::to_string(pid));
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

private:
    pid_t next_ = 100;
    int fd_ = 10;
    std::map<pid_t, Proc> procs_;
    std::map<int, std::pair<pid_t, bool>> fds_;  // fd -> (pid, is its input)
};

// One server image: its store, drivers and hub, over a filesystem and a host that outlive it.
struct Image {
    std::unique_ptr<DurableStore> store;
    std::unique_ptr<Drivers> drivers;
    std::unique_ptr<sync::Hub> hub;
    // Sessions the hub tells present before the drivers adopt or start, as the server's start does for the primary
    // conversation (Hub::ensurePrimary) before Drivers::adopt.
    std::vector<sync::SessionId> presentFirst;
    BusRelay::Runner busRun;     // nova-bus, for a send to an AI outside Nexus: none unless a test gives one
    BusRelay::Spawn busSpawn;
    std::string build;           // the build this image runs (Options::build)
    std::string harness = "claude";
    std::string driverLine;      // the drivers file's `driver` line for `harness`; "/fake/driver" when empty
    std::string toolkit;         // its helper, told to each driver at its hello (Options::toolkit)
    std::string from;            // the build the swap adopts from (Drivers::adopt)
    std::vector<std::string> logged;   // the drivers' log lines (Options::logged)
    // The harnesses retired at idle (Options::retireAtIdle): the default, without which claude (ada's) is kept.
    std::optional<std::set<std::string>> retireAtIdle;
    // The accounts and AIs this image reads at its start: ada, limited, unless a test says otherwise.
    accounts::Registry registry = [] {
        accounts::Registry r;
        r.ais.push_back(accounts::AI{"ada", {}, std::string()});
        return r;
    }();

    // Opens over `fs` and `host`: the drivers started as a boot starts them, or, with `adopt`, adopting those.
    bool open(store::MemFs& fs, FakeHost& host, const std::vector<SwapSession>* adopt, std::string* why) {
        store = std::make_unique<DurableStore>();
        if (!store->open(fs, "/store", why)) return false;
        Drivers::Options o;
        o.table = "/drivers";
        o.home = "/home";
        o.timing = Timing{kFar, kFar, kFar, kFar};
        o.clock = [] { return kNow; };
        o.machine = "box";
        o.host = &host;
        o.readTable = [this](std::string* text, std::string*) {
            *text = "driver " + harness + " " + (driverLine.empty() ? "/fake/driver" : driverLine) + "\nai ada " + harness +
                    " /work\n";
            return true;
        };
        o.quiet = true;
        o.busRun = busRun;
        o.busSpawn = busSpawn;
        o.build = build;
        o.toolkit = toolkit;
        o.logged = [this](const std::string& line) { logged.push_back(line); };
        if (retireAtIdle) o.retireAtIdle = *retireAtIdle;
        drivers = std::make_unique<Drivers>(*store, std::move(o));
        sync::Limits limits;
        hub = std::make_unique<sync::Hub>(*store, limits, drivers.get());
        drivers->attach(*hub);
        hub->useAccounts(registry, nullptr);
        for (sync::SessionId id : presentFirst) drivers->present(id, true);
        if (adopt != nullptr) return drivers->adopt(*adopt, why, from);
        if (!drivers->start(kNow)) {
            *why = "drivers start failed";
            return false;
        }
        return true;
    }

    bool serve() {
        bool changed = false;
        return drivers->serve(kNow, &changed);
    }

    // The exec, stood in for: nothing of this image is closed, killed or reaped.
    void vanish(FakeHost& host) {
        host.frozen = true;
        drivers.reset();
        hub.reset();
        store.reset();
        host.frozen = false;
    }
};

struct Run {
    store::MemFs fs;
    FakeHost host;
    Image image;
    sync::SessionId id = 0;
    pid_t pid = -1;
    std::uint64_t turn = 0;
    std::uint64_t num = 0;

    FakeHost::Proc& proc() { return *host.find(pid); }

    void send(const std::string& text, sync::ActionKind kind = sync::ActionKind::Send) {
        sync::Action a;
        a.num = ++num;
        a.kind = kind;
        a.session = id;
        a.text = text;
        std::string why;
        CHECK(image.hub->apply(a, &why, "window"));
        CHECK(image.serve());
    }

    // Boot, a session for ada, its driver's hello (naming native-bus, with nativeBus), and a prompt sent: the driver is
    // in a turn.
    void begin(bool nativeBus = false, bool canSteer = false) {
        std::string why;
        CHECK(image.open(fs, host, nullptr, &why));
        sync::Action ensure;
        ensure.num = ++num;
        ensure.kind = sync::ActionKind::Ensure;
        ensure.aiName = "ada";
        CHECK(image.hub->apply(ensure, &why, "window"));
        CHECK(image.serve());
        const std::vector<sync::SessionId> ids = image.store->ids();
        CHECK(ids.size() == 1);
        if (ids.empty()) return;
        id = ids[0];
        // The driver starts for the first prompt; its hello lets the prompt be written.
        send("first prompt");
        pid = image.drivers->pid(id);
        CHECK(pid > 0);
        if (pid <= 0) return;
        CHECK(image.drivers->supervisor(id)->phase() == Phase::Starting);
        std::string starting;
        CHECK(!image.drivers->swappable(&starting));
        CHECK(contains(starting, "is starting"));
        std::vector<std::string> features{"limit"};
        if (nativeBus) features.push_back("native-bus");
        if (canSteer) features.insert(features.end(), {"steer", "settled"});
        proc().out += driver::encode(driver::Hello{1, image.harness, features}).line;
        proc().out += driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
        CHECK(image.serve());
        CHECK(image.drivers->supervisor(id)->phase() == Phase::Working);
        turn = image.drivers->supervisor(id)->state().openTurn;
        CHECK(turn != 0);
    }

    // The driver's output so far: a whole line and half of the next.
    std::string half() const { return driver::encode(driver::Text{turn, "second half of it"}).line; }
    void outputBeforeCut() {
        proc().out += driver::encode(driver::Text{turn, "part one; "}).line;
        const std::string h = half();
        proc().out += h.substr(0, h.size() / 2);
        CHECK(image.serve());
        CHECK(proc().out.empty());
    }

    // The rest: the half line's end and the turn done.
    void finishTurn() {
        const std::string h = half();
        proc().out += h.substr(h.size() / 2);
        proc().out += driver::encode(driver::Done{turn, driver::Outcome::Ok, {}, {}}).line;
        CHECK(image.serve());
    }

    void secondTurn() {
        send("second prompt");
        const std::uint64_t t2 = image.drivers->supervisor(id)->state().openTurn;
        CHECK(t2 != 0 && t2 != turn);
        proc().out += driver::encode(driver::Text{t2, "answer two"}).line;
        proc().out += driver::encode(driver::Done{t2, driver::Outcome::Ok, {}, {}}).line;
        CHECK(image.serve());
        CHECK(image.drivers->supervisor(id)->phase() == Phase::Idle);
    }
};

// The record's sessions through its text, as the exec carries them.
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
        std::fprintf(stderr, "drivers_swap_test: the record does not read back: %s\n", why.c_str());
        ++failures;
        return {};
    }
    CHECK(back == r);
    return back.sessions;
}

void testMidturn() {
    // The run with no swap.
    Run plain;
    plain.begin();
    plain.outputBeforeCut();
    plain.finishTurn();
    CHECK(plain.image.drivers->supervisor(plain.id)->phase() == Phase::Idle);
    const std::vector<std::string> plainAtDone = plain.host.events;
    const sync::Sessions plainShownAtDone = plain.image.hub->state();
    plain.secondTurn();

    // The same run, swapped at the cut, under a server that retires claude's drivers at idle (`retire-at-idle claude`).
    Run swapped;
    swapped.image.retireAtIdle = std::set<std::string>{"claude"};
    swapped.begin();
    swapped.outputBeforeCut();
    std::string why;
    CHECK(swapped.image.drivers->swappable(&why));
    const std::vector<SwapSession> sessions = throughText(swapped.image.drivers->swapSessions());
    CHECK(sessions.size() == 1);
    CHECK(!sessions.empty() && sessions[0].process && !sessions[0].process->reader.partial.empty());
    const sync::Sessions shownBefore = swapped.image.hub->state();
    const std::vector<std::string> toldBefore = swapped.host.events;
    swapped.image.vanish(swapped.host);
    CHECK(swapped.image.open(swapped.fs, swapped.host, &sessions, &why));
    // Nothing was told to the driver, nothing was started or killed, and the sessions show as they did.
    CHECK(swapped.host.events == toldBefore);
    CHECK(swapped.image.hub->state() == shownBefore);
    CHECK(swapped.image.drivers->pid(swapped.id) == swapped.pid);
    CHECK(swapped.image.drivers->supervisor(swapped.id)->phase() == Phase::Working);
    CHECK(swapped.image.drivers->supervisor(swapped.id)->state().openTurn == swapped.turn);
    CHECK(swapped.proc().alive);
    CHECK(swapped.image.drivers->supervisor(swapped.id)->staleBuild());
    swapped.finishTurn();

    // To the turn's done, the swapped run is the plain run: every word, nothing written again, nothing ended.
    CHECK(swapped.host.events == plainAtDone);
    CHECK(swapped.image.hub->state() == plainShownAtDone);
    for (const std::string& e : swapped.host.events) {
        CHECK(e.rfind("kill ", 0) != 0);
        CHECK(e.rfind("invalid ", 0) != 0);
    }
    std::size_t sends = 0;
    for (const std::string& e : swapped.host.events) sends += e.rfind("send ", 0) == 0 ? 1 : 0;
    CHECK(sends == 1);  // the prompt sent once (PromptOnce)
    // Then the driver of the build before, idle, is retired quietly: its input closed, nothing shown.
    CHECK(swapped.image.drivers->supervisor(swapped.id)->phase() == Phase::Ending);
    CHECK(!swapped.proc().inOpen);
}

void testRefusals() {
    // Not swappable while a driver is starting (its hello not in yet): checked in Run::begin.
    // Not swappable while the drivers are held (a pass in the middle of its batch).
    {
        Run r;
        r.begin();
        std::string why;
        CHECK(r.image.drivers->swappable(&why));
        r.image.drivers->hold();
        CHECK(!r.image.drivers->swappable(&why));
        CHECK(!why.empty());
        r.image.drivers->release(kNow);
        CHECK(r.image.drivers->swappable(&why));
    }
    // Adopt refuses a session the store does not hold, and a reader the record cannot have come from.
    {
        Run r;
        r.begin();
        std::string why;
        std::vector<SwapSession> sessions = r.image.drivers->swapSessions();
        r.image.vanish(r.host);
        std::vector<SwapSession> unknown = sessions;
        unknown[0].id = r.id + 40;
        Image other;
        CHECK(!other.open(r.fs, r.host, &unknown, &why));
        CHECK(contains(why, "which the store does not hold"));
        other.vanish(r.host);
        std::vector<SwapSession> badReader = sessions;
        badReader[0].process->reader.lineNumber = 0;
        CHECK(!other.open(r.fs, r.host, &badReader, &why));
        CHECK(contains(why, "reader"));
        other.vanish(r.host);
        CHECK(r.image.open(r.fs, r.host, &sessions, &why));
        CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Working);
    }
}

// A session told present before the drivers adopt (the start tells the primary conversation so before adoption), with
// a prompt queued behind the open turn: nothing is made for it ahead of the adoption. A supervisor made then would cut
// the open turn the record carries, start a second driver on the same session, and be dropped by the adoption with
// that driver left running.
void testPresentFirst() {
    Run r;
    r.begin();
    sync::Action q;
    q.num = ++r.num;
    q.kind = sync::ActionKind::Queue;
    q.session = r.id;
    q.text = "queued behind the turn";
    std::string why;
    CHECK(r.image.hub->apply(q, &why, "window"));
    CHECK(r.image.serve());
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Working);
    const std::vector<SwapSession> sessions = throughText(r.image.drivers->swapSessions());
    const std::vector<std::string> toldBefore = r.host.events;
    r.image.vanish(r.host);
    r.image.presentFirst = {r.id};
    CHECK(r.image.open(r.fs, r.host, &sessions, &why));
    CHECK(r.host.events == toldBefore);     // no driver started, nothing written or killed
    CHECK(r.image.drivers->pid(r.id) == r.pid);
    CHECK(r.image.drivers->supervisor(r.id)->state().openTurn == r.turn);
    const sync::StoredSession* stored = r.image.store->find(r.id);
    CHECK(stored != nullptr && stored->driver.openTurn == r.turn);  // the turn is not cut in the store
    CHECK(stored != nullptr && stored->queue.size() == 1);
}

void testRelay() {
    std::vector<std::pair<std::string, std::string>> runs;   // nova-bus's words and input, each time it ran
    CommandResult next;
    next.end = CommandResult::End::Exited;
    next.out = "outside 1730800000000-7\n";
    std::deque<std::packaged_task<CommandResult()>> held;    // the sends started, run when the test says
    Run r;
    r.image.busRun = [&](const nexus::Command& c, int, std::string_view input) {
        std::string words = c.program;
        for (const auto& a : c.arguments) words += " " + a;
        runs.push_back({words, std::string(input)});
        return next;
    };
    r.image.busSpawn = [&](std::function<CommandResult()> job) {
        std::packaged_task<CommandResult()> task(std::move(job));
        auto result = task.get_future();
        held.push_back(std::move(task));
        return result;
    };
    r.begin(true);
    (void)r.image.hub->setBusSenders({{"ada", {"outside"}}});   // ada's roster: outside, an AI of the fleet only
    r.image.drivers->setBusRoutes({}, false, {{"ada", "127.0.0.1:6380"}});
    const auto results = [&] {
        std::vector<driver::BusResult> out;
        for (const auto& m : r.proc().got)
            if (const auto* b = std::get_if<driver::BusResult>(&m)) out.push_back(*b);
        return out;
    };
    const auto busSend = [&](const std::string& nonce, const std::string& to) {
        r.proc().out += driver::encode(driver::BusSend{r.turn, nonce, to, "Review", "Please check.", {}}).line;
        CHECK(r.image.serve());
    };
    const auto runHeld = [&] {
        CHECK(held.size() == 1);
        if (held.empty()) return;
        auto task = std::move(held.front());
        held.pop_front();
        task();
        CHECK(r.image.serve());
    };
    const std::string first(32, 'a'), second(32, 'b'), third(32, 'c'), fourth(32, 'd');

    // To a name in the AI's roster that is not a Nexus AI: handed to nova-bus, run once with the AI's own name, the
    // hook's environment and nothing else, the body on its input; answered only once it has ended, and no swap
    // while it runs.
    busSend(first, "outside");
    CHECK(held.size() == 1 && runs.empty() && results().empty());
    std::string why;
    CHECK(!r.image.drivers->swappable(&why) && contains(why, "being sent on the message bus"));
    busSend(first, "outside");   // the same send read again: still one
    CHECK(held.size() == 1);
    runHeld();
    CHECK(runs.size() == 1);
    CHECK(!runs.empty() && runs[0].first == "/usr/bin/env -i HOME=/home PATH=/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin "
                                            "NOVA_BUS_REDIS=127.0.0.1:6380 NOVA_BUS_USER=bus /home/.local/bin/nova-secrets "
                                            "exec --only NOVA_BUS_PASSWORD -- /home/.local/bin/nova-bus send --as ada "
                                            "--to outside -- Review -");
    CHECK(!runs.empty() && runs[0].second == "Please check.\n");
    auto told = results();
    CHECK(told.size() == 1);
    CHECK(!told.empty() && told[0] == (driver::BusResult{first, "Sent to outside on the message bus as ada (id 1730800000000-7).", ""}));
    CHECK(r.image.drivers->swappable(&why));

    // A name in neither list: refused at once, saying why, and nothing run.
    busSend(second, "stranger");
    told = results();
    CHECK(told.size() == 2 && told.back().nonce == second && told.back().receipt.empty() &&
          contains(told.back().error, "stranger is not an AI of this nexus and not in your message bus roster"));
    CHECK(held.empty() && runs.size() == 1);

    // nova-bus refuses it: the AI is told why, and the message sent again (a new nonce) goes.
    next = CommandResult{};
    next.end = CommandResult::End::Exited;
    next.code = 1;
    next.err = "SEND FAILED to=outside: no such recipient\n";
    busSend(third, "outside");
    runHeld();
    told = results();
    CHECK(told.size() == 3 && told.back().nonce == third && told.back().receipt.empty() &&
          contains(told.back().error, "Not sent to outside: SEND FAILED to=outside: no such recipient"));
    next.code = 0;
    next.err.clear();
    next.out = "outside 1730800000000-9\n";
    busSend(fourth, "outside");
    runHeld();
    told = results();
    CHECK(told.size() == 4 && told.back().nonce == fourth && contains(told.back().receipt, "(id 1730800000000-9)"));
    CHECK(runs.size() == 3);
}

// Adopted under a configuration that differs from the one the image before ran: the work is held to the new one, as a
// reload would hold it. A turn running on a driver started unlimited, adopted where ada is limited now, is stopped
// through the person's stop; so is one adopted where ada is no longer in ais.json. Adopted where nothing changed,
// nothing is written (testMidturn).
void testNewConfig() {
    for (const bool removed : {false, true}) {
        Run r;
        r.image.registry.ais[0].limit = false;
        r.begin();
        CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Working);
        const std::vector<SwapSession> sessions = throughText(r.image.drivers->swapSessions());
        const std::vector<std::string> toldBefore = r.host.events;
        r.image.vanish(r.host);
        if (removed) {
            r.image.registry.ais.clear();
        } else {
            r.image.registry.ais[0].limit = true;
        }
        std::string why;
        CHECK(r.image.open(r.fs, r.host, &sessions, &why));
        std::vector<std::string> told = toldBefore;
        told.push_back("stop " + std::to_string(r.turn));
        CHECK(r.host.events == told);   // the open turn stopped, nothing else written, no driver started
        CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Stopping);
        CHECK(r.image.drivers->pid(r.id) == r.pid);
    }
}

// Two helpers, one per build, each an executable file in the test's working directory: the build a driver was started
// from is the one whose helper its hello was answered with (Drivers::readSome, ServerInfo).
std::string helperOf(const std::string& build) {
    const std::string dir = "drivers-swap-stale-" + build;
    ::mkdir(dir.c_str(), 0755);
    const std::string path = dir + "/nexus-tools";
    std::ofstream(path) << "#!/bin/sh\nexit 0\n";
    CHECK(::chmod(path.c_str(), 0755) == 0);
    return path;
}

// The helper paths a driver was told at its hello (ServerInfo::toolkit), in order.
std::vector<std::string> toldToolkit(const FakeHost::Proc& p) {
    std::vector<std::string> out;
    for (const driver::ServerMessage& m : p.got)
        if (const auto* info = std::get_if<driver::ServerInfo>(&m)) out.push_back(info->toolkit);
    return out;
}

// A run of build a whose turn has ended, swapped to build b: what the record carries, the image vanished.
std::vector<SwapSession> swapToB(Run& r) {
    const std::vector<SwapSession> sessions = throughText(r.image.drivers->swapSessions());
    r.image.vanish(r.host);
    r.image.build = "b";
    r.image.toolkit = helperOf("b");
    r.image.from = "a";
    r.image.logged.clear();
    return sessions;
}

bool loggedRetired(const Image& image, pid_t pid) {
    const std::string want = "driver " + std::to_string(pid) + " retired at idle: it runs build a, the server b";
    return std::any_of(image.logged.begin(), image.logged.end(),
        [&](const std::string& l) { return l.find(want) != std::string::npos; });
}

// A driver adopted idle from the build before is retired at the adoption, quietly: its input closed, nothing shown in
// the transcript, the AI idle (never red), no failed start, the log naming both builds. The next prompt starts a driver
// of the new build, which is told the new build's helpers at its hello, resuming the same session; it is never retired.
void testStaleIdle() {
    Run r;
    r.image.retireAtIdle = std::set<std::string>{"claude"};   // as a server configured `retire-at-idle claude`
    r.image.build = "a";
    r.image.toolkit = helperOf("a");
    r.begin();
    CHECK(toldToolkit(r.proc()) == std::vector<std::string>{helperOf("a")});
    r.proc().out += driver::encode(driver::Done{r.turn, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Idle);
    const std::size_t entries = r.image.store->find(r.id)->transcript.size();
    const std::vector<SwapSession> sessions = swapToB(r);
    std::string why;
    CHECK(r.image.open(r.fs, r.host, &sessions, &why));
    const Supervisor* sup = r.image.drivers->supervisor(r.id);
    CHECK(sup->phase() == Phase::Ending && sup->retiring());
    CHECK(!r.proc().inOpen);
    CHECK(loggedRetired(r.image, r.pid));
    CHECK(r.image.store->find(r.id)->transcript.size() == entries);   // nothing in the transcript
    const sync::SessionView* shown = r.image.hub->state().find(r.id);
    CHECK(shown != nullptr && shown->activity == sync::Activity::Idle);
    // Collected: no failed start, nothing red, nothing owed.
    CHECK(r.image.serve());
    CHECK(r.image.drivers->pid(r.id) == -1);
    sup = r.image.drivers->supervisor(r.id);
    CHECK(sup->phase() == Phase::None && sup->failedStarts() == 0 && !sup->crashed() && !sup->owed());
    shown = r.image.hub->state().find(r.id);
    CHECK(shown != nullptr && shown->activity == sync::Activity::Idle);
    // The next prompt: a driver of build b, told b's helpers at its hello, sent the prompt once.
    const pid_t old = r.pid;
    r.send("after the swap");
    r.pid = r.image.drivers->pid(r.id);
    CHECK(r.pid > 0 && r.pid != old);
    if (r.pid <= 0 || r.pid == old) return;
    r.proc().out += driver::encode(driver::Hello{1, "claude", {"limit"}}).line;
    CHECK(r.image.serve());
    const std::vector<std::string> told = toldToolkit(r.proc());
    CHECK(told == std::vector<std::string>{helperOf("b")});
    CHECK(!r.proc().got.empty() && std::holds_alternative<driver::ServerInfo>(r.proc().got.front()));
    std::size_t sends = 0;
    for (const std::string& e : r.host.events) sends += e.find("send ") == 0 && e.find("after the swap") != std::string::npos;
    CHECK(sends == 1);
    sup = r.image.drivers->supervisor(r.id);
    CHECK(sup->phase() == Phase::Working && !sup->staleBuild());
}

// Follow a held goal through the window action, policy, store, supervisor and driver protocol.
void testQueuedGoal() {
    for (bool intoTurn : {false, true}) {
        Run codex;
        codex.image.harness = "codex";
        codex.begin(false, intoTurn);
        if (codex.pid <= 0) return;
        const auto written = codex.proc().got.size();
        codex.send("/goal held objective", sync::ActionKind::Queue);
        const auto* held = codex.image.store->find(codex.id);
        CHECK(held && held->driver.queuedGoals == std::vector<std::uint64_t>{0});
        CHECK(codex.proc().got.size() == written);
        if (intoTurn) codex.send("", sync::ActionKind::TakeQueue);
        else {
            codex.proc().out += driver::encode(driver::Done{codex.turn, driver::Outcome::Ok, {}, {}}).line;
            CHECK(codex.image.serve());
        }
        auto& messages = codex.proc().got;
        CHECK(messages.size() == written + 1);
        if (messages.size() != written + 1) continue;
        if (intoTurn) {
            const auto* m = std::get_if<driver::Steer>(&messages.back());
            CHECK(m && m->goalCommand && m->text == "/goal held objective");
        } else {
            const auto* m = std::get_if<driver::Send>(&messages.back());
            CHECK(m && m->goalCommand && m->prompt == "/goal held objective");
        }
        const auto* delivered = codex.image.store->find(codex.id);
        CHECK(delivered && delivered->queue.empty() && delivered->driver.queuedGoals.empty() && delivered->info.goal.empty());
    }
}

// A driver adopted mid-turn from the build before runs its turn to the done, every word, nothing written to it; then,
// idle, it is retired, and a prompt queued while it ends starts the new build's driver.
void testStaleWorking() {
    // A working Codex driver from the earlier build may ignore the new field. The person's
    // command is not sent until the replacement can receive it intact; the server log says so, and nothing of the
    // server's own is written into the conversation (AGENTS.md): red with the old notice planted back.
    {
        Run codex;
        codex.image.harness = "codex";
        codex.image.build = "a";
        codex.begin();
        auto sessions = swapToB(codex);
        std::string why;
        CHECK(codex.image.open(codex.fs, codex.host, &sessions, &why));
        auto before = codex.host.events;
        codex.send("/goal clear");
        CHECK(codex.host.events == before);
        auto* tab = codex.image.store->find(codex.id);
        CHECK(tab && !tab->transcript.empty() && tab->transcript.back()->text == "/goal clear");
        if (tab)
            for (const auto& e : tab->transcript) CHECK(!contains(e->text, "older build"));
        codex.proc().out += driver::encode(driver::Done{codex.turn, driver::Outcome::Ok, {}, {}}).line;
        CHECK(codex.image.serve());
        CHECK(codex.image.serve());  // collect the retiring process
        CHECK(codex.image.drivers->pid(codex.id) == -1);
        const auto oldPid = codex.pid;
        codex.send("/goal clear");
        codex.pid = codex.image.drivers->pid(codex.id);
        CHECK(codex.pid > 0 && codex.pid != oldPid);
        if (codex.pid > 0) {
            codex.proc().out += driver::encode(driver::Hello{1, "codex", {"limit"}}).line;
            CHECK(codex.image.serve());
            auto& lines = codex.proc().got;
            CHECK(std::any_of(lines.begin(), lines.end(), [](const auto& m) {
                const auto* send = std::get_if<driver::Send>(&m);
                return send && send->goalCommand && send->prompt == "/goal clear";
            }));
        }
    }
    Run r;
    r.image.retireAtIdle = std::set<std::string>{"claude"};
    r.image.build = "a";
    r.image.toolkit = helperOf("a");
    r.begin();
    const std::vector<SwapSession> sessions = swapToB(r);
    const std::vector<std::string> toldBefore = r.host.events;
    std::string why;
    CHECK(r.image.open(r.fs, r.host, &sessions, &why));
    CHECK(r.host.events == toldBefore);
    CHECK(r.proc().inOpen && r.image.drivers->supervisor(r.id)->phase() == Phase::Working);
    CHECK(!loggedRetired(r.image, r.pid));
    r.proc().out += driver::encode(driver::Text{r.turn, "every word"}).line;
    r.proc().out += driver::encode(driver::Done{r.turn, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    CHECK(r.host.events == toldBefore);         // nothing written to it, nothing ended
    CHECK(!r.proc().inOpen && loggedRetired(r.image, r.pid));
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Ending);
    // Queued while it ends: it waits, and starts the driver of build b once the old one is collected.
    sync::Action q;
    q.num = ++r.num;
    q.kind = sync::ActionKind::Queue;
    q.session = r.id;
    q.text = "queued while it ends";
    CHECK(r.image.hub->apply(q, &why, "window"));
    CHECK(r.image.serve());
    const pid_t fresh = r.image.drivers->pid(r.id);
    CHECK(fresh > 0 && fresh != r.pid);
    if (fresh <= 0 || fresh == r.pid) return;
    r.pid = fresh;
    r.proc().out += driver::encode(driver::Hello{1, "claude", {"limit"}}).line;
    CHECK(r.image.serve());
    CHECK(toldToolkit(r.proc()) == std::vector<std::string>{helperOf("b")});
    CHECK(r.host.events.back().find("queued while it ends") != std::string::npos);
    const Supervisor* sup = r.image.drivers->supervisor(r.id);
    CHECK(sup->failedStarts() == 0 && !sup->crashed());
}

// A driver adopted idle from the build before whose harness does not report all its live work between turns (Claude's,
// by default: its Monitor watchers and session schedules) is never retired: its input stays open, and it runs on until
// its next natural restart; `nexus-server stale` names it and why (Drivers::staleReport).
void testStaleKeptClaude() {
    Run r;
    r.image.build = "a";
    r.image.toolkit = helperOf("a");
    r.begin();
    r.proc().out += driver::encode(driver::Done{r.turn, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    const std::vector<SwapSession> sessions = swapToB(r);
    std::string why;
    CHECK(r.image.open(r.fs, r.host, &sessions, &why));
    CHECK(r.image.serve());
    CHECK(r.image.serve());
    const Supervisor* sup = r.image.drivers->supervisor(r.id);
    CHECK(sup->phase() == Phase::Idle && sup->staleBuild() && !sup->retiring());
    CHECK(r.proc().inOpen && !loggedRetired(r.image, r.pid));
    CHECK(r.image.drivers->pid(r.id) == r.pid);
    const std::vector<std::string> report = r.image.drivers->staleReport();
    CHECK(report.size() == 1);
    CHECK(!report.empty() && report[0] == "session " + std::to_string(r.id) + " ada (claude): driver " +
                              std::to_string(r.pid) + " runs build a, kept: its harness runs work between turns its "
                              "driver does not report");
}

// A driver of a harness retired at idle whose AI says retire_at_idle false in ais.json is kept while it says so; a
// reload that lifts the hold retires it at the next pass.
void testStaleHeld() {
    Run r;
    r.image.retireAtIdle = std::set<std::string>{"claude"};
    r.image.registry.ais.front().retireAtIdle = false;
    r.image.build = "a";
    r.image.toolkit = helperOf("a");
    r.begin();
    r.proc().out += driver::encode(driver::Done{r.turn, driver::Outcome::Ok, {}, {}}).line;
    CHECK(r.image.serve());
    const std::vector<SwapSession> sessions = swapToB(r);
    std::string why;
    CHECK(r.image.open(r.fs, r.host, &sessions, &why));
    CHECK(r.image.serve());
    CHECK(r.proc().inOpen && !loggedRetired(r.image, r.pid));
    const std::vector<std::string> report = r.image.drivers->staleReport();
    CHECK(report.size() == 1 && report[0].find("kept: its AI says retire_at_idle false in ais.json") != std::string::npos);
    accounts::Registry lifted = r.image.registry;
    lifted.ais.front().retireAtIdle = true;
    std::vector<std::string> lines;
    CHECK(r.image.hub->applyAccounts(lifted, "lift the hold", &lines));
    CHECK(r.image.serve());
    CHECK(!r.proc().inOpen && loggedRetired(r.image, r.pid));
    CHECK(r.image.drivers->supervisor(r.id)->phase() == Phase::Ending);
}

} // namespace

// ---- pinned_claude: a harness update holds a Claude line that names no --claude (harness_update.h pinHolds) ----------
// A drivers file from before setup wrote `--claude <path>` has a Claude line that finds its own claude, so a start during
// a Claude update would run the version being tried: the update waited for a hand edit of that file, on every live
// install. While the update pins claude, each start names the pinned file itself (Drivers::resolve); a line that
// already names it is not given a second; another harness is never given one; and with no pin a start runs the line as
// it is.

// The command of the first driver a prompt starts, under `line` as the harness's `driver` line, with `pin` applied (the
// real file of the program a Claude update pinned) for `pinFor`; empty `pin`: none.
std::vector<std::string> startedCommand(const std::string& harness, const std::string& line, const std::string& pin,
                                        const std::string& pinFor) {
    Run r;
    r.image.harness = harness;
    r.image.driverLine = line;
    std::string why;
    CHECK(r.image.open(r.fs, r.host, nullptr, &why));
    if (!pin.empty()) r.image.drivers->pinPrograms({{"/x/claude", pin}}, pinFor);
    sync::Action ensure;
    ensure.num = ++r.num;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "ada";
    CHECK(r.image.hub->apply(ensure, &why, "window"));
    CHECK(r.image.serve());
    const std::vector<sync::SessionId> ids = r.image.store->ids();
    CHECK(ids.size() == 1);
    if (ids.empty()) return {};
    r.id = ids[0];
    r.send("first prompt");
    CHECK(r.host.spawned.size() == 1);
    return r.host.spawned.empty() ? std::vector<std::string>{} : r.host.spawned.back();
}

bool hasPair(const std::vector<std::string>& c, const std::string& a, const std::string& b) {
    for (std::size_t i = 0; i + 1 < c.size(); ++i)
        if (c[i] == a && c[i + 1] == b) return true;
    return false;
}

void testPinnedClaude() {
    const std::string real = "/real/versions/2.1.300";
    // A line from before setup named the person's claude: the pinned file is named for the start.
    const auto bare = startedCommand("claude", "/n/node /d/main.js", real, "claude");
    CHECK(hasPair(bare, "--claude", real));
    CHECK(std::count(bare.begin(), bare.end(), "--claude") == 1);
    // With no update running, the line is run as it is (the driver finds its own claude).
    const auto unpinned = startedCommand("claude", "/n/node /d/main.js", "", "");
    CHECK(std::find(unpinned.begin(), unpinned.end(), "--claude") == unpinned.end());
    // A line that names the program: the word is the real file, and no second --claude is added.
    const auto named = startedCommand("claude", "/n/node /d/main.js --claude /x/claude", real, "claude");
    CHECK(hasPair(named, "--claude", real));
    CHECK(std::count(named.begin(), named.end(), "--claude") == 1);
    // A pin for another harness never gives a Claude line one.
    const auto other = startedCommand("claude", "/n/node /d/main.js", real, "codex");
    CHECK(std::find(other.begin(), other.end(), "--claude") == other.end());
}

int main(int argc, char** argv) {
    struct Group {
        const char* name;
        void (*run)();
    };
    const Group groups[] = {{"midturn", testMidturn}, {"refusals", testRefusals},
                            {"presentfirst", testPresentFirst}, {"relay", testRelay}, {"newconfig", testNewConfig},
                            {"stale_idle", testStaleIdle}, {"stale_working", testStaleWorking}, {"queued_goal", testQueuedGoal},
                            {"stale_kept_claude", testStaleKeptClaude}, {"stale_held", testStaleHeld},
                            {"pinned_claude", testPinnedClaude}};
    bool ran = false;
    for (const Group& g : groups) {
        if (argc > 1 && std::strcmp(argv[1], g.name) != 0) continue;
        g.run();
        ran = true;
    }
    if (!ran) {
        std::fprintf(stderr, "drivers_swap_test: no group %s\n", argc > 1 ? argv[1] : "");
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "drivers_swap_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("drivers_swap_test: ok\n");
    return 0;
}
