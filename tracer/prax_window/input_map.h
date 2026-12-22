// The Prax window tracer's input mapping (THROWAWAY; see NOTES.md): core's Input messages (core/interface/interface.h,
// as core/window/apple.mm fills them from NSEvents) into Prax's app events (pr/app_event.h), as v1's window reads them.

#pragma once

#include <cstdint>
#include <string>

#include "pr/app_event.h"

#include "v2_side.h"

namespace tracer {

// What the mapping could not fill, counted, for the notes.
struct InputGaps {
    std::uint64_t events = 0;
    std::uint64_t unknownKeyCode = 0;       // a mac key code with no PrAppKeyCode in the table here
    std::uint64_t keySymOutsideBmp = 0;     // key_sym is one UTF-16 unit; a key whose character is two has none
    std::uint64_t compositionUpdates = 0;   // marked text: mapped, but its selection range is only a caret
    std::uint64_t compositionEnds = 0;
    std::uint64_t pointerEvents = 0;        // no click count, no pointer type, no pressure
    std::uint64_t scrollEvents = 0;         // no phase a trackpad's momentum needs (scroll_phase is 0 from apple.mm)
    std::uint64_t dropped = 0;              // resize and focus: no Prax event; the frame's tick carries the size
};

// One Prax event for `in`, false when it has none (resize, focus). `text` backs the event's string view and must
// outlive its use. `time` is the event's time in seconds; `scale` the frame's, for pointer positions.
bool mapInput(const V2Input& in, double time, PrAppEvent* out, std::string* text, InputGaps* gaps);

// The scripted typist's side: the Input core would send for a key of a US keyboard typing `c` (ASCII), and for Return.
V2Input keyInput(bool down, char c, std::uint32_t modifiers);
V2Input textInput(const std::string& text);
V2Input returnInput(bool down, std::uint32_t modifiers);

} // namespace tracer
