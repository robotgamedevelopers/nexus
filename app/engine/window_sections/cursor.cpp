#include "app/engine/window_state.h"

#include "app/sync/session_cursor.h"

#include <algorithm>
#include <string>

namespace nexus::app::engine::window_sections {

namespace {

std::string shown(const char* open, std::uint64_t session, sync::CursorLook look, std::uint32_t agents) {
    return std::string(open) + "\"session\":\"" + std::to_string(session) + "\",\"look\":\"" +
           sync::cursor_look_name(look) + "\",\"agents\":" + std::to_string(std::max<std::uint32_t>(1u, agents));
}

}  // namespace

std::string cursor(const WindowStateInput& in) {
    const auto& strip = in.shell.tab_strip();
    const auto* active = strip.active_tab();
    const std::uint64_t selected =
        active != nullptr && active->group == window::TabGroup::Ai ? active->session_id : 0;
    // As the shell shows a tab's session: the state heard, and over its idle a prompt just sent (pressed_prompts.h).
    const auto tab_session = [&](const char* open, std::uint64_t session) {
        const auto* bar = in.shell.find_cursor(session);
        return bar == nullptr ? shown(open, session, sync::CursorLook::None, 1)
                              : shown(open, session, bar->state().look, bar->state().requested_agents);
    };
    std::string out = "{";
    if (selected != 0) {
        out = tab_session("{", selected) + ",\"nudges\":" + std::to_string(in.shell.scanner_nudges(selected)) + ",";
    }
    out += "\"others\":[";
    bool first = true;
    const auto add = [&](const std::string& one) {
        out += (first ? "" : ",") + one + "}";
        first = false;
    };
    for (const auto& tab : strip.tabs()) {
        if (tab.group != window::TabGroup::Ai) continue;
        if (tab.session_id != 0 && tab.session_id != selected) add(tab_session("{", tab.session_id));
        // The sessions of an AI that no tab shows, from the state alone.
        const auto* sessions = in.shell.tab_sessions(tab.tab_id);
        if (sessions == nullptr || in.sync == nullptr) continue;
        for (const auto session : *sessions) {
            if (session == tab.session_id) continue;
            std::uint32_t agents = 0;
            const auto state = sync::replicated_cursor_of(
                *in.sync, session, in.sync->ready() ? sync::LinkPhase::Connected : sync::LinkPhase::Connecting, 0, &agents);
            add(shown("{", session, sync::cursor_look(state), agents));
        }
    }
    return out + "]}";
}

}  // namespace nexus::app::engine::window_sections
