// A refused login on the server (roadmap row 2.5, t-sp-sign-in), as v1.0.80 holds it:
//   - a driver's NoCredential holds its session and ends its driver (v1 supervisor.cpp:1428-1442: held_, signInHeld_,
//     the driver ended at once if idle, else at its turn's end; nothing is started again until the person prompts);
//   - the account is signed out for this run (v1 Hub::reportSignedIn, hub.cpp:4111-4158, refused_): no other AI's
//     prompt, wake or held mail opens a turn on any session on it (holdReason, hub.cpp:2091-2095; deliverNote,
//     hub.cpp:1900-1912); the person's own prompt still does, on a fresh driver (supervisor.cpp:927-932);
//   - the login landing signs the account in again, and every session on it opens at most one turn
//     (clear_account_sign_in_hold, in sessions.cpp; v1 Drivers::signedIn, drivers.cpp:1678-1688, and writeNext,
//     supervisor.cpp:2378-2379), a turn the refusal cut owing one "go on" when nothing else waits (recover,
//     supervisor.cpp:2679-2702).
// Kept in memory only, as v1 keeps refused_: a server restart forgets it (hub.h:1415).
#include "sessions.h"

namespace nexus::app::drivers {

bool DriverSessionManager::account_signed_out(std::string_view account) const {
    return !account.empty() && signed_out_.count(std::string(account)) > 0;
}

bool DriverSessionManager::held_for_sign_in(const Runtime& rt) const {
    return rt.snap.sign_in_held || account_signed_out(rt.snap.config.account);
}

void DriverSessionManager::hold_for_sign_in(Runtime& rt, std::uint64_t failed_turn, std::uint64_t now_ms) {
    rt.snap.sign_in_held = true;
    rt.snap.driver_down = true;
    rt.retrying_login = false;
    if (failed_turn != 0) rt.go_on_owed = true;
    if (!rt.snap.config.account.empty()) signed_out_.insert(rt.snap.config.account);
    // Its driver is ended now: v2's Error has already closed the turn, which is where v1 ends a working driver. The
    // exit path in poll_session reaps it (closing_since_ms), and nothing it writes after is applied.
    if (rt.proc && !rt.ended_for_sign_in) {
        (void)rt.proc->terminate(true);
        rt.ended_for_sign_in = true;
        if (!rt.closing_since_ms) rt.closing_since_ms = now_ms;
    }
}

void DriverSessionManager::lift_own_hold_for_retry(Runtime& rt) {
    if (!rt.snap.sign_in_held) return;
    rt.snap.sign_in_held = false;
    rt.go_on_owed = false;  // the person's prompt is the turn that settles it
    rt.retrying_login = true;
    // Down only for the login: up again, so the prompt opens now, or (queued while the refused driver is still
    // being reaped) at the reap's drain. A credits hold keeps it down, as resume_after_sign_in does.
    const bool credit_held =
        rt.snap.credits.holds(last_now_ms_, account_has_fallback_credits(rt.snap.config.harness,
                                                                         rt.snap.config.account_has_fallback)) ||
        rt.snap.credits.out();
    if (!credit_held) rt.snap.driver_down = false;
}

Status DriverSessionManager::keep_while_held(Runtime& rt, std::string prompt, bool is_peer, std::uint64_t* turn_out) {
    std::string scrubbed = scrub_text(prompt);
    if (!queued_prompt_fits(rt, scrubbed, is_peer)) return Status::refused(std::string(kPromptLineTooLarge));
    rt.snap.queue.push_back(SessionSnapshot::QueuedPrompt{std::move(scrubbed), is_peer, false});
    if (turn_out) *turn_out = 0;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) rt.snap.queue.pop_back();
    return ps;
}

} // namespace nexus::app::drivers
