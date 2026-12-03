// What a Windows terminal tab's shell runs, read through WSL2: the pure half. Pure: no OS, no process, no time (time is
// an argument), so that it is unit-tested on every platform (tests/window/test_foreground.cpp) and its walk is checked
// against models/WslForeground.tla (tests/model/wsl_foreground_walk.cpp, WslForegroundTrace.tla).
//
// On Windows a terminal tab's shell is a bash inside WSL2 (terminal_launch.h), so the process Windows knows, wsl.exe,
// says nothing about what runs in the shell: the shell's foreground process group and its arguments are Linux's, in
// WSL2's /proc. The window reads them as macOS reads them through sysctl and Linux through /proc (foreground.h), through
// one helper process per window: `wsl.exe --exec /bin/bash --noprofile --norc -s`, given kWslForegroundScript on its
// standard input, which then answers one request a line:
//
//   fg <mark>    the /proc/<pid>/stat line of the shell whose environment holds NEXUS_TERMINAL=<mark> (terminal_launch.h
//                sets it on the launch line): the one of the processes holding the mark whose parent does not hold it,
//                since every process the shell starts inherits it. The helper keeps the pid it found, and finds it again
//                when that pid no longer holds the mark.
//   args <pid>   the bytes of /proc/<pid>/cmdline: each argument ended by a NUL.
//
// Each answer is "<n>\n" and then n bytes, or "-1\n" for none (no such process, or one it may not read). The helper is a
// bash loop with no process started per request (bash's own read and mapfile), so an answer is one pipe's round trip.
//
// WslForeground is the helper's life: launched, ready once it prints "ready\n", asked one request at a time, and ended
// when it is slow (kStartSeconds to start, kReplySeconds to answer) or says what is not an answer, then launched again
// no sooner than kRetrySeconds later. An answer is the answer to the request asked, because a helper that did not
// answer in time is ended with what it would have said (the window's end of its pipe closed), never asked again
// (models/WslForeground.tla AnswerIsAsked; WWslKeepsLateHelper is the helper kept past its deadline, whose late answer is
// then taken as the next request's).

#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace nexus {

// The variable a WSL2 shell's launch line sets to its mark (terminal_launch.h terminalLaunch).
constexpr std::string_view kWslMarkVariable = "NEXUS_TERMINAL";

// The mark of shell number `shell` of the window whose Windows process id is `process`: "<process>-<shell>", unique
// among the shells of every window on the machine.
std::string wslShellMark(unsigned long process, int shell);

// The script the helper is given on its standard input (above). It prints "ready\n" and then answers until its input
// ends, which is when the window closes its end or ends.
extern const char* const kWslForegroundScript;

// The largest answer taken: an argument list is at most the system's limit (2 MiB on Linux), and a stat line far less.
constexpr std::size_t kWslMaxAnswer = std::size_t(4) << 20;

class WslForeground {
public:
    enum class State {
        Off,        // no helper: launched when the retry time is reached
        Starting,   // launched, its "ready\n" not yet read
        Ready,      // asked, or ready to be
    };
    enum class Answer {
        Waiting,    // not all of it has come
        Value,      // the bytes
        None,       // "-1": no such process, or one the helper may not read
    };

    // How long a helper has to print "ready\n": a stopped WSL2 machine starts within it (terminal_launch.h waits as long
    // for its probe).
    static constexpr double kStartSeconds = 60;
    // How long it has to answer a request: a pipe's round trip through WSL2 takes about a millisecond; the frame thread
    // may be the one waiting (terminals.cpp observe), so a helper that is slow is ended rather than waited for.
    static constexpr double kReplySeconds = 0.25;
    // How long after a helper is ended, or could not be launched, the next is launched.
    static constexpr double kRetrySeconds = 5;

    State state() const { return state_; }
    bool asking() const { return asking_; }
    // Off with the retry time reached: the caller launches a helper, then says how that went.
    bool shouldLaunch(double now) const { return state_ == State::Off && now >= retryAt_; }
    // The helper started (its script written to it): Starting, until its "ready\n" or kStartSeconds from `now`.
    void launched(double now);
    // It could not be started: Off until kRetrySeconds from `now`.
    void launchFailed(double now);
    // What the helper printed, as it arrives: in Starting, "ready\n" makes it Ready; in Ready, an answer's bytes. Bytes
    // that are neither make it garbled: overdue.
    void received(std::string_view bytes);
    // Ready and not asking: the line to write to the helper for `op` and `arg` (one word each), asked until answered or
    // kReplySeconds from `now`.
    std::string ask(std::string_view op, std::string_view arg, double now);
    // The answer to what was asked, once it has all come: Value with `bytes`, or None; either ends the asking. Waiting
    // while it has not all come, or nothing is asked.
    Answer take(std::string* bytes);
    // Its deadline passed (Starting, or Ready and asking) or it printed what is not an answer: the caller ends the helper
    // and calls ended.
    bool overdue(double now) const;
    // The helper is ended, with whatever it had still to say: Off until kRetrySeconds from `now`.
    void ended(double now);

private:
    State state_ = State::Off;
    bool asking_ = false;
    bool garbled_ = false;
    double retryAt_ = 0;
    double deadline_ = 0;
    std::string buffer_;    // what the helper printed and is not yet taken
};

} // namespace nexus
