#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

std::string lock(const WindowStateInput& in) {
    return in.shell.client_lock().draws_content() ? "{\"locked\":false}" : "{\"locked\":true}";
}

}  // namespace nexus::app::engine::window_sections
