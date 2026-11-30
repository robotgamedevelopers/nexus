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
//   drivers_swap_test           runs every group
//   drivers_swap_test <group>   runs one: midturn refusals

#include <errno.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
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
        std::vector<driver::ServerMessage> got;
    };

    bool frozen = false;
    std::vector<std::string> events;  // every send and stop, in order: what the drivers were told

    pid_t spawn(const std::vector<std::string>& argv, int* in, int* out, std::string* why) override {
        if (argv.empty()) {
            *why = "no program";
            return -1;
        }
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
        o.readTable = [](std::string* text, std::string*) {
            *text = "driver claude /fake/driver\nai ada claude /work\n";
            return true;
        };
        o.quiet = true;
        drivers = std::make_unique<Drivers>(*store, std::move(o));
        sync::Limits limits;
        hub = std::make_unique<sync::Hub>(*store, limits, drivers.get());
        drivers->attach(*hub);
        accounts::Registry reg;
        reg.ais.push_back(accounts::AI{"ada", {}, std::string()});
        hub->useAccounts(reg, nullptr);
        for (sync::SessionId id : presentFirst) drivers->present(id, true);
        if (adopt != nullptr) return drivers->adopt(*adopt, why);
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

    void send(const std::string& text) {
        sync::Action a;
        a.num = ++num;
        a.kind = sync::ActionKind::Send;
        a.session = id;
        a.text = text;
        std::string why;
        CHECK(image.hub->apply(a, &why, "window"));
        CHECK(image.serve());
    }

    // Boot, a session for ada, its driver's hello, and a prompt sent: the driver is in a turn.
    void begin() {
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
        proc().out += driver::encode(driver::Hello{1, "claude", {"limit"}}).line;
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

    // The rest: the half line's end, the turn done, and a second prompt sent and answered.
    void outputAfterCut() {
        const std::string h = half();
        proc().out += h.substr(h.size() / 2);
        proc().out += driver::encode(driver::Done{turn, driver::Outcome::Ok, {}, {}}).line;
        CHECK(image.serve());
        CHECK(image.drivers->supervisor(id)->phase() == Phase::Idle);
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
    plain.outputAfterCut();

    // The same run, swapped at the cut.
    Run swapped;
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
    swapped.outputAfterCut();

    // From there, the swapped run is the plain run.
    CHECK(swapped.host.events == plain.host.events);
    CHECK(swapped.image.hub->state() == plain.image.hub->state());
    for (const std::string& e : swapped.host.events) {
        CHECK(e.rfind("kill ", 0) != 0);
        CHECK(e.rfind("invalid ", 0) != 0);
    }
    std::size_t sends = 0;
    for (const std::string& e : swapped.host.events) sends += e.rfind("send ", 0) == 0 ? 1 : 0;
    CHECK(sends == 2);  // each prompt sent once (PromptOnce)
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

} // namespace

int main(int argc, char** argv) {
    struct Group {
        const char* name;
        void (*run)();
    };
    const Group groups[] = {{"midturn", testMidturn}, {"refusals", testRefusals}, {"presentfirst", testPresentFirst}};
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
