// The in-memory rig of the drivers' side of the swap: driver processes behind Drivers::Host, and one server image (its
// store, drivers and hub) over a filesystem and a host that outlive it. Shared by drivers_swap_test and swap_adopt_walk
// (models/SwapAdoptTrace.tla). No OS processes, files, sockets or clock.
#pragma once

#include <errno.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "server/driver_jobs.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "server/swap_record.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/hub.h"

namespace swap_rig {

using namespace nexus;
using namespace nexus::server;

inline constexpr Millis kNow = 5000;
inline constexpr Millis kFar = 1000000000;

inline bool contains(const std::string& s, const std::string& part) { return s.find(part) != std::string::npos; }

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

    // The process table processes() answers (a driver's tree, for a test of its end) and every group signalled.
    std::vector<ProcRow> rows;
    std::vector<pid_t> groupsSignalled;
    std::vector<ProcRow> processes() override { return rows; }

    void killGroup(pid_t pid, int) override {
        if (frozen) return;
        groupsSignalled.push_back(pid);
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
    std::function<Millis()> clockFn;
    std::function<Millis()> wallFn;
    std::function<bool(std::string*, std::string*)> tableReader;
    std::string notesDir;
    decltype(Drivers::Options::relayUi) relayUi;
    std::function<driver::BusResult(const driver::House&)> version;
    std::function<driver::BusResult(const std::string&, const driver::House&)> discord;
    std::function<void(std::function<void()>)> runFiles;
    std::string from;            // the build the swap adopts from (Drivers::adopt)
    std::vector<std::string> logged;   // the drivers' log lines (Options::logged)
    // The harnesses retired at idle (Options::retireAtIdle): the default, without which claude (ada's) is kept.
    std::optional<std::set<std::string>> retireAtIdle;
    // The swap record's planted fault (Drivers::Options::swapFault): swap_adopt_walk's faulty walks.
    Drivers::Options::SwapFault swapFault = Drivers::Options::SwapFault::None;
    bool endDroppedAtOpen = true;    // false: the test calls endDropped itself, after looking between the two
    std::size_t adoptedCount = 0;    // what endDropped counted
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
        o.clock = clockFn ? clockFn : [] { return kNow; };
        o.wall = wallFn;
        o.notesDir = notesDir;
        o.machine = "box";
        o.host = &host;
        o.readTable = tableReader ? tableReader : [this](std::string* text, std::string*) {
            *text = "driver " + harness + " " + (driverLine.empty() ? "/fake/driver" : driverLine) + "\nai ada " + harness +
                    " /work\n";
            return true;
        };
        o.quiet = true;
        o.busRun = busRun;
        o.busSpawn = busSpawn;
        o.build = build;
        o.toolkit = toolkit;
        o.relayUi = relayUi;
        o.version = version;
        o.discord = discord;
        o.runFiles = runFiles;
        o.logged = [this](const std::string& line) { logged.push_back(line); };
        if (retireAtIdle) o.retireAtIdle = *retireAtIdle;
        o.swapFault = swapFault;
        drivers = std::make_unique<Drivers>(*store, std::move(o));
        sync::Limits limits;
        hub = std::make_unique<sync::Hub>(*store, limits, drivers.get());
        drivers->attach(*hub);
        hub->useAccounts(registry, nullptr);
        for (sync::SessionId id : presentFirst) drivers->present(id, true);
        if (adopt != nullptr) {
            if (!drivers->adopt(*adopt, why, from)) return false;
            // The server ends the record's dropped entries once it serves (Server::run, Drivers::endDropped).
            return !endDroppedAtOpen || drivers->endDropped(kNow, &adoptedCount, why);
        }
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


} // namespace swap_rig
