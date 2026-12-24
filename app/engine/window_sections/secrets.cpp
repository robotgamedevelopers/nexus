#include "app/engine/window_secrets.h"
#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

// Codes and names, never a value, an address or a code to type (window_secrets.h).
std::string secrets(const WindowStateInput& in) { return in.secrets != nullptr ? in.secrets->facts_json() : "{}"; }

}  // namespace nexus::app::engine::window_sections
