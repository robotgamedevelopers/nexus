// Rows 1.12, 1.19: drives the real job ledger (app/engine/job_ledger.h EngineOwnedLedger and JobSweeps over
// jobs::OwnedLedger, and broker::finish_ssh, which decides what a run's end does to it) with a seeded random walk, and
// writes its trace as JobLedgerTraceData.tla for app/engine/models/JobLedgerTrace.tla.
//
//     app_job_ledger_walk <seed> <steps> <out.tla> [--faulty-believes | --faulty-memory]
//
// No process, socket, thread or real clock. The walk is the machines, ssh's words, the AIs, the store's refusals, the
// server's death (everything but the store is made again) and the clock. Two slots, each an AI with one job at a time.
//
// --faulty-believes: "no record of it" is believed at once; --faulty-memory: the server's death empties the ledger's
// store, as when the broker kept it in memory. TLC must reject each trace with TraceMatches violated.
#include "app/broker/ssh_github.h"
#include "app/broker/ssh_job.h"
#include "app/engine/job_ledger.h"
#include "tests/walk.h"

#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace nexus::app;
using broker::ssh_job::MachineAnswer;
using broker::ssh_job::MachineSays;

namespace {

constexpr std::int64_t kStep = engine::kNoRecordBelievedAfterSeconds / 2;  // Believe = 2 of these

class RefusingStore : public jobs::MemoryOwnedStore {
public:
    bool refuse = false;
    jobs::Status upsert(const jobs::OwnedEntry& entry) override {
        if (refuse) return jobs::Status{jobs::Code::os, 0, "the store refused"};
        return MemoryOwnedStore::upsert(entry);
    }
};

struct Slot {
    std::string ai, host, job;
    std::string call = "none", remote = "none", said = "none";
    int age = 0;  // for the walk's own part only: what the machines and the clock may do
    std::shared_ptr<void> open;
    engine::JobSweeps::Answer answer;
};

// What dies with the server.
struct Server {
    jobs::AuditLog audit;
    jobs::OwnedLedger ledger;
    engine::EngineOwnedLedger mine;
    engine::JobSweeps sweeps;
    Server(jobs::ManualClock& clock, jobs::OwnedStore& store, engine::JobSweeps::Ask ask, std::int64_t believed_after)
        : audit(clock),
          ledger(clock, audit, &store),
          mine(ledger, [&clock] { return clock.now_seconds(); }),
          sweeps(ledger, std::move(ask),
                 [this](const std::string& a, const std::string& h, const std::string& j) { return mine.call_ended(a, h, j); },
                 [&clock] { return clock.now_seconds(); }, believed_after) {}
};

class Walk {
public:
    Walk(std::uint32_t seed, int steps, std::string faulty) : rng_(seed), steps_(steps), faulty_(std::move(faulty)) {
        for (int d = 1; d <= 2; ++d) {
            slots_[d].ai = d == 1 ? "ada" : "bo";
            slots_[d].host = d == 1 ? "space" : "bench";
        }
    }

    bool main() {
        if (!start()) return false;
        for (int k = 0; k <= steps_; ++k) {  // walk::write counts one record as the start
            if (!step()) return false;
        }
        // Every kind of step was taken: a walk that never cut a connection says nothing about cuts.
        for (const char* op : {"declare", "sshstarts", "running", "ended", "notreached", "cut", "none", "reuse", "begins",
                               "never", "jobends", "ask", "looks", "answer", "unreached", "ownrelease", "crash", "start",
                               "tick", "nothing", "pause"}) {
            if (kinds_[op] == 0 && steps_ >= 400) return fail(std::string("the walk took no step ") + op);
        }
        return true;
    }
    bool write(const std::string& path) const { return walk::write(path, "JobLedgerTraceData", record_, ""); }

private:
    static bool fail(const std::string& why) {
        std::fprintf(stderr, "job_ledger_walk: %s\n", why.c_str());
        return false;
    }

    bool start() {
        server_ = std::make_unique<Server>(
            clock_, store_,
            [this](const std::string& ai, const std::string& host, const std::string& job, engine::JobSweeps::Answer answer) {
                for (auto& [d, s] : slots_) {
                    if (s.ai != ai) continue;
                    if (s.host != host || s.job != job) return false;
                    asks_ += (asks_.empty() ? "" : ", ") + std::to_string(d);
                    s.answer = std::move(answer);
                    s.said = "none";
                    return true;
                }
                return false;
            },
            faulty_ == "believes" ? 0 : engine::kNoRecordBelievedAfterSeconds);
        return server_->ledger.load().ok() || fail("the ledger did not load");
    }

    bool rowed(const Slot& s) {
        std::uint64_t next = 0;
        std::vector<jobs::OwnedEntry> rows;
        (void)store_.load(next, rows);
        bool in_store = false, in_ledger = false;
        for (const auto& e : rows) in_store = in_store || (e.owner == s.ai && !s.job.empty() && e.ssh_job == s.job);
        if (!server_) return in_store;
        for (const auto& e : server_->ledger.list(s.ai)) in_ledger = in_ledger || e.ssh_job == s.job;
        torn_ = torn_ || in_store != in_ledger;
        return in_store;
    }

    bool rec(const std::string& op, int d = 1, bool ok = true, const std::string& asks = "") {
        const auto pair = [this](auto f) { return "<<" + f(slots_[1]) + ", " + f(slots_[2]) + ">>"; };
        const auto word = [](const std::string& w) { return "\"" + w + "\""; };
        for (auto& [k, s] : slots_) {
            // Whether the call is open is the code's word.
            if (server_ && !s.job.empty() &&
                server_->mine.call_ended(s.ai, s.host, s.job).has_value() == (s.call == "open")) {
                return fail("the ledger and the call disagree at " + op);
            }
        }
        std::string r = "[op |-> \"" + op + "\", d |-> " + std::to_string(d) + ", ok |-> " + walk::boolean(ok) +
                        ", asks |-> <<" + asks + ">>, up |-> " + walk::boolean(server_ != nullptr);
        r += ", row |-> " + pair([this](Slot& s) { return walk::boolean(rowed(s)); });
        r += ", call |-> " + pair([&](Slot& s) { return word(s.call); });
        r += ", remote |-> " + pair([&](Slot& s) { return word(s.remote); });
        r += ", said |-> " + pair([&](Slot& s) { return word(s.said); });
        r += ", asked |-> " + pair([](Slot& s) { return walk::boolean(static_cast<bool>(s.answer)); }) + "]";
        if (torn_) return fail("the store and the ledger disagree at " + op);
        record_.push_back(r);
        ++kinds_[op];
        return true;
    }

    std::string new_job() {
        char buf[24];
        std::snprintf(buf, sizeof buf, "%016x", ++jobs_made_);
        return buf;
    }

    // The run's end, through the code that decides it.
    void finish(Slot& s, const broker::CommandOutput& out) {
        broker::CallerContext caller;
        caller.ai_name = s.ai;
        broker::BrokerRunPlan plan;
        plan.tool = "nexus_ssh";
        plan.action = "run";
        plan.target = s.host;
        plan.ssh_job = s.job;
        plan.ssh_command = "ninja -C build";
        plan.timeout_seconds = 60;
        (void)broker::finish_ssh(caller, plan, out, server_->mine);
        close_call(s);
    }
    void close_call(Slot& s) {
        s.open.reset();
        s.call = "closed";
        s.age = 0;
    }
    static broker::CommandOutput said(int code, std::string text) {
        broker::CommandOutput out;
        out.exit_code = code;
        out.stdout_text = std::move(text);
        return out;
    }

    bool step() {
        std::vector<std::pair<std::string, int>> can;
        if (!server_) can.emplace_back("start", 1);
        for (auto& [d, s] : slots_) {
            if (s.remote == "starting") {
                can.emplace_back("begins", d);
                can.emplace_back("never", d);
            }
            if (s.remote == "running") can.emplace_back("jobends", d);
            // A call lives long enough, as a rule, to see its job begin and end.
            if (s.call == "open" && s.remote == "starting") can.emplace_back("begins", d);
            if (s.call == "open" && s.remote == "running") can.emplace_back("jobends", d);
            if (s.answer && s.said == "none") can.emplace_back("looks", d);
            if (!server_) continue;
            if (s.call == "none") can.emplace_back("declare", d);
            if (s.call == "open") {
                if (rng_.below(4) == 0) can.emplace_back("none", d);
                if (rng_.below(3) == 0) can.emplace_back("nothing", d);
                if (s.remote == "none") {
                    can.emplace_back("sshstarts", d);
                    can.emplace_back("sshstarts", d);
                }
                if (s.remote == "running" || s.remote == "ended") can.emplace_back("running", d);
                if (s.remote == "ended") can.emplace_back("ended", d);
                if (s.remote == "none" || s.remote == "never") can.emplace_back("notreached", d);
                if (rng_.below(3) == 0) can.emplace_back("cut", d);
            }
            if (s.call == "closed" && !rowed(s) && !s.answer && s.remote != "starting" && s.remote != "running") {
                can.emplace_back("reuse", d);
            }
            if (s.answer) {
                if (s.said != "none") {
                    can.emplace_back("answer", d);
                    can.emplace_back("answer", d);
                }
                if (rng_.below(4) == 0) can.emplace_back("unreached", d);
            }
            if (rowed(s) && rng_.below(8) == 0) can.emplace_back("ownrelease", d);
            if (rowed(s) && s.call == "closed") can.emplace_back("ask", d);  // an edge while an ask is out waits for it
        }
        if (server_ && rng_.below(12) == 0) can.emplace_back("crash", 1);
        if (server_ && rng_.below(12) == 0) can.emplace_back("pause", 1);
        bool ticks = false, may = server_ != nullptr;
        for (const auto& [d, s] : slots_) {
            if (s.call == "closed" && s.age < 2) ticks = true;
            if (s.call == "closed" && s.remote == "starting" && s.age == 1) may = false;  // the machine's bound
        }
        if (ticks && may) can.emplace_back("tick", 1);
        if (can.empty()) return fail("no step can be taken");
        const auto [op, d] = can[rng_.below(static_cast<unsigned>(can.size()))];
        Slot& s = slots_[d];
        static const char* const kSays[] = {"", "dash: set -m said something\n", "Welcome\n1\n2\n3\n4\n5\n6\n7\n8\n9\n"};
        const std::string first = kSays[rng_.below(3)];  // the login shell's own words
        if (op == "start") {
            if (!start()) return false;
        } else if (op == "crash") {
            server_.reset();
            for (auto& [k, x] : slots_) {
                if (x.call == "open") x.call = "closed";
                x.open.reset();
                x.answer = {};
                x.said = "none";
                x.age = 0;
            }
            if (faulty_ == "memory") store_ = RefusingStore{};
        } else if (op == "pause") {
            server_->sweeps.pause(kStep);
            for (auto& [k, x] : slots_) {
                // Answers still on their way find nobody.
                if (x.answer && rng_.below(2) == 0) x.answer(MachineAnswer{MachineSays::exited, "0"});
                x.answer = {};
                x.said = "none";
            }
        } else if (op == "tick") {
            clock_.advance(kStep);
            for (auto& [k, x] : slots_) {
                if (x.call == "closed" && x.age < 2) ++x.age;
            }
        } else if (op == "begins" || op == "never" || op == "jobends") {
            s.remote = op == "begins" ? "running" : op == "never" ? "never" : "ended";
        } else if (op == "looks") {
            s.said = s.remote == "running" ? "running" : s.remote == "ended" ? "exited" : "unknown";
        } else if (op == "declare") {
            s.job = new_job();
            store_.refuse = rng_.below(6) == 0;
            const bool taken = !store_.refuse;
            s.open = server_->mine.ssh_job_call(s.ai, s.host, s.job);
            std::string why;
            if (server_->mine.ssh_job_started(s.ai, s.host, s.job, "ninja -C build", why) != taken) return fail("declare");
            store_.refuse = false;
            s.call = "open";
            return rec(op, d, taken);
        } else if (op == "sshstarts") {
            s.remote = "starting";
        } else if (op == "running") {
            finish(s, said(0, first + "nexus-job-started " + s.job + "\nnexus-job-running " + s.job + " 0\n"));
        } else if (op == "ended") {
            finish(s, said(0, first + "nexus-job-started " + s.job + "\nnexus-job-exit " + s.job + " 3 2\nhi"));
        } else if (op == "notreached") {
            static const char* const kNot[] = {"ssh: connect to host 192.0.2.9 port 22: Connection refused\n",
                                               "Host key verification failed.\n",
                                               "bo@192.0.2.9: Permission denied (publickey).\n"};
            const unsigned which = rng_.below(4);
            finish(s, which == 3 ? said(1, "This account is currently not available.\n") : said(255, kNot[which]));
            s.remote = "never";
        } else if (op == "cut") {
            const bool begun = s.remote == "running" || s.remote == "ended";
            static const char* const kCut[] = {"client_loop: send disconnect: Broken pipe\n",
                                               "Connection to 192.0.2.9 closed by remote host.\n",
                                               "Connection closed by 192.0.2.9 port 22\n", ""};
            finish(s, said(rng_.below(3) == 0 ? 137 : 255,  // 137: the local ssh was killed
                           first + (begun && rng_.below(2) == 0 ? "nexus-job-started " + s.job + "\n" : std::string()) +
                               kCut[rng_.below(4)]));
        } else if (op == "none") {
            broker::CommandOutput out;
            const unsigned how = rng_.below(3);
            if (how == 0) {
                close_call(s);  // its connection closed: no reply is made
                return rec(op, d, false);
            } else {
                out.timed_out = how == 1;
                if (how == 2) {
                    out.interrupted = true;
                    out.spawn_error = "the AI was stopped";
                }
                finish(s, out);
            }
        } else if (op == "reuse") {
            s.job.clear();
            s.call = s.remote = "none";
            s.age = 0;
        } else if (op == "answer") {
            const auto give = std::exchange(s.answer, {});
            const MachineSays says = s.said == "running"  ? MachineSays::running
                                     : s.said == "exited" ? MachineSays::exited
                                                          : MachineSays::unknown;
            s.said = "none";
            give(MachineAnswer{says, "0"});
        } else if (op == "unreached") {
            const auto give = std::exchange(s.answer, {});
            s.said = "none";
            give(MachineAnswer{});
        } else if (op == "ownrelease") {
            for (const auto& e : server_->ledger.list(s.ai)) {
                std::string why;
                if (!server_->mine.release(s.ai, e.id, why)) return fail("the AI's own release: " + why);
            }
        } else if (op == "ask" || op == "nothing") {
            // A turn's edge: this AI's sweep now, and the other's if its wait is over. A job whose call is open is not asked.
            if (op == "nothing" && s.answer) return fail("an ask under way beside an open call");
            asks_.clear();
            server_->sweeps.turn_edge(s.ai);
            server_->sweeps.tick();
            const std::string asks = asks_;
            return rec(asks.empty() ? "nothing" : "ask", d, true, asks);
        }
        return rec(op, d);
    }

    walk::Random rng_;
    int steps_;
    std::string faulty_;
    jobs::ManualClock clock_;
    RefusingStore store_;
    std::map<int, Slot> slots_;
    std::unique_ptr<Server> server_;
    unsigned jobs_made_ = 0;
    bool torn_ = false;
    std::string asks_;  // of the edge under way
    std::vector<std::string> record_;
    std::map<std::string, int> kinds_;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "believes" && args.faulty != "memory") {
        std::fprintf(stderr, "job_ledger_walk: unknown fault %s\n", args.faulty.c_str());
        return 2;
    }
    Walk w(args.seed, args.steps, args.faulty);
    return w.main() && w.write(args.out) ? 0 : 1;
}
