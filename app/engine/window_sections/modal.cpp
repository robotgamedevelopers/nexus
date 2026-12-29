#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"

namespace nexus::app::engine::window_sections {

std::string modal(const WindowStateInput& in) {
    // The sheet stands over any other (v1.0.80 src/view.cpp openModal).
    if (in.shell.help_open()) return "{\"open\":\"help\"}";
    if (in.shell.secret_dialog_covers()) {
        // What it is for, for a dialog no request opened (state["secrets"]["ask"] says more of one that a request did).
        const auto& card = in.shell.secret_dialog().card();
        return "{\"open\":\"secret\",\"account\":" + nexus::starlark::detail::json_escape(card.account) +
               ",\"what\":" + nexus::starlark::detail::json_escape(card.pill.key_name) + ",\"empty\":" +
               (card.pill.secret_bytes.find_first_not_of(" \t\r\n") == std::string::npos ? "true}" : "false}");
    }
    if (in.shell.vault_card_open()) return "{\"open\":\"vault\"}";   // state["secrets"]["vault"] says which page
    if (!in.shell.archive_question_open()) return "{\"open\":\"\"}";
    return "{\"open\":\"archive\",\"session\":" +
           nexus::starlark::detail::json_escape(in.shell.archive_question_label()) + "}";
}

}  // namespace nexus::app::engine::window_sections
