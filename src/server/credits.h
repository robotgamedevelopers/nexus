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

namespace nexus::server {

class Credits {
public:
    // The latest reset time read as one (2^53 seconds, as the drivers bound it): its milliseconds fit 64 bits.
    static constexpr std::uint64_t kMaxResetAt = std::uint64_t{1} << 53;

    // The harness reported the account's usage limit on the open turn: when it said the credits come back (none: it
    // did not say). Kept for out(), which comes once the rotation has been tried.
    void limitReported(std::optional<std::uint64_t> resetAt) { reported_ = resetAt.value_or(0); }

    // No account could take the work: the AI is out of credits, resetting when the last report said (or no time).
    // Out already, it stays out, one bubble: only the reset time follows the newest report.
    void exhausted() {
        shown_.out = true;
        shown_.resetAt = reported_;
    }

    // A turn answered with no error: the credits are back, and the bubble goes.
    void answered() {
        shown_ = {};
        reported_ = 0;
    }

    // The session's account changed (Glenn, 2026-11-30: "I really need the ability to switch accounts while out of
    // credits."): the credits that ran out were the old account's, so the bubble, its reset time and its hold go.
    void accountChanged() {
        shown_ = {};
        reported_ = 0;
    }

    bool out() const { return shown_.out; }
    // Out, and the reset time the harness gave (Unix seconds) is after `wallMs` (milliseconds since 1970).
    bool holds(std::uint64_t wallMs) const {
        return shown_.out && shown_.resetAt != 0 && shown_.resetAt <= kMaxResetAt && shown_.resetAt * 1000 > wallMs;
    }
    const sync::Credits& shown() const { return shown_; }
    std::uint64_t reported() const { return reported_; }

    // A swap carries the credits across the exec: the new image takes them back as the old one held them.
    void restore(const sync::Credits& shown, std::uint64_t reported) {
        shown_ = shown;
        reported_ = reported;
    }

private:
    sync::Credits shown_{};
    std::uint64_t reported_ = 0;
};

} // namespace nexus::server
