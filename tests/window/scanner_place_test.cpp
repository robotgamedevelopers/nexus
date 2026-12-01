// Where the scanner stands among an AI tab's last bubbles, and its glide between spots (src/scanner_place.h; Glenn,
// 2026-12-01: "can we try a visualization where the AI cursor (knight rider) is above the text bubbles I just
// posted?"). Pure logic: time and the measured places are arguments, no clock, no files, no network.

#include <cmath>
#include <cstdio>
#include <optional>
#include <vector>

#include "scanner_place.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using nexus::ScannerGlide;
using nexus::ScannerSpot;
using nexus::TailItem;

// Above the queued prompts only while the setting is on and the server holds some; at the end otherwise.
void aboveOnlyWithPromptsQueued() {
    CHECK(nexus::scannerSpot(true, 0) == ScannerSpot::End);
    CHECK(nexus::scannerSpot(true, 1) == ScannerSpot::AboveUnread);
    CHECK(nexus::scannerSpot(true, 5) == ScannerSpot::AboveUnread);
    CHECK(nexus::scannerSpot(false, 0) == ScannerSpot::End);
    CHECK(nexus::scannerSpot(false, 3) == ScannerSpot::End);
}

// With N prompts queued the scanner stands above all of them, and they keep their order; the sending and held bubbles
// stay after the queued ones, below it too. Off (or none queued) it stands last, as it always did.
void queuedStandBelowTheScannerInOrder() {
    using T = TailItem;
    CHECK(nexus::tailOrder(ScannerSpot::AboveUnread, 2, 0, false) == (std::vector{T::Scanner, T::Queued, T::Queued}));
    CHECK(nexus::tailOrder(ScannerSpot::AboveUnread, 3, 1, true) ==
          (std::vector{T::Scanner, T::Queued, T::Queued, T::Queued, T::Sending, T::Held}));
    CHECK(nexus::tailOrder(ScannerSpot::End, 2, 1, true) ==
          (std::vector{T::Queued, T::Queued, T::Sending, T::Held, T::Scanner}));
    CHECK(nexus::tailOrder(ScannerSpot::End, 0, 0, false) == (std::vector{T::Scanner}));
    // Held alone never moves it: a held message is not the AI's yet.
    CHECK(nexus::tailOrder(nexus::scannerSpot(true, 0), 0, 0, true) == (std::vector{T::Held, T::Scanner}));
    // Whatever the spot, the scanner shows exactly once.
    for (auto spot : {ScannerSpot::End, ScannerSpot::AboveUnread})
        for (std::size_t q = 0; q < 4; ++q) {
            const auto tail = nexus::tailOrder(spot, q, 1, true);
            std::size_t scanners = 0;
            for (auto item : tail) scanners += item == T::Scanner;
            CHECK(scanners == 1);
        }
}

// The glide: at the frame the spot changes the lamps stand where they were last drawn; over the move's time they go to
// where the layout put the spot, eased at both ends; frame by frame at 60 Hz no step is a jump, they only go one way,
// and they arrive exactly.
void glidesFromWhereItWasToItsSpot() {
    ScannerGlide glide;
    glide.settle(ScannerSpot::End);
    const double seconds = 0.2, t0 = 1000;
    CHECK(glide.aim(ScannerSpot::AboveUnread, t0, 12.f, false));
    CHECK(glide.spot == ScannerSpot::AboveUnread);
    CHECK(glide.at(t0, seconds, false, std::nullopt) == 12.f);   // the first frame, not yet laid out at its spot
    CHECK(glide.at(t0, seconds, false, 92.f) == 12.f);
    CHECK(std::abs(glide.at(t0 + seconds / 2, seconds, false, 92.f) - 52.f) < 1e-4);
    CHECK(glide.at(t0 + seconds, seconds, false, 92.f) == 92.f);
    CHECK(!glide.gliding(t0 + seconds, seconds, false) && glide.gliding(t0 + seconds / 2, seconds, false));
    // The largest step of a smoothstep over distance d in n frames is 1.5 d / n.
    const float d = 80;
    const int frames = 12;
    float before = 12;
    for (int f = 1; f <= frames + 2; ++f) {
        const float now = glide.at(t0 + f / 60.0, seconds, false, 92.f);
        CHECK(now >= before);
        CHECK(now - before <= 1.5f * d / frames + 1e-3f);
        before = now;
    }
    CHECK(before == 92.f);
    // Back down past the bubbles the AI took: the same, the other way.
    CHECK(glide.aim(ScannerSpot::End, t0 + 1, 92.f, false));
    CHECK(glide.at(t0 + 1, seconds, false, 4.f) == 92.f);
    before = 92;
    for (int f = 1; f <= frames + 2; ++f) {
        const float now = glide.at(t0 + 1 + f / 60.0, seconds, false, 4.f);
        CHECK(now <= before);
        CHECK(before - now <= 1.5f * (92 - 4) / frames + 1e-3f);
        before = now;
    }
    CHECK(before == 4.f);
}

// The spot changing again mid-glide starts the new glide from where the lamps are: no jump either way.
void aMoveMidGlideStartsWhereTheLampsAre() {
    ScannerGlide glide;
    glide.settle(ScannerSpot::End);
    const double seconds = 0.2, t0 = 50;
    glide.aim(ScannerSpot::AboveUnread, t0, 0.f, false);
    const double t1 = t0 + 0.07;
    const float shown = glide.at(t1, seconds, false, 100.f);
    CHECK(shown > 0 && shown < 100);
    CHECK(glide.aim(ScannerSpot::End, t1, shown, false));
    CHECK(glide.at(t1, seconds, false, 0.f) == shown);
    CHECK(glide.at(t1 + 1.0 / 60, seconds, false, 0.f) < shown);
    CHECK(glide.at(t1 + seconds, seconds, false, 0.f) == 0.f);
}

// Reduced motion: no glide, the lamps at the new spot in the frame it changes. Not known where they were (a tab just
// shown, a new text scale), or a move time of 0: the same.
void noGlideWhenItCannotOrMustNot() {
    ScannerGlide glide;
    glide.settle(ScannerSpot::End);
    CHECK(!glide.aim(ScannerSpot::AboveUnread, 10, 5.f, true));
    CHECK(glide.spot == ScannerSpot::AboveUnread);
    CHECK(!glide.gliding(10, 0.2, true) && glide.at(10, 0.2, true, 70.f) == 70.f);
    CHECK(!glide.aim(ScannerSpot::End, 11, std::nullopt, false));
    CHECK(!glide.gliding(11, 0.2, false) && glide.at(11, 0.2, false, 3.f) == 3.f);
    CHECK(glide.aim(ScannerSpot::AboveUnread, 12, 3.f, false));
    CHECK(!glide.gliding(12, 0, false) && glide.at(12, 0, false, 40.f) == 40.f);
    // The first spot ever drawn is taken at once, and the same spot again starts nothing.
    ScannerGlide fresh;
    CHECK(!fresh.aim(ScannerSpot::AboveUnread, 1, 9.f, false));
    CHECK(!fresh.aim(ScannerSpot::AboveUnread, 2, 9.f, false));
    CHECK(!fresh.gliding(2, 0.2, false));
}

} // namespace

int main() {
    aboveOnlyWithPromptsQueued();
    queuedStandBelowTheScannerInOrder();
    glidesFromWhereItWasToItsSpot();
    aMoveMidGlideStartsWhereTheLampsAre();
    noGlideWhenItCannotOrMustNot();
    if (failures) std::fprintf(stderr, "%d checks failed\n", failures);
    return failures ? 1 : 0;
}
