#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"

namespace nexus::app::engine::window_sections {

// The find bar of the Prax transcript, or the hand-drawn one's while that is what shows.
std::string find(const WindowStateInput& in) {
    const auto& c = in.shell.transcript_control();
    if (!c.find_open) return in.shell.transcript_find_open() ? "{\"open\":true}" : "{\"open\":false}";
    // Older entries are still coming: the count can only grow.
    const bool loading = in.sync != nullptr && in.sync->history_first(c.session()) > 1;
    return "{\"open\":true,\"query\":" + nexus::starlark::detail::json_escape(c.query) +
           ",\"focus\":" + std::to_string(c.focus) + ",\"current\":" + std::to_string(c.current) +
           ",\"total\":" + std::to_string(c.total) + ",\"capped\":" + (c.capped ? "true" : "false") + ",\"loading\":" +
           (loading ? "true}" : "false}");
}

}  // namespace nexus::app::engine::window_sections
