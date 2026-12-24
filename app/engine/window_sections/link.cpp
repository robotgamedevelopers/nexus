#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

std::string link(const WindowStateInput& in) {
    // `holds`: the server is lost, and its card stands over the tab in front.
    return std::string("{\"ready\":") + (in.sync != nullptr && in.sync->ready() ? "true" : "false") +
           ",\"holds\":" + (in.shell.disconnected_holds() ? "true}" : "false}");
}

}  // namespace nexus::app::engine::window_sections
