// A driver that stops reading its input (src/server/drivers.cpp flushInput): what the server has for it waits, up to
// Options::maxInput bytes; past that the driver is taken as broken, as one whose input pipe fails: what waits is dropped
// and its input closed, so a driver that never reads holds no more of the server's memory than that.
//
// In memory only: the store on store::MemFs, the driver a fake process behind Drivers::Host, the time a constant.

#include <errno.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "server/drivers.h"
#include "server/durable.h"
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

// One driver process in memory: what the server writes is taken until `stalled`, then refused as a full pipe; what a
// test puts in `out` is what the server reads.
class FakeHost : public Drivers::Host {
public:
    bool alive = true;
    bool inOpen = true;
    bool stalled = false;
    std::size_t taken = 0;  // bytes of input the driver read
    std::string out;

    pid_t spawn(const std::vector<std::string>& argv, int* in, int* outFd, std::string* why) override {
        if (argv.empty()) {
            *why = "no program";
            return -1;
        }
        *in = 10;
        *outFd = 11;
        return 100;
    }

    ssize_t write(int fd, const char*, std::size_t size, int* err) override {
        if (fd != 10 || !alive || !inOpen) {
            *err = EPIPE;
            return -1;
        }
        if (stalled) {
            *err = EAGAIN;
            return -1;
        }
        taken += size;
        *err = 0;
        return static_cast<ssize_t>(size);
    }

    ssize_t read(int fd, char* data, std::size_t size, int* err) override {
        if (fd != 11) {
            *err = EBADF;
            return -1;
        }
        if (!out.empty()) {
            const std::size_t n = std::min(size, out.size());
            std::memcpy(data, out.data(), n);
            out.erase(0, n);
            *err = 0;
            return static_cast<ssize_t>(n);
        }
        if (alive) {
            *err = EAGAIN;
            return -1;
        }
        *err = 0;
        return 0;
    }

    void close(int fd) override {
        if (fd == 10) inOpen = false;
    }

    void killGroup(pid_t, int) override { alive = false; }
    bool exited(pid_t) override { return !alive; }
    std::string reap(pid_t) override { return "exited with status 0"; }
};

// A driver that asks the server something over and over and never reads the answers: past `maxInput` bytes of answers
// waiting, its input is closed. Under it, nothing is dropped.
void aDriverThatStopsReadingIsTakenAsBroken() {
    store::MemFs fs;
    FakeHost host;
    std::string why;
    DurableStore store;
    CHECK(store.open(fs, "/store", &why));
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
    o.maxInput = 64 * 1024;
    Drivers drivers(store, std::move(o));
    sync::Hub hub(store, sync::Limits{}, &drivers);
    drivers.attach(hub);
    accounts::Registry reg;
    reg.ais.push_back(accounts::AI{"ada", {}, std::string()});
    hub.useAccounts(reg, nullptr);
    CHECK(drivers.start(kNow));
    bool changed = false;
    sync::Action ensure;
    ensure.num = 1;
    ensure.kind = sync::ActionKind::Ensure;
    ensure.aiName = "ada";
    CHECK(hub.apply(ensure, &why, "window"));
    CHECK(drivers.serve(kNow, &changed));
    const std::vector<sync::SessionId> ids = store.ids();
    CHECK(ids.size() == 1);
    if (ids.empty()) return;
    sync::Action send;
    send.num = 2;
    send.kind = sync::ActionKind::Send;
    send.session = ids[0];
    send.text = "first prompt";
    CHECK(hub.apply(send, &why, "window"));
    CHECK(drivers.serve(kNow, &changed));
    CHECK(drivers.pid(ids[0]) > 0);
    host.out += driver::encode(driver::Hello{1, "claude", {"limit"}}).line;
    host.out += driver::encode(driver::Credential{driver::Billing::Subscription, "max"}).line;
    CHECK(drivers.serve(kNow, &changed));
    const std::uint64_t turn = drivers.supervisor(ids[0])->state().openTurn;
    CHECK(turn != 0);
    CHECK(host.taken > 0);

    // The driver stops reading; it asks about the bus again and again. Each answer waits for it.
    host.stalled = true;
    const std::string query = driver::encode(driver::BusQuery{turn, std::string(32, 'a'), "status"}).line;
    const std::size_t answer = driver::encode(driver::BusResult{std::string(32, 'a'), {}, "Bus status unavailable."}).line.size();
    // Under the bound: everything waits, nothing is dropped.
    for (std::size_t i = 0; i < (32 * 1024) / answer; ++i) host.out += query;
    for (int round = 0; round < 64 && !host.out.empty(); ++round) CHECK(drivers.serve(kNow, &changed));
    CHECK(host.out.empty());
    CHECK(host.inOpen);
    // Past it: the driver's input is closed, as a pipe that fails.
    for (std::size_t i = 0; i < (64 * 1024) / answer; ++i) host.out += query;
    for (int round = 0; round < 64 && !host.out.empty(); ++round) CHECK(drivers.serve(kNow, &changed));
    CHECK(host.out.empty());
    CHECK(!host.inOpen);
}

void concurrentDefaultHostConstructionIsRaceFree() {
    std::atomic<int> ready{0};
    auto worker = [&](int holdFd) {
        ready.fetch_add(1, std::memory_order_acq_rel);
        while (ready.load(std::memory_order_acquire) < 2) {}
        for (int i = 0; i < 64; ++i) {
            store::MemFs fs;
            DurableStore store;
            std::string why;
            CHECK(store.open(fs, "/store", &why));
            Drivers::Options o;
            o.table = "/drivers";
            o.home = "/home";
            o.timing = Timing{kFar, kFar, kFar, 100};
            o.clock = [] { return kNow; };
            o.quiet = true;
            o.buildHold = holdFd;
            Drivers d(store, std::move(o));
        }
    };
    std::thread t1(worker, 10);
    std::thread t2(worker, 20);
    t1.join();
    t2.join();
}

}  // namespace

int main() {
    aDriverThatStopsReadingIsTakenAsBroken();
    concurrentDefaultHostConstructionIsRaceFree();
    if (failures != 0) {
        std::fprintf(stderr, "drivers_input_test: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("drivers_input_test: a driver that stops reading its input is taken as broken past the bound\n");
    return 0;
}
