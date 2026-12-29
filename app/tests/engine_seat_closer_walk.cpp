// Seeded trace walk binding app/engine/models/EngineSeatCloser.tla to the real SeatCloser and its thread. Each close
// handed to it waits until the walk lets it go, so every step is taken one at a time; each wait here has a bound.
//
//   app_engine_seat_closer_walk SEED STEPS OUT.tla [--faulty-count]
//
// --faulty-count records one descriptor too few while one is being closed, so Matches must fail (the walk binds).
#include "walk.h"

#if defined(_WIN32)
int main() { return 0; }  // the lane is POSIX's (app/engine/seat_closer.h)
#else
#include "app/engine/seat_closer.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

using nexus::app::engine::SeatCloser;

struct World {
    std::mutex mu;
    std::condition_variable cv;
    std::string cur = "none";  // what is being closed, as the close itself saw it
    int closed = 0;
    int let_go = 0;            // closes the walk has allowed to end

    // Waits until `done`, 10 s at most: past that the lane does not do what the walk expects of it.
    template <class F>
    void wait(const char* what, F done) {
        std::unique_lock<std::mutex> lock(mu);
        if (!cv.wait_for(lock, std::chrono::seconds(10), done)) {
            std::fprintf(stderr, "walk: %s did not happen\n", what);
            std::exit(1);
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    walk::Random rnd(args.seed);
    const auto lane = std::make_shared<SeatCloser>();
    const auto w = std::make_shared<World>();
    std::vector<std::string> records;
    std::deque<std::string> line;  // what the walk handed over and is not taken yet
    std::string cur = "none";
    int closed = 0, n_two_kinds = 0, n_ends = 0, n_behind = 0;

    const auto emit = [&](const char* op, const std::string& k, int n) {
        std::size_t passed = lane->passed();
        if (args.faulty == "count" && cur == "passed" && passed > 0) --passed;
        records.push_back(std::string("[op |-> \"") + op + "\", k |-> \"" + k + "\", n |-> " + std::to_string(n) +
                          ", passed |-> " + std::to_string(passed) + ", own |-> " + std::to_string(lane->own()) +
                          ", cur |-> \"" + cur + "\", closed |-> " + std::to_string(closed) + "]");
    };
    // The lane takes the oldest: seen by the close itself.
    const auto take = [&] {
        const std::string next = line.front();
        w->wait("the next close", [&] { return w->cur == next; });
        line.pop_front();
        cur = next;
        emit("take", next, 1);
    };

    emit("init", "own", 0);
    while (static_cast<int>(records.size()) <= args.steps) {
        const bool idle = cur == "none";
        if (idle || (line.size() < 6u && rnd.below(2) == 0)) {
            const bool pass = lane->passed() == 0 && rnd.below(2) == 0;  // as the endpoint: none while one is not closed
            const std::string k = pass ? "passed" : "own";
            const int n = 1 + static_cast<int>(rnd.below(3));
            if (!line.empty() && line.back() != k) ++n_two_kinds;
            if (!idle) ++n_behind;
            // Handed over one by one, as the endpoint does. The first may be taken before the last is there, so a line is
            // only begun with one; what joins it waits behind a close that is not let go.
            const int now = idle ? 1 : n;
            for (int i = 0; i < now; ++i) {
                line.push_back(k);
                lane->hand(pass ? SeatCloser::Kind::passed : SeatCloser::Kind::own, [w, k] {
                    std::unique_lock<std::mutex> lock(w->mu);
                    w->cur = k;
                    const int mine = w->closed + 1;
                    w->cv.notify_all();
                    w->cv.wait(lock, [&] { return w->let_go >= mine; });
                    w->closed = mine;
                    w->cur = "none";
                    w->cv.notify_all();
                });
            }
            emit("hand", k, now);
            if (idle) {
                emit("start", k, 1);
                take();
            }
            continue;
        }
        // Let the close that waits end, and see the lane count it.
        const std::size_t before = lane->passed() + lane->own();
        {
            std::lock_guard<std::mutex> lock(w->mu);
            ++w->let_go;
            w->cv.notify_all();
        }
        w->wait("the end of a close", [&] { return w->closed == closed + 1; });
        for (int i = 0; i < 10000 && lane->passed() + lane->own() == before; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));  // counted a moment after the close returned
        }
        ++closed;
        cur = "none";
        emit("finish", "own", 1);
        if (!line.empty()) {
            take();
        } else {
            emit("end", "own", 1);
            ++n_ends;
        }
    }
    {   // Whatever still waits is let go, so the thread ends with the walk.
        std::lock_guard<std::mutex> lock(w->mu);
        w->let_go = 1 << 20;
        w->cv.notify_all();
    }
    for (int i = 0; i < 10000 && lane->passed() + lane->own() > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::fprintf(stderr, "walk: both kinds in one line %d, handed over behind a waiting close %d, the thread ended and began again %d\n",
                 n_two_kinds, n_behind, n_ends);
    if (n_two_kinds == 0 || n_behind == 0 || n_ends < 2) {
        std::fprintf(stderr, "walk: this seed did not reach all of that; choose another\n");
        return 1;
    }
    return walk::write(args.out, "EngineSeatCloserTraceData", records, "") ? 0 : 1;
}
#endif
