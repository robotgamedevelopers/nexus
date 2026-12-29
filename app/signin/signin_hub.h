// The server's whole side of secrets and sign-ins: v1.0.80's Hub (src/sync/hub.cpp :4089-4892 and :4892-5130) for
// these two, over the desks it used (secrets.h, signin.h). It decides everything; a window only shows what it is given
// and sends what the person did. models/Secrets.tla and models/SignIn.tla are its models, bound to it by
// tests/secrets_walk.cpp and tests/signin_walk.cpp.
//
// Pure but for what Env does: no clock of its own, no file, no thread, no process. Everything the person reads is named
// here by a code and its facts (Env::tell, act's refusal) and worded in scripts/views/secret_words.star. No value, URL
// or code is ever in a log line, a reply, a code or its facts.
//
// Who a window is, is its link's: act() takes the token the server gave the link (private_link.h), never one a window
// names (v1 let a window name its own token once, Hub::fromLink; v2 has no such windows).
#pragma once

#include "private_state.h"
#include "secrets.h"
#include "signin.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::signin {

struct HubAccount {
    std::string name;
    std::string provider;
    std::string email;
    // v1 accounts::Account::requiresVerifiedEmail: a Claude account with an email signs in as that email, in the
    // browser, and never by a paste.
    bool requires_verified_email() const { return provider == "claude" && !email.empty(); }
};

struct HubSession {
    std::string ai;
    std::string account;
    bool primary = false;
};

// Why an ask (askSecret, askVaultSecret, requestSignIn) was refused before any request was made; empty: it was taken.
// The answer to a taken ask comes later, once, in Env::answered.
namespace refusal {
constexpr const char* kNoStore = "no-store";                // this server takes no secrets
constexpr const char* kBadName = "bad-name";                // the account, the file or the secret's name is no name
constexpr const char* kNoAccount = "no-account";            // no such account is set up
constexpr const char* kNotLinked = "not-linked";            // the account is not the asking AI's
constexpr const char* kVerifiedSignIn = "verified-sign-in"; // the account signs in in the browser, not by a paste
constexpr const char* kNoSuchFile = "no-such-secret";       // its provider documents no such secret
constexpr const char* kBadReason = "bad-reason";            // the reason is not one plain line (isSecretWhy)
constexpr const char* kNameTaken = "name-taken";            // the store would put it in another's place
constexpr const char* kNoSession = "no-session";            // the asker is no session here
constexpr const char* kNoId = "id-not-kept";                // the request's id could not be made durable
constexpr const char* kNoSignIn = "no-sign-in";             // this server does not sign the account in
}  // namespace refusal

// What nexus itself says on a request's card (SecretRequest::own), a code the window words.
namespace own_words {
constexpr const char* kLoginMissing = "login-missing";  // the account has no login it can use
constexpr const char* kNotOneToken = "not-one-token";   // what was pasted before was not one token
constexpr const char* kWindowTooOld = "window-too-old"; // no linked window signs in in the browser
constexpr const char* kVaultEntry = "vault-entry";      // a named entry of the AI's vault
constexpr const char* kVaultEntryChild = "vault-entry-child";  // the same, asked for by a sub-agent of the AI
}  // namespace own_words

// Why a window's action did nothing, for its card (act).
namespace act_refusal {
constexpr const char* kSessionChanged = "session-changed";  // the session or its account is not what the person saw
constexpr const char* kOfferChanged = "offer-changed";      // the sign-in the person chose is no longer the one there
constexpr const char* kHomeTaken = "home-taken:";          // and whose login the sign-in would replace
constexpr const char* kCannotPaste = "cannot-paste";        // the flow ends in a code this window cannot take
// And SignInDesk::code's own (signin.h code_refusal).
}  // namespace act_refusal

class SignInHub {
public:
    struct Env {
        // The next number of `sequence` (kSecretIdsClient, kSignInIdsClient), made durable before it is given, so that
        // no number is given twice across restarts. Nothing, with why, when it could not be kept.
        std::function<std::optional<std::uint64_t>(const std::string& sequence, std::string* why)> mint;
        std::function<std::vector<HubAccount>()> accounts;
        std::function<bool(const std::string& ai, const std::string& account)> linked;
        std::function<std::optional<HubSession>(SessionId session)> session;
        std::function<std::vector<SessionId>(const std::string& account)> sessions_on;
        // Another account whose login a sign-in of `account` pressed in this session would replace; empty or unset: none.
        std::function<std::string(SessionId session, const HubAccount& account)> home_taken_by;
        // Moves a session to another of its AI's accounts, as the person's own choice of it does.
        std::function<void(SessionId session, const std::string& account)> switch_account;
        // Whether the provider holds a login for the account now (v1's probe): asked before an enrolment is believed.
        std::function<bool(const std::string& account)> probe;
        // Whether a pasted login signs anything in. When it does not, nexus never asks for one of itself.
        bool pastes_sign_in = true;
        // The account became signed in: its held sessions go on (v1 Responder::signedIn).
        std::function<void(const std::string& account)> signed_in;
        // A line for one session's conversation: a function of secret_words.star and its text arguments. Only for a
        // value the person gave that was dropped, or a switch they asked for that did not happen (v1's rule).
        std::function<void(SessionId session, const std::string& words, const std::vector<std::string>& args)> tell;
        std::function<void(const SecretReply& reply)> answered;
        std::function<void(const std::string& line)> log;
        // For the walks and the tests alone: every note, shown or not, and every log line's own fields.
        std::function<void(const SecretNote& note)> noted;
        std::function<void(const SecretLog& line)> logged;
        std::function<void()> changed;          // what windows receive changed (stateFor)
        std::function<bool()> takers;           // whether a window that can show a secret's card is linked
        std::function<std::uint64_t()> now_ms;
    };

    // What runs a sign-in (v1 SignInHooks; the providers' work). Unset: this server signs nobody in, and an account
    // with no login is asked for by a paste where its provider has one.
    struct Runner {
        std::function<void(std::uint64_t id, const std::string& account, bool device)> start;
        std::function<void(const std::string& account)> stop;
        std::function<void(std::uint64_t id, const std::string& account, const SignInTarget& target,
                           const SecretValue& query)> replay;
        std::function<void(std::uint64_t id, const std::string& account, const SecretValue& code)> code;
        // Whether a linked window signs in in the browser. Unset: yes.
        std::function<bool()> takers;
        // Whether this server can sign the account in with its provider's program. Unset: yes. One it cannot is asked for by
        // a paste, where its provider has one, as without a runner.
        std::function<bool(const HubAccount& account)> signs_in;
        // Nothing signs in yet, and will.
        std::function<bool()> held;
    };

    // `keeper` may be null: then this server takes no secrets. Both outlive the hub.
    SignInHub(Env env, SecretKeeper* keeper) : env_(std::move(env)), keeper_(keeper) {}
    SignInHub(const SignInHub&) = delete;
    SignInHub& operator=(const SignInHub&) = delete;

    void set_runner(Runner runner, std::string host);
    // The accounts whose login works at the start (v1's probe at useAccounts).
    void start_signed_in(const std::set<std::string>& accounts) { signedIn_ = accounts; }

    // ---- What windows receive and send.
    PrivateState state_for(const std::string& window) const;
    // A window's action. Empty, or a code saying why it did nothing (act_refusal, code_refusal).
    std::string act(const std::string& window, const PrivateAction& action);
    void window_gone(const std::string& window);
    // The set of linked windows changed: with none left that signs in in the browser, a paste is asked for instead.
    void windows_changed();

    // ---- Asks. Empty when taken; else a code (refusal).
    std::string ask_secret(const SecretAsker& asker, const std::string& account, const std::string& what,
                           const std::string& why);
    std::string ask_vault_secret(const SecretAsker& asker, const std::string& name, bool by_child);
    std::string request_sign_in(const std::string& account);
    // The person chose the account for a session. The choice asks for no sign-in: an account counts as signed in until
    // its provider refuses it. Only one refused already in this run is offered again (v1 Hub::set; models/SignIn.tla
    // Select, then Need).
    void account_chosen(const std::string& account);

    // ---- What drivers and the runner report.
    void report_signed_in(const std::string& account, bool signed_in);
    // An offer nobody has pressed goes when its account cannot be signed in here any more (its home took another's login).
    void withdraw_stale_offers();
    std::string home_taken_by(SessionId session, const std::string& account) const;
    void sign_in_url(const std::string& account, std::uint64_t id, const SecretValue& url);
    void sign_in_code_wanted(const std::string& account, std::uint64_t id);
    void sign_in_paste_page(const std::string& account, std::uint64_t id, const SecretValue& url);
    void sign_in_printed(const std::string& account, const SecretValue& token);
    void sign_in_enrolled(const std::string& account, const std::string& provider, std::uint64_t id);
    // The flow (id), started for `asked`, ended with a login that is `actual`'s, kept there (v1 signInEnrolledAs): actual
    // is signed in, the sessions that waited for asked move to it, and nothing is asked again.
    void sign_in_enrolled_as(const std::string& asked, const std::string& actual, const std::string& provider,
                             std::uint64_t id);
    // A login was finished after its flow had ended (its deadline, a cancel that crossed it): it is there, and the
    // account is signed in all the same (models/SignIn.tla Print, EveryPrintTaken).
    void sign_in_late(const std::string& account);
    // The session whose tab the account's sign-in was last started from; 0 for none.
    SessionId pressed_in(const std::string& account) const;
    void sign_in_exited(const std::string& account, std::uint64_t id, const std::string& why);
    // An account now signs in in the browser alone (it was given an email): its open paste ends, said.
    void retire_paste(const std::string& account);

    // ---- Time and the end.
    std::optional<std::uint64_t> wake_at() const;   // when tick() next has something to do
    void tick();                                    // deadlines, retries, and nexus's own ask made again
    void drop();                                    // the server is ending

    // ---- For the walks and the tests: v1's own names.
    const std::set<std::string>& signed_in() const { return signedIn_; }
    const std::set<std::string>& refused() const { return refused_; }
    const SignInDesk& sign_ins() const { return signIns_; }
    const SecretDesk& secrets() const { return desk_; }
    void expire_secrets();
    void retry_secrets();
    std::optional<std::string> reask_secrets();
    bool reask_pending() const { return !reask_.empty(); }
    void expire_sign_ins();
    void drop_sign_ins();
    void drop_secrets();
    void inject_claim_fault() { signIns_.injectClaimFault(); }
    void inject_callback_fault() { signIns_.injectCallbackFault(); }
    void inject_echo_fault() { desk_.injectEchoFault(); }
    void inject_select_fault() { selectFault_ = true; }

private:
    std::optional<HubAccount> account(const std::string& name) const;
    std::uint64_t now() const { return env_.now_ms ? env_.now_ms() : 0; }
    void log(const std::string& line) const { if (env_.log) env_.log(line); }
    bool signs_in(const std::string& account) const;
    bool paste_instead() const;
    void ask_paste_login(const std::string& account);
    void need_sign_in(const std::string& account);
    // `own`: the words are nexus's (own_words), else null and `why` is the asker's.
    std::string ask(SecretAsker asker, const std::string& account, const std::string& what, const std::string& why,
                    const char* own);
    std::string enqueue(const SecretAsker& asker, const std::string& account, const std::string& what,
                        const std::string& why, const char* own, bool vault);
    std::string act_sign_in(const std::string& window, const PrivateAction& action);
    std::string act_claim(const std::string& window, const PrivateAction& action);
    void do_secrets(const SecretEffects& effects);
    void do_sign_ins(const SignInEffects& effects);
    void switch_signed_in(const std::string& account);
    void drop_switches(const std::string& account);
    void note_account(const std::string& account, const std::string& text) const;

    Env env_;
    SecretKeeper* keeper_ = nullptr;
    std::optional<Runner> runner_;
    SecretDesk desk_;
    SignInDesk signIns_;
    std::set<std::string> signedIn_;
    std::set<std::string> refused_;     // refused by their provider in this run
    std::map<std::uint64_t, std::string> own_;  // the open requests whose words are nexus's own
    std::uint64_t unkept_ = ~std::uint64_t{0};  // names a captured login whose id could not be kept: each its own
    std::map<std::string, std::set<SessionId>> switchOnSignIn_;     // sessions that move once the account signs in
    std::map<SessionId, std::deque<std::uint64_t>> askTimes_;
    std::deque<std::pair<std::string, std::string>> reask_;
    std::map<std::string, SessionId> pressed_;      // by account: the tab its sign-in was claimed from
    bool selectFault_ = false;
};

}  // namespace nexus::app::signin
