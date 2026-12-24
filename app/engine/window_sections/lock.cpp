#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"

namespace nexus::app::engine::window_sections {

// Facts of the lock and nothing else: this section is one of the three a locked window's game is given.
std::string lock(const WindowStateInput& in) {
    const auto& lock = in.shell.client_lock();
    if (lock.draws_content()) return "{\"locked\":false}";
    return "{\"locked\":true,\"prompting\":" +
           std::string(lock.state() == window::LockState::Prompting ? "true" : "false") + ",\"reason\":\"" +
           window::lock_reason_name(lock.reason()) + "\",\"detail\":" +
           nexus::starlark::detail::json_escape(lock.last_detail()) + "}";
}

}  // namespace nexus::app::engine::window_sections
