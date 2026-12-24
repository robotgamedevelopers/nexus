#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

// `top` is where the hand-drawn composer begins, px from the window's top, while one shows (gone with piece W3).
// Whether the shown session's draft is empty, whether text is held above it, and whether the prompt has the keyboard. Its
// words are not here: a keystroke must not call the game.
std::string prompt(const WindowStateInput& in) {
    const auto* tab = in.shell.tab_strip().active_tab();
    const auto& drafts = in.shell.composer_drafts();
    const auto draft = drafts.find(tab != nullptr ? tab->session_id : 0);
    const bool empty = draft == drafts.end() || (draft->second.text.empty() && draft->second.quoted_images.empty() &&
                                                 draft->second.quoted_text_blocks.empty());
    const auto top = in.shell.composer_top();
    const bool held = draft != drafts.end() && !draft->second.held_text.empty();
    return std::string("{\"empty\":") + (empty ? "true" : "false") + ",\"held\":" + (held ? "true" : "false") + ",\"focused\":" +
           (in.shell.focused_composer_session() != 0 ? "true" : "false") +
           (top ? ",\"top\":" + std::to_string(*top) : std::string()) + "}";
}

}  // namespace nexus::app::engine::window_sections
