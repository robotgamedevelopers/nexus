#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"
#include "app/sync/prompt_outbox.h"
#include "app/sync/session_cursor.h"

namespace nexus::app::engine::window_sections {

std::string menu(const WindowStateInput& in) {
    namespace jl = nexus::starlark::detail;
    const char* open = "";
    switch (in.shell.active_tab_menu()) {
    case window::TabMenuKind::None: break;
    case window::TabMenuKind::SessionMenu: open = "session"; break;
    case window::TabMenuKind::AccountMenu: open = "account"; break;
    case window::TabMenuKind::PhoneMenu: open = "phone"; break;
    case window::TabMenuKind::Picker: open = "picker"; break;
    case window::TabMenuKind::AccountServerDialog: open = "server"; break;
    }
    std::string out = std::string("{\"open\":\"") + open + "\",\"sessions\":[";
    const auto* tab = in.shell.tab_strip().active_tab();
    const auto* ids = tab != nullptr && tab->group == window::TabGroup::Ai ? in.shell.tab_sessions(tab->tab_id) : nullptr;
    if (ids != nullptr) {
        for (std::size_t i = 0; i < ids->size(); ++i) {
            const std::uint64_t id = (*ids)[i];
            const auto name = in.sync != nullptr ? sync::read_replicated_session_name(*in.sync, id) : std::string();
            const auto look = in.sync != nullptr ? in.shell.session_light(*in.sync, id) : sync::CursorLook::Grey;
            out += std::string(i == 0 ? "" : ",") + "{\"id\":\"" + std::to_string(id) + "\",\"name\":" +
                   jl::json_escape(name) + ",\"look\":\"" + sync::cursor_look_name(look) + "\",\"shown\":" +
                   (id == tab->session_id ? "true}" : "false}");
        }
    }
    return out + "]}";
}

}  // namespace nexus::app::engine::window_sections
