#include "app/engine/window_state.h"
#include "app/starlark/json_lite.h"

namespace nexus::app::engine::window_sections {

std::string link(const WindowStateInput& in) {
    namespace jl = nexus::starlark::detail;
    std::string out = in.sync != nullptr && in.sync->ready() ? "{\"ready\":true" : "{\"ready\":false";
    if (in.elsewhere) {
        const auto& e = *in.elsewhere;
        out += ",\"host\":" + jl::json_escape(e.host) + ",\"phase\":\"" +
               (e.connected ? "connected" : e.problem.empty() ? "connecting" : "failed") +
               "\",\"problem\":" + jl::json_escape(e.problem);
    }
    return out + "}";
}

}  // namespace nexus::app::engine::window_sections
