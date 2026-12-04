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
// read `group`, so the background thread should poll again against the new state.
bool commitFrameForeground(ForegroundSeen& shared, ForegroundSeen& seen, int group, std::string remote);

// Background thread, outside the lock: whether a polled `group` differs from `snapshot`, or `snapshot` is not settled
// (foregroundSettled), and needs its arguments read.
bool pollNeedsArguments(const ForegroundSeen& snapshot, int group, int shell);

// Background thread, under the lock, after polling `group` against `snapshot`: commits when `shared` is still at
// `snapshot.seq` and the group or its remote changed; asks for a recheck without overwriting `shared` when
// `shared.seq` moved.
PollCommit commitPollForeground(ForegroundSeen& shared, const ForegroundSeen& snapshot, int group, std::string remote);

} // namespace nexus
