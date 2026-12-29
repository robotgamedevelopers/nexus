// The lines that left a terminal's screen, as the server keeps them: numbered, painted once each, and followed from the
// emulator's by what changed. Pure over terminal_screen.h; models/AppTerminalHistory.tla has its arithmetic, with the
// window's half (terminal_view.h common_history, paint_terminal).
#pragma once

#include "terminal_screen.h"
#include "terminal_view.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace nexus::app::terminals {

class KeptLines {
public:
    // Brings these up to what `screen` keeps now. Lines leave at either end (the oldest past the most, the newest when a
    // taller screen takes them back) and come at the last.
    void follow(const TerminalScreen& screen);

    std::uint64_t first() const { return first_; }      // the first line's number
    // The lines; the same pointer while they are the same.
    const HistoryRef& lines() const { return shared_; }

private:
    std::uint64_t first_ = 0;
    std::vector<std::pair<std::uint64_t, LineRef>> kept_;   // each line's revision and painted text
    HistoryRef shared_ = std::make_shared<const std::vector<LineRef>>();
};

}  // namespace nexus::app::terminals
