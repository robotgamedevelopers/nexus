// The server's terminals on a thread of their own (terminal_shells.h): starting a shell, reading its output and waiting
// for its end never happen on the engine's loop. The loop posts what the book decided and pulls the newest screens; the
// thread makes ready_fd readable when there is something to pull, which wakes the loop. POSIX only.
#pragma once

#include "terminal_host.h"
#include "terminal_shells.h"

#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace nexus::app::terminals {

class TerminalRunner final : public TerminalHost {
public:
    // `launch` is asked for on the thread, before the first shell.
    TerminalRunner(std::function<ShellLaunch()> launch, ScreenFactory screens);
    ~TerminalRunner() override;     // ends every shell (~TerminalShells) and the thread
    TerminalRunner(const TerminalRunner&) = delete;
    TerminalRunner& operator=(const TerminalRunner&) = delete;

    void post(TerminalEffect effect) override;
    bool pull(TerminalReport& out) override;
    int ready_fd() const override { return ready_[0]; }

private:
    void run();

    std::function<ShellLaunch()> launch_;
    ScreenFactory screens_;
    int wake_[2] = {-1, -1};        // the loop writes: orders wait
    int ready_[2] = {-1, -1};       // the thread writes: a report waits
    std::mutex mu_;
    std::deque<TerminalEffect> orders_;
    TerminalReport report_;
    bool reported_ = false;
    bool stopping_ = false;
    std::thread thread_;            // last: it starts once everything above is made
};

}  // namespace nexus::app::terminals
