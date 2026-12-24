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

void ClaudeRenewals::has_sign_in(const std::string& account) { accounts_[account].none = false; }

void ClaudeRenewals::signed_in(const std::string& account) {
    Account& a = accounts_[account];
    const bool running = a.running;
    const bool forced = a.forced;
    a = Account{};
    a.running = running;
    a.forced = forced;
    a.replaced = running;
}

bool ClaudeRenewals::waits(const std::string& account) const {
    const auto it = accounts_.find(account);
    if (it == accounts_.end()) return false;
    const Account& a = it->second;
    return a.running || a.asked || a.owed || a.caught || a.start;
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
        if (!(in_use && !a.none) && !a.asked && !a.owed && !a.start) continue;
        if (a.next_ms > now_ms && !a.asked && !a.start_now) continue;
        a.next_ms = now_ms + kLookMs;
        a.running = true;
        a.forced = a.asked || a.owed;
        a.asked = a.owed = a.start_now = a.replaced = false;
        runs.push_back({name, in_use && busy[name], a.forced});
    }
    return runs;
}

ClaudeRenewals::Ended ClaudeRenewals::ended(const std::string& account, RenewalOutcome outcome, std::uint64_t now_ms) {
    Account& a = accounts_[account];
    Ended out;
    const bool refusal = a.forced || a.caught;
    const bool waited = refusal || a.start;
    // The login the run read is not the stored one any more: its answer is about none.
    if (a.replaced && outcome != RenewalOutcome::renewed) outcome = RenewalOutcome::not_due;
    a.running = a.forced = a.caught = a.replaced = false;
    const bool first = a.told != outcome;
    a.told = outcome;
    if (outcome != RenewalOutcome::deferred) a.deferred = 0;
    switch (outcome) {
        case RenewalOutcome::renewed:
        case RenewalOutcome::not_due:
            if (refusal) {
                if (now_ms - a.last_answer_ms >= kWindowMs) a.answers = 0;
                a.last_answer_ms = now_ms;
                ++a.answers;
            }
            a.start = false;
            out.tell = outcome == RenewalOutcome::renewed;
            out.then = waited || out.tell ? Then::release : Then::go_on;
            return out;
        case RenewalOutcome::interrupted:
        case RenewalOutcome::revoked:
            a.start = false;
            out.tell = first;
            out.then = Then::sign_in;
            return out;
        case RenewalOutcome::none:
            a.none = true;
            a.start = false;
            out.then = waited ? Then::sign_in : Then::go_on;
            return out;
        case RenewalOutcome::deferred:
            out.tell = ++a.deferred == kDeferredTell;
            break;
        case RenewalOutcome::unusable:
        case RenewalOutcome::no_settings:
            out.tell = first;
            break;
    }
    // No answer. What was owed one stays so; starts nobody owed go on.
    a.owed = refusal;
    if (!waited) out.then = Then::go_on;
    return out;
}

ClaudeRenewals::View ClaudeRenewals::view(const std::string& account, std::uint64_t now_ms) const {
    const auto it = accounts_.find(account);
    if (it == accounts_.end()) return {};
    const Account& a = it->second;
    return {a.running, a.forced, a.asked, a.owed, a.caught, a.start, a.replaced,
            now_ms - a.last_answer_ms >= kWindowMs ? 0 : a.answers};
}

}  // namespace nexus::app::engine
