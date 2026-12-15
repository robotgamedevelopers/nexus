// The restart wait after a hook's inbox refuses a delivery (BusListeners::refusedRetryAfter): 1 s for the first refusal
// in a row, doubling for each next, up to 32 s, and never past the cap the policy gives. A value of the schedule, so no
// clock, hook or process is involved.
#include "server/bus_listener.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>

#define CHECK(c) do { if (!(c)) { std::fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #c); std::exit(1); } } while (0)

int main() {
    using namespace std::chrono_literals;
    using nexus::server::BusListeners;
    const auto cap = 30s;
    CHECK(BusListeners::refusedRetryAfter(1, cap) == 1s);
    CHECK(BusListeners::refusedRetryAfter(2, cap) == 2s);
    CHECK(BusListeners::refusedRetryAfter(3, cap) == 4s);
    CHECK(BusListeners::refusedRetryAfter(4, cap) == 8s);
    CHECK(BusListeners::refusedRetryAfter(5, cap) == 16s);
    CHECK(BusListeners::refusedRetryAfter(6, cap) == 30s);      // 32 s, cut to the cap
    CHECK(BusListeners::refusedRetryAfter(60, cap) == 30s);
    CHECK(BusListeners::refusedRetryAfter(3, 3s) == 3s);
    CHECK(BusListeners::refusedRetryAfter(0, cap) == 1s);       // never a shift by a negative count
    std::puts("ok");
    return 0;
}
