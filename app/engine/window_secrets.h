// The window's side of secrets and sign-ins (swap row 4.13, piece D5): what the server asked for, what the person does
// about it, and the browser. v1.0.80's LinkSecrets and LinkSignIn (src/frame_host.h, src/frame_host.cpp :218-600,
// :960-1108, :1409-1465), over the sealed channel (app/signin/private_link.h) and the pieces v1 had for it
// (signin::SecretPrompt, SignInOpener, SignInGate, SignInNotices).
//
// The card (piece W7) shows ask() and draws nothing of a value: its field holds one, this gives it to the server. What
// the game reads is facts_json(): codes and names, never a value, a URL or a code to type. The code a vendor's device
// page asks for is shown to the person: device_code(), given to the game as its session's (window_sections/session.cpp).
//
// One step a tick, and nothing waits. A page opens in the browser only after the person pressed for that account in
// this window, and only on an address its provider's sign-in may use (signin::parseOfferedSignInUrl).
//
// While the client is locked the window has no ask, no facts and no notices, takes no step (no claim, no page, no
// callback sent up), and what was typed is wiped (v1 LinkSignIn::lock, LinkSecrets::lock).
#pragma once

#include "app/signin/private_link.h"
#include "app/signin/sign_in_notices.h"
#include "app/signin/signin.h"
#include "app/signin/signin_gate.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace nexus::app::engine {

class WindowSecrets {
public:
    struct Env {
        // Opens an address in the system's browser; false when it cannot. Unset: no page is opened, and the person is
        // told so (notice "no-browser").
        std::function<bool(const std::string& url)> open_url;
        // The window's own machine, and whether the server is known to be it (the local pair).
        std::string host_name;
        bool same_machine = false;
        // The session and account of the tab that shows; {0, ""} for a tab with neither.
        std::function<std::pair<std::uint64_t, std::string>()> active;
        // The AI of the session of the tab that shows; empty for none, or none told of yet.
        std::function<std::string()> active_ai;
        // The email Claude's page is asked to choose before it authorizes, for a sign-in to `account` beside another
        // signed in already (v1 FrameHost::chooseAccountFirst); empty: the address is opened as it came.
        std::function<std::string(const std::string& account)> choose_email;
        // The account a session is on now; the sign-in of another says nothing in its tab. Unset: not asked.
        std::function<std::string(std::uint64_t session)> account_of;
        // Whether the server says that `account` needs a sign-in; and whether this window holds the server's state. A link that
        // drops is told by link_lost.
        std::function<bool(const std::string& account)> needs;
        std::function<bool()> connected;
        // A sign-in this window was in ended, and the server says the account is signed in.
        std::function<void()> signed_in;
        // A test's gate in place of a real one on this machine's loopback.
        std::function<std::unique_ptr<signin::SignInGate>(const signin::SignInTarget& target)> open_gate;
    };

    WindowSecrets(sync::ChannelTransport& transport, Env env);
    WindowSecrets(const WindowSecrets&) = delete;
    WindowSecrets& operator=(const WindowSecrets&) = delete;

    void tick();
    // The link to the server ended, or is back after it did (UnifiedWindowEngine::tick_window_sync, before tick): nothing said
    // over it stands. A new server under the same link says so itself.
    void link_lost();
    // Whether the exchange with the server is made: it can ask this window for a secret.
    bool linked() const { return link_.linked(); }
    void lock();
    void unlock() { locked_ = false; }

    // ---- The card.
    enum class AskKind : std::uint8_t { Secret, Code };
    struct Ask {
        AskKind kind = AskKind::Secret;
        std::uint64_t id = 0;       // its own among asks of its kind
        std::string account;
        std::string what;           // a secret's name; empty for a code
        std::string asker;          // the AI that asked; empty for nexus itself and for a code
        std::string why;            // the asker's words
        std::string own;            // or nexus's, as a code (signin::own_words)
        std::string provider;       // a code's
    };
    // What the card asks for now: this window's sign-in code first, else the oldest request not answered here.
    std::optional<Ask> ask() const;
    // Return and Escape on the card. A value with nothing in it but blanks, or that is no code for a code, is not sent:
    // false, and the card stays.
    bool answer(const Ask& ask, signin::SecretValue value);
    void cancel(const Ask& ask);
    // The ask the card shows, kept by whoever shows it, so that it is that one which is cancelled when it is put away.
    const std::optional<Ask>& on_card() const { return on_card_; }
    void set_on_card(std::optional<Ask> ask) { on_card_ = std::move(ask); }

    // ---- The person's own pages of the vault of the AI in front (v1 LinkSecrets::openVault and on). They close, and
    // all they hold is wiped, when another tab or account is in front, the link ends or the window locks.
    enum class VaultPage : std::uint8_t { None, Waiting, Saving, Names, Read, Write, Message };
    struct Vault {
        VaultPage page = VaultPage::None;
        std::uint64_t id = 0;               // another each time one opens
        std::uint64_t session = 0;
        std::string ai;
        std::string account;
        std::string name;                   // the entry; empty for the names
        std::string why;                    // the card's words, by their name in the layer's ui_text; empty for none
        std::vector<std::string> names;
        std::string lit;                    // the name that is lit
    };
    // `action`: names, show or set. False when no AI's session with an account is in front, or no server is heard.
    bool open_vault(std::string_view action, const std::string& name);
    void close_vault();
    const Vault& vault() const { return vault_; }
    // The entry shown, for the element that draws it alone; empty for none, and while locked.
    std::string_view vault_value() const { return locked_ ? std::string_view() : std::string_view(vault_value_.bytes()); }
    bool point_vault(const std::string& name);
    // Return on the page that asks for a value. False when there is none, or it is on its way already.
    bool save_vault(signin::SecretValue value);

    // ---- Sign-ins.
    // The person pressed Sign in for `account` in the tab of `session` (v1 activateSignIn, startSessionLogin). `ai`
    // non-empty enrolls one of that AI's accounts and moves no session. Pressed again, it opens the page again.
    void sign_in(std::uint64_t session, const std::string& account, const std::string& provider,
                 const std::string& ai = std::string());
    // Whether a press that would send a prompt signs `account` in instead (v1 FrameHost::signInTakesEnter): its provider
    // refused it (Env::needs) and the server offers its sign-in, or this window is in that sign-in. With no link the press
    // says so and keeps what is typed. Where the server can run no sign-in the prompt goes, and tries the login again.
    bool takes_send(const std::string& account) const;
    // Whether a code to type on a vendor's page may show (device_code): asked before anything of it is read.
    bool in_a_sign_in() const { return !mine_.empty(); }
    // The person did something in the tab of `session`: its notice ends (signin::SignInNotices).
    void person_acted(std::uint64_t session) { notices_.personActed(session); }
    // The code to type on the vendor's page this window opened for `account`; empty for none.
    std::string device_code(const std::string& account) const;

    // ---- What the game reads.
    // {"linked", "ask": {kind, id, account, what, asker, why, own, provider} or null, "sign_ins": [{id, account,
    //  provider, holder: "none" | "here" | "elsewhere", opened, code_wanted, device}], "notices": {session: {code,
    //  account, provider, detail}}, "vault": {page, account, name, why, names, lit} or null}; "{}" while locked.
    std::string facts_json() const;
    // Changes when facts_json would.
    std::uint64_t revision() const { return revision_; }

private:
    struct Notice {
        std::string code;       // secret_words.star notice_text
        std::string account;
        std::string provider;
        std::string detail;
    };
    bool here(const signin::SignInOffer& offer) const;
    bool can_open_private_page() const { return env_.same_machine; }
    bool off_machine(const std::string& provider) const;
    bool mine(const signin::SignInOffer& offer) const { return !token().empty() && offer.opener == token(); }
    const std::string& token() const { return link_.state().self; }
    bool owns_active(const std::string& account) const;
    const signin::SignInOffer* offer_for(const std::string& account) const;
    const signin::SignInOffer* code_offer() const;
    void took_state();
    void poll_gate();
    void close_gate();
    void choose(const std::string& account);
    std::string reopen(const signin::SignInOffer& offer);
    bool open_page(const signin::SignInOffer& offer, const signin::SecretValue& url);
    void step();
    std::uint64_t send(signin::PrivateActionKind kind, std::uint64_t request, signin::SecretValue value = {});
    void settle_answers();
    void ask_vault(signin::PrivateActionKind kind, signin::SecretValue value = {});
    void settle_vault();
    bool vault_in_front() const;
    void say(std::uint64_t session, bool progress, const Notice& notice);
    void say_for(const std::string& account, bool progress, const std::string& code, const std::string& detail = {});

    Env env_;
    signin::PrivateWindow link_;
    std::uint64_t seen_ = 0;
    signin::SecretPrompt prompt_;
    signin::SignInOpener opener_;
    std::unique_ptr<signin::SignInGate> gate_;
    std::uint64_t gate_flow_ = 0;
    bool locked_ = false;
    std::optional<std::string> active_account_;
    std::map<std::string, std::uint64_t> claim_sessions_;           // which tab's session an account's sign-in is for
    std::map<std::string, std::uint64_t> pending_claims_;           // the claim's action, until it is answered
    struct SentCode {
        std::uint64_t action = 0;
        std::uint64_t flow = 0;
        std::string account;
    };
    std::map<std::uint64_t, SentCode> codes_sent_;                  // by flow
    std::set<std::uint64_t> codes_put_away_;                        // Escape, until Sign in is pressed again
    std::set<std::uint64_t> device_wait_said_;
    std::map<std::string, std::uint64_t> mine_;                     // the flows this window is in, by account
    std::set<std::uint64_t> declined_;                              // those it ended itself (choose)
    // Those that ended with nothing offered after them: signed in once the server says so. An offer can also go because
    // another ask for the login is open, or the login that came could not be kept.
    std::map<std::string, std::uint64_t> gone_;                     // the account, and its tab's session
    // Claude's page is asked for the account by its email, and after a try that did so and did not finish, opened as it
    // came: no sign-in is ever stuck on a form of the address that does not work (v1 askedForAccount_, plainNext_).
    std::set<std::string> asked_by_email_;
    std::set<std::string> plain_next_;
    void settle_flows();
    void settle_gone();
    bool connected() const { return link_.linked() && (!env_.connected || env_.connected()); }
    bool still_on(const std::string& account) const;
    signin::SignInNotices notices_;                                 // each text a Notice as JSON
    std::optional<Ask> on_card_;
    Vault vault_;
    signin::SecretValue vault_value_;
    std::uint64_t vault_action_ = 0;    // the one not answered yet
    std::uint64_t vaults_ = 0;
    std::uint64_t revision_ = 1;
    std::string last_facts_;
};

}  // namespace nexus::app::engine
