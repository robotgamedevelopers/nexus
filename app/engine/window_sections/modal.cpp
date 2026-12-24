#include "app/engine/window_state.h"

namespace nexus::app::engine::window_sections {

// "covers": the open dialog is still drawn by hand, over the header too, so the game shows the hand-drawn picture alone
// (window.star). False once piece W7 draws the cards.
std::string modal(const WindowStateInput& in) {
    const bool secret = in.shell.secret_dialog_covers();
    const bool archive = in.shell.archive_question_open();
    return std::string("{\"open\":\"") + (secret ? "secret" : archive ? "archive" : "") + "\",\"covers\":" +
           (secret || archive ? "true" : "false") + "}";
}

}  // namespace nexus::app::engine::window_sections
