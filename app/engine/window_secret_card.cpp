// What the server asks this window for (window_secrets.h), and a sign-in's code, held in the shell's secret dialog
// (app/window/secret_dialog.h), whose field alone holds what is typed. The game draws its card
// (scripts/views/window_cards.star); without the Prax window, or while its script cannot draw, the hand-drawn one shows.
#include "app/engine/engine.h"

#include "app/engine/window_secrets.h"
#include "app/sync/session_info.h"
#include "app/sync/sync.h"

#include <string>
#include <utility>

namespace nexus::app::engine {

namespace {

// An ask's name in the dialog: its own among secrets and codes both.
std::string request_of(const WindowSecrets::Ask& ask) {
    return (ask.kind == WindowSecrets::AskKind::Code ? "code-" : "secret-") + std::to_string(ask.id);
}

}  // namespace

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
        if (!ask || request_of(*ask) != shown_secret_) return window::Status::not_found("the request is no longer open");
        // Sent once, on this press; the dialog goes with it, as v1's did. What is no value, or no code, is not sent.
        if (!secrets_->answer(*ask, signin::SecretValue(value))) return window::Status::refused("nothing to send");
        shown_secret_.clear();
        return window::Status::ok();
    });
}

void UnifiedWindowEngine::show_secret_ask() {
    if (shell_.client_lock().draws_content()) secrets_->unlock();
    else secrets_->lock();
    const auto ask = secrets_->ask();
    const std::string wanted = ask ? request_of(*ask) : std::string();
    const auto& dialog = shell_.secret_dialog();
    const bool showing = dialog.is_open() && !shown_secret_.empty() && dialog.card().request_id == shown_secret_;
    if (!shown_secret_.empty() && !showing) {
        // Escape, or a press outside, closed it: the person cancelled, for every window.
        if (wanted == shown_secret_) secrets_->cancel(*ask);
        shown_secret_.clear();
        return;     // the next one, if there is one, opens on the next tick
    }
    if (showing && wanted == shown_secret_) return;
    if (showing) {  // answered elsewhere, ended, or the window locked: it goes, and what was typed is wiped
        shown_secret_.clear();
        (void)shell_.cancel_secret_dialog(false);
        return;
    }
    if (wanted.empty() || dialog.is_open()) return;
    const auto* tab = shell_.tab_strip().active_tab();
    if (tab == nullptr || tab->group != window::TabGroup::Ai) return;
    const std::string asker = ask->asker.empty() ? std::string("nexus") : ask->asker;
    const std::string what = ask->kind == WindowSecrets::AskKind::Code ? std::string("sign-in-code") : ask->what;
    if (shell_.open_ai_vault_prompt(tab->tab_id, asker, ask->account, what, wanted).is_ok()) shown_secret_ = wanted;
}

}  // namespace nexus::app::engine
