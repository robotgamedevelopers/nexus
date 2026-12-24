// Trace walk for models/AnswerRoom.tla: a seeded walk over the real RoomQueue with three AIs and a room of 6. After every
// step it records of each call whether it is in, waits or is gone, and what is held. AnswerRoomTrace.tla checks that each
// record is one step of the model and that the model's state is the recorded one. The walk fails if a case the model
// names was never met. --faulty-stuck: reports a call that went in out of the wait as still waiting.
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "app/outbound/answer_room.h"
#include "walk.h"

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "stuck") {
        std::fprintf(stderr, "unknown fault kind: %s\n", args.faulty.c_str());
        return 2;
    }
    constexpr std::uint64_t kMaxCalls = 50;  // AnswerRoomTrace.cfg
    const char* const kAis[3] = {"ada", "emma", "ivy"};
    const std::size_t kSizes[4] = {1, 2, 3, 9};
    nexus::app::outbound::RoomQueue room(6);
    walk::Random rnd(args.seed);
    std::uint64_t calls = 0;
    bool fault_done = false;
    std::vector<std::string> before(kMaxCalls + 1, "unused");
    std::vector<std::string> records;
    int waited = 0, went_in = 0, gave_up = 0, alone = 0, two_at_once = 0, passed_an_older = 0;

    const auto state = [&](std::uint64_t c) -> std::string {
        if (c > calls) return "unused";
        return room.holds(c) ? "in" : room.waits(c) ? "waiting" : "gone";
    };
    const auto record = [&](const char* op, const char* ai, std::size_t size, std::uint64_t call) {
        std::string st;
        int now_in = 0;
        std::uint64_t oldest_waiting = 0;
        for (std::uint64_t c = 1; c <= kMaxCalls; ++c) {
            std::string now = state(c);
            if (now == "waiting" && oldest_waiting == 0) oldest_waiting = c;
            if (before[c] == "waiting" && now == "in") {
                ++now_in;
                if (oldest_waiting != 0) ++passed_an_older;  // its AI's turn, not its age
                if (args.faulty == "stuck" && !fault_done) {
                    now = "waiting";
                    fault_done = true;
                }
            }
            if (before[c] == "unused" && now == "waiting") ++waited;
            before[c] = now;
            st += (c > 1 ? ", \"" : "\"") + now + "\"";
        }
        went_in += now_in;
        if (now_in > 1) ++two_at_once;
        if (room.held() > 6) ++alone;
        records.push_back(std::string("[op |-> \"") + op + "\", ai |-> \"" + ai + "\", size |-> " + std::to_string(size) +
                          ", call |-> " + std::to_string(call) + ", held |-> " + std::to_string(room.held()) +
                          ", st |-> <<" + st + ">>]");
    };
    record("start", "ada", 1, 1);
    for (int step = 0; step < args.steps; ++step) {
        std::vector<std::uint64_t> in, waiting;
        for (std::uint64_t c = 1; c <= calls; ++c) {
            if (room.holds(c)) in.push_back(c);
            else if (room.waits(c)) waiting.push_back(c);
        }
        const unsigned pick = rnd.below(10);
        if (calls < kMaxCalls && (in.empty() || pick < 5)) {
            const unsigned who = rnd.below(5);  // emma asks more often
            const char* ai = who < 3 ? kAis[1] : kAis[who == 3 ? 0 : 2];
            const unsigned what = rnd.below(8);
            const std::size_t size = kSizes[what < 7 ? what % 3 : 3];
            room.ask(++calls, ai, size);
            record("ask", ai, size, calls);
        } else if (!waiting.empty() && pick < 6) {
            const std::uint64_t c = waiting[rnd.below(static_cast<unsigned>(waiting.size()))];
            room.leave(c);
            ++gave_up;
            record("leave", "ada", 1, c);
        } else if (!in.empty()) {
            const std::uint64_t c = in[rnd.below(static_cast<unsigned>(in.size()))];
            room.leave(c);
            record("leave", "ada", 1, c);
        } else {
            break;
        }
    }
    if (waited == 0 || went_in == 0 || gave_up == 0 || alone == 0 || two_at_once == 0 || passed_an_older == 0) {
        std::fprintf(stderr, "walk: a case was never met: waited %d, went in %d, gave up %d, larger than the room %d, "
                             "two at once %d, before an older one %d\n",
                     waited, went_in, gave_up, alone, two_at_once, passed_an_older);
        return 1;
    }
    if (!args.faulty.empty() && !fault_done) return 1;
    return walk::write(args.out, "AnswerRoomTraceData", records, "") ? 0 : 1;
}
