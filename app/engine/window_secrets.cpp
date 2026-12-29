#include "app/engine/window_secrets.h"

#include "app/starlark/json_lite.h"

#include <algorithm>
#include <string_view>
#include <utility>

namespace nexus::app::engine {

namespace {

namespace jl = nexus::starlark::detail;
using signin::PrivateAction;
using signin::PrivateActionKind;
using signin::SecretValue;
using signin::SignInOffer;

// The value with what a paste brings at its ends cut: spaces and line breaks.
SecretValue trimmed(const SecretValue& value) {
    const std::string_view b = value.bytes();
    constexpr std::string_view kBlank = " \t\r\n";
    const std::size_t first = b.find_first_not_of(kBlank);
    if (first == std::string_view::npos) return {};
    return SecretValue(b.substr(first, b.find_last_not_of(kBlank) - first + 1));
}

// A code as a page's own copy button or a chat gives it: a pair of quote marks around it goes too, straight, curly or a
// backtick, however many times (v1 src/view.cpp askValue).
SecretValue code_of(const SecretValue& value) {
    constexpr std::pair<std::string_view, std::string_view> kQuotes[] = {
        {"\"", "\""}, {"'", "'"}, {"`", "`"}, {"\xe2\x80\x9c", "\xe2\x80\x9d"}, {"\xe2\x80\x98", "\xe2\x80\x99"}};
    SecretValue out = trimmed(value);
    for (bool again = true; again;) {
        again = false;
        for (const auto& [open, close] : kQuotes) {
            const std::string_view b = out.bytes();
            if (b.size() < open.size() + close.size() || b.substr(0, open.size()) != open ||
                b.substr(b.size() - close.size()) != close) {
                continue;
            }
            out = trimmed(SecretValue(b.substr(open.size(), b.size() - open.size() - close.size())));
            again = true;
        }
    }
    return out;
}

std::string field(const char* name, const std::string& value) {
    return "\"" + std::string(name) + "\":" + jl::json_escape(value);
}

std::string flag(const char* name, bool value) { return "\"" + std::string(name) + "\":" + (value ? "true" : "false"); }

}  // namespace

WindowSecrets::WindowSecrets(sync::ChannelTransport& transport, Env env)
    : env_(std::move(env)), link_(transport), seen_(link_.revision()) {}

void WindowSecrets::link_lost() {
    link_.lost();
    took_state();
}

// v1 LinkSignIn::lost and LinkSecrets on a link not connected: what the window was shown, typed and was doing goes. What
// it claimed and opened stays, so nothing is claimed or opened twice.
void WindowSecrets::took_state() {
    seen_ = link_.revision();
    opener_.setToken(token());
    if (!link_.linked()) {
        close_vault();
        prompt_.lost();
        opener_.lost();
        close_gate();
        active_account_.reset();
        claim_sessions_.clear();
        pending_claims_.clear();
        codes_sent_.clear();
        codes_put_away_.clear();
        mine_.clear();
        declined_.clear();
        gone_.clear();
        notices_.clear();
        return;
    }
    prompt_.received(link_.state().requests);
    opener_.received(link_.state().offers);
    // A flow that is gone takes what this window kept of it.
    const auto live = [&](std::uint64_t id) {
        const auto& offers = link_.state().offers;
        return std::any_of(offers.begin(), offers.end(), [&](const SignInOffer& o) { return o.id == id; });
    };
    settle_flows();
    for (auto it = codes_put_away_.begin(); it != codes_put_away_.end();) it = live(*it) ? std::next(it) : codes_put_away_.erase(it);
    for (auto it = codes_sent_.begin(); it != codes_sent_.end();) it = live(it->first) ? std::next(it) : codes_sent_.erase(it);
    for (auto it = claim_sessions_.begin(); it != claim_sessions_.end();) {
        const bool kept = pending_claims_.count(it->first) != 0 || offer_for(it->first) != nullptr;
        it = kept ? std::next(it) : claim_sessions_.erase(it);
    }
}

// What became of the flows this window was in: an account that is offered anew is not signed in, and a code the person gave
// for it was not enough. One that is offered no more waits for the server's word (settle_gone).
void WindowSecrets::settle_flows() {
    const std::map<std::string, std::uint64_t> before = std::exchange(mine_, {});
    for (const SignInOffer& o : link_.state().offers) {
        if (mine(o)) mine_[o.account] = o.id;
        gone_.erase(o.account);
    }
    for (const auto& [account, flow] : before) {
        const SignInOffer* offer = offer_for(account);
        if (offer != nullptr && offer->id == flow) continue;
        const bool declined = declined_.erase(flow) != 0;
        const bool by_email = asked_by_email_.erase(account) != 0;
        plain_next_.erase(account);
        if (offer == nullptr) {
            const auto claim = claim_sessions_.find(account);
            if (!declined && claim != claim_sessions_.end()) gone_[account] = claim->second;
            continue;
        }
        if (by_email) plain_next_.insert(account);
        if (!declined && codes_sent_.count(flow) != 0 && still_on(account)) say_for(account, false, "code-not-finished");
    }
}

void WindowSecrets::settle_gone() {
    for (auto it = gone_.begin(); it != gone_.end();) {
        if (env_.needs && env_.needs(it->first)) {
            ++it;
            continue;
        }
        if (!env_.account_of || env_.account_of(it->second) == it->first) notices_.end(it->second);
        it = gone_.erase(it);
        if (env_.signed_in) env_.signed_in();
    }
}

bool WindowSecrets::still_on(const std::string& account) const {
    const auto it = claim_sessions_.find(account);
    return it != claim_sessions_.end() && (!env_.account_of || env_.account_of(it->second) == account);
}

bool WindowSecrets::takes_send(const std::string& account) const {
    if (locked_ || account.empty()) return false;
    const bool needs = env_.needs && env_.needs(account);
    if (!connected()) return needs;
    const SignInOffer* offer = offer_for(account);
    return offer != nullptr && (needs || mine(*offer));
}

void WindowSecrets::lock() {
    if (locked_) return;
    locked_ = true;
    opener_.hidden();
    prompt_.type({});
    close_vault();
    ++revision_;
}

bool WindowSecrets::here(const SignInOffer& offer) const {
    if (signin::signsInByPastedCode(offer.provider)) return true;   // its pages are the vendor's own: nothing to bind
    if (signin::usesLocalSignInPage(offer.provider)) return can_open_private_page();
    return env_.same_machine || signin::sameMachine(std::string_view(), offer.host, env_.host_name);
}

bool WindowSecrets::off_machine(const std::string& provider) const {
    return signin::usesLocalSignInPage(provider) && !can_open_private_page();
}

bool WindowSecrets::owns_active(const std::string& account) const {
    const auto it = claim_sessions_.find(account);
    return it == claim_sessions_.end() || (env_.active && env_.active().first == it->second);
}

const SignInOffer* WindowSecrets::offer_for(const std::string& account) const {
    for (const SignInOffer& o : link_.state().offers) {
        if (o.account == account) return &o;
    }
    return nullptr;
}

// models/SignInPaste.tla Paste: held by this window, opened here, a code wanted, none sent from here, and its tab shows.
const SignInOffer* WindowSecrets::code_offer() const {
    if (locked_ || token().empty() || !env_.active) return nullptr;
    const auto [session, account] = env_.active();
    if (session == 0 || account.empty()) return nullptr;
    for (const SignInOffer& o : link_.state().offers) {
        if (mine(o) && o.codeWanted && owns_active(o.account) && opener_.pasting().count(o.id) != 0 &&
            codes_sent_.count(o.id) == 0 && codes_put_away_.count(o.id) == 0 &&
            (o.account == account || claim_sessions_.count(o.account) != 0)) {
            return &o;
        }
    }
    return nullptr;
}

std::optional<WindowSecrets::Ask> WindowSecrets::ask() const {
    if (locked_) return std::nullopt;
    if (const SignInOffer* o = code_offer()) {
        Ask a;
        a.kind = AskKind::Code;
        a.id = o->id;
        a.account = o->account;
        a.provider = o->provider;
        return a;
    }
    const signin::SecretRequest* r = prompt_.showing();
    if (r == nullptr) return std::nullopt;
    Ask a;
    a.id = r->id;
    a.account = r->account;
    a.what = r->what;
    a.asker = r->askerName;
    a.why = r->why;
    a.own = r->own;
    return a;
}

bool WindowSecrets::vault_in_front() const {
    if (locked_ || !link_.linked() || !env_.active || !env_.active_ai) return false;
    const auto [session, account] = env_.active();
    return session != 0 && session == vault_.session && account == vault_.account && env_.active_ai() == vault_.ai;
}

bool WindowSecrets::open_vault(std::string_view action, const std::string& name) {
    const bool sets = action == "set", names = action == "names";
    if (locked_ || !link_.linked() || !env_.active || !env_.active_ai || (!sets && !names && action != "show")) return false;
    if (names != name.empty() || (!names && !signin::isVaultSecretName(name))) return false;
    const auto [session, account] = env_.active();
    const std::string ai = env_.active_ai();
    if (session == 0 || account.empty() || ai.empty()) return false;
    close_vault();
    vault_.id = ++vaults_;
    vault_.session = session;
    vault_.account = account;
    vault_.ai = ai;
    vault_.name = name;
    if (sets) {
        vault_.page = VaultPage::Write;
        vault_.why = "vault_enter_value";
    } else {
        vault_.page = VaultPage::Waiting;   // with no words: what it confirms is the person's own Return
        ask_vault(names ? PrivateActionKind::VaultNames : PrivateActionKind::VaultShow);
    }
    return true;
}

void WindowSecrets::close_vault() {
    if (vault_action_ != 0) link_.forget(vault_action_);
    vault_action_ = 0;
    vault_value_.clear();
    vault_ = {};
}

void WindowSecrets::ask_vault(PrivateActionKind kind, SecretValue value) {
    PrivateAction a;
    a.kind = kind;
    a.session = vault_.session;
    a.account = vault_.account;
    a.ai = vault_.ai;
    a.name = vault_.name;
    a.secret = std::move(value);
    vault_action_ = link_.send(std::move(a));
}

bool WindowSecrets::point_vault(const std::string& name) {
    if (std::find(vault_.names.begin(), vault_.names.end(), name) == vault_.names.end()) return false;
    vault_.lit = name;
    return true;
}

bool WindowSecrets::save_vault(SecretValue value) {
    if (vault_.page != VaultPage::Write || !vault_in_front()) return false;
    // v1 askCard submits only when askValue leaves something (src/view.cpp): spaces, tabs and line breaks at the
    // ends, and quotes around them, are cut, and nothing left is not sent. A key's ends are cut again as it is sent
    // (LinkSecrets::submit, src/frame_host.cpp). Any other name is sent as typed, so several lines reach the vault,
    // which keeps one line and refuses them (vaultSecretShape).
    constexpr std::string_view kKey = "API_KEY", kEnd = "_API_KEY";
    const std::string& name = vault_.name;
    const bool key = name == kKey || (name.size() > kEnd.size() && name.compare(name.size() - kEnd.size(), kEnd.size(), kEnd) == 0);
    if (code_of(value).empty()) return false;
    if (key) value = trimmed(value);
    vault_.page = VaultPage::Saving;
    vault_.why.clear();
    ask_vault(PrivateActionKind::VaultSet, std::move(value));
    return true;
}

void WindowSecrets::settle_vault() {
    if (vault_.page == VaultPage::None) return;
    if (!vault_in_front()) return close_vault();
    if (vault_action_ == 0) return;
    SecretValue reply;
    const auto said = link_.take_answer(vault_action_, &reply);
    if (!said) return;
    vault_action_ = 0;
    if (vault_.page == VaultPage::Saving) {
        if (said->empty()) return close_vault();    // saved: the card goes, and nothing more is said
        vault_.page = VaultPage::Write;
        vault_.why = "vault_save_failed";
        return;
    }
    if (!said->empty()) {
        vault_.page = VaultPage::Message;
        // No vault on this server: the request never started. v1's trigger was a window that could not start
        // the request (LinkSecrets::fetchVault, src/frame_host.cpp). A request that ran and was refused keeps vault_failed.
        vault_.why = *said == signin::kNoVault ? "vault_unavailable" : "vault_failed";
    } else if (!vault_.name.empty()) {
        vault_value_ = std::move(reply);
        vault_.page = VaultPage::Read;
    } else {
        std::string_view lines = reply.bytes();
        for (std::size_t end = lines.find('\n'); end != std::string_view::npos; end = lines.find('\n')) {
            vault_.names.emplace_back(lines.substr(0, end));
            lines.remove_prefix(end + 1);
        }
        vault_.page = VaultPage::Names;
        if (vault_.names.empty()) vault_.why = "vault_empty";
        else vault_.lit = vault_.names.front();
    }
}

std::uint64_t WindowSecrets::send(PrivateActionKind kind, std::uint64_t request, SecretValue value) {
    PrivateAction a;
    a.kind = kind;
    a.request = request;
    a.secret = std::move(value);
    return link_.send(std::move(a));
}

bool WindowSecrets::answer(const Ask& asked, SecretValue value) {
    const auto now = ask();
    if (!now || now->kind != asked.kind || now->id != asked.id) return false;
    if (asked.kind == AskKind::Secret) {
        prompt_.type(value.bytes());
        std::uint64_t id = 0;
        SecretValue sent;
        if (!prompt_.submit(&id, &sent)) return false;
        (void)send(PrivateActionKind::SecretAnswer, id, std::move(sent));
        return true;
    }
    SecretValue code = code_of(value);
    if (code.empty()) return false;
    if (!signin::isSignInCode(code)) {
        say_for(asked.account, false, signin::code_refusal::kNotACode);
        return false;
    }
    PrivateAction a;
    a.kind = PrivateActionKind::SignInCode;
    a.request = asked.id;
    a.session = env_.active().first;
    a.account = asked.account;
    a.secret = std::move(code);
    codes_sent_[asked.id] = SentCode{link_.send(std::move(a)), asked.id, asked.account};
    notices_.end(env_.active().first);      // what was said of the code before it
    return true;
}

void WindowSecrets::cancel(const Ask& asked) {
    const auto now = ask();
    if (!now || now->kind != asked.kind || now->id != asked.id) return;
    if (asked.kind == AskKind::Code) {
        codes_put_away_.insert(asked.id);   // the flow goes on to its deadline; Sign in asks again
        return;
    }
    std::uint64_t id = 0;
    if (prompt_.cancel(&id)) (void)send(PrivateActionKind::SecretCancel, id);
}

void WindowSecrets::close_gate() {
    gate_.reset();
    gate_flow_ = 0;
}

void WindowSecrets::poll_gate() {
    // The gate's flow left the state (it ended, or another window took it), or the link was lost: the gate closes.
    if (gate_ && opener_.gate() != gate_flow_) close_gate();
    if (!gate_) return;
    SecretValue query;
    std::string why;
    if (gate_->take(&query)) {
        (void)send(PrivateActionKind::SignInCallback, gate_flow_, std::move(query));
        close_gate();
        opener_.gateClosed();
    } else if (gate_->failed(&why)) {
        // The flow stays where it is and ends at its deadline; the window says why its browser cannot finish.
        for (const SignInOffer& o : opener_.view()) {
            if (o.id == gate_flow_) say_for(o.account, false, "gate-failed", why);
        }
        close_gate();
        opener_.gateClosed();
    }
}

// The person's newest choice ends this tab's other sign-ins (v1 LinkSignIn::choose): a callback already received goes to
// its own account first, and a page still open elsewhere is declined, as declining in the browser does.
void WindowSecrets::choose(const std::string& account) {
    poll_gate();
    for (const SignInOffer& o : opener_.view()) {
        if (o.account == account || !mine(o) || !owns_active(o.account) || !o.cancelSupported) continue;
        if (gate_ && o.id == gate_flow_) {
            SecretValue late;
            if (gate_->stopAndTake(&late)) {
                (void)send(PrivateActionKind::SignInCallback, gate_flow_, std::move(late));
            } else {
                declined_.insert(o.id);
                (void)send(PrivateActionKind::SignInCancel, o.id);
            }
            close_gate();
            opener_.gateClosed();
            continue;
        }
        declined_.insert(o.id);
        (void)send(PrivateActionKind::SignInCancel, o.id);
    }
    active_account_ = account;
}

bool WindowSecrets::open_page(const SignInOffer& offer, const SecretValue& url) {
    if (!env_.open_url) return false;
    if (offer.provider == "claude" && env_.choose_email && plain_next_.count(offer.account) == 0) {
        if (const std::string email = env_.choose_email(offer.account); !email.empty()) {
            asked_by_email_.insert(offer.account);
            return env_.open_url(signin::claudeChooseAccountUrl(url.bytes(), email));
        }
    }
    return env_.open_url(url.bytes());
}

// The page again, on an explicit press (v1 LinkSignIn::reopen). The notice's code, or empty.
std::string WindowSecrets::reopen(const SignInOffer& offer) {
    if (!owns_active(offer.account)) return "other-tab";
    codes_put_away_.erase(offer.id);
    if (offer.url.empty() || opener_.opened().count(offer.id) == 0) return "opening";
    const bool device = signin::signsInOnDevicePage(offer.provider) && !offer.pasteUrl.empty() && !can_open_private_page();
    const bool paste = opener_.pasting().count(offer.id) != 0 && !offer.pasteUrl.empty();
    const SecretValue& page = device || paste ? offer.pasteUrl : offer.url;
    signin::SignInTarget target;
    if (!signin::parseOfferedSignInUrl(offer.provider, page.bytes(), &target)) return "bad-address";
    if (!device && !paste) {
        if (signin::usesLocalSignInPage(offer.provider) && !can_open_private_page()) return "server-machine";
        if (!here(offer) && opener_.gate() != offer.id) return "callback-gone";
    }
    if (!open_page(offer, page)) return "no-browser";
    return device ? "device-code" : std::string();
}

void WindowSecrets::sign_in(std::uint64_t session, const std::string& account, const std::string& provider,
                            const std::string& ai) {
    if (locked_ || session == 0 || account.empty()) return;
    const auto tell = [&](const std::string& code, bool progress) {
        if (code.empty()) notices_.end(session);
        else say(session, progress, Notice{code, account, provider, {}});
    };
    if (!connected()) return tell("reconnect", false);
    if (signin::usesLocalSignInPage(provider) && !signin::signsInOnDevicePage(provider) && !can_open_private_page()) {
        return tell("server-machine", false);
    }
    const SignInOffer* offer = offer_for(account);
    if (offer != nullptr && !offer->opener.empty()) {
        if (!mine(*offer)) return tell("other-window", false);
        if (!owns_active(account)) return tell("other-tab", false);
        choose(account);
        return tell(reopen(*offer), true);
    }
    choose(account);
    if (pending_claims_.count(account) != 0) return;    // on its way
    PrivateAction a;
    a.kind = PrivateActionKind::SignInClaim;
    a.request = offer != nullptr ? offer->id : 0;
    a.session = session;
    a.account = account;
    a.ai = ai;
    a.pastes_code = true;
    a.off_machine = off_machine(provider);
    claim_sessions_[account] = session;
    pending_claims_[account] = link_.send(std::move(a));
}

std::string WindowSecrets::device_code(const std::string& account) const {
    if (locked_) return {};
    const SignInOffer* o = offer_for(account);
    if (o == nullptr || !mine(*o) || opener_.opened().count(o->id) == 0 || can_open_private_page() ||
        !signin::devicePage(o->provider, o->pasteUrl.bytes())) {
        return {};
    }
    return signin::deviceCode(o->pasteUrl.bytes());
}

void WindowSecrets::settle_answers() {
    for (auto it = pending_claims_.begin(); it != pending_claims_.end();) {
        const auto said = link_.take_answer(it->second);
        if (!said) {
            ++it;
            continue;
        }
        const std::string account = it->first;
        it = pending_claims_.erase(it);
        if (said->empty() || *said == signin::kLinkLost) continue;
        // Whose login is in the way, with nothing offered here: /signin has said it in the conversation.
        if (said->rfind("home-taken:", 0) == 0 && offer_for(account) == nullptr) continue;
        // A code, and with some a name after it.
        const std::size_t colon = said->find(':');
        say_for(account, false, said->substr(0, colon), colon == std::string::npos ? std::string() : said->substr(colon + 1));
    }
    for (auto it = codes_sent_.begin(); it != codes_sent_.end();) {
        const auto said = it->second.action != 0 ? link_.take_answer(it->second.action) : std::nullopt;
        if (!said) {
            ++it;
            continue;
        }
        if (said->empty()) {
            it->second.action = 0;  // taken: this flow asks for no other
            ++it;
            continue;
        }
        // Refused: the card opens again, so the person can paste the right one, and the window says why.
        if (*said != signin::kLinkLost) say_for(it->second.account, false, *said);
        it = codes_sent_.erase(it);
    }
}

void WindowSecrets::step() {
    poll_gate();
    // Only what the person chose here is claimed or opened: with nothing chosen, no page opens by itself.
    if (!active_account_ || !owns_active(*active_account_)) return;
    const auto same = [](const SignInOffer& o, const void* self) {
        return static_cast<const WindowSecrets*>(self)->here(o);
    };
    signin::SignInOpener::Step next = opener_.next(same, this, &*active_account_);
    using Kind = signin::SignInOpener::Step::Kind;
    if (next.kind == Kind::Refused) {
        // The window's own check of the page's host: nothing is opened, and the address is never shown.
        say_for(next.account, false, "bad-address");
    } else if (next.kind == Kind::Open) {
        const SignInOffer* offer = offer_for(next.account);
        if (offer == nullptr) return;
        if (next.gate) {
            gate_ = env_.open_gate ? env_.open_gate(next.target) : std::make_unique<signin::SignInGate>(next.target);
            gate_flow_ = next.id;
        }
        if (!open_page(*offer, next.url)) {
            say_for(next.account, false, "no-browser");
        } else if (next.devicePage) {
            say_for(next.account, true, "device-code");
        } else {
            say_for(next.account, true, std::string());
        }
        (void)send(PrivateActionKind::SignInOpened, next.id);
    } else {
        // A device flow held off the server's machine, whose vendor page has not come yet: said once, never silent.
        for (const SignInOffer& o : opener_.view()) {
            if (mine(o) && signin::signsInOnDevicePage(o.provider) && !o.url.empty() && o.pasteUrl.empty() && !here(o) &&
                device_wait_said_.insert(o.id).second) {
                say_for(o.account, true, "device-wait");
                break;
            }
        }
    }
}

void WindowSecrets::say(std::uint64_t session, bool progress, const Notice& n) {
    const std::string text = "{" + field("code", n.code) + "," + field("account", n.account) + "," +
                             field("provider", n.provider) + "," + field("detail", n.detail) + "}";
    if (progress) notices_.progress(session, text);
    else notices_.outcome(session, text);
}

void WindowSecrets::say_for(const std::string& account, bool progress, const std::string& code, const std::string& detail) {
    const auto it = claim_sessions_.find(account);
    if (it == claim_sessions_.end()) return;
    if (code.empty()) {
        notices_.end(it->second);
        return;
    }
    const SignInOffer* o = offer_for(account);
    say(it->second, progress, Notice{code, account, o != nullptr ? o->provider : std::string(), detail});
}

void WindowSecrets::tick() {
    link_.tick();
    if (link_.revision() != seen_) took_state();
    if (link_.linked() && !locked_) {
        settle_answers();
        settle_gone();
        step();
        // A progress notice whose sign-in is over ends by itself (models/SignInNotice.tla Sweep).
        notices_.sweep([this](std::uint64_t session) {
            return std::any_of(claim_sessions_.begin(), claim_sessions_.end(),
                               [&](const auto& claim) { return claim.second == session; });
        });
    }
    settle_vault();
    std::string facts = facts_json();
    if (facts != last_facts_) {
        last_facts_ = std::move(facts);
        ++revision_;
    }
}

std::string WindowSecrets::facts_json() const {
    if (locked_) return "{}";
    std::string out = "{" + flag("linked", link_.linked()) + ",\"ask\":";
    if (const auto a = ask()) {
        out += "{" + field("kind", a->kind == AskKind::Code ? "code" : "secret") + "," + field("id", std::to_string(a->id)) +
               "," + field("account", a->account) + "," + field("what", a->what) + "," + field("asker", a->asker) + "," +
               field("why", a->why) + "," + field("own", a->own) + "," + field("provider", a->provider) + "}";
    } else {
        out += "null";
    }
    out += ",\"sign_ins\":[";
    bool first = true;
    for (const SignInOffer& o : link_.state().offers) {
        if (!first) out += ",";
        first = false;
        const bool opened = mine(o) && opener_.opened().count(o.id) != 0;
        out += "{" + field("id", std::to_string(o.id)) + "," + field("account", o.account) + "," +
               field("provider", o.provider) + "," + field("holder", o.opener.empty() ? "none" : mine(o) ? "here" : "elsewhere") +
               "," + flag("opened", opened) + "," + flag("code_wanted", mine(o) && o.codeWanted) + "," +
               flag("device", !device_code(o.account).empty()) + "}";
    }
    out += "],\"notices\":{";
    first = true;
    for (const auto& [session, notice] : notices_.shown) {
        if (!first) out += ",";
        first = false;
        out += "\"" + std::to_string(session) + "\":" + notice.text;
    }
    out += "},\"vault\":";
    if (vault_.page == VaultPage::None) return out + "null}";
    constexpr const char* kPages[] = {"", "waiting", "saving", "names", "read", "write", "message"};
    out += "{" + field("page", kPages[static_cast<std::size_t>(vault_.page)]) + "," + field("account", vault_.account) + "," +
           field("name", vault_.name) + "," + field("why", vault_.why) + "," + field("lit", vault_.lit) + ",\"names\":[";
    first = true;
    for (const auto& name : vault_.names) {
        if (!first) out += ",";
        first = false;
        out += jl::json_escape(name);
    }
    return out + "]}}";
}

}  // namespace nexus::app::engine
