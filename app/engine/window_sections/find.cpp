#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

std::string find(const WindowStateInput& in) {
    return in.shell.transcript_find_open() ? "{\"open\":true}" : "{\"open\":false}";
}

}  // namespace nexus::app::engine::window_sections
