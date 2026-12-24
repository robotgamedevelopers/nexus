#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"

namespace nexus::app::engine::window_sections {

std::string session(const WindowStateInput& in) {
    namespace jl = nexus::starlark::detail;
    const auto* tab = in.shell.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai || tab->session_id == 0) return "{}";
    return "{\"id\":\"" + std::to_string(tab->session_id) + "\",\"ai\":" + jl::json_escape(tab->title) + "}";
}

}  // namespace nexus::app::engine::window_sections
