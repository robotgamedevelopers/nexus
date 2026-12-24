#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

// Whether the shown session's draft is empty and whether the prompt has the keyboard. The draft is not here: a keystroke
// must not call the game. What stands above it changes on a press alone: `held`, the held text, `sending`, what is on its
// way, and `queued`, what waits unread on the server.
std::string prompt(const WindowStateInput& in) {
    const auto* tab = in.shell.tab_strip().active_tab();
    const auto& drafts = in.shell.composer_drafts();
    const auto draft = drafts.find(tab != nullptr ? tab->session_id : 0);
    const bool empty = draft == drafts.end() || (draft->second.text.empty() && draft->second.quoted_images.empty() &&
                                                 draft->second.quoted_text_blocks.empty());
    const bool held = draft != drafts.end() && !draft->second.held_text.empty();
    return std::string("{\"empty\":") + (empty ? "true" : "false") + ",\"held\":" + (held ? "true" : "false") + ",\"focused\":" +
           (in.shell.focused_composer_session() != 0 ? "true" : "false") + "}";
}

}  // namespace nexus::app::engine::window_sections
