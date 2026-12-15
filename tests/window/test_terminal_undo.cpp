// Unit tests of undo close for terminal tabs, the pure part (src/terminal_undo.h ClosedTerminals): which closed
// terminal Command-Shift-T brings back, and when a kept shell ends. Time is an argument: no clock, no shell, no file.

#include <cstdio>
#include <vector>

#include "terminal_undo.h"

namespace {

using namespace nexus;
using Ids = std::vector<std::size_t>;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

ClosedTerminal closed(std::size_t id, double at, std::size_t slot = 0) {
    return ClosedTerminal{id, "terminals", slot, at};
}

// The newest closed comes back first, with the place it stood in; then the one before; then none.
void newestComesBackFirst() {
    ClosedTerminals k;
    CHECK(!k.takeNewest());
    CHECK(k.keep(closed(3, 10, 1), 16).empty());
    CHECK(k.keep(closed(5, 20, 0), 16).empty());
    auto c = k.takeNewest();
    CHECK(c && c->id == 5 && c->slot == 0 && c->group == "terminals");
    c = k.takeNewest();
    CHECK(c && c->id == 3 && c->slot == 1 && c->closedAt == 10);
    CHECK(!k.takeNewest() && k.empty());
}

// A shell is kept for the grace and no longer: at closedAt + grace it ends, the oldest first; before, nothing ends.
void theGraceEndsEachShellOnTime() {
    ClosedTerminals k;
    k.keep(closed(1, 100), 16);
    k.keep(closed(2, 400), 16);
    CHECK(k.expire(100, 600).empty());
    CHECK(k.expire(699.9, 600).empty());
    CHECK(k.expire(700, 600) == Ids{1});
    CHECK(k.ids() == Ids{2});
    CHECK(k.expire(999, 600).empty());
    CHECK(k.expire(1000, 600) == Ids{2});
    CHECK(k.empty());
    // A clock that went back ends none early.
    k.keep(closed(7, 50), 16);
    CHECK(k.expire(10, 600).empty() && k.ids() == Ids{7});
}

// A grace of 0 (undo close turned off) ends every kept shell at once.
void noGraceEndsEveryShell() {
    ClosedTerminals k;
    k.keep(closed(1, 100), 16);
    k.keep(closed(2, 100), 16);
    CHECK(k.expire(100, 0) == (Ids{1, 2}));
    CHECK(k.empty());
}

// Past `most` kept, a close ends the oldest kept shell at once; with none to keep, the one closed.
void thePastTheMostEndsTheOldest() {
    constexpr std::size_t kMost = 16;
    ClosedTerminals k;
    for (std::size_t i = 0; i < kMost; ++i) CHECK(k.keep(closed(i, double(i)), kMost).empty());
    CHECK(k.keep(closed(100, 100), kMost) == Ids{0});
    CHECK(k.size() == kMost);
    CHECK(k.ids().front() == 1 && k.ids().back() == 100);
    CHECK(k.keep(closed(101, 101), 2) == (Ids{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}));
    CHECK(k.ids() == (Ids{100, 101}));
    ClosedTerminals none;
    CHECK(none.keep(closed(7, 1), 0) == Ids{7} && none.empty());
}

// A shell that ended on its own while kept leaves the list, wherever it stood; the rest keep their order.
void anEndedShellLeaves() {
    ClosedTerminals k;
    k.keep(closed(1, 1), 16);
    k.keep(closed(2, 2), 16);
    k.keep(closed(3, 3), 16);
    CHECK(k.remove(2));
    CHECK(!k.remove(2));
    CHECK(k.ids() == (Ids{1, 3}));
    CHECK(k.takeNewest()->id == 3);
}

} // namespace

int main() {
    newestComesBackFirst();
    theGraceEndsEachShellOnTime();
    noGraceEndsEveryShell();
    thePastTheMostEndsTheOldest();
    anEndedShellLeaves();
    if (failures != 0) {
        std::fprintf(stderr, "%d failed\n", failures);
        return 1;
    }
    std::printf("terminal_undo: all passed\n");
    return 0;
}
