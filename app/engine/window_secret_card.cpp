// What the server asks this window for (window_secrets.h), shown in the shell's own secret dialog
// (app/window/secret_dialog.h), whose field alone holds what is typed. The dialog is the hand-drawn window's; the card
// of the Prax window (piece W7) shows the same ask in its place, and a sign-in's code, which this one does not.
#include "app/engine/engine.h"

#include "app/engine/window_secrets.h"
#include "app/sync/session_info.h"
#include "app/starlark/json_lite.h"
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
    shell_.set_secret_save_handler([this](const std::string&, const std::string& name, const std::string& value) {
        const auto ask = secrets_ ? secrets_->ask() : std::nullopt;
        // The very request the dialog shows, by its kind and names too: sign-ins count their own numbers.
        if (!ask || ask->kind != WindowSecrets::AskKind::Secret || ask->id != shown_secret_ || ask->what != name ||
            ask->account != shell_.secret_dialog().card().account) {
            return window::Status::not_found("the request is no longer open");
        }
        // Nothing but blanks: not sent, and the dialog stays for the value, still this request's.
        if (!secrets_->answer(*ask, signin::SecretValue(value))) return window::Status::refused("nothing was pasted");
        shown_secret_ = 0;      // sent once, on this press; the dialog goes with it, as v1's did
        return window::Status::ok();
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
    const std::string asker = ask->asker.empty() ? std::string("nexus") : ask->asker;
    // Who asks and why, or what nexus says of it, in the game's words (v1 src/view.cpp askLine).
    namespace jl = starlark::detail;
    const auto said = call_view("scripts/views/secret_words.star", "ask_line",
                                "[" + jl::json_escape(ask->asker) + "," + jl::json_escape(ask->account) + "," +
                                    jl::json_escape(ask->what) + "," + jl::json_escape(ask->why) + "," +
                                    jl::json_escape(ask->own) + "]");
    jl::JsonValue line;
    std::string bad;
    // Without its words the card would not say who asks, or that it is a vault's entry: it waits for them.
    if (!said.ok || !jl::parse_json(said.result_json, line, bad) || line.as_string() == nullptr) return;
    // Tab 0: over the whole window, whichever tab is in front.
    if (shell_.open_ai_vault_prompt(0, asker, ask->account, ask->what, std::to_string(ask->id),
                                    *line.as_string()).is_ok()) {
        shown_secret_ = wanted;
    }
}

}  // namespace nexus::app::engine
