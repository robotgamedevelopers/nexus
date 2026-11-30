// Trace walk: drives the real /restart handshake (nexus::ClientRestart, src/client_restart.h) with a seeded random walk,
// and writes the trace as ClientRestartTraceData.tla, for TLC to check against models/ClientRestart.tla
// (models/ClientRestartTrace.tla). No process, socket, lock or clock: the walk plays the person, the ports (the OS's
// part: the new window's process, its socket and the client home's lock, as main.cpp's ports reach them), the new
// window itself, and the time.
//
//   client_restart_walk <seed> <steps> <out.tla> [--faulty-ended | --faulty-ready]
//
// The steps it records, each with the old window's state (its phase, and "spawned" between the spawn port and the
// release port inside begin), the new window's, who holds the lock and whether "R" is in the socket:
//   spawn    /restart: the state saved, the new window started (begin, the spawn port); a failed save or spawn
//            changes nothing and is not recorded
//   release  the old window lets the lock go (the release port), and waits
//   lock     the new window takes the free lock
//   ready    it says "R"
//   die      it ends on its own before it is ready (it could not open, timed out on the lock, crashed)
//   exit     a tick reads "R": the old window ends (the exit port)
//   fail     a tick reads the socket closed, or passes the deadline: the old window asks the new one to stop
//   kill     the new window ends on the stop, or on the kill a later tick sends
//   reclaim  a tick finds the stopped window ended: the old window takes the lock back (the reclaim port)
//
// The faults, for the tests that show the check can fail:
//   --faulty-ended  the ended port says a stopped window has ended without waiting for it: the old window takes the
//                   lock back from a new window still running
//   --faulty-ready  the poll port reads a socket closed without "R" as "R": the old window ends for a new one that died

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "client_restart.h"

namespace {

using namespace nexus;

enum class Fault { None, Ended, Ready };
enum class New { None, Locking, Up, Ready, Dead };
enum class Lock { Old, New, Free };

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "client_restart_walk: %s\n", why.c_str());
    std::exit(1);
}

class Walk {
public:
    Walk(std::uint64_t seed, Fault fault) : rng_(seed), fault_(fault), restart_(ports()) {}

    void run(std::size_t steps) {
        for (std::size_t i = 0; i < steps && restart_.phase() != RestartPhase::Exiting; ++i) {
            const auto ops = enabled();
            step(ops[below(ops.size())]);
        }
    }

    // The walk did what its check is about: a restart failed by the socket and one by the deadline, a stopped window
    // killed and the lock taken back, an "R" too late, and in the end the old window gone for a ready new one (the
    // faulty walks: the fault fired).
    bool fired() const {
        if (fault_ != Fault::None) return fired_;
        return gone_ && deadline_ && reclaimed_ && killed_ && late_ && restart_.phase() == RestartPhase::Exiting;
    }

    void write(const std::string& path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE ClientRestartTraceData ----\n"
            << "\\* Written by tests/model/client_restart_walk.cpp, seed " << seed
            << (fault_ == Fault::Ended ? ", --faulty-ended" : fault_ == Fault::Ready ? ", --faulty-ready" : "")
            << ".\nEXTENDS Naturals, Sequences\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

private:
    std::size_t below(std::size_t n) { return std::uniform_int_distribution<std::size_t>(0, n - 1)(rng_); }

    bool alive() const { return new_ == New::Locking || new_ == New::Up || new_ == New::Ready; }

    // The new window's process ends: the OS lets its lock go, and its socket closes.
    void end(const char* op) {
        new_ = New::Dead;
        if (lock_ == Lock::New) lock_ = Lock::Free;
        record(op);
    }

    // The ports, as main.cpp's reach the OS, over the walk's process, socket and lock.
    RestartPorts ports() {
        RestartPorts p;
        p.save = [this](std::string* why) {
            if (below(8) == 0) {
                *why = "the walk's disk is full";
                return false;
            }
            return true;
        };
        p.spawn = [this](std::string* why) {
            if (restart_.phase() != RestartPhase::Idle) fail("spawn outside begin");
            if (below(8) == 0) {
                *why = "the walk's executable is gone";
                return false;
            }
            new_ = New::Locking;
            said_ = false;
            signalled_ = false;
            spawned_ = true;
            record("spawn");
            // The new window runs from here on: it may end before the old one has let the lock go.
            if (below(6) == 0) end("die");
            return true;
        };
        p.release = [this] {
            lock_ = Lock::Free;
            spawned_ = false;
        };
        p.poll = [this] {
            if (said_) return RestartSignal::Ready;
            if (new_ == New::Dead) return fault_ == Fault::Ready ? RestartSignal::Ready : RestartSignal::Gone;
            return RestartSignal::None;
        };
        p.stop = [this](bool) { signalled_ = true; };
        p.ended = [this] { return fault_ == Fault::Ended || new_ == New::Dead; };
        p.reclaim = [this](std::string* why) {
            // main.cpp drops the child (its socket with it), then claims the home.
            said_ = false;
            if (spawned_ || lock_ == Lock::Old) return true;   // the spawn failed: the lock was never let go
            if (lock_ == Lock::New) {
                *why = "another window holds the client home";
                return false;
            }
            lock_ = Lock::Old;
            return true;
        };
        p.exit = [] {};
        p.failed = [](const std::string&) {};
        return p;
    }

    std::vector<const char*> enabled() const {
        std::vector<const char*> ops = {"begin", "tick", "tick", "tick"};
        if (new_ == New::Locking && lock_ == Lock::Free) ops.insert(ops.end(), {"lock", "lock"});
        if (new_ == New::Up) ops.push_back("ready");
        if (new_ == New::Locking || new_ == New::Up) ops.push_back("die");
        if (signalled_ && alive()) ops.insert(ops.end(), {"kill", "kill"});
        return ops;
    }

    void step(const std::string& op) {
        if (op == "begin") {
            if (restart_.begin(now_)) record("release");
        } else if (op == "tick") {
            now_ += double(below(6));
            const auto before = restart_.phase();
            const New was = new_;
            const bool said = said_;
            restart_.tick(now_);
            const auto after = restart_.phase();
            if (after == before) return;
            if (after == RestartPhase::Exiting) {
                if (fault_ == Fault::Ready && !said) fired_ = true;
                record("exit");
            } else if (after == RestartPhase::Stopping) {
                if (was == New::Dead) gone_ = true; else deadline_ = true;
                record("fail");
            } else if (after == RestartPhase::Idle) {
                if (fault_ == Fault::Ended && was != New::Dead) fired_ = true;
                reclaimed_ = true;
                record("reclaim");
            }
        } else if (op == "lock") {
            new_ = New::Up;
            lock_ = Lock::New;
            record("lock");
        } else if (op == "ready") {
            new_ = New::Ready;
            said_ = true;
            if (restart_.phase() == RestartPhase::Stopping) late_ = true;
            record("ready");
        } else if (op == "die") {
            end("die");
        } else if (op == "kill") {
            killed_ = true;
            end("kill");
        }
    }

    void record(const char* op) {
        const char* old = nullptr;
        switch (restart_.phase()) {
            case RestartPhase::Idle: old = spawned_ ? "spawned" : "idle"; break;
            case RestartPhase::Waiting: old = "waiting"; break;
            case RestartPhase::Stopping: old = "stopping"; break;
            case RestartPhase::Exiting: old = "gone"; break;
        }
        const char* n = new_ == New::None ? "none" : new_ == New::Locking ? "locking" : new_ == New::Up ? "up"
                        : new_ == New::Ready ? "ready" : "dead";
        const char* l = lock_ == Lock::Old ? "old" : lock_ == Lock::New ? "new" : "free";
        std::ostringstream r;
        r << "[op |-> \"" << op << "\", old |-> \"" << old << "\", new |-> \"" << n << "\", lock |-> \"" << l
          << "\", said |-> " << (said_ ? "TRUE" : "FALSE") << "]";
        trace_.push_back(r.str());
    }

    std::mt19937_64 rng_;
    Fault fault_;
    New new_ = New::None;
    Lock lock_ = Lock::Old;
    bool said_ = false, signalled_ = false, spawned_ = false;
    double now_ = 100;
    bool fired_ = false, gone_ = false, deadline_ = false, reclaimed_ = false, killed_ = false, late_ = false;
    std::vector<std::string> trace_;
    ClientRestart restart_;   // last: its ports reach the members above
};

} // namespace

int main(int argc, char** argv) {
    const bool faultArg = argc == 5 && (std::strcmp(argv[4], "--faulty-ended") == 0 ||
                                        std::strcmp(argv[4], "--faulty-ready") == 0);
    if (argc < 4 || argc > 5 || (argc == 5 && !faultArg)) {
        std::fprintf(stderr, "usage: client_restart_walk <seed> <steps> <out.tla> [--faulty-ended | --faulty-ready]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    const Fault fault = argc < 5 ? Fault::None
        : std::strcmp(argv[4], "--faulty-ended") == 0 ? Fault::Ended : Fault::Ready;
    // A walk that never did what its check is about would pass for the wrong reason: try the seed's next attempts until
    // one does.
    for (std::uint64_t attempt = 0; attempt < 10000; ++attempt) {
        Walk walk(seed * 10000 + attempt, fault);
        walk.run(steps);
        if (walk.fired()) {
            walk.write(argv[3], seed);
            return 0;
        }
    }
    fail("no walk from seed " + std::to_string(seed) + " did what its check is about in 10000 attempts");
}
