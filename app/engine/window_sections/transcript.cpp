#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

std::string transcript(const WindowStateInput& in) {
    const auto& c = in.shell.transcript_control();
    // `what` is one of the engine's own names (window_transcript_actions.cpp): nothing in it needs escaping.
    return "{\"serial\":" + std::to_string(c.serial) + ",\"session\":\"" + std::to_string(c.asked_session) +
           "\",\"what\":\"" + c.what + "\",\"selected\":" + (c.selected ? "true}" : "false}");
}

}  // namespace nexus::app::engine::window_sections
