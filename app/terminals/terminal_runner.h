// The server's terminals on a thread of their own (terminal_shells.h): starting a shell, reading its output and waiting
// for its end never happen on the engine's loop. The loop posts what the book decided and pulls the newest screens; the
// thread makes ready_fd readable when there is something to pull, which wakes the loop. POSIX only.
#pragma once

#include "terminal_host.h"
#include "terminal_shells.h"

#include <chrono>
#include <functional>
#include <memory>

namespace nexus::app::terminals {

class TerminalRunner final : public TerminalHost {
public:
    // `launch` is asked for on the thread, before the first shell. Throws when the system has no descriptor or thread
    // to give.
    TerminalRunner(std::function<ShellLaunch()> launch, ScreenFactory screens);
    // Ends every shell (~TerminalShells) and the thread, and waits for that at most kStopWait: a thread held by the
    // system (a directory on a network that does not answer) is left behind, and its shells go with the process.
    ~TerminalRunner() override;
    TerminalRunner(const TerminalRunner&) = delete;
    TerminalRunner& operator=(const TerminalRunner&) = delete;

    // Longer than the 200 ms the shells are given to go, and well inside the second core gives a whole upgrade's
    // handover (core/supervisor/peer.cpp kHandoverWaitMs).
    static constexpr std::chrono::milliseconds kStopWait{400};

    void post(TerminalEffect effect) override;
    bool pull(TerminalReport& out) override;
    int ready_fd() const override;

private:
    struct Shared;      // the thread's too, so that it outlives this object if it must
    static void run(const std::shared_ptr<Shared>& s);
    std::shared_ptr<Shared> s_;
};

}  // namespace nexus::app::terminals
