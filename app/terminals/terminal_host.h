// Where the server's terminals run, as the server's loop sees it: orders go in, reports come out, and neither waits.
// TerminalRunner (terminal_runner.h) is the one in production; a test or a walk gives its own.
#pragma once

#include "terminal_book.h"
#include "terminal_view.h"

#include <string>
#include <utility>
#include <vector>

namespace nexus::app::terminals {

struct TerminalReport {
    std::vector<TerminalRef> views;                              // every terminal's screen now, in id order
    std::vector<std::pair<TerminalId, std::string>> ended;       // shells that ended since the last report, and how
};

class TerminalHost {
public:
    virtual ~TerminalHost() = default;
    virtual void post(TerminalEffect effect) = 0;
    // True, with the report, when something changed since the last pull.
    virtual bool pull(TerminalReport& out) = 0;
    // A descriptor that is readable while a report waits, for the loop's poll; -1 for none.
    virtual int ready_fd() const { return -1; }
};

}  // namespace nexus::app::terminals
