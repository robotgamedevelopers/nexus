// Secrets and sign-ins on the server (swap row 4.13, piece D5): the hub that decides (app/signin/signin_hub.h) over this
// engine's own store, vault, drivers and words, and the sealed channel to the window (app/signin/private_link.h).
//
// The engine holds one of these from open to close and gives it three calls: attach and detach with the window's
// transport, and tick on its loop. Nothing here waits, runs a program or reads the disk but for the vault's one write
// of a value the person gave, which the vault makes durable before it answers, as it does for every other caller.
//
// Where a value goes: from the sealed channel into the desk, and from the desk into the vault. It is in no record, no
// log line, no Starlark call and no reply. Its vault name is the importer's (migration::canonical_vault_secret_name),
// in the seat the importer would have chosen: the server's for a Claude account, whose login the server renews and hands
// to its drivers; else the first AI in ais.json that lists the account, else the server's. A Claude account with an email
// is ACCT_<ACCOUNT>_VERIFIED_CLAUDE_JSON there, one without is ACCT_<ACCOUNT>_OAUTH_TOKEN, and neither is ever the other.
//
// An account is refused, and so offered to be signed in, when a driver of a session on it says it has no login (the
// session is held for its sign-in, drivers::SessionSnapshot::sign_in_held). The person is asked then, again when a window
// links while it is still held, and again at each prompt sent to a held session. It is signed in again when a turn on it
// is answered, or when its login is stored here, which lets every session on it go on
// (DriverSessionManager::clear_account_sign_in_hold) where a stored login reaches the drivers
// (Env::login_reaches_drivers). Where it does not, nexus asks for none of itself:
// the person is not asked for what would change nothing. An AI's own ask is taken and stored either way, and the hold
// stays.
//
// What runs a provider's sign-in is set_runner's (app/engine/sign_in_runner.h, set as the engine opens). Without a
// provider's program there is none, and this server signs nobody in, and asks for a paste where a provider has one, as v1 does without its helper.
#pragma once

#include "app/engine/tool_asks.h"
#include "app/signin/private_link.h"
#include "app/signin/signin_hub.h"
#include "core/platform/platform.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace nexus::app::store { class Store; }
namespace nexus::app::vault { class VaultStore; }
namespace nexus::app::drivers { class DriverSessionManager; }

namespace nexus::app::drivers {
struct SessionConfig;
}

namespace nexus::app::engine {

// The account's own secret, or an AI's named entry, in the engine's vault.
class VaultSecretKeeper final : public signin::SecretKeeper {
public:
    struct Account {
        signin::HubAccount facts;
        std::string seat;       // whose vault seat holds its secrets
    };
    VaultSecretKeeper(vault::VaultStore& vault, std::vector<Account> accounts)
        : vault_(vault), accounts_(std::move(accounts)) {}

    bool takes(const std::string& account, const std::string& what, bool vault) const override;
    bool supportsVault() const override { return true; }
    // Removes every login name in `names` for `account` from each of `seats` (/logout): a seat never registered
    // holds nothing, and a name not there is success. False, with why, when the vault itself cannot be written.
    bool forget(const std::string& account, const std::vector<std::string>& seats,
                const std::vector<std::string>& names, std::string* why);
    signin::Kept keep(const std::string& account, const std::string& what, const signin::SecretValue& value,
                      std::string* why) override;
    signin::Kept keepVault(const std::string& ai, const std::string& account, const std::string& name,
                           const signin::SecretValue& value, std::string* why) override;

    // The entries of an AI's own vault, as the person's pages show them: never an account's login or a minted key, which
    // live in the same seat (takes). False when the vault could not be read.
    bool entries(const std::string& ai, const std::string& account, std::vector<std::string>& names) const;
    bool entry(const std::string& ai, const std::string& account, const std::string& name, signin::SecretValue& value);

private:
    const Account* find(const std::string& name) const;
    signin::Kept put(const std::string& seat, const std::string& name, const signin::SecretValue& value,
                     std::string* why);
    vault::VaultStore& vault_;
    std::vector<Account> accounts_;
};

class SecretService {
public:
    // The names of an AI's own secrets (VaultSecretKeeper::entries), none for one that never had a seat. False when its
    // vault could not be read.
    bool own_names(const std::string& ai, const std::string& account, std::vector<std::string>& names) const;
    struct Env {
        store::Store* store = nullptr;
        vault::VaultStore* vault = nullptr;
        drivers::DriverSessionManager* drivers = nullptr;
        // A function of scripts/views/secret_words.star with its JSON argument list, and its text; nothing when the
        // words could not be had, and then nothing is said.
        std::function<std::optional<std::string>(const std::string& fn, const std::string& args_json)> words;
        std::function<std::uint64_t()> now_ms;
        // Moves a session to another of its AI's accounts, as the person's own choice of it does. Unset: a sign-in to
        // another account leaves the session where it is.
        // False when it could not be moved: it is told so.
        std::function<bool(const std::string& session_id, const std::string& account)> switch_account;
        // Whether the provider confirmed the account's login, as last known: asked on the engine's loop, for every account
        // at the start, so it answers from memory and never runs a program or waits. Unset: only an answered turn does.
        std::function<bool(const std::string& account)> probe;
        // A driver is started with the login the vault holds for its account.
        bool login_reaches_drivers = false;
        // A login of `account` was stored just now: whatever else keeps a word on the account hears it. True when that let
        // the account's sessions go on too (Claude's renewal: UnifiedServerEngine::claude_sign_in_stored).
        std::function<bool(const std::string& account, bool claude)> stored{};
        // Another account whose login is in the home that a sign-in of `account` from this tab would write to; empty: none.
        std::function<std::string(const drivers::SessionConfig& tab, const std::string& account, const std::string& provider)>
            home_taken_by{};
    };
    // Reads accounts.json and ais.json of `state_dir`; with neither there, no account is known and nothing is asked.
    SecretService(Env env, const std::string& state_dir);
    ~SecretService();
    SecretService(const SecretService&) = delete;
    SecretService& operator=(const SecretService&) = delete;

    // Each window has a channel of its own, by the engine's name for the window.
    void attach(std::uint64_t window, sync::ChannelTransport& transport);
    void detach(std::uint64_t window);
    void tick();
    // The person sent this session a prompt: one held for its sign-in asks for it again, as v1's next start did.
    void prompted(const std::string& session_id);
    // /signin in this session: its account's sign-in is offered, though its login may still work (the person asks for
    // it); the window that sent it presses it (engine.cpp apply_draft_submission_results). Said in the session when there
    // is no way to sign it in.
    void sign_in_asked(const std::string& session_id);
    // /logout in this session (v1.0.80 src/server/server.cpp signOutWith, drivers.cpp retireForSignOut,
    // secret_files.cpp forgetClaude): the account's saved login is removed under the locks a sign-in takes, its idle
    // drivers are retired, and its sign-in is offered again, the conversation keeping its binding. Refused, said in
    // the session, while its sign-in runs or its work does. Starts that wait for its login end refused, by the gate.
    void sign_out(const std::string& session_id);

    // An AI's ask, on behalf of the session its connection is bound to: a secret of an account, or a named entry of the
    // AI's vault. A code when it is refused at once (signin::refusal); else empty, and `done` is called once, later,
    // with the answer: stored, or refused with v1's reason. It never carries the value.
    using Answered = std::function<void(const signin::SecretReply& reply)>;
    std::string ask(std::uint64_t session, const std::string& account, const std::string& what, const std::string& why,
                    Answered done);
    std::string ask_vault(std::uint64_t session, const std::string& name, Answered done, bool by_child);
    // The same for the AI's tool, in the words it reads: "stored", or "refused: " and v1's reason. Only while the session
    // has a turn open; when that turn ends it hears "refused: cancelled", and the person may still answer the card, whose
    // value is stored all the same (v1.0.80 docs/secrets.md, "A request outlives its asker").
    void ask_for_tool(const std::string& session, const std::string& account, const std::string& what, const std::string& why,
                      ToolAsks::Done done);
    // nexus_secrets set: a named entry of the AI's own vault, asked for and answered the same way, but for "cancelled".
    // The value goes from the dialog to the vault: no tool, and nobody waiting for this, is given it.
    void ask_vault_for_tool(const std::string& session, const std::string& name, bool by_child, ToolAsks::Done done);
    // The person stopped this session's turn, just now: before a prompt of theirs can end the stop.
    void stopped(const std::string& session);
    // The session's asker went (its connection closed): its answer is told to nobody.
    void forget_asker(std::uint64_t session);

    // The person's page of an AI's vault (asks_vault): what the window's sealed channel is answered.
    std::string vault_page(const signin::PrivateAction& action, signin::SecretValue& reply);
    signin::SignInHub& hub() { return *hub_; }
    void set_runner(signin::SignInHub::Runner runner, const std::string& host) { hub_->set_runner(std::move(runner), host); }
    std::vector<signin::HubAccount> accounts() const;
    // The AIs the account is given to, in the order of ais.json.
    std::vector<std::string> given_to(const std::string& account) const;
    bool window_linked() const {
        for (const auto& [name, link] : links_) {
            if (link->linked()) return true;
        }
        return false;
    }

private:
    struct Seen {
        std::string account;
        bool answered = false;
    };
    void ask_again(const std::string& account);
    void say(signin::SessionId id, const std::string& words, const std::vector<std::string>& args);
    void follow_holds();
    std::uint64_t tool_turn(const std::string& session);
    void tool_ask(const std::string& session, ToolAsks::Done done,
                  const std::function<std::string(std::uint64_t id, Answered answer)>& asks);
    void settle_tool_asks();
    std::map<std::string, std::uint64_t> stopped_turns_;    // by session: the turn the person stopped, until it is over
    std::string session_name(signin::SessionId id) const;

    // A Claude login's vault entries out of every seat that may hold one, under the renewal's lock.
    std::string forget_claude_login(const VaultSecretKeeper::Account& row);
    // Every home a saved login of `account` may be in: its sessions' account homes, then every linked AI's own.
    std::vector<std::string> homes_for(const std::string& account) const;

    Env env_;
    std::string state_dir_;
    std::vector<VaultSecretKeeper::Account> accounts_;
    std::map<std::string, std::set<std::string>> linked_;   // each AI's accounts
    std::vector<std::string> ais_;
    std::unique_ptr<VaultSecretKeeper> keeper_;
    std::unique_ptr<signin::SignInHub> hub_;
    std::map<std::uint64_t, std::unique_ptr<signin::PrivateServer>> links_;
    std::uint64_t beaten_ = 0;      // the window whose vault request may run last, in turn (tick)
    std::set<std::string> held_;                            // the accounts a session is held for, as last seen
    bool stored_ = false;                   // a login was stored since the last tick: its home is that account's now
    std::map<std::string, std::uint64_t> asked_for_;    // the flow /signin asked for, by account, until it ends
    std::map<std::string, Seen> seen_;                      // each session, as last seen
    bool followed_ = false;
    std::string answered_;                                  // the account whose turn was answered, while that is told
    std::map<std::uint64_t, Answered> waiting_;             // by the ask's own number
    std::map<std::uint64_t, std::uint64_t> asker_of_;       // the ask's number to its session
    ToolAsks tool_asks_;                                    // by the ask's own number: those a tool waits for
    std::uint64_t next_ask_ = 0;
};

}  // namespace nexus::app::engine
