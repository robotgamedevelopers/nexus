// The input modes a server terminal's program set, read from its output as it goes to the screen: v1.0.80's
// src/server/terminal_screen.h TerminalModes, carried. Pure: no OS, no time, no Prax.
//
// DECSET and DECRST (CSI ? Pm h, CSI ? Pm l) of kInputModes, the keypad's ESC = and ESC > (as mode 66), and the resets
// that clear them all (RIS, ESC c; DECSTR, CSI ! p). The emulator keeps these modes too but does not tell them, and the
// window's keys must follow them. A sequence cut between two reads continues in the next. A string (OSC, DCS, APC, PM,
// SOS) is skipped to its end, so that its bytes never read as a mode.
#pragma once

#include "terminal_view.h"

#include <cstdint>
#include <set>
#include <string>
#include <string_view>

namespace nexus::app::terminals {

class TerminalModes {
public:
    void feed(std::string_view bytes);
    // The modes set, as TerminalView::modes says them: ascending, comma-separated ("1,2004"); empty for none.
    std::string text() const;

private:
    enum class State : std::uint8_t { Ground, Escape, Csi, String, StringEscape };
    void finish_csi(char final);
    State state_ = State::Ground;
    std::string params_;            // a CSI's parameter and intermediate bytes, bounded
    std::set<std::uint32_t> set_;
};

}  // namespace nexus::app::terminals
