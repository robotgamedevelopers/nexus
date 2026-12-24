#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"

namespace nexus::app::engine::window_sections {

std::string link(const WindowStateInput& in) {
    // `holds`: the server is lost, and its card stands over the tab in front; `refusal`: the line it says, if it has one.
    const bool holds = in.shell.disconnected_holds();
    return std::string("{\"ready\":") + (in.sync != nullptr && in.sync->ready() ? "true" : "false") +
           ",\"holds\":" + (holds ? "true,\"refusal\":" + starlark::detail::json_escape(in.shell.link_refusal()) + "}" : "false}");
}

}  // namespace nexus::app::engine::window_sections
