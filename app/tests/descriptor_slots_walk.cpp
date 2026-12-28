// Trace walk for engine/models/DescriptorSlots.tla: a seeded walk over the real AsyncJobCoordinator (its manual
// executor: no threads, no time, no sockets) with three AIs and three slots. After every step it records what the
// coordinator says of each job: started, waiting or gone. DescriptorSlotsTrace.tla checks each record is one step of
// the model and that the model's state is the recorded one. The walk fails if a case the model names was never met.
// --faulty-stuck: reports a job that started out of the wait as still waiting, so the check must fail.
#include "app/engine/async_jobs.h"
#include "walk.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "stuck") {
        std::fprintf(stderr, "unknown fault kind: %s\n", args.faulty.c_str());
        return 2;
    }
    constexpr std::uint64_t kMaxJobs = 60;  // DescriptorSlotsTrace.cfg
    const char* const kAis[3] = {"ada", "emma", "ivy"};
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    coord.set_descriptor_slots(3);
    const engine::AsyncConnectionTag conn = coord.open_connection(1);
    walk::Random rnd(args.seed);
    std::uint64_t jobs = 0;
    bool fault_done = false;
    std::vector<std::string> before(kMaxJobs + 1, "unused");
    std::vector<std::string> records;
    int promoted = 0, waited = 0, dropped = 0, kept_slot = 0, left_free = 0, took_last = 0, given_to_none = 0;

    const auto state = [&](std::uint64_t j) -> std::string {
        if (j > jobs) return "unused";
        const auto s = coord.snapshot_job(j);
        if (!s) return "gone";
        if (s->waiting) return "waiting";
        return s->worker_active ? "started" : "gone";
    };
    const auto record = [&](const char* op, const char* ai, std::uint64_t job) {
        std::string st;
        for (std::uint64_t j = 1; j <= kMaxJobs; ++j) {
            std::string now = state(j);
            if (before[j] == "waiting" && now == "started") {
                ++promoted;
                if (args.faulty == "stuck" && !fault_done) {
                    now = "waiting";
                    fault_done = true;
                }
            }
            if (before[j] == "unused" && now == "waiting") ++waited;
            before[j] = now;
            st += (j > 1 ? ", \"" : "\"") + now + "\"";
        }
        records.push_back(std::string("[op |-> \"") + op + "\", ai |-> \"" + ai + "\", job |-> " + std::to_string(job) +
                          ", st |-> <<" + st + ">>]");
    };
    record("start", "ada", 1);
    const auto in = [&](const char* want) {
        std::vector<std::uint64_t> out;
        for (std::uint64_t j = 1; j <= jobs; ++j) {
            if (state(j) == want) out.push_back(j);
        }
        return out;
    };
    for (int step = 0; step < args.steps; ++step) {
        const auto started = in("started");
        const auto waiting = in("waiting");
        const unsigned pick = rnd.below(10);
        if (jobs < kMaxJobs && (started.empty() || pick < 5)) {
            // One AI asks more often than the others: its calls must not hold up theirs.
            const unsigned who = rnd.below(5);
            const char* ai = who < 3 ? kAis[1] : kAis[who == 3 ? 0 : 2];
            engine::AsyncJobSpec spec;
            spec.ai_name = ai;
            spec.conn = conn;
            spec.tool_name = "nexus_mail";
            spec.holds_descriptor = true;
            spec.work = [](const std::atomic<bool>&) { return std::string("done"); };
            std::uint64_t id = 0;
            if (!coord.submit(std::move(spec), &id).ok() || id != jobs + 1) {
                std::fprintf(stderr, "walk: submit refused\n");
                return 1;
            }
            jobs = id;
            if (started.size() == 2) ++(state(id) == "waiting" ? left_free : took_last);  // one slot free: whose?
            record("submit", ai, id);
        } else if (!waiting.empty() && pick < 7) {
            const std::uint64_t j = waiting[rnd.below(static_cast<unsigned>(waiting.size()))];
            if (!coord.cancel_job(j)) return 1;
            ++dropped;
            record("drop", "ada", j);
        } else if (!started.empty()) {
            const std::uint64_t j = started[rnd.below(static_cast<unsigned>(started.size()))];
            // A started job that is cancelled keeps its slot until its worker is done: no step of the model.
            if (pick == 9) {
                const auto held = coord.snapshot_job(j);
                if (held && held->state == engine::AsyncJobState::running && coord.cancel_job(j)) {
                    ++kept_slot;
                    if (state(j) != "started") {
                        std::fprintf(stderr, "walk: a cancelled job lost its slot before its worker was done\n");
                        return 1;
                    }
                }
            }
            if (!coord.finish_manual_worker(j)) return 1;
            // The slot that came back is the kept one, and only AIs with one running wait: it stays free.
            if (started.size() == 3 && !waiting.empty() && in("started").size() == 2) ++given_to_none;
            record("finish", "ada", j);
        } else {
            break;
        }
    }
    if (promoted == 0 || waited == 0 || dropped == 0 || kept_slot == 0 || left_free == 0 || took_last == 0 || given_to_none == 0) {
        std::fprintf(stderr, "walk: a case was never met: promoted %d, waited %d, dropped %d, kept its slot %d, "
                     "the last slot left %d, taken %d, given back to none %d\n",
                     promoted, waited, dropped, kept_slot, left_free, took_last, given_to_none);
        return 1;
    }
    if (!args.faulty.empty() && !fault_done) return 1;
    coord.shutdown();
    return walk::write(args.out, "DescriptorSlotsTraceData", records, "") ? 0 : 1;
}
