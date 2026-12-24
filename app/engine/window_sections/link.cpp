#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

std::string link(const WindowStateInput& in) {
    return in.sync != nullptr && in.sync->ready() ? "{\"ready\":true}" : "{\"ready\":false}";
}

}  // namespace nexus::app::engine::window_sections
