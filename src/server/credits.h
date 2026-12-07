// Out of credits (Glenn, 2026-11-30: "It is important to show a dark red bubble "Out of credits" with bold white text
// when an AI is out of credits.", "In this out of credits mode, once this is up, i don't want to see additional
// reports or text about being out of credits, just keep the cursor red.", "check that we're still otu of credits, if
// so, pulse the red cursor while you are working, and stop. red." and "if we are no longer out of credits, return to
// blue and remove the "Out of credits" bubble").
//
// One session's credits as its supervisor works them out (models/OutOfCredits.tla, bound by tests/server/
// credits_walk): out once its harness reported its account's usage limit and no account could take the work (Drivers:
// the rotation found none, Supervisor::rotationExhausted); back once a turn is answered with no error. While out, the
// window shows one "Out of credits" bubble under the transcript (a state, never a transcript entry, so it cannot
// stack and goes when the credits come back), a turn that runs is the check (the cursor pulses red), and the cursor is
// solid red after it. In memory only, as the activity is: a server that starts again knows nothing of it until the
// next turn's limit.
//
// Held (the owner, 2026-11-30: "I'd like to use use the account ethically, without attempting to circumvent any limits
// or try to put any additional load onto anthropic's services."): out, with a reset time the harness gave that has not
// come, nothing but the person's own prompts (sent or queued) go to the account (holds()): a wake, a bus message,
// a goal reminder and a recovery wait for the reset time. With no reset time, a prompt or a wake is the check, as above.
//
// No OS, no time: the time now is an argument.

#pragma once

#include "sync/sessions.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace nexus::server {

class Credits {
public:
    // The latest reset time read as one (2^53 seconds, as the drivers bound it): its milliseconds fit 64 bits.
    static constexpr std::uint64_t kMaxResetAt = std::uint64_t{1} << 53;

    // The harness reported the usage limit of `account` (the account its driver runs on) on the open turn: when it
    // said the credits come back (none: it did not say). Kept for out(), which comes once the rotation has been tried.
    // The reset time, once known, stays until the credits come back or the account changes (Glenn, 2026-11-30: the
    // bubble "initially had the resets at, but then it went away"; OutOfCredits.tla ResetKept): a later report with no
    // time (the person's next prompt, the check, reaching the limit again) keeps it, and so keeps the hold; a newer
    // report that gives a time replaces it. A report of another account starts afresh.
    void limitReported(std::optional<std::uint64_t> resetAt, const std::string& account) {
        if (account != account_) {
            reported_ = 0;
            account_ = account;
        }
        if (resetAt) reported_ = *resetAt;
    }

    // No account could take the work: the AI is out of credits on the account that reported the limit, resetting
    // when the reports said (or no time). Out already, it stays out, one bubble: only the reset time follows the
    // newest report that gave one.
    void exhausted() {
        shown_.out = true;
        shown_.resetAt = reported_;
        shown_.account = account_;
    }

    // A turn answered with no error: the credits are back, and the bubble goes; a provider's stated wait is over too.
    void answered() { clear(); }

    // Another session on the account answered, or a usage lookup reported credits available: the out-of-credits state
    // clears, while any stated rate-limit wait (`waitUntil_`) on this session stays until its time or an answered turn.
    void available() {
        shown_ = {};
        reported_ = 0;
        account_.clear();
    }

    // The provider throttled the open turn or was overloaded (a driver's rate-limit, after the harness's own retries),
    // and said when to come back (Unix seconds), or did not. A stated wait holds what the person did not ask for until
    // it passes (waits), as a reset time holds out of credits, with no bubble and nothing in the transcript (the owner,
    // 2026-11-30: "without attempting to circumvent any limits or try to put any additional load onto anthropic's
    // services"). The later of two stated waits stands; one not stated leaves an earlier one as it was.
    void throttled(std::optional<std::uint64_t> resetAt) {
        if (resetAt && *resetAt != 0 && *resetAt <= kMaxResetAt && *resetAt > waitUntil_) waitUntil_ = *resetAt;
    }

    // The session's account changed (Glenn, 2026-11-30; OutOfCredits.tla Switch): the credits that ran out were the
    // old account's, so the bubble, its reset time and its hold go with it, and so does a wait the provider stated
    // for that account.
    void accountChanged() { clear(); }

    bool out() const { return shown_.out; }
    // Out, and the reset time the harness gave (Unix seconds) is after `wallMs` (milliseconds since 1970).
    bool heldOut(std::uint64_t wallMs) const {
        return shown_.out && shown_.resetAt != 0 && shown_.resetAt <= kMaxResetAt && shown_.resetAt * 1000 > wallMs;
    }
    // Out, and the reset time the harness gave (Unix seconds) has come (`wallMs >= resetAt * 1000`).
    bool resetExpired(std::uint64_t wallMs) const {
        return shown_.out && shown_.resetAt != 0 && shown_.resetAt <= kMaxResetAt && shown_.resetAt * 1000 <= wallMs;
    }
    // Milliseconds remaining until an active hold (`resetAt` or `waitUntil`) expires, or none when none is ahead.
    std::optional<std::uint64_t> holdRemainingMs(std::uint64_t wallMs) const {
        std::optional<std::uint64_t> rem;
        const auto consider = [&](std::uint64_t unixSec) {
            if (unixSec == 0 || unixSec > kMaxResetAt) return;
            const std::uint64_t atMs = unixSec * 1000;
            if (atMs <= wallMs) return;
            const std::uint64_t d = atMs - wallMs;
            if (!rem || d < *rem) rem = d;
        };
        if (shown_.out) consider(shown_.resetAt);
        consider(waitUntil_);
        return rem;
    }
    // The wait the provider stated with a rate limit or an overload is after `wallMs`.
    bool waits(std::uint64_t wallMs) const { return waitUntil_ != 0 && waitUntil_ * 1000 > wallMs; }
    // Nothing but the person's own prompt goes to the account: out with a reset time ahead, or a stated wait ahead.
    bool holds(std::uint64_t wallMs) const { return heldOut(wallMs) || waits(wallMs); }
    std::uint64_t waitUntil() const { return waitUntil_; }
    // What the window shows: out, the reset time, and the account that ran out by its name (the hub turns the name
    // into the text to show: Hub::setCredits).
    const sync::Credits& shown() const { return shown_; }
    std::uint64_t reported() const { return reported_; }
    const std::string& reportedAccount() const { return account_; }

    // A swap carries the credits across the exec: the new image takes them back as the old one held them.
    void restore(const sync::Credits& shown, std::uint64_t reported, std::string account) {
        shown_ = shown;
        reported_ = reported;
        account_ = std::move(account);
    }

private:
    void clear() {
        shown_ = {};
        reported_ = 0;
        account_.clear();
        waitUntil_ = 0;
    }

    sync::Credits shown_{};
    std::uint64_t reported_ = 0;
    std::string account_;       // the account the reports were of
    std::uint64_t waitUntil_ = 0;   // a provider's stated wait, Unix seconds; not carried across a swap or a restart
};

} // namespace nexus::server
