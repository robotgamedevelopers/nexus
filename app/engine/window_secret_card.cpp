// What the server asks this window for (window_secrets.h), and a sign-in's code, held in the shell's secret dialog
// (app/window/secret_dialog.h), whose field alone holds what is typed. The game draws its card
// (scripts/views/window_cards.star); without the Prax window, or while its script cannot draw, the hand-drawn one shows.
#include "app/engine/engine.h"

#include "app/engine/window_host.h"
#include "app/engine/window_secrets.h"
#include "app/signin/signin_hub.h"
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

std::string vault_request(const WindowSecrets::Vault& vault) { return "vault-" + std::to_string(vault.id); }

bool takes_a_value(const WindowSecrets::Vault& vault) {
    return vault.page == WindowSecrets::VaultPage::Write || vault.page == WindowSecrets::VaultPage::Saving;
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
    env.active_ai = [this]() -> std::string {
        const auto* tab = shell_.tab_strip().active_tab();
        if (tab == nullptr || tab->group != window::TabGroup::Ai || tab->session_id == 0 || !win_sync_) return {};
        const auto info = sync::read_replicated_session_info(*win_sync_, tab->session_id);
        return info ? info->ai : std::string();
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
        if (secrets_ && takes_a_value(secrets_->vault()) && shown_secret_ == vault_request(secrets_->vault())) {
            // Its card stays until the vault has it, and keeps what was typed for another try.
            if (!secrets_->save_vault(signin::SecretValue(value))) return window::Status::refused("nothing to save");
            shell_.secret_dialog().hold(true);      // what is kept for another try is what was sent
            return window::Status::busy("being saved");
        }
        const auto ask = secrets_ ? secrets_->ask() : std::nullopt;
        // The very request the dialog shows, by its kind and names too: sign-ins count their own numbers.
        if (!ask || request_of(*ask) != shown_secret_ || name_of(*ask) != name ||
            ask->account != shell_.secret_dialog().card().account) {
            return window::Status::not_found("the request is no longer open");
        }
        // No value, or no code: not sent, and the dialog stays for one, still this request's.
        if (!secrets_->answer(*ask, signin::SecretValue(value))) return window::Status::refused("nothing to send");
        secrets_->set_on_card({});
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
    // The vault's own pages come first, as in v1; an AI's ask waits until they are closed.
    if (shown_vault_ && !shell_.vault_card()) secrets_->close_vault();     // Escape, or a press outside
    const auto& vault = secrets_->vault();
    const bool open = vault.page != WindowSecrets::VaultPage::None, typed = takes_a_value(vault);
    shown_vault_ = open && !typed;
    shell_.set_vault_card(shown_vault_);
    const auto ask = open ? std::nullopt : secrets_->ask();
    const std::string wanted = typed ? vault_request(vault) : ask ? request_of(*ask) : std::string();
    const auto& dialog = shell_.secret_dialog();
    const bool showing = dialog.is_open() && !shown_secret_.empty() && dialog.card().request_id == shown_secret_;
    if (!shown_secret_.empty() && !showing) {
        // Escape, or a press outside, closed it: the person cancelled, for every window.
        // An ask is cancelled by its own name: a page of the vault may have opened since, and an ask that is no longer the
        // server's is not there to cancel.
        if (wanted == shown_secret_ && typed) secrets_->close_vault();
        else if (secrets_->on_card()) secrets_->cancel(*secrets_->on_card());
        secrets_->set_on_card({});
        shown_secret_.clear();
        return;     // the next one, if there is one, opens on the next tick
    }
    if (showing && wanted == shown_secret_) {
        if (typed) shell_.secret_dialog().hold(vault.page == WindowSecrets::VaultPage::Saving);
        return;
    }
    if (showing) {  // answered elsewhere, ended, or the window locked: it goes, and what was typed is wiped
        secrets_->set_on_card({});
        shown_secret_.clear();
        (void)shell_.cancel_secret_dialog(false);
        secret_went_ = input_now();
        return;
    }
    if (wanted.empty() || dialog.is_open()) return;
    if (typed) return open_vault_dialog(wanted);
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
    if (shell_.open_ai_vault_prompt(0, asker, ask->account, name_of(*ask), wanted, *line.as_string(),
                                    ask->own == signin::own_words::kVaultEntry ? signin::kVaultValueBytes : signin::kSecretValueBytes).is_ok()) {
        shown_secret_ = wanted;
        secrets_->set_on_card(ask);
    }
}

// The page that asks for an entry's value: the same field as an ask's, its value in the dialog alone.
void UnifiedWindowEngine::open_vault_dialog(const std::string& request) {
    namespace jl = starlark::detail;
    const auto& vault = secrets_->vault();
    // A layer whose words cannot be used leaves nexus's own.
    for (const std::string& layer : {window_layer(), std::string("{}")}) {
        const auto said = call_view("scripts/views/window_vault.star", "typed_line",
                                    "[" + jl::json_escape(vault.account) + "," + jl::json_escape(vault.name) + "," +
                                        jl::json_escape(vault.why) + "," + layer + "]");
        jl::JsonValue line;
        std::string bad;
        if (!said.ok || !jl::parse_json(said.result_json, line, bad) || line.as_string() == nullptr) continue;
        if (!shell_.open_ai_vault_prompt(0, "nexus", vault.account, vault.name, request, *line.as_string(), signin::kVaultValueBytes).is_ok()) break;
        shown_secret_ = request;
        return;
    }
    secrets_->close_vault();    // never a page nobody sees, which would hold back every ask
}

bool UnifiedWindowEngine::open_vault(const std::string& action, const std::string& name) {
    if (!secrets_ || !secrets_->open_vault(action, name)) return false;
    shown_vault_ = false;   // a card put away since the last beat was another page's
    show_secret_ask();      // its card is there on the press
    return secrets_->vault().page != WindowSecrets::VaultPage::None;
}

}  // namespace nexus::app::engine
