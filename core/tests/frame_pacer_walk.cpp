// Model walk binding nexus::core::window::FramePacer to core/models/FramePacerTrace.tla: a seeded run of the display's
// ticks, the loop's asks and the window's answers (right, late, for frames never asked for), the machine's own state
// written after every step. --faulty-drop plants a tick forgotten while a frame is in flight, which TLC rejects.
#include <cstdint>
#include <string>
#include <vector>

#include "walk.h"
#include "window/frame_pacer.h"

int main(int argc, char** argv) {
    using nexus::core::window::FramePacer;
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    const bool f_drop = args.faulty == "drop";
    if (!args.faulty.empty() && !f_drop) return 2;

    FramePacer pacer(5'000'000'000ull);
    std::vector<std::string> records;
    std::uint64_t frame = 0, now = 1;
    bool faulted = false;
    const auto emit = [&](const char* op, std::uint64_t answered, const char* kind, bool due) {
        records.push_back(std::string("[op |-> \"") + op + "\", answered |-> " + std::to_string(answered) + ", kind |-> \"" +
                          kind + "\", due |-> " + walk::boolean(due) + ", inFlight |-> " +
                          std::to_string(pacer.in_flight()) + ", hasSurface |-> " + walk::boolean(pacer.has_surface()) + "]");
    };
    emit("init", 0, "none", pacer.due());
    walk::Random rng(args.seed);
    while (static_cast<int>(records.size()) - 1 < args.steps || (f_drop && !faulted)) {
        now += rng.below(20'000'000);
        const unsigned pick = rng.below(10);
        if (pick < 3) {
            const bool before = pacer.due();
            pacer.display_ticked(now + 16'000'000);
            const bool drop = f_drop && !faulted && pacer.in_flight() != 0 && !before;
            faulted = faulted || drop;
            emit("tick", 0, "none", drop ? false : pacer.due());
            if (drop) break;
        } else if (pick < 6 && frame < 999) {
            std::uint64_t present = 0;
            const bool was_due = pacer.due(), was_free = pacer.in_flight() == 0;
            if (pacer.take(++frame, now, present) != (was_due && was_free)) return 1;
            emit("take", 0, "none", pacer.due());
        } else if (frame > 0) {
            const std::uint64_t which = pacer.in_flight() != 0 && rng.below(3) != 0 ? pacer.in_flight() : 1 + rng.below(static_cast<unsigned>(frame));
            const bool unchanged = rng.below(2) == 0;
            (void)pacer.answered(which, unchanged ? FramePacer::Answer::unchanged : FramePacer::Answer::surface);
            emit("answer", which, unchanged ? "unchanged" : "surface", pacer.due());
        }
    }
    return walk::write(args.out, "FramePacerTraceData", records, "") ? 0 : 1;
}
