#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

std::string text(const WindowStateInput& in) {
    const auto& steps = in.shell.text_steps();
    return steps ? "{\"steps\":" + std::to_string(*steps) + "}" : "{}";
}

}  // namespace nexus::app::engine::window_sections
