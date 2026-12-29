// The loop's book of Claude sign-in renewals (claude_renewals.h).
#include "app/engine/claude_renewals.h"

namespace nexus::app::engine {

bool ClaudeRenewals::refused(const std::string& account, std::uint64_t now_ms) {
    Account& a = accounts_[account];
    if (a.asked || a.caught) return true;
    if (now_ms - a.last_answer_ms >= kWindowMs) a.answers = 0;
    if (a.answers >= kMaxAnswers) return false;
    if (a.running) {
        a.caught = true;
    } else {
        a.owed = false;
        a.asked = true;
    }
    return true;
}

void ClaudeRenewals::ended_token(const std::string& account) {
    Account& a = accounts_[account];
    a.none = false;
    if (a.start) return;
    a.start = true;
    a.start_now = true;
}

void ClaudeRenewals::look(const std::string& account) {
    Account& a = accounts_[account];
    a.none = false;
    if (!a.running) a.start_now = true;  // else the run that is out answers it
}

void ClaudeRenewals::has_sign_in(const std::string& account) { accounts_[account].none = false; }

void ClaudeRenewals::signed_in(const std::string& account) {
    Account& a = accounts_[account];
    const bool running = a.running;
    const bool forced = a.forced;
    const bool looked = a.looked;
    a = Account{};
    a.running = running;
    a.forced = forced;
    a.looked = looked;
    a.replaced = running;
}

void ClaudeRenewals::nobody_waits(const std::string& account) {
    const auto it = accounts_.find(account);
    if (it == accounts_.end() || it->second.running || it->second.asked || it->second.start_now) return;
    it->second.start = it->second.owed = false;
}

bool ClaudeRenewals::waits(const std::string& account) const {
    const auto it = accounts_.find(account);
    if (it == accounts_.end()) return false;
    const Account& a = it->second;
    return a.running || a.asked || a.start_now;
}

bool ClaudeRenewals::owes_refusal(const std::string& account) const {
    const auto it = accounts_.find(account);
    return it != accounts_.end() && (it->second.asked || it->second.owed || it->second.caught || it->second.forced);
}

bool ClaudeRenewals::owes_start(const std::string& account) const {
    const auto it = accounts_.find(account);
    return it != accounts_.end() && it->second.start;
}

bool ClaudeRenewals::may_start(const std::string& account, bool refused, const std::function<bool()>& token_ended) {
    // An answer still owed holds those it is owed to, not the account.
    if (waits(account) || owes_start(account) || (refused && owes_refusal(account))) return false;
    if (!token_ended()) return true;
    ended_token(account);
    return false;
}

bool ClaudeRenewals::urgent() const {
    for (const auto& [name, a] : accounts_) {
        if (!a.running && (a.asked || a.start_now)) return true;
    }
    return false;
}

std::vector<ClaudeRenewals::Run> ClaudeRenewals::due(const std::vector<Use>& uses, std::uint64_t now_ms) {
    std::map<std::string, bool> busy;
    for (const Use& use : uses) {
        busy[use.account] = busy[use.account] || use.busy;
        (void)accounts_[use.account];
    }
    std::vector<Run> runs;
    for (auto& [name, a] : accounts_) {
        const bool in_use = busy.count(name) != 0;
        if (a.running) continue;
        if (!(in_use && !a.none) && !a.asked && !a.owed && !a.start && !a.start_now) continue;
        if (a.next_ms > now_ms && !a.asked && !a.start_now) continue;
        a.next_ms = now_ms + (a.deferred >= kDeferredSlow ? kSlowMs : kLookMs);
        a.running = true;
        a.forced = a.asked || a.owed;
        a.looked = !in_use && !a.forced && !a.start;
        a.asked = a.owed = a.start_now = a.replaced = false;
        runs.push_back({name, in_use && busy[name], a.forced});
    }
    return runs;
}

ClaudeRenewals::Ended ClaudeRenewals::ended(const std::string& account, RenewalOutcome outcome, std::uint64_t now_ms) {
    Account& a = accounts_[account];
    Ended out;
    const bool forced = a.forced;
    const bool caught = a.caught;
    const bool refusal = forced || caught;
    const bool waited = refusal || a.start;
    out.look_alone = a.looked && !waited;
    // The login the run read is not the stored one any more: its answer is about none.
    const bool replaced = a.replaced && outcome != RenewalOutcome::renewed;
    if (replaced) outcome = RenewalOutcome::not_due;
    a.running = a.forced = a.caught = a.replaced = a.looked = false;
    const bool first = out.look_alone || a.told != outcome;
    if (!out.look_alone) a.told = outcome;  // said again to those it matters to
    if (outcome != RenewalOutcome::deferred) a.deferred = 0;
    switch (outcome) {
        case RenewalOutcome::not_due:
            a.start = a.start_now = false;  // the stored token is live
            out.then = Then::go_on;
            if (caught && !forced) {
                a.asked = true;  // caught by a look that found nothing due: a run of its own answers it
            } else if (caught || (forced && !replaced)) {
                a.owed = true;   // asked for and not renewed: work runs on the token, and the run left it alone
            } else if (waited) {
                out.then = Then::release;
            }
            return out;
        case RenewalOutcome::renewed:
            if (refusal) {
                if (now_ms - a.last_answer_ms >= kWindowMs) a.answers = 0;
                a.last_answer_ms = now_ms;
                ++a.answers;
            }
            a.start = a.start_now = false;
            out.tell = true;
            out.then = Then::release;
            return out;
        case RenewalOutcome::interrupted:
        case RenewalOutcome::revoked:
            a.start = a.start_now = false;
            out.tell = first;
            out.then = out.look_alone ? Then::go_on : Then::sign_in;
            return out;
        case RenewalOutcome::none:
            a.none = true;
            a.start = a.start_now = false;
            out.then = waited ? Then::sign_in : Then::go_on;
            return out;
        case RenewalOutcome::deferred:
            if (!out.look_alone) out.tell = ++a.deferred == kDeferredTell;   // a look's own is the look's line
            break;
        case RenewalOutcome::unusable:
        case RenewalOutcome::other_email:
        case RenewalOutcome::no_settings:
            out.tell = first;
            break;
    }
    // No answer. What was owed one stays so, and only that waits: the account's other sessions go on.
    a.owed = refusal;
    out.then = Then::go_on;
    return out;
}

ClaudeRenewals::View ClaudeRenewals::view(const std::string& account, std::uint64_t now_ms) const {
    const auto it = accounts_.find(account);
    if (it == accounts_.end()) return {};
    const Account& a = it->second;
    return {a.running, a.forced, a.asked, a.owed, a.caught, a.start, a.replaced, a.start_now, a.looked,
            now_ms - a.last_answer_ms >= kWindowMs ? 0 : a.answers};
}

}  // namespace nexus::app::engine
