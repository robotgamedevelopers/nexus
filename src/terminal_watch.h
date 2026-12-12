// Synchronization of one terminal's foreground process group between the terminals' background thread (which polls four
// times a second) and the frame thread (which reads the group when the terminal's title changes): models/TerminalWatch.tla.
// Pure logic: no OS, no clock, no locks; PraxTerminals holds its mutex around the shared state and runs system calls
// outside it.

#pragma once

#include <cstdint>
#include <string>

namespace nexus {

struct ForegroundSeen {
    std::uint64_t seq = 0;      // 0 before any observation; rises at each committed observation
    int group = -1;             // foreground process group leader, or -1
    std::string remote;         // remoteLabel of that group's arguments; empty when not ssh
};

struct PollCommit {
    bool changed = false;       // shared took a new foreground observation: wake the window
    bool recheck = false;       // a frame-thread observation committed while the poll ran: poll again
};

// Frame thread, under the lock: copies a newer background observation into the frame thread's `seen`.
void takeForegroundWatch(const ForegroundSeen& shared, ForegroundSeen& seen);

// Whether `seen`'s remote is final for its group: the shell's own group (`shell`, its process id), no group, or an ssh
// session found. Any other group's arguments are read again at each look: its leader may not have exec'd yet (between
// the shell giving it the terminal and its exec it still carries the shell's arguments), or its arguments could not be
// read, and a group whose first read came too early would otherwise never show its session (window_terminal,
// 2026-12-03). A local program in the foreground costs one read of its arguments a poll, and on Windows, whose shell is
// known by its mark rather than its WSL2 process id (foreground.h), so does the shell at its prompt.
bool foregroundSettled(const ForegroundSeen& seen, int shell);

// Frame thread, outside the lock, when the terminal's title changed: whether `group` needs its process arguments read.
bool foregroundNeedsArguments(const ForegroundSeen& seen, int group, int shell);

// Frame thread, under the lock, after reading `group` (and `remote` when foregroundNeedsArguments said so) for a new
// title: records the observation in both `seen` and `shared`. Returns true if `shared` changed while the frame thread
// read `group`, so the background thread should poll again against the new state. Since v1.0.29 the frame thread reads
// no foreground, so the window calls neither this nor foregroundNeedsArguments (models/TerminalWatch.tla still checks
// them); a new title waits for a poll round instead (waitTitle below).
bool commitFrameForeground(ForegroundSeen& shared, ForegroundSeen& seen, int group, std::string remote);

// Background thread, outside the lock: whether a polled `group` differs from `snapshot`, or `snapshot` is not settled
// (foregroundSettled), and needs its arguments read.
bool pollNeedsArguments(const ForegroundSeen& snapshot, int group, int shell);

// Background thread, under the lock, after polling `group` against `snapshot`: commits when `shared` is still at
// `snapshot.seq` and the group or its remote changed; asks for a recheck without overwriting `shared` when
// `shared.seq` moved.
PollCommit commitPollForeground(ForegroundSeen& shared, const ForegroundSeen& snapshot, int group, std::string remote);

// A new title waits for the foreground (models/TabLabelForeground.tla). TabLabel takes a title as the tab's own when it
// is observed outside a session, so the remote label it is observed with must be as of that title: a title ssh's
// remote side set, observed with a foreground read before ssh was seen, would become the label the tab returns to when
// the session ends (window_terminal on Linux, 2026-12-12). The frame thread reads no foreground itself (it stays off
// the frame's path), so a title the label has not taken waits, and the poll thread is asked for a round, which runs at
// once (recheck); once a round that began after the ask has committed, the label takes the title with that round's
// foreground. A title that changes again meanwhile waits for the next round.
//
// Residual risk: the model holds under two assumptions about time (models/TabLabelForeground.tla), and where the real
// world breaks either, the race can still happen:
//  - a session that sets its title and exits before the round's read: an ssh whose remote rc sets the title and exits
//    at once is read as the shell, so its title becomes the tab's own label (the guards of SshEnd and SshStart);
//  - a round that runs late: the start thread that polls also starts shells, and on Windows its WSL2 probe can hold it
//    for up to kWsl2ProbeTimeoutSeconds (60 s, terminal_launch.h), longer than kSessionTailSeconds, so a title the
//    remote side left can be taken after the session's tail and shown as the tab's (the `owed` assumption).
struct TitleWait {
    std::string taken;          // the title the label last took (TabLabel::observe)
    std::string waiting;        // a newer title, until a round begun after it was seen is done
    std::uint64_t round = 0;    // the round asked for `waiting`; 0 when no title waits
};

// Frame thread, once a frame, after takeForegroundWatch and with `done` read in the same hold of the lock (the latest
// ask a committed round began after; the poll thread's titleRoundDone): takes `waiting` if its round is done, then, if
// the program's `title` is not the one taken, waits on it and asks for round ++asked. Returns true when it asked: the
// caller hands `asked` to the poll thread and wakes it.
bool waitTitle(TitleWait& w, const std::string& title, std::uint64_t done, std::uint64_t& asked);

// Poll thread, under the lock, as a round's commits are made: `covers` is the frame thread's `asked` as the round took
// its snapshot. Unless the round must run again (a commit asked for a recheck), every ask up to `covers` is done.
// Returns true when `done` rose: the window wakes, so the frame thread takes the waiting titles.
bool titleRoundDone(std::uint64_t& done, std::uint64_t covers, bool recheck);

} // namespace nexus
