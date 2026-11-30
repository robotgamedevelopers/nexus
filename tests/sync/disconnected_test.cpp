// Unit tests of the "Disconnected" card's notice (src/sync/disconnected.h): when the card shows, that it waits out the
// grace, never blinks while the link stays lost, goes the moment the link is heard, and which tabs it covers. Logic
// only: time is an argument (from 1000 s), and nothing runs. Each test names the plant that turns it red.

#include <cstdint>
#include <cstdio>

#include "sync/disconnected.h"

namespace {

using namespace nexus;
using namespace nexus::sync;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

constexpr std::uint64_t kStart = 1000 * 1000;
constexpr std::uint64_t kFrame = 8;   // about one frame at 120 Hz

// A link that is heard shows nothing, however long. Plant: start Shown.
void heardShowsNothing() {
    DisconnectNotice n;
    for (std::uint64_t t = kStart; t < kStart + 10000; t += kFrame) {
        n.observe(false, t);
        CHECK(!n.shown());
        CHECK(n.state() == NoticeState::Live);
    }
}

// Lost: nothing for the grace, then the card, at the first frame past it. Plant: show at the first lost frame
// (no Grace), or wait twice the grace.
void lostShowsAfterTheGrace() {
    DisconnectNotice n;
    n.observe(false, kStart);
    n.observe(true, kStart + 100);
    CHECK(n.state() == NoticeState::Grace);
    CHECK(!n.shown());
    CHECK(!n.graceOver(kStart + 100 + kDisconnectedGraceMs - 1));
    n.observe(true, kStart + 100 + kDisconnectedGraceMs - 1);
    CHECK(!n.shown());
    CHECK(n.graceOver(kStart + 100 + kDisconnectedGraceMs));
    n.observe(true, kStart + 100 + kDisconnectedGraceMs);
    CHECK(n.shown());
}

// A loss shorter than the grace, as a handover whose new server is heard at once: the card never shows, and the next
// loss waits a whole grace of its own. Plant: keep the first loss's time across a heard frame.
void briefLossShowsNothing() {
    DisconnectNotice n;
    std::uint64_t t = kStart;
    n.observe(true, t);
    for (int i = 0; i < 60; ++i) {
        t += kFrame;
        n.observe(true, t);
        CHECK(!n.shown());
    }
    n.observe(false, t += kFrame);
    CHECK(n.state() == NoticeState::Live);
    t += kDisconnectedGraceMs;
    n.observe(true, t);
    CHECK(!n.shown());
    n.observe(true, t + kDisconnectedGraceMs - 1);
    CHECK(!n.shown());
    n.observe(true, t + kDisconnectedGraceMs);
    CHECK(n.shown());
}

// Once up, the card stays for every frame the link stays lost, a minute of frames: never one frame without it. Plant:
// go back to Grace from Shown (the grace timed again each frame).
void shownNeverBlinks() {
    DisconnectNotice n;
    std::uint64_t t = kStart;
    n.observe(true, t);
    n.observe(true, t += kDisconnectedGraceMs);
    CHECK(n.shown());
    int off = 0;
    for (int i = 0; i < 7500; ++i) {
        n.observe(true, t += kFrame);
        off += !n.shown();
    }
    CHECK(off == 0);
}

// The link heard again clears the card in that same frame, and it comes back only after a new grace. Plant: keep Shown
// on a heard frame.
void heardClearsAtOnce() {
    DisconnectNotice n;
    std::uint64_t t = kStart;
    n.observe(true, t);
    n.observe(true, t += kDisconnectedGraceMs);
    CHECK(n.shown());
    n.observe(false, t += kFrame);
    CHECK(!n.shown());
    CHECK(n.state() == NoticeState::Live);
    n.observe(true, t += kFrame);
    CHECK(!n.shown());
}

// A clock that reads earlier than the loss (none should, but a frame's time is the platform's): never shows early.
// Plant: drop the now >= since guard in graceOver.
void earlierClockNeverShows() {
    DisconnectNotice n;
    n.observe(true, kStart);
    n.observe(true, kStart - 5);
    CHECK(!n.shown());
    CHECK(!n.graceOver(kStart - 5));
}

// Dashboards and AIs show it; terminals never, and a plugin's tab never. Plant: cover every kind.
void covers() {
    CHECK(disconnectCovers(TabKind::Dashboard));
    CHECK(disconnectCovers(TabKind::AI));
    CHECK(!disconnectCovers(TabKind::Terminal));
    CHECK(!disconnectCovers(TabKind::Extension));
}

} // namespace

int main() {
    heardShowsNothing();
    lostShowsAfterTheGrace();
    briefLossShowsNothing();
    shownNeverBlinks();
    heardClearsAtOnce();
    earlierClockNeverShows();
    covers();
    if (failures) {
        std::fprintf(stderr, "disconnected_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("disconnected_test: all passed\n");
    return 0;
}
