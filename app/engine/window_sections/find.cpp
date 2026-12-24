#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"

namespace nexus::app::engine::window_sections {

// The find bar of the Prax transcript, or the hand-drawn one's while that is what shows.
std::string find(const WindowStateInput& in) {
    const auto& c = in.shell.transcript_control();
    if (!c.find_open) return in.shell.transcript_find_open() ? "{\"open\":true}" : "{\"open\":false}";
    return "{\"open\":true,\"query\":" + nexus::starlark::detail::json_escape(c.query) +
           ",\"focus\":" + std::to_string(c.focus) + ",\"current\":" + std::to_string(c.current) +
           ",\"total\":" + std::to_string(c.total) + ",\"capped\":" + (c.capped ? "true}" : "false}");
}

}  // namespace nexus::app::engine::window_sections
