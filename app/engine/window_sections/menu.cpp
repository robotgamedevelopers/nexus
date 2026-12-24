#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

std::string menu(const WindowStateInput& in) {
    const char* open = "";
    switch (in.shell.active_tab_menu()) {
    case window::TabMenuKind::None: break;
    case window::TabMenuKind::SessionMenu: open = "session"; break;
    case window::TabMenuKind::AccountMenu: open = "account"; break;
    case window::TabMenuKind::PhoneMenu: open = "phone"; break;
    case window::TabMenuKind::Picker: open = "picker"; break;
    case window::TabMenuKind::AccountServerDialog: open = "server"; break;
    }
    return std::string("{\"open\":\"") + open + "\"}";
}

}  // namespace nexus::app::engine::window_sections
