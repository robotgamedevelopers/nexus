// Row 1.19, jobs part 2: drives the real sweeper (app/broker/ssh_job_sweep.h JobSweeper) over the real owned-work
// ledger (jobs::OwnedLedger, its nexus_ssh hooks) with a seeded random walk, and writes its trace as a TLA+ module
// (JobSweepTraceData.tla) for app/models/JobSweepTrace.tla, under which TLC checks that the trace is a behaviour of
// app/models/JobSweep.tla.
//
//     app_broker_ssh_job_sweep_walk <seed> <steps> <out.tla> [--faulty-unknown-held | --faulty-stale-acts |
//                                                             --faulty-no-backoff]
//
// No process, socket, thread or clock: the walk is the machines (it keeps each job's truth and answers each ask with
// it, or with no answer; a dead ask's answer is anything), the AI (turns, declarations through the ledger's nexus_ssh
// hook, its own releases), the ledger store's refusals, and the clock. Three declaration slots, two on machine "a"
// and one on "b"; a sweep asks two at most; the waits are 600, 1200 and 2400 s, written in units of 600.
//
// --faulty-unknown-held holds a job its machine has no record of (v1 before b7ceed2eb); --faulty-stale-acts acts on
// an answer to an ask a kick replaced; --faulty-no-backoff waits 600 s after every sweep. TLC must reject each trace
// with TraceMatches violated.
#include "app/broker/ssh_job_sweep.h"
#include "tests/walk.h"

#include <cstdio>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace nexus::app;
using namespace nexus::app::broker::ssh_job;

namespace {

constexpr int kSlots = 3;
constexpr std::int64_t kEvery = 600;
constexpr std::int64_t kLongest = 2400;
constexpr std::size_t kMost = 2;
const char* const kOwner = "emma";

std::string host_of(int d) { return d == 3 ? "b" : "a"; }

class FlakyStore : public jobs::MemoryOwnedStore {
public:
    int fail_removes = 0;
    jobs::Status remove(const std::string& owner, const std::string& id) override {
        if (fail_removes > 0) {
            --fail_removes;
            return jobs::Status{jobs::Code::os, 0, "the store refused"};
        }
        return MemoryOwnedStore::remove(owner, id);
    }
};

std::string seq(const std::vector<int>& v) {
    std::string s = "<<";
    for (std::size_t k = 0; k < v.size(); ++k) s += (k ? ", " : "") + std::to_string(v[k]);
    return s + ">>";
}

class Walk {
public:
    Walk(std::uint32_t seed, int steps, std::string faulty) : rng_(seed), steps_(steps), faulty_(std::move(faulty)) {
        sweeper_ = std::make_unique<JobSweeper>(ledger_, kOwner, [this](const SweepAsk& a) {
            sent_.push_back(a);
            return true;
        }, SweepSettings{kEvery, kLongest, kMost});
        JobSweeper::Faults f;
        f.unknown_held = faulty_ == "unknown-held";
        f.stale_acts = faulty_ == "stale-acts";
        f.no_backoff = faulty_ == "no-backoff";
        sweeper_->set_faults_for_test(f);
        for (int d = 1; d <= kSlots; ++d) truth_[d] = "running";
    }

    bool main() {
        // The AI's own declaration and another AI's nexus_ssh job: the sweeper never touches either.
        if (!ledger_.declare(kOwner, "Inky benchmark on macbook", "", "", mine_).ok()) return fail("declare");
        if (!ledger_.note_ssh_job_started("johnny", "a", "00000000000000ff", "make", theirs_).ok()) {
            return fail("johnny's job");
        }
        for (int s = 0; s < steps_; ++s) {
            if (!step()) return false;
        }
        // Answer what is still asked, so the trace ends with every ask's answer seen at least once more.
        for (int guard = 0; guard < 16 && sweeper_->asking().has_value(); ++guard) {
            if (!answer()) return false;
        }
        bool mine_kept = false, theirs_kept = false;
        for (const auto& e : ledger_.list(kOwner)) mine_kept = mine_kept || e.id == mine_.id;
        for (const auto& e : ledger_.list("johnny")) theirs_kept = theirs_kept || e.id == theirs_.id;
        if (!mine_kept || !theirs_kept) return fail("a declaration not the sweeper's was released");
        return true;
    }

    bool write_trace(const std::string& path) const {
        std::FILE* f = std::fopen(path.c_str(), "wb");
        if (f == nullptr) return false;
        std::fprintf(f,
                     "------------------------ MODULE JobSweepTraceData ------------------------\n"
                     "\\* Written by app/tests/ssh_job_sweep_walk.cpp: a trace of the real sweeper over the real\n"
                     "\\* owned-work ledger, for JobSweepTrace.tla.\n"
                     "EXTENDS Integers, TLC\n"
                     "TraceDecls == {1, 2, 3}\nTraceHosts == {\"a\", \"b\"}\n"
                     "TraceHostOf == [d \\in {1, 2, 3} |-> IF d = 3 THEN \"b\" ELSE \"a\"]\n"
                     "TraceMost == %zu\nTraceEvery == 1\nTraceLongest == %lld\nTraceMaxTurns == %d\n"
                     "Trace == <<\n",
                     kMost, static_cast<long long>(kLongest / kEvery), turns_ > 1 ? turns_ : 1);
        for (std::size_t k = 0; k < rows_.size(); ++k) {
            std::fprintf(f, "    %s%s\n", rows_[k].c_str(), k + 1 < rows_.size() ? "," : "");
        }
        std::fprintf(f, ">>\n=============================================================================\n");
        const bool ok = std::fclose(f) == 0;
        std::printf("records %zu", rows_.size());
        for (const auto& [op, n] : kinds_) std::printf(" %s %d", op.c_str(), n);
        std::printf("\n");
        return ok;
    }

private:
    bool fail(const std::string& why) {
        std::fprintf(stderr, "ssh_job_sweep_walk: %s\n", why.c_str());
        return false;
    }

    int slot_of(const std::string& own_id) const {
        const auto it = slot_by_id_.find(own_id);
        return it == slot_by_id_.end() ? 0 : it->second;
    }
    bool on_ledger(const std::string& own_id) const {
        for (const auto& e : ledger_.list(kOwner)) {
            if (e.id == own_id) return true;
        }
        return false;
    }
    std::vector<int> slots(const std::vector<std::string>& ids, bool held_only) const {
        std::vector<int> out;
        for (const std::string& id : ids) {
            if (held_only && !on_ledger(id)) continue;
            out.push_back(slot_of(id));
        }
        return out;
    }

    // The slots the sweep has released since the last look; a release of a running job is the ghost `wrong`.
    void settle() {
        for (int d = 1; d <= kSlots; ++d) {
            if (!id_[d].empty() && !on_ledger(id_[d])) {
                if (truth_[d] == "running") wrong_ = true;
                id_[d].clear();
            }
        }
    }

    void record(const std::string& op, int d, const std::string& says, bool ok) {
        settle();
        std::ostringstream o;
        o << "[op |-> \"" << op << "\", d |-> " << d << ", says |-> \"" << says << "\", ok |-> "
          << walk::boolean(ok) << ", held |-> <<";
        for (int k = 1; k <= kSlots; ++k) o << (k > 1 ? ", " : "") << walk::boolean(!id_[k].empty());
        o << ">>, job |-> <<";
        for (int k = 1; k <= kSlots; ++k) o << (k > 1 ? ", " : "") << "\"" << truth_.at(k) << "\"";
        o << ">>, fresh |-> " << seq(slots(sweeper_->fresh(), false)) << ", order |-> "
          << seq(slots(sweeper_->asked_order(), false)) << ", phase |-> \"" << sweep_phase_name(sweeper_->phase())
          << "\", todo |-> " << seq(slots(sweeper_->todo(), true)) << ", unreached |-> {";
        bool first = true;
        for (const std::string& h : sweeper_->unreached()) {
            o << (first ? "" : ", ") << "\"" << h << "\"";
            first = false;
        }
        const auto& a = sweeper_->asking();
        o << "}, ask |-> [d |-> " << (a.has_value() ? slot_of(a->own_id) : 0) << ", live |-> "
          << walk::boolean(sweeper_->asking_live()) << "], wait |-> " << sweeper_->wait_seconds() / kEvery
          << ", before |-> " << sweeper_->before() << ", quiet |-> " << walk::boolean(sweeper_->quiet())
          << ", turn |-> " << walk::boolean(turn_) << ", turns |-> " << turns_ << ", wrong |-> "
          << walk::boolean(wrong_) << "]";
        rows_.push_back(o.str());
        ++kinds_[op];
    }

    std::string new_job() {
        char buf[17];
        std::snprintf(buf, sizeof buf, "%08x%08x", rng_.below(0x7fffffff), ++jobs_made_);
        return buf;
    }

    void kick() {
        if (sweeper_->asking().has_value()) orphans_.push_back(*sweeper_->asking());
        sweeper_->kick(now_);
    }

    static std::string truth_says(const std::string& truth) {
        if (truth == "running") return "running";
        if (truth == "unknown") return "unknown";
        return "exit";
    }

    bool answer() {
        const SweepAsk a = *sweeper_->asking();
        const bool live = sweeper_->asking_live();
        const int d = slot_of(a.own_id);
        std::string says;
        static const char* const kAll[] = {"exit", "running", "unknown", "unreached"};
        if (live) {
            says = rng_.below(4) == 0 ? "unreached" : truth_says(truth_[d]);
        } else {
            says = kAll[rng_.below(4)];
        }
        const bool refuse = rng_.below(5) == 0;
        store_.fail_removes = refuse ? 1 : 0;
        MachineAnswer m;
        m.says = says == "exit" ? MachineSays::exited
               : says == "running" ? MachineSays::running
               : says == "unknown" ? MachineSays::unknown : MachineSays::unreached;
        if (m.says == MachineSays::exited) m.exit = truth_[d] == "killed" ? "killed" : "0";
        if (!sweeper_->answer(a.ticket, m, now_)) return fail("the ask under way's answer was refused");
        const bool ok = !(refuse && store_.fail_removes == 0);
        store_.fail_removes = 0;
        record("answer", d, says, ok);
        return true;
    }

    bool step() {
        std::vector<std::string> can;
        const SweepPhase phase = sweeper_->phase();
        if (!turn_) can.push_back("turnstart");
        if (turn_) can.push_back("turnend");
        if (phase == SweepPhase::waiting) {
            can.push_back("due");
            can.push_back("early");
        }
        if (sweeper_->asking().has_value()) {
            can.push_back("answer");
            can.push_back("answer");
            can.push_back("answer");
        }
        if (!orphans_.empty()) can.push_back("stale");
        for (int d = 1; d <= kSlots; ++d) {
            if (turn_ && id_[d].empty()) can.push_back("declare");
            if (!id_[d].empty()) can.push_back("ownrelease");
            if (!id_[d].empty() && truth_[d] != "unknown") can.push_back("jobends");
        }
        const std::string op = can[rng_.below(static_cast<unsigned>(can.size()))];
        if (op == "turnstart" || op == "turnend") {
            turn_ = op == "turnstart";
            if (turn_) ++turns_;
            kick();
            record(op, 0, "exit", true);
        } else if (op == "due") {
            now_ = sweeper_->due();
            if (!sweeper_->tick(now_)) return fail("a due sweep did not start");
            record(op, 0, "exit", true);
        } else if (op == "early") {
            // The clock moves on, short of the due time (a sweep ends at now_, so its due time is past now_).
            const std::int64_t short_of = sweeper_->due() - 1 - static_cast<std::int64_t>(rng_.below(300));
            if (short_of > now_) now_ = short_of;
            if (now_ >= sweeper_->due()) return fail("the clock is past a sweep not yet run");
            if (sweeper_->tick(now_)) return fail("a sweep started before it was due");
            record(op, 0, "exit", true);
        } else if (op == "answer") {
            return answer();
        } else if (op == "stale") {
            const std::size_t k = rng_.below(static_cast<unsigned>(orphans_.size()));
            const SweepAsk old = orphans_[k];
            orphans_.erase(orphans_.begin() + static_cast<std::ptrdiff_t>(k));
            static const MachineSays kAll[] = {MachineSays::exited, MachineSays::running, MachineSays::unknown,
                                               MachineSays::unreached};
            const bool taken = sweeper_->answer(old.ticket, MachineAnswer{kAll[rng_.below(4)], "0"}, now_);
            if (taken) return fail("a stale answer was taken as the ask under way's");
            record(op, 0, "exit", true);
        } else {
            std::vector<int> ds;
            for (int d = 1; d <= kSlots; ++d) {
                if (op == "declare" && turn_ && id_[d].empty()) ds.push_back(d);
                if (op == "ownrelease" && !id_[d].empty()) ds.push_back(d);
                if (op == "jobends" && !id_[d].empty() && truth_[d] != "unknown") ds.push_back(d);
            }
            const int d = ds[rng_.below(static_cast<unsigned>(ds.size()))];
            if (op == "declare") {
                jobs::OwnedEntry e;
                job_[d] = new_job();
                if (!ledger_.note_ssh_job_started(kOwner, host_of(d), job_[d], "ninja -C build", e).ok()) {
                    return fail("declare");
                }
                id_[d] = e.id;
                slot_by_id_[e.id] = d;
                truth_[d] = "running";
            } else if (op == "ownrelease") {
                const bool ok = rng_.below(2) == 0 ? ledger_.note_ssh_job_finished(kOwner, host_of(d), job_[d]).ok()
                                                   : ledger_.release(kOwner, id_[d]).ok();
                if (!ok) return fail("the AI's own release");
                id_[d].clear();
            } else {
                if (truth_[d] == "running") {
                    static const char* const kEnds[] = {"exited", "killed", "unknown"};
                    truth_[d] = kEnds[rng_.below(3)];
                } else {
                    truth_[d] = "unknown";  // collected over a day ago
                }
            }
            record(op, d, "exit", true);
        }
        return true;
    }

    walk::Random rng_;
    int steps_;
    std::string faulty_;
    jobs::ManualClock clock_;
    jobs::AuditLog audit_{clock_};
    FlakyStore store_;
    jobs::OwnedLedger ledger_{clock_, audit_, &store_};
    std::unique_ptr<JobSweeper> sweeper_;
    std::vector<SweepAsk> sent_, orphans_;
    jobs::OwnedEntry mine_, theirs_;
    std::map<int, std::string> id_, job_, truth_;
    std::map<std::string, int> slot_by_id_;
    std::int64_t now_ = 1000;
    bool turn_ = false;
    int turns_ = 0;
    bool wrong_ = false;
    unsigned jobs_made_ = 0;
    std::vector<std::string> rows_;
    std::map<std::string, int> kinds_;
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "unknown-held" && args.faulty != "stale-acts" &&
        args.faulty != "no-backoff") {
        std::fprintf(stderr, "ssh_job_sweep_walk: unknown fault %s\n", args.faulty.c_str());
        return 2;
    }
    Walk w(args.seed, args.steps, args.faulty);
    bool ok = w.main();
    ok = ok && w.write_trace(args.out);
    return ok ? 0 : 1;
}
