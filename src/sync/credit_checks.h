// The credits check at a switch of account (Glenn, 2026-12-01: "when you switch, could you please check to see if the
// account has credits -- and if it does, go to a blue prompt (knight rider), otherwise, update the 'Out of credits' red
// dialog for the latest selected account." and "This will fix the common case where one sub runs out, and then i want
// to quickly scrub my other accounts to switch to one that has credits available, see").
//
// What the hub knows of each account's credits, and what each session shows of it (models/OutOfCredits.tla: known,
// kreset, fresh, watch, shownOn, flying; bound by tests/server/credits_walk through the hub).
//
// An answer about an account is a lookup's result (Server::refreshSubscriptionUsage: Available, Out with the reset
// time when the provider gave one, or Unknown: it failed, or says nothing either way) or a turn's own evidence (its
// harness reported the account's usage limit: Out; it was answered with no error: Available). The newest answer that
// claims something stands until a newer one, or until its reset time arrives.
//
// A person's switch of a session to an account (theirs alone: `/account <email>`, the picker; never the
// server's rotation) is an ask for that account's credits (Glenn, 2026-12-01: "My own switch is an ask for the credits
// on teh account. yes. correct."). The session then watches the account: an answer still fresh (reuseFor, 300 s by
// default) is used at once, so scrubbing back shows the state with no lookup; otherwise one lookup is asked for, one in
// flight per account and at most one per account per kLookupEveryMs. While it runs the session shows nothing of it
// (ready, as Unknown is: never a false "Out of credits"). An Out answer for the account a session watches shows its
// bubble; an Available one takes it away; Unknown changes nothing. The bubble is the session's, of the account it is
// on: an answer for an account the session has left never reaches it (BubbleOnItsAccount), and leaving takes the
// bubble away in the same step.
//
// The reset time (Glenn, 2026-12-01: "the exception being I think if the account reset time has arrived! edge-y but
// yes :)"): an Out answer stops standing the moment its reset time arrives, inside the reuse time or not. The account
// is unknown from then on, the bubble goes, and the next lookup a person asks for runs even within kLookupEveryMs of
// the last, once per reset. An Out answer with no reset time keeps the plain reuse time.
//
// A bubble shown from here puts no hold on anything (server/credits.h holds only what a turn's own limit reported):
// the person's prompt goes as ever and is the check; a wake that reaches the limit takes the supervisor's path.
//
// No OS, no time, no hub: the time now (milliseconds since 1970) is an argument, and the caller says whether an
// account can be looked up at all.

#pragma once

#include "sync/sessions.h"

#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::sync {

enum class CreditVerdict : std::uint8_t { Unknown = 0, Available = 1, Out = 2 };

// What a usage lookup read (the Claude helper's `usage`, nexus_rpc.usage for Codex): the percentages used of the
// weekly, the Fable and the short window (-1: not read), whether the account runs on past its included usage (Codex:
// credits; Claude: extra usage), and when a used-up window resets (Unix seconds; 0: not said).
struct QuotaBucket {
    unsigned minutes = 0;
    unsigned usedPercent = 0;
    std::string model{};
    bool operator==(const QuotaBucket&) const = default;
};

struct UsageReading {
    int weekly = -1;
    int fable = -1;
    int shortWindow = -1;
    bool beyond = false;
    std::uint64_t resetAt = 0;
    std::vector<QuotaBucket> buckets{};
    bool operator==(const UsageReading&) const = default;
};

// The longest a usage lookup runs (Server::refreshSubscriptionUsage): past it the lookup is cut, and it is told as
// timed out, never as unavailable.
inline constexpr int kUsageLookupSeconds = 15;

// How a usage lookup ended, never silently (Glenn, 2026-12-05: one account's /usage said "Unavailable" and the server
// log said nothing): each end is one line in the server log and what the next /usage says (the server policy's
// conversation.star words it). `code` is the helper's exit status (Failed) or the signal (CouldNotRun, why "signal");
// `why` is one fixed word, never anything the helper printed: NoLookup's reason, CouldNotRun's.
enum class LookupEnd : std::uint8_t { None, Read, ReadNothing, TimedOut, Failed, CouldNotRun, Unreadable, NoLookup };
struct UsageLookupEnd {
    LookupEnd how = LookupEnd::None;
    int code = 0;
    std::string why{};
    bool operator==(const UsageLookupEnd&) const = default;
};
// The word the server policy reads for each end ("" for None).
inline const char* lookupEndWord(LookupEnd how) {
    switch (how) {
    case LookupEnd::None: return "";
    case LookupEnd::Read: return "read";
    case LookupEnd::ReadNothing: return "read_nothing";
    case LookupEnd::TimedOut: return "timed_out";
    case LookupEnd::Failed: return "failed";
    case LookupEnd::CouldNotRun: return "could_not_run";
    case LookupEnd::Unreadable: return "unreadable";
    case LookupEnd::NoLookup: return "no_lookup";
    }
    return "";
}

// A lookup's one line of output, "<weekly> <fable> <short> [<beyond 0|1> [<reset, Unix seconds>]]": whole numbers
// only, as both helpers print them. None when the three percentages are not there; a later field that is missing or
// is not a number reads as its default, never as a claim.
inline std::optional<UsageReading> readUsage(const std::string& text) {
    const auto splitWords = [](std::string_view line) {
        std::vector<std::string> out;
        std::string cur;
        for (char c : line) {
            if (c == ' ' || c == '\t' || c == '\r') {
                if (!cur.empty()) out.push_back(std::exchange(cur, {}));
            } else {
                cur += c;
            }
        }
        if (!cur.empty()) out.push_back(cur);
        return out;
    };
    const auto number = [](const std::string& w, bool negative, std::int64_t* out) {
        std::size_t i = 0;
        const bool minus = negative && !w.empty() && w[0] == '-';
        if (minus) i = 1;
        if (i == w.size() || w.size() - i > 18) return false;
        std::int64_t value = 0;
        for (; i < w.size(); ++i) {
            if (w[i] < '0' || w[i] > '9') return false;
            value = value * 10 + (w[i] - '0');
        }
        *out = minus ? -value : value;
        return true;
    };
    std::vector<std::vector<std::string>> lines;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const auto nl = text.find('\n', pos);
        const std::string_view raw = nl == std::string::npos
            ? std::string_view(text).substr(pos)
            : std::string_view(text).substr(pos, nl - pos);
        auto w = splitWords(raw);
        if (!w.empty()) lines.push_back(std::move(w));
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
    if (lines.empty()) return std::nullopt;
    const auto& words = lines.front();
    if (words.size() < 3 || words.size() > 5) return std::nullopt;
    std::int64_t weekly = 0, fable = 0, shortWindow = 0;
    if (!number(words[0], true, &weekly) || !number(words[1], true, &fable) || !number(words[2], true, &shortWindow))
        return std::nullopt;
    const auto percent = [](std::int64_t v) { return v >= 0 && v <= INT32_MAX ? static_cast<int>(v) : -1; };
    UsageReading reading{percent(weekly), percent(fable), percent(shortWindow), false, 0};
    std::int64_t beyond = 0, resetAt = 0;
    if (words.size() > 3 && number(words[3], false, &beyond)) reading.beyond = beyond == 1;
    if (words.size() > 4 && number(words[4], false, &resetAt)) reading.resetAt = static_cast<std::uint64_t>(resetAt);
    for (std::size_t i = 1; i < lines.size() && reading.buckets.size() < 16; ++i) {
        const auto& b = lines[i];
        if (b.size() < 3 || b.size() > 4 || b[0] != "bucket") return std::nullopt;
        std::int64_t mins = 0, pct = 0;
        if (!number(b[1], false, &mins) || !number(b[2], false, &pct) || mins < 1 || mins > 525600 || pct < 0 || pct > INT32_MAX)
            return std::nullopt;
        reading.buckets.push_back({static_cast<unsigned>(mins), static_cast<unsigned>(pct), b.size() > 3 ? b[3] : std::string{}});
    }
    return reading;
}

class CreditChecks {
public:
    // At most one lookup per account in this long (AGENTS.md, "Nexus puts no load on a provider's paid account that no
    // person asked for"): the rule, not a setting. The one exception is the lookup after a reset time arrived.
    static constexpr std::uint64_t kLookupEveryMs = 5 * 60 * 1000;
    // How long an answer is used again without asking (the server policy's credits_reuse_seconds).
    static constexpr std::uint64_t kDefaultReuseMs = 5 * 60 * 1000;
    // The latest reset time read as one (2^53 seconds, as the drivers bound it): its milliseconds fit 64 bits.
    static constexpr std::uint64_t kMaxResetAt = std::uint64_t{1} << 53;

    // The answer that stands for an account: its verdict (never Unknown while it stands), the reset time given with an
    // Out (Unix seconds; 0: none), and when it was learned.
    struct Known {
        CreditVerdict verdict = CreditVerdict::Unknown;
        std::uint64_t resetAt = 0;
        std::uint64_t atMs = 0;
        bool operator==(const Known&) const = default;
    };
    // The bubble a session shows from an answer: the account (by name) and its reset time.
    struct Shown {
        std::string account;
        std::uint64_t resetAt = 0;
        bool operator==(const Shown&) const = default;
    };

    void reuseFor(std::uint64_t ms) { reuseMs_ = ms; }
    std::uint64_t reuse() const { return reuseMs_; }

    // The reset times that have arrived by `nowMs`: each such Out answer stands no more, the bubbles shown from it go,
    // and the account's next lookup is let through once. Every call below settles them first. Returns the sessions
    // whose bubble went since the caller was last told (here or by answered()), so that each is sent again.
    std::vector<SessionId> tick(std::uint64_t nowMs) {
        expire(nowMs);
        return std::exchange(gone_, {});
    }

    // A person switched session `id` to `account` (empty: to none). What the session showed of the account it left
    // goes. With no turn open (`idle`) it watches the new account: a fresh answer is used at once, else a lookup is
    // asked for when the account has one (`lookable`) and the rule lets it start. An account with no lookup has only
    // what its own turns said, and nothing newer can be had without a turn: an "out" with a reset time still ahead is
    // used until that time, past the reuse time too. With a turn open nothing is claimed: that turn runs on the
    // account it started on, and the next prompt is the check.
    void switched(SessionId id, const std::string& account, bool idle, bool lookable, std::uint64_t nowMs) {
        expire(nowMs);
        left(id);
        if (account.empty() || !idle) return;
        watch_[id] = account;
        if (fresh(account, nowMs)) {
            const Known& k = known_.at(account);
            if (k.verdict == CreditVerdict::Out) shown_[id] = Shown{account, k.resetAt};
            return;
        }
        if (lookable) {
            ask(account, nowMs);
        } else if (const Known k = known(account); k.verdict == CreditVerdict::Out && k.resetAt != 0) {
            shown_[id] = Shown{account, k.resetAt};     // not arrived: tick erased the ones that have
        }
    }

    // The session's account changed by any other hand (the server's rotation, a roster edit), or the session is gone:
    // it watches nothing and shows nothing from here. True when a bubble went.
    bool left(SessionId id) {
        watch_.erase(id);
        return shown_.erase(id) != 0;
    }
    // The session is closed: nothing is kept of it.
    void closed(SessionId id) {
        left(id);
        working_.erase(id);
    }

    // A person asked for `account`'s usage (`/usage`): a lookup starts when the rule lets it. True when one is, or
    // already was, in flight.
    bool ask(const std::string& account, std::uint64_t nowMs) {
        expire(nowMs);
        if (flying_.contains(account)) return true;
        const auto last = lookedAt_.find(account);
        const bool due = last == lookedAt_.end() || nowMs < last->second || nowMs - last->second >= kLookupEveryMs;
        if (!due && !excused_.contains(account)) return false;
        excused_.erase(account);
        lookedAt_[account] = nowMs;
        flying_.insert(account);
        asked_.insert(account);
        return true;
    }
    // How long until ask() may start a lookup of `account` (0: now, or one is in flight): what /usage says of the next
    // lookup the five-minute rule lets through. Call after ask() at the same time, which settles reset times.
    std::uint64_t waitBeforeLookup(const std::string& account, std::uint64_t nowMs) const {
        if (flying_.contains(account) || excused_.contains(account)) return 0;
        const auto last = lookedAt_.find(account);
        if (last == lookedAt_.end() || nowMs < last->second || nowMs - last->second >= kLookupEveryMs) return 0;
        return kLookupEveryMs - (nowMs - last->second);
    }
    // The lookups to start now: each account once, in flight until answered().
    std::set<std::string> takeAsked() { return std::exchange(asked_, {}); }

    // An answer about `account`: a lookup's result (`lookup`: it ends the one in flight, whatever it says) or a turn's
    // evidence. Out with a reset time already arrived is Out with none. Unknown claims nothing and changes nothing
    // shown. Returns the sessions whose bubble changed.
    std::vector<SessionId> answered(const std::string& account, CreditVerdict verdict, std::uint64_t resetAt,
                                    std::uint64_t nowMs, bool lookup) {
        std::vector<SessionId> changed = tick(nowMs);
        if (lookup) flying_.erase(account);
        if (verdict == CreditVerdict::Unknown || account.empty()) return changed;
        if (verdict != CreditVerdict::Out || resetAt > kMaxResetAt || arrived(resetAt, nowMs)) resetAt = 0;
        // Rotation uses only turn evidence. A meter may update the bubble but must neither create
        // a refusal nor renew its deadline. Keep a turn's own reset separate from the display cache.
        if (!lookup) {
            if (verdict == CreditVerdict::Out) {
                const auto prior = turnLimit(account, nowMs);
                limits_[account] = Known{verdict, resetAt ? resetAt : prior.resetAt, nowMs};
            } else {
                limits_.erase(account);
            }
        }
        // The reset time, once known, stays with the Out answer until a newer one gives another (ResetKept).
        const auto was = known_.find(account);
        if (verdict == CreditVerdict::Out && resetAt == 0 && was != known_.end() &&
                was->second.verdict == CreditVerdict::Out) {
            resetAt = was->second.resetAt;
        }
        known_[account] = Known{verdict, resetAt, nowMs};
        std::vector<SessionId> watchers;
        for (const auto& [id, watched] : watch_) {
            if (watched == account) watchers.push_back(id);
        }
        for (SessionId id : watchers) {
            const auto it = shown_.find(id);
            if (verdict == CreditVerdict::Out) {
                const Shown next{account, resetAt};
                if (it == shown_.end() || !(it->second == next)) {
                    shown_[id] = next;
                    changed.push_back(id);
                }
            } else if (it != shown_.end()) {
                shown_.erase(it);
                unwatchWorking(id);
                changed.push_back(id);
            }
        }
        return changed;
    }

    // A turn runs in session `id`: with no bubble shown the turn is the check, and no later answer paints over work
    // that runs. A bubble shown stays through the turn (the check), as the supervisor's does; if it goes while the turn
    // still runs (its reset time arrived, a newer answer), the watch goes with it.
    void turnOpened(SessionId id) {
        working_.insert(id);
        if (!shown_.contains(id)) watch_.erase(id);
    }
    // No turn runs in session `id` any more.
    void turnClosed(SessionId id) { working_.erase(id); }
    // A turn of session `id` on `account` was answered with no error: the account has credits, whatever was known,
    // and the session's watch is over. Returns the sessions whose bubble went.
    std::vector<SessionId> turnAnswered(SessionId id, const std::string& account, std::uint64_t nowMs) {
        std::vector<SessionId> changed = answered(account, CreditVerdict::Available, 0, nowMs, false);
        if (left(id)) changed.push_back(id);
        return changed;
    }
    // The session's own turn reached its account's limit and no account took the work: the supervisor's bubble says it
    // (server/credits.h), and this one, if any, is the same account's and goes with its watch (one bubble).
    bool superseded(SessionId id) { return left(id); }

    // `account` is gone, signed out or another login now: nothing is known of it, and no session shows it. A lookup
    // in flight still ends at answered(). Returns the sessions whose bubble went.
    std::vector<SessionId> forget(const std::string& account) {
        std::vector<SessionId> changed;
        known_.erase(account);
        limits_.erase(account);
        excused_.erase(account);
        for (auto it = watch_.begin(); it != watch_.end();) {
            if (it->second == account) {
                if (shown_.erase(it->first) != 0) changed.push_back(it->first);
                it = watch_.erase(it);
            } else {
                ++it;
            }
        }
        return changed;
    }

    // The bubble session `id` shows from an answer, while the session is on `account` and the reset time has not come:
    // never another account's, never past its reset, whatever was not yet ticked.
    std::optional<Shown> shown(SessionId id, const std::string& account, std::uint64_t nowMs) const {
        const auto it = shown_.find(id);
        if (it == shown_.end() || it->second.account != account || arrived(it->second.resetAt, nowMs))
            return std::nullopt;
        return it->second;
    }

    // Whether the answer about `account` is used again without asking: it claims something, is within the reuse time,
    // and, Out with a reset time, that time has not come.
    bool fresh(const std::string& account, std::uint64_t nowMs) const {
        const auto it = known_.find(account);
        if (it == known_.end() || it->second.verdict == CreditVerdict::Unknown) return false;
        const Known& k = it->second;
        if (nowMs >= k.atMs && nowMs - k.atMs >= reuseMs_) return false;
        return !(k.verdict == CreditVerdict::Out && arrived(k.resetAt, nowMs));
    }
    // Whether `account` is known to be out now, for the server's own choice of account at a limit: out until the reset
    // time it gave, or, with none, for the reuse time.
    bool knownOut(const std::string& account, std::uint64_t nowMs) const {
        return turnLimit(account, nowMs).verdict == CreditVerdict::Out;
    }
    Known turnLimit(const std::string& account, std::uint64_t nowMs) const {
        const auto it = limits_.find(account);
        if (it == limits_.end()) return {};
        const auto& limit = it->second;
        const bool expired = limit.resetAt ? arrived(limit.resetAt, nowMs)
            : nowMs >= limit.atMs && nowMs - limit.atMs >= reuseMs_;
        return expired ? Known{} : limit;
    }

    // As held, for the walk and the tests: nothing here is checked against the time.
    Known known(const std::string& account) const {
        const auto it = known_.find(account);
        return it == known_.end() ? Known{} : it->second;
    }
    std::string watching(SessionId id) const {
        const auto it = watch_.find(id);
        return it == watch_.end() ? std::string() : it->second;
    }
    std::optional<Shown> shownRaw(SessionId id) const {
        const auto it = shown_.find(id);
        return it == shown_.end() ? std::nullopt : std::optional<Shown>(it->second);
    }
    const std::set<std::string>& flying() const { return flying_; }

private:
    static bool arrived(std::uint64_t resetAt, std::uint64_t nowMs) {
        return resetAt != 0 && resetAt <= kMaxResetAt && resetAt * 1000 <= nowMs;
    }
    void expire(std::uint64_t nowMs) {
        for (auto it = known_.begin(); it != known_.end();) {
            if (it->second.verdict == CreditVerdict::Out && arrived(it->second.resetAt, nowMs)) {
                excused_.insert(it->first);
                it = known_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = shown_.begin(); it != shown_.end();) {
            if (arrived(it->second.resetAt, nowMs)) {
                gone_.push_back(it->first);
                unwatchWorking(it->first);
                it = shown_.erase(it);
            } else {
                ++it;
            }
        }
    }
    // The bubble of session `id` went: with a turn running, the turn is the check from here, and the watch is over.
    void unwatchWorking(SessionId id) {
        if (working_.contains(id)) watch_.erase(id);
    }

    std::uint64_t reuseMs_ = kDefaultReuseMs;
    std::map<std::string, Known> limits_;               // actual turn refusals, independent of lookup results
    std::map<std::string, Known> known_;                // by account: the answer that stands
    std::map<std::string, std::uint64_t> lookedAt_;     // by account: when its last lookup started
    std::set<std::string> excused_;                     // a reset time arrived since: the next lookup is let through
    std::set<std::string> flying_;                      // lookups asked for and not answered
    std::set<std::string> asked_;                       // of those, the ones not yet handed to the server
    std::map<SessionId, std::string> watch_;            // each session a person switched: the account it watches
    std::set<SessionId> working_;                       // the sessions a turn runs in
    std::vector<SessionId> gone_;                       // bubbles gone at their reset time, not yet told (tick)
    std::map<SessionId, Shown> shown_;                  // each session's bubble from an answer
};

} // namespace nexus::sync
