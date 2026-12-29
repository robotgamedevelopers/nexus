// The server's terminals' processes and screens: v1.0.80's src/server/terminal_host.h, carried. Each terminal is a
// login shell on a pseudoterminal of the server's own, so that it keeps running while no window is linked.
//
// It does what the book decides (terminal_book.h): starts a shell for a create, writes a window's input to its shell,
// resizes its pseudoterminal, ends it on a close. It reads every shell's output into a terminal emulator of its own
// (terminal_screen.h), keeps the input modes the program set (terminal_modes.h), and gives the screens as rows of
// painted text, each row painted again only when the emulator says it changed. A shell that ends is reaped, and its
// terminal says how it ended (TerminalView::ended) until a window closes it.
//
// The shell is v1's: the person's login shell (SHELL, else the password database's, else /bin/sh) with -l, in the
// directory asked for when it is one, else the home directory, with TERM=xterm-256color and COLORTERM=truecolor, and
// the server's environment less every NEXUS_ variable.
//
// While a shell runs ssh in its foreground its terminal's title is where that goes, else the one its program set,
// else the shell's name (remote_label.h); four times a second, and at each new title, the foreground is looked at.
//
// Nothing a terminal shows or is sent is written to the store, a log or a file.
//
// One thread uses it, and no call waits (terminal_runner.h gives it a thread of its own, never the engine's loop):
// output is read without blocking, at most kReadBudget bytes a terminal a serve; input the pseudoterminal cannot take
// now waits in order, all of it: a paste to a busy program loses nothing. The emulator's answers
// to a program that asks without reading them are kept up to kAnswerLimit at a time, however many keys wait. POSIX only.
#pragma once

#include "remote_label.h"
#include "terminal_book.h"
#include "terminal_history.h"
#include "terminal_host.h"
#include "terminal_modes.h"
#include "terminal_screen.h"

#include "core/platform/platform.h"

#include <poll.h>

#include <chrono>
#include <cstddef>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::terminals {

struct ShellLaunch {
    std::string program;
    std::vector<std::string> arguments;     // after argv[0], which is `program`
    std::vector<std::string> environment;   // NAME=value each
    std::string home;
    std::vector<Machine> machines;          // the fleet's, which name a terminal in ssh to one of them
};

// The login shell from `environment` (NAME=value each) and the password database, as above.
[[nodiscard]] ShellLaunch login_shell(const std::vector<std::string>& environment);

class TerminalShells {
public:
    static constexpr std::size_t kReadBudget = 64u * 1024u;
    static constexpr std::size_t kTakenKept = 1024u * 1024u;    // of the input the shell has taken, before its room is given up
    static constexpr std::size_t kAnswerLimit = 64u * 1024u;
    static constexpr std::chrono::milliseconds kWatchEvery{250};    // v1's

    TerminalShells(ShellLaunch launch, ScreenFactory screens);
    ~TerminalShells();  // ends every shell: SIGHUP to its process group, then SIGKILL 200 ms later to what is left,
                        // which is reaped behind it: this never waits for a shell that will not go
    TerminalShells(const TerminalShells&) = delete;
    TerminalShells& operator=(const TerminalShells&) = delete;

    void apply(TerminalEffect effect);

    // The pseudoterminals to poll, added to `out`: each for input, and for output while input waits for it.
    void fds(std::vector<pollfd>& out) const;
    // How long the poll may wait for the terminals alone: 50 ms while a shell is still to be reaped, else until the
    // foregrounds are next looked at, -1 with no shell running.
    int wait_ms() const;
    // Reads what each shell wrote, writes what waits for each, reaps each that ended. True when a screen changed since
    // the last report.
    bool serve();
    // What the server's loop is told; serve() is false again until something changes.
    void report(TerminalReport& out);
    // The ends alone, onto `out`, for a report not yet taken: the rest waits for the next.
    void take_ended(std::vector<std::pair<TerminalId, std::string>>& out);

private:
    struct Running;
    struct Closing {
        std::unique_ptr<core::platform::Process> process;
        std::chrono::steady_clock::time_point closed_at{};
        bool termed = false;
        bool killed = false;
    };
    void spawn(const TerminalEffect& e);
    void flush(Running& t);
    void end(Running& t, std::string how);
    void hang_up(Running& t);
    void watch(Running& t);
    std::string own_title(const Running& t) const;
    TerminalRef view(Running& t);

    ShellLaunch launch_;
    ScreenFactory screens_;
    std::map<TerminalId, std::unique_ptr<Running>> running_;
    std::vector<Closing> closing_;       // shells of closed terminals, signalled and not yet reaped
    std::vector<std::pair<TerminalId, std::string>> ended_;
    std::string answer_;
    std::chrono::steady_clock::time_point watch_at_{};
    bool changed_ = false;
};

}  // namespace nexus::app::terminals
