#include "app/engine/window_state.h"
#include "app/starlark/json_lite.h"

#include "app/starlark/json_lite.h"

namespace nexus::app::engine::window_sections {

std::string link(const WindowStateInput& in) {
    namespace jl = nexus::starlark::detail;
    // `holds`: the server is lost, and its card stands over the tab in front; `refusal`: the line it says, if it has one.
    const bool holds = in.shell.disconnected_holds();
    std::string out = std::string("{\"ready\":") + (in.sync != nullptr && in.sync->ready() ? "true" : "false") +
                      ",\"holds\":" + (holds ? "true,\"refusal\":" + jl::json_escape(in.shell.link_refusal()) : "false");
    if (in.elsewhere) {
        const auto& e = *in.elsewhere;
        out += ",\"host\":" + jl::json_escape(e.host) + ",\"phase\":\"" +
               (e.connected ? "connected" : e.problem.empty() ? "connecting" : "failed") +
               "\",\"problem\":" + jl::json_escape(e.problem);
    }
    return out + "}";
}

}  // namespace nexus::app::engine::window_sections
