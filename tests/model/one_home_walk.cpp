// Trace walk: drives one conversation's Supervisor (src/server/supervisor.h) with the command the server gives it for
// the AI's account (home.h addMemory: the AI's one memory directory) and the old homes it grants (home.h
// oldHomesGranted: ais.json's "old_homes" less what the AI said it is done with), over a seeded random walk, and
// writes the trace as OneHomeTraceData.tla for TLC to check against models/OneHome.tla (models/OneHomeTrace.tla).
// No files, no clock, no sockets, no processes: the walk plays the driver (its hello, its done, its exit).
//
//   one_home_walk <seed> <steps> <out.tla> [--faulty-keep-read | --faulty-memory]
//
// The AI f is limited, with the accounts a1 and a2 and the old homes /old/a and /old/b. The steps, each recorded with
// the code's state after it (the account, the old homes configured and done, the grant last given to the
// Supervisor, whether a driver runs and a turn is open, and what the running driver was started with):
//   prompt   the person sends a prompt (a driver starts if none runs: the walk answers its hello)
//   finish   the open turn's done (a driver retiring is ended: the walk exits it)
//   switch   the session moves to the other account (Supervisor::setAccount with that account's command)
//   restart  the idle driver exits on its own
//   drop     an old home is taken out of ais.json and the server syncs (Drivers::syncSlot: setReads)
//   add      one is put back, and the server syncs
//   moved    the AI writes that it is done with one (its home's .old-homes-done); the server reads it at its next sync
//   sync     the server syncs with the files as they are
//
// The faults, for the tests that show the check can fail:
//   --faulty-keep-read  a sync that leaves the driver as it is (setReads never called)
//   --faulty-memory     each account's memory its own (the command's memory directory named by the account)

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "accounts/registry.h"
#include "driver/protocol.h"
#include "server/home.h"
#include "server/supervisor.h"

namespace {

using namespace nexus;
using namespace nexus::server;

const std::vector<std::string> kAccts{"a1", "a2"};
const std::vector<std::string> kDirs{"/old/a", "/old/b"};
const std::string kHome = "/Users/walk";

enum class Fault { None, KeepRead, Memory };

[[noreturn]] void fail(const std::string& why) {
    std::fprintf(stderr, "one_home_walk: %s\n", why.c_str());
    std::exit(1);
}

std::uint64_t rngState = 0;
std::uint64_t rnd() {
    rngState ^= rngState >> 12;
    rngState ^= rngState << 25;
    rngState ^= rngState >> 27;
    return rngState * 2685821657736338717ULL;
}
std::size_t pick(std::size_t n) { return static_cast<std::size_t>(rnd() % n); }

std::string q(const std::string& s) { return "\"" + s + "\""; }

std::string set(const std::vector<std::string>& v) {
    std::set<std::string> s(v.begin(), v.end());
    std::string out = "{";
    for (const std::string& x : s) out += (out.size() > 1 ? ", " : "") + q(x);
    return out + "}";
}

std::string tf(bool b) { return b ? "TRUE" : "FALSE"; }

class Walk {
public:
    explicit Walk(Fault fault) : fault_(fault), account_(kAccts[pick(2)]) {
        first_ = account_;
        registry_.accounts = {accounts::Account{"a1", "claude"}, accounts::Account{"a2", "claude"}};
        accounts::AI f{"f", {"a1", "a2"}, "a1"};
        f.oldHomes = kDirs;
        registry_.ais = {f};
        seen_ = granted();
        Config c;
        c.name = "f";
        c.command = command(account_);
        c.cwd = "/Users/walk/nexus/f";
        c.configured = "the walk";
        c.account = account_;
        c.limited = true;
        c.reads = seen_;
        c.maxRecoveries = 0;
        Output o;
        sup_ = std::make_unique<Supervisor>(c, sync::DriverState{}, now_, &o);
    }

    std::vector<std::string> command(const std::string& account) const {
        std::vector<std::string> c{"/node", "/main.js", "--account", account};
        if (fault_ == Fault::Memory) {
            addMemoryDir(&c, "claude", kHome + "/.nexus/server/ais/f/" + account + "/memory");
        } else {
            addMemory(&c, "claude", kHome, &registry_, "f");
        }
        return c;
    }

    std::vector<std::string> granted() const {
        std::string doneText;
        for (const std::string& d : done_) doneText += d + "\n";
        return oldHomesGranted(registry_.ais[0].oldHomes, doneText);
    }

    void step() {
        const bool running = sup_->alive();
        const bool working = sup_->phase() == Phase::Working;
        std::vector<std::string> ops;
        if (!working) ops.push_back("prompt");
        if (working) ops.push_back("finish");
        ops.push_back("switch");
        if (running && !working) ops.push_back("restart");
        ops.insert(ops.end(), {"drop", "add", "moved", "sync"});
        const std::string op = ops[pick(ops.size())];
        std::string arg;
        std::vector<std::string>& olds = registry_.ais[0].oldHomes;
        if (op == "prompt") {
            run(sup_->prompt("p", tick()));
        } else if (op == "finish") {
            run(sup_->message(driver::Done{sup_->state().openTurn, driver::Outcome::Ok, std::nullopt, std::nullopt},
                              tick()));
        } else if (op == "switch") {
            arg = account_ == "a1" ? "a2" : "a1";
            account_ = arg;
            const std::vector<std::string> c = command(arg);
            run(sup_->setAccount(arg, tick(), false, &c));
        } else if (op == "restart") {
            run(sup_->exited("exited with status 0", tick()));
        } else if (op == "drop" || op == "add") {
            std::vector<std::string> candidates;
            for (const std::string& d : kDirs) {
                const bool in = std::find(olds.begin(), olds.end(), d) != olds.end();
                if (in == (op == "drop")) candidates.push_back(d);
            }
            if (candidates.empty()) return;
            arg = candidates[pick(candidates.size())];
            if (op == "drop") olds.erase(std::find(olds.begin(), olds.end(), arg));
            else olds.push_back(arg);
            sync();
        } else if (op == "moved") {
            // Rarely: once the AI is done with both, nothing is left to read, and the walk would show no grant.
            if (pick(16) != 0) return;
            std::vector<std::string> candidates;
            for (const std::string& d : olds) {
                if (std::find(done_.begin(), done_.end(), d) == done_.end()) candidates.push_back(d);
            }
            if (candidates.empty()) return;
            arg = candidates[pick(candidates.size())];
            done_.push_back(arg);
        } else {
            sync();
        }
        record(op, arg);
    }

    void write(const std::string& path) const {
        std::ofstream out(path);
        out << "---- MODULE OneHomeTraceData ----\n"
            << "TraceAccounts == " << set(kAccts) << "\n"
            << "TraceDirs == " << set(kDirs) << "\n"
            << "TraceMemory == " << q(aiMemoryDir(kHome, &registry_, "f")) << "\n"
            << "TraceAccount == " << q(first_) << "\n"
            << "Trace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
        if (!out) fail("cannot write " + path);
    }

    std::string first_;
    std::size_t recorded() const { return trace_.size(); }

private:
    Millis tick() { return now_ += 1; }

    // The server's sync (Drivers::syncSlot): the grant decided again from the files as they are.
    void sync() {
        seen_ = granted();
        if (fault_ != Fault::KeepRead) run(sup_->setReads(seen_, tick()));
    }

    // Plays the driver for what the Supervisor asked: a start is answered with its hello, a stop with its done, an
    // input closed with its exit; until nothing more is asked.
    void run(Output o) {
        for (int guard = 0; guard < 16; ++guard) {
            bool more = false;
            for (const Command& c : o.commands) {
                if (c.kind == Command::Kind::Start) {
                    started(c.argv);
                    o = sup_->message(driver::Hello{driver::kProtocolVersion, "claude", {"limit"}}, tick());
                    more = true;
                    break;
                }
                if (c.kind == Command::Kind::Write && c.line.find("\"kind\":\"stop\"") != std::string::npos) {
                    o = sup_->message(driver::Done{sup_->state().openTurn, driver::Outcome::Stopped, std::nullopt,
                                                   std::nullopt}, tick());
                    more = true;
                    break;
                }
                if (c.kind == Command::Kind::CloseInput || c.kind == Command::Kind::Terminate ||
                    c.kind == Command::Kind::Kill) {
                    o = sup_->exited("exited with status 0", tick());
                    more = true;
                    break;
                }
            }
            if (!more) return;
        }
        fail("the Supervisor asked for more than 16 rounds in one step");
    }

    void started(const std::vector<std::string>& argv) {
        held_.clear();
        mem_.clear();
        for (std::size_t i = 0; i + 1 < argv.size(); ++i) {
            if (argv[i] == "--read-dir") held_.push_back(argv[i + 1]);
            if (argv[i] == "--memory-dir") mem_ = argv[i + 1];
        }
    }

    void record(const std::string& op, const std::string& arg) {
        std::ostringstream r;
        r << "[op |-> " << q(op) << ", arg |-> " << q(arg) << ", account |-> " << q(account_)
          << ", configured |-> " << set(registry_.ais[0].oldHomes) << ", done |-> " << set(done_)
          << ", seen |-> " << set(seen_) << ", running |-> " << tf(sup_->alive())
          << ", working |-> " << tf(sup_->phase() == Phase::Working) << ", held |-> " << set(held_)
          << ", mem |-> " << q(mem_) << "]";
        trace_.push_back(r.str());
    }

    Fault fault_;
    std::string account_;
    accounts::Registry registry_;
    std::vector<std::string> done_, seen_, held_;
    std::string mem_;
    Millis now_ = 1'000;
    std::unique_ptr<Supervisor> sup_;
    std::vector<std::string> trace_;
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4 || argc > 5) {
        std::fprintf(stderr, "usage: one_home_walk <seed> <steps> <out.tla> [--faulty-keep-read | --faulty-memory]\n");
        return 2;
    }
    Fault fault = Fault::None;
    if (argc == 5) {
        if (std::strcmp(argv[4], "--faulty-keep-read") == 0) fault = Fault::KeepRead;
        else if (std::strcmp(argv[4], "--faulty-memory") == 0) fault = Fault::Memory;
        else fail(std::string("unknown fault ") + argv[4]);
    }
    rngState = 0x9E3779B97F4A7C15ULL ^ std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    Walk walk(fault);
    for (std::size_t i = 0; walk.recorded() < steps && i < steps * 4; ++i) walk.step();
    walk.write(argv[3]);
    return 0;
}
