#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

std::string dashboard(const WindowStateInput& in) {
    const auto& asks = in.shell.dashboard_page();
    return "{\"home\":" + std::to_string(asks.home) + ",\"reload\":" + std::to_string(asks.reload) + "}";
}

}  // namespace nexus::app::engine::window_sections
