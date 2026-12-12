// One pointing gesture per terminal. A press in the grid owns the drag through its release even outside the
// grid. A press left to the view (including Shift-selection) must never produce a release in the program.
// The emulator owns the button and motion encodings. TerminalPointer.tla checks this routing decision.
#pragma once

#include <cstdint>
#include <optional>

namespace nexus {

class TerminalPointer {
public:
#ifdef NEXUS_TERMINAL_POINTER_WALK
    bool allowOrphan = false;
#endif
    enum class Event { Press, Move, Release, Wheel };
    bool route(Event event, std::uint32_t id, bool overGrid, bool shift, bool reporting) {
        const bool hit = overGrid && !shift && reporting;
        if (event == Event::Wheel) return hit;
        if (event == Event::Press) {
            if (!hit || owner_) return false;
            owner_ = id;
            return true;
        }
        if (event == Event::Move) return owner_ ? *owner_ == id : hit;
        if (owner_ != id) {
#ifdef NEXUS_TERMINAL_POINTER_WALK
            if (allowOrphan) return true;
#endif
            return false;
        }
        owner_.reset();
        return true;
    }

    std::optional<std::uint32_t> owner() const { return owner_; }

private:
    std::optional<std::uint32_t> owner_;
};

} // namespace nexus
