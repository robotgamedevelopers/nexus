#include "signin_hub.h"

#include <algorithm>
#include <cstdio>
#include <iterator>

namespace nexus::app::signin {

namespace {

// v1 accounts::isName: 1 to 64 letters, digits, '-', '_' and '.', not starting with '.' or '-'.
bool is_name(const std::string& s) {
    if (s.empty() || s.size() > 64 || s.front() == '.' || s.front() == '-') return false;
    return std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
               c == '.';
    });
}

// What request `id` asked for, from the step's own answers.
std::string what_of(const SecretEffects& effects, std::uint64_t id) {
    for (const SecretReply& r : effects.replies) {
        if (r.id == id) return r.what;
    }
    return std::string();
}

}  // namespace

std::optional<HubAccount> SignInHub::account(const std::string& name) const {
    if (!env_.accounts) return std::nullopt;
    for (HubAccount& a : env_.accounts()) {
        if (a.name == name) return std::move(a);
    }
    return std::nullopt;
}

void SignInHub::note_account(const std::string& account, const std::string& text) const {
    // A line about an account's login the person is not shown (v1 noteAccount): the log has it, no conversation does.
    log("account " + account + ": " + text);
}

// ---------------------------------------------------------------------------------------------------------------------
// What windows receive and send

PrivateState SignInHub::state_for(const std::string& window) const {
    PrivateState s;
    s.self = window;
    s.requests = desk_.open();
    for (SecretRequest& r : s.requests) {
        if (const auto it = own_.find(r.id); it != own_.end()) r.own = it->second;
    }
    s.offers = signIns_.offersFor(window);
    return s;
}

std::string SignInHub::act(const std::string& window, const PrivateAction& action) {
    switch (action.kind) {
        case PrivateActionKind::SecretAnswer:
        case PrivateActionKind::SecretCancel:
            if (keeper_ == nullptr) {
                log(describe(action) + " dropped: this server takes no secrets");
                return {};
            }
            do_secrets(action.kind == PrivateActionKind::SecretCancel
                           ? desk_.cancel(action.request)
                           : desk_.answer(action.request, action.secret, *keeper_, now()));
            return {};
        case PrivateActionKind::SignInClaim:
        case PrivateActionKind::SignInOpened:
        case PrivateActionKind::SignInCallback:
        case PrivateActionKind::SignInCancel:
        case PrivateActionKind::SignInCode:
            break;
        case PrivateActionKind::VaultNames:     // not the hub's (private_link.h Hooks::vault)
        case PrivateActionKind::VaultShow:
        case PrivateActionKind::VaultSet:
            return kNoVault;
    }
    if (!runner_ || !isClaimToken(window)) {
        log(describe(action) + " dropped: this server signs nothing in in the window");
        return refusal::kNoSignIn;
    }
    return act_sign_in(window, action);
}

std::string SignInHub::act_sign_in(const std::string& window, const PrivateAction& action) {
    switch (action.kind) {
        case PrivateActionKind::SignInClaim:
            return act_claim(window, action);
        case PrivateActionKind::SignInCancel:
            do_sign_ins(signIns_.cancel(action.request, window));
            return {};
        case PrivateActionKind::SignInOpened:
            do_sign_ins(signIns_.opened(action.request, window));
            return {};
        case PrivateActionKind::SignInCode: {
            // models/SignInPaste.tla CodeWith: from the flow's holder alone, once, while its process waits.
            std::string why;
            do_sign_ins(signIns_.code(action.request, window, action.secret, &why));
            return why;
        }
        case PrivateActionKind::SignInCallback:
            do_sign_ins(signIns_.callback(action.request, window, action.secret));
            return {};
        case PrivateActionKind::VaultNames:
        case PrivateActionKind::VaultShow:
        case PrivateActionKind::VaultSet:
        case PrivateActionKind::SecretAnswer:
        case PrivateActionKind::SecretCancel:
            break;
    }
    return {};
}

std::string SignInHub::act_claim(const std::string& window, const PrivateAction& action) {
    std::uint64_t id = action.request;
    if (!action.account.empty() || action.session != 0) {
        // The card names the exact session and account the person chose: checked again here, after any change still on
        // its way, before a flow is made or claimed.
        const std::optional<HubSession> s = env_.session ? env_.session(action.session) : std::nullopt;
        const auto linked = [&](const std::string& ai) { return env_.linked && env_.linked(ai, action.account); };
        if (const std::string holder = home_taken_by(action.session, action.account); !holder.empty()) return act_refusal::kHomeTaken + holder;
        const bool out = signs_in(action.account) && signedIn_.count(action.account) == 0;
        if (!action.ai.empty()) {
            // Enrolling an account of the AI's leaves every session where it is.
            const bool own = s && s->ai == action.ai && (s->primary ? s->account == action.account : linked(s->ai));
            if (!own || !out) return act_refusal::kSessionChanged;
        } else if (s && !action.account.empty() && s->account != action.account && !s->primary && linked(s->ai) &&
                   signs_in(action.account)) {
            // A login switch: the session stays where it is until the sign-in succeeds, then moves; to an account
            // signed in already it moves now.
            if (signedIn_.count(action.account) != 0) {
                if (env_.switch_account) env_.switch_account(action.session, action.account);
                return {};
            }
            switchOnSignIn_[action.account].insert(action.session);
        } else if (!s || action.account.empty() || s->account != action.account || !out ||
                   (!s->primary && !linked(s->ai))) {
            return act_refusal::kSessionChanged;
        }
        if (id == 0) need_sign_in(action.account);
        const auto flow = signIns_.flowOf(action.account);
        if (!flow || (id != 0 && flow->first != id)) {
            if (const auto p = switchOnSignIn_.find(action.account); p != switchOnSignIn_.end()) {
                p->second.erase(action.session);
                if (p->second.empty()) switchOnSignIn_.erase(p);
            }
            return act_refusal::kOfferChanged;
        }
        id = flow->first;
        pressed_[action.account] = action.session;
    }
    // A flow that ends in a pasted code goes only to a window that takes one.
    for (const SignInOffer& o : signIns_.offers()) {
        if (o.id == id && signsInByPastedCode(o.provider) && !action.pastes_code) {
            log("sign-in " + std::to_string(id) + ": " + o.account +
                ": a claim from a window that cannot take a pasted code, refused");
            return act_refusal::kCannotPaste;
        }
    }
    do_sign_ins(signIns_.claim(id, window, now(), action.off_machine));
    return {};
}

void SignInHub::window_gone(const std::string& window) {
    do_sign_ins(signIns_.windowGone(window));
}

void SignInHub::windows_changed() {
    if (!paste_instead()) return;
    SignInEffects out;
    std::set<std::string> browser_only;
    if (env_.accounts) {
        for (const HubAccount& a : env_.accounts()) {
            if (a.requires_verified_email()) browser_only.insert(a.name);
        }
    }
    const std::vector<std::string> accounts = signIns_.fallBack(&out, browser_only);
    do_sign_ins(out);
    for (const std::string& a : accounts) ask_paste_login(a);
}

// ---------------------------------------------------------------------------------------------------------------------
// Asks

std::string SignInHub::ask_secret(const SecretAsker& asker, const std::string& name, const std::string& what,
                                  const std::string& why) {
    return ask(asker, name, what, why, asker.session == 0 ? own_words::kLoginMissing : nullptr);
}

std::string SignInHub::ask(SecretAsker asker, const std::string& name, const std::string& what, const std::string& why,
                           const char* own) {
    if (keeper_ == nullptr) return refusal::kNoStore;
    // The account and the file are names before they reach any line: what an AI writes in them cannot forge one.
    if (!is_name(name) || !is_name(what)) return refusal::kBadName;
    const std::optional<HubAccount> a = account(name);
    if (!a) return refusal::kNoAccount;
    if (asker.session != 0) {
        // Who asks is what the server knows of the session, never what the ask says of itself.
        const std::optional<HubSession> s = env_.session ? env_.session(asker.session) : std::nullopt;
        if (!s) return refusal::kNoSession;
        const bool its = s->primary ? s->account == name : env_.linked && env_.linked(s->ai, name);
        if (!its) return refusal::kNotLinked;
        asker.name = s->ai;     // the name on the card is the session's own AI
    }
    if (a->requires_verified_email() && what == loginFile(a->provider)) return refusal::kVerifiedSignIn;
    const std::vector<std::string> files = secretFiles(a->provider);
    if (std::find(files.begin(), files.end(), what) == files.end()) return refusal::kNoSuchFile;
    if (!keeper_->takes(name, what, false)) return refusal::kNameTaken;
    if (!isSecretWhy(why)) return refusal::kBadReason;
    return enqueue(asker, name, what, why, own, false);
}

std::string SignInHub::ask_vault_secret(const SecretAsker& asker, const std::string& name, bool by_child) {
    if (keeper_ == nullptr) return refusal::kNoStore;
    if (!isVaultSecretName(name)) return refusal::kBadName;
    const std::optional<HubSession> s =
        asker.session != 0 && env_.session ? env_.session(asker.session) : std::nullopt;
    if (!s || s->ai.empty()) return refusal::kNoSession;
    if (!keeper_->supportsVault()) return refusal::kNoStore;
    if (s->account.empty()) return refusal::kNoAccount;
    if (!s->primary && !(env_.linked && env_.linked(s->ai, s->account))) return refusal::kNotLinked;
    if (!keeper_->takes(s->account, name, true)) return refusal::kNameTaken;
    SecretAsker known = asker;
    known.name = s->ai;     // the vault entry's AI is the session's own
    return enqueue(known, s->account, name, std::string(),
                   by_child ? own_words::kVaultEntryChild : own_words::kVaultEntry, true);
}

std::string SignInHub::enqueue(const SecretAsker& asker, const std::string& name, const std::string& what,
                               const std::string& why, const char* own, bool vault) {
    // One open ask per asker, and a few a minute: refused busy at once, before a request is made or an id minted.
    if (asker.session != 0) {
        const std::uint64_t at = now();
        std::deque<std::uint64_t>& times = askTimes_[asker.session];
        while (!times.empty() && times.front() + kSecretAskWindowMs <= at) times.pop_front();
        const bool pending = desk_.waiting(asker.session);
        if (pending || times.size() >= kSecretAsksPerWindow) {
            do_secrets(desk_.refuseAtOnce(asker, name, what,
                                          pending ? "one of its asks is open already"
                                                  : "it asked " + std::to_string(times.size()) +
                                                        " times in the last minute"));
            return {};
        }
        times.push_back(at);
    }
    std::string failed;
    const std::optional<std::uint64_t> id = env_.mint ? env_.mint(kSecretIdsClient, &failed) : std::nullopt;
    if (!id) {
        log("secret ask for " + name + ": the request's id was not kept: " + failed);
        return refusal::kNoId;
    }
    const bool takers = env_.takers && env_.takers();
    if (own != nullptr) own_[*id] = own;
    do_secrets(vault ? desk_.askVault(*id, asker, name, what, why, takers, now())
                     : desk_.ask(*id, asker, name, what, why, takers, now()));
    return {};
}

std::string SignInHub::request_sign_in(const std::string& name) {
    if (!is_name(name)) return refusal::kBadName;
    const std::optional<HubAccount> a = account(name);
    if (!a) return refusal::kNoAccount;
    if (!hasSignIn(a->provider) || !signs_in(name)) return refusal::kNoSignIn;
    if (signedIn_.count(name) != 0) return {};
    need_sign_in(name);
    return {};
}

void SignInHub::account_chosen(const std::string& name) {
    if (signs_in(name) && (refused_.count(name) != 0 || selectFault_)) need_sign_in(name);
}

// ---------------------------------------------------------------------------------------------------------------------
// Sign-ins

void SignInHub::set_runner(Runner runner, std::string host) {
    runner_ = std::move(runner);
    signIns_.setHost(std::move(host));
    if (!env_.accounts) return;
    // Every account refused in this run that signs in in the app: a flow each (v1 needAll).
    for (const HubAccount& a : env_.accounts()) {
        if (refused_.count(a.name) != 0 && signedIn_.count(a.name) == 0 && signs_in(a.name)) need_sign_in(a.name);
    }
}

bool SignInHub::signs_in(const std::string& name) const {
    const std::optional<HubAccount> a = account(name);
    return runner_.has_value() && keeper_ != nullptr && a && hasSignIn(a->provider) &&
           (!runner_->signs_in || runner_->signs_in(*a));
}

bool SignInHub::paste_instead() const {
    return runner_ && runner_->takers && env_.takers && env_.takers() && !runner_->takers();
}

void SignInHub::ask_paste_login(const std::string& name) {
    const std::optional<HubAccount> a = account(name);
    if (!a || signedIn_.count(name) != 0 || loginFile(a->provider).empty() || desk_.busy(name)) return;
    (void)ask(SecretAsker{}, name, loginFile(a->provider), std::string(), own_words::kWindowTooOld);
}

void SignInHub::need_sign_in(const std::string& name) {
    const std::optional<HubAccount> a = account(name);
    if (!a || signedIn_.count(name) != 0 || signIns_.live(name) || desk_.busy(name)) return;
    if (paste_instead() && !a->requires_verified_email()) {
        ask_paste_login(name);
        return;
    }
    std::string failed;
    const std::optional<std::uint64_t> id = env_.mint ? env_.mint(kSignInIdsClient, &failed) : std::nullopt;
    if (!id) {
        log(name + ": a sign-in was not started: its id was not kept: " + failed);
        return;
    }
    do_sign_ins(signIns_.need(*id, name, a->provider));
}

void SignInHub::report_signed_in(const std::string& name, bool in) {
    const std::optional<HubAccount> a = account(name);
    if (!a) return;
    if (in && a->requires_verified_email()) in = env_.probe && env_.probe(name);
    if (in) {
        refused_.erase(name);
        signedIn_.insert(name);
        switch_signed_in(name);
        // Signed in otherwise (a paste, its driver): a flow for it ends, its process ended.
        if (signIns_.live(name)) do_sign_ins(signIns_.signedIn(name));
        return;
    }
    refused_.insert(name);
    signedIn_.erase(name);
    if (signs_in(name)) {
        need_sign_in(name);
        return;
    }
    if (runner_ && runner_->held && runner_->held()) return;  // offered at the person's word (set_runner)
    // No sign-in here for its provider: nexus itself asks for the login by one paste, unless a request for it is open
    // or its value held already.
    if (!env_.pastes_sign_in || keeper_ == nullptr || loginFile(a->provider).empty() || desk_.busy(name)) return;
    (void)ask_secret(SecretAsker{}, name, loginFile(a->provider), std::string());
}

std::string SignInHub::home_taken_by(SessionId session, const std::string& name) const {
    const std::optional<HubAccount> a = account(name);
    return a && env_.home_taken_by ? env_.home_taken_by(session, *a) : std::string();
}

void SignInHub::withdraw_stale_offers() {
    if (!env_.accounts) return;
    for (const HubAccount& a : env_.accounts()) {
        const auto flow = signIns_.flowOf(a.name);
        if (flow && flow->second == SignInState::Needed && !signs_in(a.name)) do_sign_ins(signIns_.signedIn(a.name));
    }
}

void SignInHub::sign_in_url(const std::string& name, std::uint64_t id, const SecretValue& url) {
    do_sign_ins(signIns_.url(name, id, url));
}

void SignInHub::sign_in_code_wanted(const std::string& name, std::uint64_t id) {
    do_sign_ins(signIns_.codeWanted(name, id));
}

void SignInHub::sign_in_paste_page(const std::string& name, std::uint64_t id, const SecretValue& url) {
    do_sign_ins(signIns_.pastePage(name, id, url));
}

void SignInHub::sign_in_printed(const std::string& name, const SecretValue& token) {
    const std::optional<HubAccount> a = account(name);
    if (!a || a->provider != "claude" || a->requires_verified_email() || keeper_ == nullptr) return;
    const auto flow = signIns_.flowOf(name);
    const bool running = flow && signInRunning(flow->second);
    // A subscription's login, not an API key nor anything else the process printed.
    if (!isSubscriptionToken(token)) {
        if (!running) {
            log(name + ": a sign-in's process printed, after its sign-in ended, a login that is not a subscription's: "
                       "dropped");
            return;
        }
        do_sign_ins(signIns_.exited(name, flow->first, "it printed a login that is not a subscription's"));
        if (runner_ && runner_->stop) runner_->stop(name);
        return;
    }
    // In time the flow is captured; late, the login is stored all the same (models/SignIn.tla Print, EveryPrintTaken).
    SignInEffects e;
    signIns_.printed(name, &e);
    do_sign_ins(e);
    std::string failed;
    const std::optional<std::uint64_t> id = env_.mint ? env_.mint(kSecretIdsClient, &failed) : std::nullopt;
    if (!id) {
        log(name + ": the login's request id was not kept (" + failed + "); it is written all the same");
    }
    do_secrets(desk_.capture(id ? *id : unkept_--, name, loginFile(a->provider), token, *keeper_, now()));
    if (signedIn_.count(name) == 0 && !desk_.busy(name)) need_sign_in(name);
}

void SignInHub::sign_in_enrolled(const std::string& name, const std::string& provider, std::uint64_t id) {
    const auto flow = signIns_.flowOf(name);
    const std::optional<HubAccount> a = account(name);
    if (!flow || flow->first != id || !signInRunning(flow->second) || !a || a->provider != provider) return;
    if (!env_.probe || !env_.probe(name)) {
        sign_in_exited(name, id, "the provider did not confirm this account's enrollment");
        return;
    }
    SignInEffects effects;
    signIns_.printed(name, &effects);
    do_sign_ins(effects);
    report_signed_in(name, true);
    if (env_.signed_in) env_.signed_in(name);
}

void SignInHub::sign_in_enrolled_as(const std::string& asked, const std::string& actual, const std::string& provider,
                                    std::uint64_t id) {
    const auto flow = signIns_.flowOf(asked);
    const std::optional<HubAccount> a = account(asked);
    if (!flow || flow->first != id || !signInRunning(flow->second) || !a || a->provider != provider) return;
    const std::optional<HubAccount> b = account(actual);
    if (!b || actual == asked || b->provider != provider || !env_.probe || !env_.probe(actual)) {
        sign_in_exited(asked, id, "the login could not be kept under the account it belongs to");
        return;
    }
    // Who moves: the sessions waiting on asked's sign-in to switch, and those on asked itself, which has no login.
    std::set<SessionId> moving;
    if (const auto it = switchOnSignIn_.find(asked); it != switchOnSignIn_.end()) {
        moving = std::move(it->second);
        switchOnSignIn_.erase(it);
    }
    if (signedIn_.count(asked) == 0 && env_.sessions_on) {
        for (const SessionId s : env_.sessions_on(asked)) moving.insert(s);
    }
    if (!moving.empty()) switchOnSignIn_[actual].insert(moving.begin(), moving.end());
    SignInEffects effects = signIns_.exited(asked, id, "its login is " + actual + "'s, kept there");
    effects.notes.clear();      // nothing failed
    do_sign_ins(effects);
    report_signed_in(actual, true);
    if (env_.signed_in) env_.signed_in(actual);
}

SessionId SignInHub::pressed_in(const std::string& name) const {
    const auto it = pressed_.find(name);
    return it == pressed_.end() ? 0 : it->second;
}

void SignInHub::sign_in_late(const std::string& name) {
    log(name + ": a sign-in's login, finished after its sign-in ended: kept");
    report_signed_in(name, true);
    if (signedIn_.count(name) != 0 && env_.signed_in) env_.signed_in(name);
}

void SignInHub::sign_in_exited(const std::string& name, std::uint64_t id, const std::string& why) {
    do_sign_ins(signIns_.exited(name, id, why));
}

void SignInHub::retire_paste(const std::string& name) {
    const std::optional<HubAccount> a = account(name);
    if (a && !loginFile(a->provider).empty()) do_secrets(desk_.retireLogin(name, loginFile(a->provider)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Time and the end

std::optional<std::uint64_t> SignInHub::wake_at() const {
    std::optional<std::uint64_t> at = desk_.deadline();
    for (const std::optional<std::uint64_t>& other : {desk_.retryAt(), signIns_.deadline()}) {
        if (other && (!at || *other < *at)) at = other;
    }
    if (!reask_.empty()) at = 0;
    return at;
}

void SignInHub::tick() {
    expire_secrets();
    retry_secrets();
    expire_sign_ins();
    (void)reask_secrets();
}

void SignInHub::expire_secrets() { do_secrets(desk_.expire(now())); }

void SignInHub::retry_secrets() {
    if (keeper_ != nullptr) do_secrets(desk_.retry(now(), *keeper_));
}

std::optional<std::string> SignInHub::reask_secrets() {
    while (!reask_.empty()) {
        const auto [name, what] = reask_.front();
        reask_.pop_front();
        if (desk_.busy(name)) continue;     // one open or held for the account already serves
        if (ask(SecretAsker{}, name, what, std::string(), own_words::kNotOneToken).empty()) return name;
    }
    return std::nullopt;
}

void SignInHub::expire_sign_ins() { do_sign_ins(signIns_.expire(now())); }

void SignInHub::drop_sign_ins() { do_sign_ins(signIns_.drop()); }

void SignInHub::drop_secrets() {
    reask_.clear();
    do_secrets(desk_.drop());
}

void SignInHub::drop() {
    drop_sign_ins();
    drop_secrets();
}

// ---------------------------------------------------------------------------------------------------------------------
// Effects

void SignInHub::do_secrets(const SecretEffects& effects) {
    for (const SecretNote& n : effects.notes) {
        if (env_.noted) env_.noted(n);
        // Only a value the person gave that was dropped is shown (SecretNote::told); every other note is a log line.
        if (!n.told || !env_.tell) continue;
        const std::vector<std::string> args{std::to_string(n.id), n.account, what_of(effects, n.id), n.cause};
        if (n.asker != 0) env_.tell(n.asker, "secret_dropped", args);
        if (n.toAccount && env_.sessions_on) {
            for (const SessionId id : env_.sessions_on(n.account)) env_.tell(id, "secret_dropped", args);
        }
    }
    for (auto it = own_.begin(); it != own_.end();) {
        it = desk_.isOpen(it->first) ? std::next(it) : own_.erase(it);
    }
    if (effects.changed && env_.changed) env_.changed();
    for (const SecretReply& r : effects.replies) {
        if (env_.answered) env_.answered(r);
    }
    for (const SecretLog& l : effects.log) {
        if (env_.logged) env_.logged(l);
        log(l.line());
    }
    // nexus's own ask refused for a paste of the wrong shape: the person is asked again (reask_secrets).
    for (const SecretReply& r : effects.replies) {
        if (r.asker.session == 0 && !r.stored && r.reason == reason::kMalformed) reask_.emplace_back(r.account, r.what);
    }
    // A login that became durable signs its account in, and any other ask for it is answered and closed: nobody is
    // asked to paste a login that is there (models/SignIn.tla NoAskWhenSignedIn).
    for (const SecretRequest& r : effects.stored) {
        const std::optional<HubAccount> a = account(r.account);
        if (a && !a->requires_verified_email() && r.what == loginFile(a->provider)) {
            do_secrets(desk_.satisfied(r.account, r.what));
            report_signed_in(r.account, true);
            if (env_.signed_in) env_.signed_in(r.account);
        }
    }
}

void SignInHub::do_sign_ins(const SignInEffects& effects) {
    for (const SignInEffects::Note& n : effects.notes) note_account(n.account, n.text);
    for (const std::string& l : effects.log) log(l);
    if (effects.changed && env_.changed) env_.changed();
    if (runner_) {
        for (const std::string& a : effects.stop) {
            if (runner_->stop) runner_->stop(a);
        }
        for (const SignInEffects::Start& s : effects.start) {
            const auto started = signIns_.startOf(s.id);
            if (runner_->start) runner_->start(s.id, s.account, started && started->first);
        }
        for (const SignInEffects::Replay& r : effects.replays) {
            if (runner_->replay) runner_->replay(r.id, r.account, r.target, r.query);
        }
        for (const SignInEffects::Code& c : effects.codes) {
            if (runner_->code) runner_->code(c.id, c.account, c.code);
        }
    }
    // A flow that ended unsigned leaves its account needing a fresh one, which a window claims when the person asks.
    for (const std::string& a : effects.needAgain) {
        drop_switches(a);
        if (signedIn_.count(a) == 0 && signs_in(a)) need_sign_in(a);
    }
}

void SignInHub::switch_signed_in(const std::string& name) {
    const auto it = switchOnSignIn_.find(name);
    if (it == switchOnSignIn_.end()) return;
    const std::set<SessionId> waiting = std::move(it->second);
    switchOnSignIn_.erase(it);
    for (const SessionId id : waiting) {
        const std::optional<HubSession> s = env_.session ? env_.session(id) : std::nullopt;
        // Only while the account is still one of its AI's.
        if (!s || s->primary || !env_.linked || !env_.linked(s->ai, name)) continue;
        if (env_.switch_account) env_.switch_account(id, name);
    }
}

// The account's sign-in ended without a login: every session waiting to move to it stays where it is, and is told so
// (silent, the person believes the work and the billing moved).
void SignInHub::drop_switches(const std::string& name) {
    const auto it = switchOnSignIn_.find(name);
    if (it == switchOnSignIn_.end()) return;
    const std::set<SessionId> waiting = std::move(it->second);
    switchOnSignIn_.erase(it);
    for (const SessionId id : waiting) {
        const std::optional<HubSession> s = env_.session ? env_.session(id) : std::nullopt;
        if (s && env_.tell) env_.tell(id, "switch_not_made", {name, s->account});
    }
}

}  // namespace nexus::app::signin
