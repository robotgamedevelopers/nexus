// Unit tests of nexus::NoticeTray (src/notice_tray.h): the Windows notification's bookkeeping, what each post,
// withdrawal and click asks of the shell and which session a click is. A stand-in shell applies the Changes as
// platform_win.cpp does. Logic only: no window, no time, no OS. Each test names the plant that turns it red.

#include "notice_look.h"
#include "notice_tray.h"

#include <cstdint>
#include <cstdio>
#include <vector>

namespace {

using nexus::NoticeTray;

int failures = 0;

void check(bool ok, const char* what, int line) {
    if (!ok) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, what);
        ++failures;
    }
}

#define CHECK(x) check((x), #x, __LINE__)

// The shell, as platform_win.cpp drives it: an icon, and the balloon on it.
struct Shell {
    bool icon = false;
    std::uint64_t balloon = 0;
    int adds = 0;

    void apply(const NoticeTray::Change& c) {
        if (c.addIcon) {
            CHECK(!icon);   // never added twice
            icon = true;
            ++adds;
        }
        if (c.showBalloon) {
            CHECK(icon);    // a balloon needs its icon
            balloon = c.session;
        }
        if (c.clearBalloon) balloon = 0;
        if (c.removeIcon) {
            icon = false;
            balloon = 0;
        }
    }
};

// A post adds the icon once and shows that session's balloon; a second session's post replaces it. Plant: addIcon on
// every post (CHECK in Shell), or balloon_ left at the first session.
void postShowsLatest() {
    NoticeTray tray;
    Shell shell;
    shell.apply(tray.post(7));
    CHECK(shell.icon && shell.balloon == 7 && shell.adds == 1);
    shell.apply(tray.post(9));
    CHECK(shell.balloon == 9 && shell.adds == 1);
    CHECK(tray.balloon() == 9);
    CHECK((tray.outstanding() == std::vector<std::uint64_t>{7, 9}));
    // Session 0 is no session.
    const auto none = tray.post(0);
    CHECK(!none.addIcon && !none.showBalloon);
    CHECK(tray.outstanding().size() == 2);
}

// A session posted again moves to the newest place, once. Plant: push_back without the erase.
void repostMoves() {
    NoticeTray tray;
    tray.post(1);
    tray.post(2);
    tray.post(1);
    CHECK((tray.outstanding() == std::vector<std::uint64_t>{2, 1}));
    CHECK(tray.iconClicked() == 1);
}

// Withdrawing the session whose balloon is up takes the balloon down; withdrawing the last takes the icon. Plant:
// faultKeepBalloon or faultKeepIcon (below), or the clear skipped.
void withdrawClears() {
    NoticeTray tray;
    Shell shell;
    shell.apply(tray.post(1));
    shell.apply(tray.post(2));
    shell.apply(tray.withdraw(2));
    CHECK(shell.icon && shell.balloon == 0);
    CHECK(tray.balloonClicked() == 0);     // a stale click opens nothing
    shell.apply(tray.withdraw(1));
    CHECK(!shell.icon && !tray.iconShown());
    CHECK(tray.iconClicked() == 0);
}

// Withdrawing another session leaves the balloon up; withdrawing one with no notice changes nothing.
void withdrawOtherKeeps() {
    NoticeTray tray;
    Shell shell;
    shell.apply(tray.post(1));
    shell.apply(tray.post(2));
    shell.apply(tray.withdraw(1));
    CHECK(shell.icon && shell.balloon == 2);
    const auto none = tray.withdraw(5);
    CHECK(!none.clearBalloon && !none.removeIcon && none.session == 0);
    CHECK(tray.balloonClicked() == 2);
}

// A balloon click is its session once; after the shell's timeout it is nothing, and the icon still reaches the newest.
// Plant: balloonClicked not clearing, or balloonGone a no-op.
void clicks() {
    NoticeTray tray;
    tray.post(3);
    tray.post(4);
    CHECK(tray.balloonClicked() == 4);
    CHECK(tray.balloonClicked() == 0);
    tray.post(3);
    tray.balloonGone();
    CHECK(tray.balloonClicked() == 0);
    CHECK(tray.iconClicked() == 3);
}

// The faulty trays the walk uses really are faulty.
void faults() {
    NoticeTray stale;
    stale.faultKeepBalloon = true;
    stale.post(1);
    stale.post(2);
    stale.withdraw(2);
    CHECK(stale.balloon() == 2);
    NoticeTray keep;
    keep.faultKeepIcon = true;
    keep.post(1);
    keep.withdraw(1);
    CHECK(keep.iconShown());
}

} // namespace

// The balloon's flags (platform_win.cpp apply): nexus's large icon always, and NIIF_NOSOUND exactly when
// ui_flags.notification_sound is off, so that Windows' notification sound follows the flag as macOS's does.
void balloonSound() {
    using namespace nexus;
    CHECK(balloonFlags(true) == (kBalloonUser | kBalloonLargeIcon));
    CHECK((balloonFlags(true) & kBalloonNoSound) == 0);
    CHECK(balloonFlags(false) == (kBalloonUser | kBalloonLargeIcon | kBalloonNoSound));
    CHECK(kBalloonUser == 0x4 && kBalloonNoSound == 0x10 && kBalloonLargeIcon == 0x20);   // shellapi.h's NIIF_*
}

// ui_flags.notification_when_active (notice_look.h), the one decision of every platform: off while nexus is active, no
// banner and no sound; otherwise the banner, with the sound as notification_sound says.
void noticeLookDecides() {
    using nexus::noticeLook;
    CHECK(!noticeLook(true, false, true).banner && !noticeLook(true, false, true).sound);
    CHECK(noticeLook(true, false, false).banner && noticeLook(true, false, false).sound);
    CHECK(noticeLook(true, true, true).banner && noticeLook(true, true, true).sound);
    CHECK(noticeLook(false, true, false).banner && !noticeLook(false, true, false).sound);
}

// Windows with no banner: the post's icon stands, its balloon is not shown, and one another session left up comes down;
// the tray, told the balloon is gone, gives a click on the icon to the newest session.
void noBalloonWhenActive() {
    nexus::NoticeTray tray;
    tray.post(1);       // a balloon up for session 1
    auto change = nexus::withoutBalloon(tray.post(2), false);
    CHECK(!change.showBalloon && change.clearBalloon && !change.removeIcon);
    tray.balloonGone();
    CHECK(tray.iconShown() && tray.balloon() == 0 && tray.iconClicked() == 2);
    nexus::NoticeTray fresh;
    change = nexus::withoutBalloon(fresh.post(3), false);
    CHECK(change.addIcon && !change.showBalloon);
    change = nexus::withoutBalloon(fresh.post(4), true);
    CHECK(change.showBalloon && !change.clearBalloon);
}

int main() {
    noticeLookDecides();
    noBalloonWhenActive();
    balloonSound();
    postShowsLatest();
    repostMoves();
    withdrawClears();
    withdrawOtherKeeps();
    clicks();
    faults();
    if (failures == 0) std::printf("notice_tray: all passed\n");
    return failures == 0 ? 0 : 1;
}
