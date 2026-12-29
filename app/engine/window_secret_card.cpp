// What the server asks this window for (window_secrets.h), and a sign-in's code, held in the shell's secret dialog
// (app/window/secret_dialog.h), whose field alone holds what is typed. The game draws its card
// (scripts/views/window_cards.star); without the Prax window, or while its script cannot draw, the hand-drawn one shows.
#include "app/engine/engine.h"

#include "app/engine/window_secrets.h"
#include "app/sync/ai_info.h"
#include "app/sync/session_info.h"
#include "app/starlark/json_lite.h"
#include "app/sync/sync.h"
#include "app/window/sound_events.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {

namespace {

// An ask's name in the dialog: its own among secrets and codes both.
std::string request_of(const WindowSecrets::Ask& ask) {
    return (ask.kind == WindowSecrets::AskKind::Code ? "code-" : "secret-") + std::to_string(ask.id);
}

std::string name_of(const WindowSecrets::Ask& ask) {
    return ask.kind == WindowSecrets::AskKind::Code ? std::string("sign-in-code") : ask.what;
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
    // Claude's page is asked for the account by its email when another Claude account of the same AI is signed in: the
    // browser very likely holds that one's session, and would hand its login over without a word (v1 chooseAccountFirst).
    env.choose_email = [this](const std::string& account) {
        const auto info = win_sync_ ? sync::read_replicated_session_info(*win_sync_, shown_session()) : std::nullopt;
        std::string email;
        bool another = false;
        if (!info) return email;
        for (const auto& ai : sync::read_replicated_ai_infos(*win_sync_)) {
            if (ai.ai != info->ai) continue;
            for (const auto& a : ai.accounts) {
                if (a.name == account) email = a.email;
                else another = another || (a.provider == "claude" && !a.needs_sign_in);
            }
        }
        return another ? email : std::string();
    };
    env.account_of = [this](std::uint64_t session) {
        const auto info = win_sync_ ? sync::read_replicated_session_info(*win_sync_, session) : std::nullopt;
        return info ? info->account : std::string();
    };
    env.needs = [this](const std::string& account) {
        for (const auto& ai : win_sync_ ? sync::read_replicated_ai_infos(*win_sync_) : std::vector<sync::AiInfoRecord>{}) {
            for (const auto& a : ai.accounts) {
                if (a.name == account) return a.needs_sign_in;      // one fact of the account, the same with every AI
            }
        }
        return false;
    };
    env.connected = [this] { return win_sync_ && win_sync_->ready(); };
    env.signed_in = [this] {
        (void)shell_.sounds().raise(window::sound_event::kAccountSignedIn, shell_.client_lock().draws_content());
    };
    secrets_ = std::make_unique<WindowSecrets>(transport, std::move(env));
    shell_.set_secret_save_handler([this](const std::string&, const std::string& name, const std::string& value) {
        const auto ask = secrets_ ? secrets_->ask() : std::nullopt;
        // The very request the dialog shows, by its kind and names too: sign-ins count their own numbers.
        if (!ask || request_of(*ask) != shown_secret_ || name_of(*ask) != name ||
            ask->account != shell_.secret_dialog().card().account) {
            return window::Status::not_found("the request is no longer open");
        }
        // No value, or no code: not sent, and the dialog stays for one, still this request's.
        if (!secrets_->answer(*ask, signin::SecretValue(value))) return window::Status::refused("nothing to send");
        shown_secret_.clear();      // sent once, on this press; the dialog goes with it, as v1's did
        return window::Status::ok();
    });
}

// The account of the shown session, as its AI has it: one the AI is no longer given has no sign-in there (v1 activeChoice).
std::optional<sync::LinkedAccount> UnifiedWindowEngine::shown_account() const {
    const auto info = win_sync_ && secrets_ ? sync::read_replicated_session_info(*win_sync_, shown_session()) : std::nullopt;
    if (!info) return std::nullopt;
    for (const auto& ai : sync::read_replicated_ai_infos(*win_sync_)) {
        if (ai.ai != info->ai) continue;
        for (const auto& a : ai.accounts) {
            if (a.name == info->account) return a;
        }
    }
    return std::nullopt;
}

bool UnifiedWindowEngine::sign_in_takes_send() const {
    const auto account = shown_account();
    return account && secrets_->takes_send(account->name);
}

void UnifiedWindowEngine::sign_in_shown() {
    if (const auto account = shown_account()) secrets_->sign_in(shown_session(), account->name, account->provider);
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
        secret_went_ = input_now();
        return;
    }
    if (wanted.empty() || dialog.is_open()) return;
    const std::string asker = ask->asker.empty() ? std::string("nexus") : ask->asker;
    // Who asks and why, or what nexus says of it, in the game's words (v1 src/view.cpp askLine).
    namespace jl = starlark::detail;
    const auto said = call_view("scripts/views/secret_words.star", "ask_line",
                                "[" + jl::json_escape(ask->asker) + "," + jl::json_escape(ask->account) + "," +
                                    jl::json_escape(name_of(*ask)) + "," + jl::json_escape(ask->why) + "," +
                                    jl::json_escape(ask->own) + "]");
    jl::JsonValue line;
    std::string bad;
    // Without its words the card would not say who asks, or that it is a vault's entry: it waits for them.
    if (!said.ok || !jl::parse_json(said.result_json, line, bad) || line.as_string() == nullptr) return;
    // Tab 0: over the whole window, whichever tab is in front.
    if (shell_.open_ai_vault_prompt(0, asker, ask->account, name_of(*ask), wanted, *line.as_string()).is_ok()) {
        shown_secret_ = wanted;
    }
}

}  // namespace nexus::app::engine
