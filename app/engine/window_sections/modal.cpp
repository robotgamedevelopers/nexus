#include "app/engine/window_state.h"

#include "app/starlark/json_lite.h"
#include "app/sync/ai_info.h"
#include "app/sync/session_info.h"

#include <algorithm>

namespace nexus::app::engine::window_sections {

namespace {

// The logout question's account as /logout asks it: the accounts list's label for it, its name where no email is
// known (window_cards.star logout).
std::string logout_label(const WindowStateInput& in, const std::string& account) {
    if (in.sync == nullptr || account.empty()) return account;
    const auto* tab = in.shell.tab_strip().active_tab();
    if (tab == nullptr) return account;
    const auto all = sync::read_replicated_ai_infos(*in.sync);
    const auto found = std::find_if(all.begin(), all.end(), [&](const auto& info) { return info.ai == tab->title; });
    if (found == all.end()) return account;
    for (const auto& linked : found->accounts) {
        if (linked.name == account && !linked.label.empty()) return linked.label;
    }
    return account;
}

}  // namespace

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
    if (in.shell.logout_question_open()) {
        const std::string account = in.shell.logout_question_account();
        return "{\"open\":\"logout\",\"account\":" +
               nexus::starlark::detail::json_escape(account) + ",\"label\":" +
               nexus::starlark::detail::json_escape(logout_label(in, account)) + "}";
    }
    if (!in.shell.archive_question_open()) return "{\"open\":\"\"}";
    return "{\"open\":\"archive\",\"session\":" +
           nexus::starlark::detail::json_escape(in.shell.archive_question_label()) + "}";
}

}  // namespace nexus::app::engine::window_sections
