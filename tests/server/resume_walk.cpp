// Trace walk: drives nexus-server's restore of interrupted AIs (src/server/drivers.cpp Drivers::start, shutdown and
// serve; src/server/supervisor.cpp markWorking, DriverState::working, childAgents_, the constructor's
// kInterruptedPrompt, owe and recover) over the real Hub and DurableStore on a MemFs, for two sessions, with a seeded
// random walk, and writes the trace as ResumeInterruptedTraceData.tla, for TLC to check against
// models/ResumeInterrupted.tla (models/ResumeInterruptedTrace.tla).
//
//   resume_walk <seed> <steps> <out.tla> [--faulty-stop-clears | --faulty-keep-mark | --faulty-untold]
//
// The seams, where the walk plays a part: the driver processes are an in-memory Drivers::Host, and the walk writes
// each driver's output (its hello, child agents, a turn's done) and ends it (its output closes, as a driver that
// exits); the clock is the walk's counter; a crash is MemFs::crash, and a crash between two sessions' restores is a
// store write that fails (MemFs::fail_at) inside Drivers::start; a reload is the hub given ais.json again, with one
// AI's "limit" changed or none (the AIs start limited, as an AI added is); the person's stop is the hub's Stop action.
//
// The steps it records, each with the code's state after it (whether the server serves, the sessions restored, and per
// session the open turn, the background agents, the committed mark, the server's prompt waiting, a recovery owed for
// work):
//   begin      a turn opens: the person's prompt, or (a driver starting for it) the server's prompt waiting
//   spawn      the driver reports a child agent in its turn
//   endturn    the driver writes the open turn's done
//   agentsdone the driver reports its child agents ended
//   exit       the driver exits while the server runs
//   recover    the clock passes the backoff of a recovery owed for work, which runs
//   reload     ais.json is read again, with session k's AI's limit as the record's lim says (Supervisor::setLimited:
//              tightened under a turn on a driver started without it, that turn is stopped and the AI told to go on)
//   personstop the person stops the open turn (the hub's Stop action)
//   tick       the clock moves and nothing of the spec's does
//   stop       the server stops: cleanly (Drivers::shutdown) or by a crash (MemFs::crash), and is read back from disk
//   start      a server starts on the store
//   restore    it restores a session (Drivers::start; one record per session, in the order it commits them)
//
// The faults, for the tests that show the check can fail:
//   --faulty-stop-clears  a clean stop commits each mark cleared as its drivers end (a supervisor that kept writing
//                         the mark once the server was stopping): an AI stopped mid-turn is not told
//   --faulty-keep-mark    the restore writes the prompt in but the mark is committed set again: told twice
//   --faulty-untold       a reload's stop of a turn is committed with the prompt to go on taken out again, as the
//                         code before 2026-11-30 wrote none: a turn the server stopped is not told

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
#include "fake_mosh.h"
#include "server/drivers.h"
#include "server/durable.h"
#include "store/fs.h"
#include "sync/hub.h"

namespace {

using namespace nexus;
using namespace nexus::server;

constexpr Millis kFar = 1000000000ULL;
constexpr Millis kTick = 150'000;      // past every recovery backoff (5 s, 30 s, 120 s)
const std::vector<std::string> kAIs{"ada", "bea"};
const std::vector<std::string> kNames{"a", "b"};   // the spec's sessions, for sessions 1 and 2

enum class Fault { None, StopClears, KeepMark, Untold };

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "resume_walk: %s\n", why.c_str());
    std::exit(1);
}

// In-memory Drivers::Host: each driver's input is taken and dropped, its output is what the walk puts in outBuf, and
// it exits when the walk ends it or its input is closed.
class FakeHost : public Drivers::Host {
public:
    struct Proc {
        bool alive = true;
        bool reaped = false;
        std::string outBuf;
    };

    pid_t spawn(const std::vector<std::string>& argv, int* in, int* out, std::string* why) override {
        if (argv.empty()) {
            *why = "no program";
            return -1;
        }
        const pid_t pid = nextPid_++;
        *in = nextFd_++;
        *out = nextFd_++;
        procs_[pid] = Proc{};
        fds_[*in] = pid;
        fds_[*out] = pid;
        inputs_.insert(*in);
        return pid;
    }
    ssize_t write(int fd, const char*, std::size_t size, int* err) override {
        Proc* p = byFd(fd);
        if (p == nullptr || !p->alive) {
            *err = EPIPE;
            return -1;
        }
        *err = 0;
        return static_cast<ssize_t>(size);
    }
    ssize_t read(int fd, char* data, std::size_t size, int* err) override {
        Proc* p = byFd(fd);
        if (p == nullptr) {
            *err = EBADF;
            return -1;
        }
        if (!p->outBuf.empty()) {
            const std::size_t n = std::min(size, p->outBuf.size());
            std::memcpy(data, p->outBuf.data(), n);
            p->outBuf.erase(0, n);
            *err = 0;
            return static_cast<ssize_t>(n);
        }
        if (p->alive) {
            *err = EAGAIN;
            return -1;
        }
        *err = 0;
        return 0;
    }
    void close(int fd) override {
        if (Proc* p = byFd(fd); p != nullptr && inputs_.contains(fd)) {
            p->alive = false;       // a driver whose input closes exits
        }
    }
    void killGroup(pid_t pid, int) override {
        if (auto it = procs_.find(pid); it != procs_.end()) it->second.alive = false;
    }
    bool exited(pid_t pid) override {
        auto it = procs_.find(pid);
        return it != procs_.end() && !it->second.alive && !it->second.reaped;
    }
    std::string reap(pid_t pid) override {
        if (auto it = procs_.find(pid); it != procs_.end()) it->second.reaped = true;
        return "exited with status 1";
    }
    Proc* find(pid_t pid) {
        auto it = procs_.find(pid);
        return it == procs_.end() ? nullptr : &it->second;
    }
    void crash() {
        procs_.clear();
        fds_.clear();
        inputs_.clear();
    }

private:
    Proc* byFd(int fd) {
        auto it = fds_.find(fd);
        return it == fds_.end() ? nullptr : find(it->second);
    }
    pid_t nextPid_ = 100;
    int nextFd_ = 10;
    std::map<pid_t, Proc> procs_;
    std::map<int, pid_t> fds_;
    std::set<int> inputs_;
};

// One session's part of the spec's state.
struct Obs {
    bool turn = false, agents = false, mark = false, pending = false, rec = false;
    bool operator==(const Obs&) const = default;
};

std::string b(bool x) { return x ? "TRUE" : "FALSE"; }

class Walk {
public:
    Walk(std::uint64_t seed, Fault fault) : rng_{seed}, fault_(fault) {
        openStore();
        openServer();
        for (const std::string& ai : kAIs) {
            sync::Action ensure;
            ensure.kind = sync::ActionKind::Ensure;
            ensure.aiName = ai;
            if (!hub_->apply(ensure)) fail("cannot make the session of " + ai);
        }
        if (!drivers_->start(now_)) fail("the first start failed");
        ids_ = store_.ids();
        if (ids_.size() != 2) fail("two sessions expected");
        restored_ = {0, 1};
    }

    void run(std::size_t steps) {
        for (std::size_t n = 0; n < steps; ++n) {
            ++now_;
            if (!up_) {
                start();
                continue;
            }
            std::vector<std::pair<std::string, std::size_t>> ops;
            for (std::size_t k = 0; k < 2; ++k) {
                const Obs o = obs(k);
                const Supervisor* sup = drivers_->supervisor(ids_[k]);
                const Phase p = sup ? sup->phase() : Phase::None;
                // Not while the driver's ending waits for its agents (a loosened limit: Supervisor::retireWaits): a prompt
                // then waits too, and the spec's Begin is not enabled (ResumeInterrupted.tla Held).
                const bool held = !o.turn && o.agents && p == Phase::Idle && sup->driverLimited() && !lims_[k];
                if (!o.turn && !held && (p == Phase::None || p == Phase::Idle || p == Phase::Starting)) {
                    ops.insert(ops.end(), 3, {"begin", k});
                }
                if (o.turn && !o.agents) ops.insert(ops.end(), 2, {"spawn", k});
                if (o.turn) ops.insert(ops.end(), 2, {"endturn", k});
                if (o.agents) ops.insert(ops.end(), 2, {"agentsdone", k});
                const Supervisor* other = drivers_->supervisor(ids_[1 - k]);
                if ((o.turn || o.agents) && !(other && other->owed())) ops.push_back({"exit", k});
                if (p == Phase::Working || (p == Phase::Stopping && o.pending)) ops.push_back({"personstop", k});
                ops.push_back({"reload", k});
            }
            ops.push_back({"tick", 0});
            ops.push_back({"stop", 0});
            const auto [op, k] = ops[rng_.below(ops.size())];
            step(op, k);
        }
    }

    // The walk did what its check is about (the faulty walks: the fault fired).
    bool fired() const {
        if (fault_ != Fault::None) return fired_;
        return cleanStops_ > 0 && crashes_ > 0 && partial_ > 0 && agentsOnlyTold_ > 0 && exitsOwed_ > 0 &&
               exitsSpent_ > 0 && recovers_ > 0 && reloads_ > 0 && told_[0] > 0 && told_[1] > 0 && serverStops_ > 0 &&
               serverStopsResumed_ > 0 && personStops_ > 0 && takenBack_ > 0;
    }

    // What the walk never did, of what fired() asks for: named when no attempt fires, so the cause is loud.
    std::string missing() const {
        std::string m;
        const std::pair<const char*, std::size_t> counts[] = {
            {"clean stops", cleanStops_}, {"crashes", crashes_}, {"partial restores", partial_},
            {"agents-only tells", agentsOnlyTold_}, {"exits owed", exitsOwed_}, {"exits spent", exitsSpent_},
            {"recoveries", recovers_}, {"reloads", reloads_}, {"tells of a", told_[0]}, {"tells of b", told_[1]},
            {"server stops", serverStops_}, {"server stops resumed", serverStopsResumed_},
            {"person stops", personStops_}, {"prompts taken back", takenBack_}};
        for (const auto& [name, n] : counts) {
            if (n == 0) m += std::string(m.empty() ? "" : ", ") + name;
        }
        return m;
    }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE ResumeInterruptedTraceData ----\n"
            << "\\* Written by tests/server/resume_walk.cpp, seed " << seed
            << (fault_ == Fault::StopClears ? ", --faulty-stop-clears" : fault_ == Fault::KeepMark ? ", --faulty-keep-mark"
                : fault_ == Fault::Untold ? ", --faulty-untold" : "")
            << ".\nEXTENDS Naturals, Sequences, TLC\nTraceS == {\"a\", \"b\"}\nTraceMaxStops == " << std::max<std::size_t>(1, stops_)
            << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    void openStore() {
        std::string why;
        if (!store_.open(fs_, "/store", &why)) fail("store open failed: " + why);
    }

    void openServer() {
        Drivers::Options opts;
        opts.table = "/drivers";
        opts.home = "/home";
        opts.timing = Timing{kFar, kFar, kFar, kFar};
        opts.clock = [this] { return now_; };
        opts.machine = "box";
        opts.host = &host_;
        opts.readTable = [](std::string* text, std::string*) {
            *text = "driver claude /fake/driver\nai ada claude /work/ada\nai bea claude /work/bea\n";
            return true;
        };
        opts.quiet = true;
        // Two recoveries in an hour, so that the walk reaches both: an exit owed a recovery, and one past them.
        opts.maxRecoveries = 2;
        opts.recoveryWindow = 3'600'000;
        drivers_ = std::make_unique<Drivers>(store_, std::move(opts));
        hub_ = std::make_unique<sync::Hub>(store_, sync::Limits{}, drivers_.get());
        drivers_->attach(*hub_);
        hub_->useAccounts(registry(), nullptr);
        up_ = true;
    }

    accounts::Registry registry() const {
        accounts::Registry reg;
        for (std::size_t k = 0; k < kAIs.size(); ++k) {
            accounts::AI ai{kAIs[k], {}, std::string()};
            ai.limit = lims_[k];
            reg.ais.push_back(ai);
        }
        return reg;
    }

    Obs obs(std::size_t k) const {
        Obs o;
        const sync::StoredSession* stored = store_.find(ids_[k]);
        if (stored == nullptr) fail("a session left the store");
        o.mark = stored->driver.working;
        o.pending = std::count(stored->driver.waiting.begin(), stored->driver.waiting.end(),
                               std::string(kInterruptedPrompt)) > 0;
        if (up_ && drivers_) {
            if (const Supervisor* sup = drivers_->supervisor(ids_[k])) {
                o.turn = sup->state().openTurn != 0;
                o.agents = sup->activeAgents() > (o.turn ? 1u : 0u);
                o.rec = sup->owed() && sup->owedWork();
            }
        }
        return o;
    }

    void serve(int rounds = 4) {
        for (int r = 0; r < rounds; ++r) {
            bool changed = false;
            if (!drivers_->serve(now_, &changed)) fail("the store failed in a serve");
        }
    }

    FakeHost::Proc* proc(std::size_t k) {
        const pid_t pid = drivers_->pid(ids_[k]);
        return pid < 0 ? nullptr : host_.find(pid);
    }

    void say(std::size_t k, const driver::DriverMessage& m) {
        FakeHost::Proc* p = proc(k);
        if (p == nullptr) fail("no driver to speak for session " + kNames[k]);
        p->outBuf += driver::encode(m).line;
        serve();
    }

    void step(const std::string& op, std::size_t k) {
        const std::vector<Obs> before{obs(0), obs(1)};
        if (op == "begin") {
            if (before[k].pending && resumeOwed_[k]) {
                ++serverStopsResumed_;
                resumeOwed_[k] = false;
            }
            const Supervisor* sup = drivers_->supervisor(ids_[k]);
            if (sup == nullptr || sup->phase() != Phase::Starting) {
                sync::Action a;
                a.kind = sync::ActionKind::Send;
                a.session = ids_[k];
                a.text = "p" + std::to_string(++prompts_);
                if (!hub_->apply(a)) fail("the hub refused a prompt");
                serve();
                sup = drivers_->supervisor(ids_[k]);
            }
            // A driver started under a limit a reload has changed since is ended at its hello and another started
            // under the new one (Supervisor::retire): it says hello in turn.
            for (int tries = 0; tries < 2 && sup != nullptr && sup->phase() == Phase::Starting; ++tries) {
                say(k, driver::Hello{1, "claude", {"limit"}});
                if (drivers_->supervisor(ids_[k])->phase() == Phase::Working) {
                    say(k, driver::Credential{driver::Billing::Subscription, "max"});
                }
                sup = drivers_->supervisor(ids_[k]);
            }
            if (!obs(k).turn) fail("a begin that opened no turn in session " + kNames[k]);
        } else if (op == "spawn" || op == "agentsdone") {
            say(k, driver::ChildAgents{op == "spawn" ? 1u : 0u});
        } else if (op == "endturn") {
            say(k, driver::Done{drivers_->supervisor(ids_[k])->state().openTurn, driver::Outcome::Ok, std::nullopt,
                                std::nullopt});
            if (resumeOwed_[k] && obs(k).turn && !obs(k).pending) {
                ++serverStopsResumed_;      // the driver kept: the prompt to go on written as the turn's done came
                resumeOwed_[k] = false;
            }
        } else if (op == "exit") {
            const bool turn = before[k].turn;
            proc(k)->alive = false;
            serve(8);
            const Supervisor* sup = drivers_->supervisor(ids_[k]);
            if (sup != nullptr && sup->phase() != Phase::None && sup->phase() != Phase::Starting) {
                fail("an exit not collected: phase " + std::to_string(static_cast<int>(sup->phase())));
            }
            if (turn) (obs(k).rec ? exitsOwed_ : exitsSpent_)++;
        } else if (op == "tick") {
            now_ += kTick;
            serve();
            std::optional<std::size_t> ran;
            for (std::size_t j = 0; j < 2; ++j) {
                if (before[j].rec && !obs(j).rec) {
                    if (ran) fail("two recoveries in one tick");
                    ran = j;
                }
            }
            if (ran) {
                ++recovers_;
                record("recover", *ran);
            } else {
                record("tick", 0);     // the clock moved and nothing of the spec's did: a stutter
            }
            return;
        } else if (op == "reload") {
            if (rng_.chance(3)) lims_[k] = !lims_[k];     // else ais.json read again as it was
            const Supervisor* sup = drivers_->supervisor(ids_[k]);
            const bool working = sup != nullptr && sup->phase() == Phase::Working;
            std::vector<std::string> report;     // nexus-server config reload: Hub::applyAccounts
            if (!hub_->applyAccounts(registry(), "reload", &report)) fail("the hub refused a reload");
            serve();
            ++reloads_;
            sup = drivers_->supervisor(ids_[k]);
            if (working && sup != nullptr && sup->phase() == Phase::Stopping) {
                ++serverStops_;
                resumeOwed_[k] = true;
                if (fault_ == Fault::Untold) {
                    sync::DriverState st = store_.find(ids_[k])->driver;
                    st.waiting.erase(std::remove(st.waiting.begin(), st.waiting.end(), std::string(kInterruptedPrompt)),
                                     st.waiting.end());
                    sync::SessionChange c;
                    c.driver = st;
                    std::string why;
                    if (!store_.commit(ids_[k], {c}, std::string(), 0, &why)) fail("fault commit: " + why);
                    fired_ = true;
                }
            }
        } else if (op == "personstop") {
            const Supervisor* sup = drivers_->supervisor(ids_[k]);
            if (sup != nullptr && sup->phase() == Phase::Stopping && before[k].pending) ++takenBack_;
            sync::Action a;
            a.kind = sync::ActionKind::Stop;
            a.session = ids_[k];
            if (!hub_->apply(a)) fail("the hub refused a stop");
            serve();
            ++personStops_;
            resumeOwed_[k] = false;
        } else if (op == "stop") {
            stop(before);
            return;
        }
        record(op, k);
    }

    // The server stops, cleanly or by a crash, and its store is read back from the disk.
    void stop(const std::vector<Obs>& before) {
        ++stops_;
        if (rng_.chance(2)) {
            ++cleanStops_;
            if (!drivers_->shutdown(now_)) fail("the store failed in the shutdown");
            serve(8);
            if (drivers_->alive()) fail("a driver outlived the shutdown");
            if (fault_ == Fault::StopClears) {
                for (std::size_t k = 0; k < 2; ++k) {
                    sync::DriverState st = store_.find(ids_[k])->driver;
                    if (!st.working) continue;
                    st.working = false;
                    sync::SessionChange c;
                    c.driver = st;
                    std::string why;
                    if (!store_.commit(ids_[k], {c}, std::string(), 0, &why)) fail("fault commit: " + why);
                    fired_ = true;
                }
            }
            hub_.reset();
            drivers_.reset();
            store_ = DurableStore{};
        } else {
            crash();
        }
        down(before);
        record("stop", 0);
    }

    void crash() {
        ++crashes_;
        hub_.reset();
        drivers_.reset();
        host_.crash();
        store_ = DurableStore{};
        fs_.fail_at(0);
        fs_.crash(fs_.plan_all(rng_.chance(2)));
    }

    // Down: the store read back, nothing running.
    void down(const std::vector<Obs>& before) {
        up_ = false;
        openStore();
        for (std::size_t k = 0; k < 2; ++k) {
            // An agents-only stop that will be told: the mark is the background agents'.
            if (before[k].agents && !before[k].turn && obs(k).mark) ++agentsOnlyTold_;
        }
    }

    // A server starts: then it restores each session (Drivers::start), unless a store write fails between them.
    void start() {
        // the store is open already (down); a crash between restores fails a write inside Drivers::start
        openServer();
        restored_.clear();
        record("start", 0);
        const std::vector<Obs> before{obs(0), obs(1)};
        const bool between = rng_.chance(3);
        if (between) fs_.fail_at(1 + rng_.below(3));
        const bool ok = drivers_->start(now_);
        fs_.fail_at(0);
        if (ok && !store_.failed()) {
            if (fault_ == Fault::KeepMark) {
                for (std::size_t k = 0; k < 2; ++k) {
                    if (!before[k].mark) continue;
                    sync::DriverState st = store_.find(ids_[k])->driver;
                    st.working = true;
                    sync::SessionChange c;
                    c.driver = st;
                    std::string why;
                    if (!store_.commit(ids_[k], {c}, std::string(), 0, &why)) fail("fault commit: " + why);
                    fired_ = true;
                }
            }
            for (std::size_t k = 0; k < 2; ++k) {
                if (before[k].mark) ++told_[k];
                restoreRecord(k, before);
            }
            return;
        }
        // The store failed inside the restores: the server dies there, and what it committed is on the disk.
        ++stops_;
        crash();
        down({Obs{}, Obs{}});
        bool any = false;
        for (std::size_t k = 0; k < 2; ++k) {
            const Obs o = obs(k);
            if (before[k].mark && !o.mark && o.pending) {
                ++told_[k];
                restoreRecord(k, before);
                any = true;
            }
        }
        if (any) ++partial_;
        record("stop", 0);
    }

    // The record of session k's restore: k and the sessions before it as the code has them now, those after it as they
    // were before the start (Drivers::start commits them one at a time, in order).
    void restoreRecord(std::size_t k, const std::vector<Obs>& before) {
        restored_.insert(k);
        std::vector<Obs> now{obs(0), obs(1)};
        for (std::size_t j = k + 1; j < 2; ++j) now[j] = before[j];
        // Down after a crash in the restores: nothing runs in the restored sessions.
        if (!up_) {
            for (Obs& o : now) o.turn = o.agents = o.rec = false;
        }
        recordState("restore", k, now, true);
    }

    void record(const std::string& op, std::size_t k) { recordState(op, k, {obs(0), obs(1)}, up_); }

    void recordState(const std::string& op, std::size_t k, const std::vector<Obs>& o, bool up) {
        const auto fn = [&](auto field) {
            return "(\"a\" :> " + b(field(o[0])) + " @@ \"b\" :> " + b(field(o[1])) + ")";
        };
        std::string set = "{";
        for (std::size_t j : restored_) set += (set.size() > 1 ? ", \"" : "\"") + kNames[j] + "\"";
        set += "}";
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", s |-> \"" << kNames[k] << "\", up |-> " << b(up) << ", restored |-> " << set
          << ", turn |-> " << fn([](const Obs& x) { return x.turn; })
          << ", agents |-> " << fn([](const Obs& x) { return x.agents; })
          << ", mark |-> " << fn([](const Obs& x) { return x.mark; })
          << ", pending |-> " << fn([](const Obs& x) { return x.pending; })
          << ", rec |-> " << fn([](const Obs& x) { return x.rec; })
          << ", lim |-> (\"a\" :> " << b(lims_[0]) << " @@ \"b\" :> " << b(lims_[1]) << ")]";
        trace_.push_back(r.str());
    }

    test::Rng rng_;
    Fault fault_;
    store::MemFs fs_;
    DurableStore store_;
    FakeHost host_;
    std::unique_ptr<Drivers> drivers_;
    std::unique_ptr<sync::Hub> hub_;
    Millis now_ = 1000;
    bool up_ = false;
    std::vector<sync::SessionId> ids_;
    std::set<std::size_t> restored_;
    std::size_t prompts_ = 0;
    std::size_t stops_ = 0, cleanStops_ = 0, crashes_ = 0, partial_ = 0, agentsOnlyTold_ = 0;
    std::size_t exitsOwed_ = 0, exitsSpent_ = 0, recovers_ = 0, reloads_ = 0;
    std::size_t told_[2] = {0, 0};
    bool lims_[2] = {true, true};           // each AI's "limit" in the ais.json the hub is given
    bool resumeOwed_[2] = {false, false};   // the server stopped session k's turn, and it has not gone on yet
    std::size_t serverStops_ = 0, serverStopsResumed_ = 0, personStops_ = 0, takenBack_ = 0;
    bool fired_ = false;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    const bool faultArg = argc == 5 && (std::strcmp(argv[4], "--faulty-stop-clears") == 0 ||
                                        std::strcmp(argv[4], "--faulty-keep-mark") == 0 ||
                                        std::strcmp(argv[4], "--faulty-untold") == 0);
    if (argc < 4 || argc > 5 || (argc == 5 && !faultArg)) {
        std::fprintf(stderr,
                     "usage: resume_walk <seed> <steps> <out.tla> [--faulty-stop-clears | --faulty-keep-mark | "
                     "--faulty-untold]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const Fault fault = argc < 5 ? Fault::None
        : std::strcmp(argv[4], "--faulty-stop-clears") == 0 ? Fault::StopClears
        : std::strcmp(argv[4], "--faulty-keep-mark") == 0 ? Fault::KeepMark : Fault::Untold;
    // A walk that never did what its check is about would pass for the wrong reason: try the seed's next attempts until
    // one does.
    std::string last;
    for (std::uint64_t attempt = 0; attempt < 1000; ++attempt) {
        Walk walk(seed * 1000 + attempt, fault);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
        last = walk.missing();
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 1000 attempts; the last " +
         "never had: " + last);
}
