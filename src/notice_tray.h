// The Windows notification's bookkeeping (platform_win.cpp postNotification), apart from the OS so that it runs in tests
// and in a walk (models/NoticeTray.tla). macOS keeps one notification per session in its notification centre and says
// which one the person clicked. Windows gives a program from a source build, with no installer, no Start menu shortcut
// and no AppUserModelID, one reliable way to post one: a balloon on a notification-area icon (Shell_NotifyIcon,
// NIF_INFO), which Windows 10 and 11 show as a toast. An icon has one balloon at a time, and a click on it says only
// "the balloon", not whose. So this keeps what the notification centre keeps for macOS:
//
//   - `outstanding`: the sessions with a notice posted and not withdrawn, oldest first (a session posted again moves to
//     the end). The icon stands exactly while there is one, so the person can still reach them after a balloon fades.
//   - `balloon`: the session whose balloon is up (0: none). A post replaces the balloon; a withdrawal of that session
//     takes it down; the shell's timeout or the person's dismissal ends it.
//
// A click on the balloon is that session's, and a click on the icon the newest outstanding session's; neither is ever a
// withdrawn session's. Each call answers what the shell must do (Change), and nothing else.

#pragma once

#include <cstdint>
#include <vector>

namespace nexus {

// The balloon's dwInfoFlags (NOTIFYICONDATAW): nexus's own icon, large, and with `sound` false NIIF_NOSOUND, so that
// ui_flags.notification_sound off keeps Windows' notification sound quiet as it does macOS's. The values are
// shellapi.h's, here so that the unit test reads them without Windows (platform_win.cpp checks that they match).
inline constexpr std::uint32_t kBalloonUser = 0x4;        // NIIF_USER
inline constexpr std::uint32_t kBalloonNoSound = 0x10;    // NIIF_NOSOUND
inline constexpr std::uint32_t kBalloonLargeIcon = 0x20;  // NIIF_LARGE_ICON
constexpr std::uint32_t balloonFlags(bool sound) {
    return kBalloonUser | kBalloonLargeIcon | (sound ? 0u : kBalloonNoSound);
}

class NoticeTray {
public:
    // What the caller does to the shell, in this order: add the icon, show the balloon of `session` (replacing any),
    // take the balloon down, remove the icon.
    struct Change {
        bool addIcon = false;
        bool showBalloon = false;
        bool clearBalloon = false;
        bool removeIcon = false;
        std::uint64_t session = 0;
    };

    // A notice for `session` (FrameHost::notify): its balloon shows, the icon first if there was none; 0 changes none.
    Change post(std::uint64_t session);
    // `session`'s notice withdrawn (its mark was read somewhere): its balloon goes if it is up, and the icon with the
    // last outstanding notice. A session with none changes nothing.
    Change withdraw(std::uint64_t session);
    // The person clicked the balloon (NIN_BALLOONUSERCLICK): its session, 0 when none is up; the balloon is gone.
    std::uint64_t balloonClicked();
    // The person clicked the icon (NIN_SELECT, NIN_KEYSELECT): the newest outstanding session, 0 with none.
    std::uint64_t iconClicked() const;
    // The shell took the balloon down by itself (NIN_BALLOONTIMEOUT, NIN_BALLOONHIDE).
    void balloonGone() { balloon_ = 0; }

    // Whether the shell holds the icon, as the Changes told it (added again when Explorer restarts: TaskbarCreated).
    bool iconShown() const { return icon_; }
    std::uint64_t balloon() const { return balloon_; }
    const std::vector<std::uint64_t>& outstanding() const { return outstanding_; }

    // For the walk's faulty trays (NoticeTray.tla Fault "stale" and "keepicon"): a withdrawal that leaves the session's
    // balloon up, and one that never removes the icon.
    bool faultKeepBalloon = false;
    bool faultKeepIcon = false;

private:
    std::vector<std::uint64_t> outstanding_;
    std::uint64_t balloon_ = 0;
    bool icon_ = false;     // what the shell holds, as the Changes told it
};

// A post's change with no balloon when the notice shows no banner (notice_look.h: nexus active and
// ui_flags.notification_when_active off): the icon still stands and its click still shows the session, and a balloon
// another session left up is taken down rather than left saying something else. The caller then tells the tray the
// balloon is gone (balloonGone), as the shell's timeout would.
inline NoticeTray::Change withoutBalloon(NoticeTray::Change change, bool banner) {
    if (!banner && change.showBalloon) {
        change.showBalloon = false;
        change.clearBalloon = true;
    }
    return change;
}

} // namespace nexus
