// What the server asks this window for (window_secrets.h), shown in the shell's own secret dialog
// (app/window/secret_dialog.h), whose field alone holds what is typed. The dialog is the hand-drawn window's; the card
// of the Prax window (piece W7) shows the same ask in its place, and a sign-in's code, which this one does not.
#include "app/engine/engine.h"

#include "app/engine/window_secrets.h"
#include "app/sync/session_info.h"
#include "app/sync/sync.h"

#include <string>
#include <utility>

namespace nexus::app::engine {

void UnifiedWindowEngine::open_window_secrets(sync::ChannelTransport& transport) {
    WindowSecrets::Env env;
    env.open_url = cfg_.open_url;
    env.host_name = signin::localHostName();
    env.same_machine = cfg_.local_roster_window;
    env.active = [this]() -> std::pair<std::uint64_t, std::string> {
        const auto* tab = shell_.tab_strip().active_tab();
        if (tab == nullptr || tab->group != window::TabGroup::Ai || tab->session_id == 0 || !win_sync_) return {0, {}};
        const auto info = sync::read_replicated_session_info(*win_sync_, tab->session_id);
        return {tab->session_id, info ? info->account : std::string()};
    };
    secrets_ = std::make_unique<WindowSecrets>(transport, std::move(env));
    shell_.set_secret_save_handler([this](const std::string&, const std::string&, const std::string& value) {
        const auto ask = secrets_ ? secrets_->ask() : std::nullopt;
        if (!ask || ask->id != shown_secret_) return window::Status::not_found("the request is no longer open");
        shown_secret_ = 0;
        // Sent once, on this press; the dialog goes with it, as v1's did.
        return secrets_->answer(*ask, signin::SecretValue(value)) ? window::Status::ok()
                                                                 : window::Status::refused("nothing was pasted");
    });
}

void UnifiedWindowEngine::show_secret_ask() {
    if (shell_.client_lock().draws_content()) secrets_->unlock();
    else secrets_->lock();
    const auto ask = secrets_->ask();
    const std::uint64_t wanted = ask && ask->kind == WindowSecrets::AskKind::Secret ? ask->id : 0;
    const auto& dialog = shell_.secret_dialog();
    const bool showing = dialog.is_open() && shown_secret_ != 0 && dialog.card().request_id == std::to_string(shown_secret_);
    if (shown_secret_ != 0 && !showing) {
        // Escape closed it: the person cancelled, for every window.
        if (ask && wanted == shown_secret_) secrets_->cancel(*ask);
        shown_secret_ = 0;
        return;     // the next request, if there is one, opens on the next tick
    }
    if (showing && wanted == shown_secret_) return;
    if (showing) {  // answered elsewhere, or ended: it goes, and what was typed is wiped
        (void)shell_.cancel_secret_dialog(false);
        shown_secret_ = 0;
        return;
    }
    if (wanted == 0 || dialog.is_open()) return;
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai) return;
    const std::string asker = ask->asker.empty() ? std::string("nexus") : ask->asker;
    if (shell_.open_ai_vault_prompt(tab->tab_id, asker, ask->account, ask->what, std::to_string(ask->id)).is_ok()) {
        shown_secret_ = wanted;
    }
}

}  // namespace nexus::app::engine
