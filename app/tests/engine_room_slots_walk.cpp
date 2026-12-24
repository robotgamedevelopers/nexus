// Seeded trace walk binding app/engine/models/AsyncRoomSlots.tla to the real AsyncJobCoordinator (manual executor: no
// thread, clock or socket): three AIs with two workers each share two descriptor slots, and submit plain jobs and ones
// that need a slot, which finish or are cancelled wherever they are. After each step it records every job's state and
// what the coordinator says it holds.
//
//   app_engine_room_slots_walk SEED STEPS OUT.tla [--faulty-slot]
//
// --faulty-slot records one held slot as free, so the trace must be refused (the walk binds).
#include "app/engine/async_jobs.h"
#include "walk.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;

namespace {
constexpr std::uint64_t kMaxJobs = 40;
const std::array<const char*, 3> kAis{{"emma", "rowan", "stella"}};
}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    engine::AsyncJobCoordinator coord(/*manual_executor=*/true);
    coord.set_max_workers_for_test(2);
    coord.set_descriptor_slots(2);
    const auto conn = coord.open_connection(1);
    std::uint64_t submitted = 0;
    bool faulted = false;
    int queued_seen = 0, waiting_seen = 0;
    std::vector<std::string> records;

    const auto state = [&](std::uint64_t j) -> std::string {
        if (j > submitted) return "unused";
        const auto s = coord.snapshot_job(j);
        if (!s) return "done";
        if (s->worker_active) return "running";  // a cancelled one keeps its worker and slot until its work returns
        if (s->state != engine::AsyncJobState::queued) return "done";
        return s->waiting ? "waiting" : "queued";
    };
    const auto record = [&](const char* op, const char* ai, bool needs, std::uint64_t job) {
        std::string st, worker, slot;
        for (std::uint64_t j = 1; j <= kMaxJobs; ++j) {
            const char* sep = j == 1 ? "" : ", ";
            const std::string now = state(j);
            const auto s = j <= submitted ? coord.snapshot_job(j) : std::nullopt;
            bool has_slot = s && s->holds_slot;
            if (args.faulty == "slot" && has_slot && !faulted) {
                has_slot = false;
                faulted = true;
            }
            queued_seen += now == "queued" ? 1 : 0;
            waiting_seen += now == "waiting" ? 1 : 0;
            st += sep + ("\"" + now + "\"");
            worker += sep + walk::boolean(s && s->holds_worker);
            slot += sep + walk::boolean(has_slot);
        }
        records.push_back(std::string("[op |-> \"") + op + "\", ai |-> \"" + ai + "\", needs |-> " + walk::boolean(needs) +
                          ", job |-> " + std::to_string(job) + ", n |-> " + std::to_string(submitted) + ", st |-> <<" + st +
                          ">>, worker |-> <<" + worker + ">>, slot |-> <<" + slot + ">>]");
    };

    record("init", kAis[0], false, 1);
    walk::Random rnd(args.seed);
    while (static_cast<int>(records.size()) <= args.steps) {
        std::vector<std::uint64_t> live;
        for (std::uint64_t j = 1; j <= submitted; ++j)
            if (state(j) != "done") live.push_back(j);
        if (submitted < kMaxJobs && (live.empty() || rnd.below(5) < 3)) {
            const char* ai = kAis[rnd.below(8) < 5 ? 0 : 1 + rnd.below(2)];  // emma asks for most
            const bool needs = rnd.below(3) != 0;
            engine::AsyncJobSpec spec;
            spec.ai_name = ai;
            spec.conn = conn;
            spec.tool_name = "t";
            spec.holds_descriptor = needs;
            spec.work = [](const std::atomic<bool>&) { return std::string("x"); };
            std::uint64_t id = 0;
            if (!coord.submit(std::move(spec), &id).ok() || id != submitted + 1) {
                std::fprintf(stderr, "engine_room_slots_walk: submit refused\n");
                return 1;
            }
            submitted = id;
            record("submit", ai, needs, id);
            continue;
        }
        if (live.empty()) break;
        const std::uint64_t j = live[rnd.below(static_cast<unsigned>(live.size()))];
        if (!(state(j) == "running" ? coord.finish_manual_worker(j) : coord.cancel_job(j))) {
            std::fprintf(stderr, "engine_room_slots_walk: job %llu would not end\n", static_cast<unsigned long long>(j));
            return 1;
        }
        record("end", kAis[0], false, j);
    }
    if (queued_seen == 0 || waiting_seen == 0) {
        std::fprintf(stderr, "engine_room_slots_walk: queued %d waiting %d: the walk never met both\n", queued_seen, waiting_seen);
        return 1;
    }
    return walk::write(args.out, "AsyncRoomSlotsTraceData", records, "") ? 0 : 1;
}
