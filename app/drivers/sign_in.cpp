// A refused login on the server (roadmap row 2.5, t-sp-sign-in), as v1.0.80 holds it:
//   - a driver's NoCredential holds its session (v1 supervisor.cpp:1428-1442: held_, signInHeld_): nothing but the
//     person's prompt or the login landing opens a turn of it. Its driver is left running, unless it failed its own
//     account check (below), where v1 ends it at once. No turn opens on it all the same: it was started with the old
//     login, so the next turn ends it and starts a fresh one (end_refused_driver); so for every driver of the account
//     older than the refusal, but one with sub-agents running, which did not refuse itself;
//   - the account is signed out for this run (v1 Hub::reportSignedIn, hub.cpp:4111-4158, refused_): no session on it
//     takes another AI's prompt or a wake, so their senders keep them (holdReason, hub.cpp:2091-2095; deliverNote,
//     hub.cpp:1900-1912), and none queued before the refusal opens a turn; the person's own queued prompts go first;
//   - the login landing signs the account in again, and every session on it opens at most one turn
//     (clear_account_sign_in_hold, in sessions.cpp; v1 Drivers::signedIn, drivers.cpp:1678-1688, and writeNext,
//     supervisor.cpp:2378-2379);
//   - the person's prompt lifts the session's own hold and a fresh driver starts for it (v1's supervisor,
//     supervisor.cpp:927-932), which holds again if the login is still missing. v1's hub refuses it first on the AI's
//     primary chat (hub.cpp:2770-2776), whose sign-in card is the way out; v2 runs no sign-in yet (part 4), so refused
//     the session would have none;
//   - a driver started after its account's last refusal whose model answers a whole turn proves the login: the account is
//     signed in (login_proved_by; v1's hub on the fresh driver's own report of its login, supervisor.cpp:1323,
//     drivers.cpp:3370, which v2's drivers do not make for every harness). A person who signs in outside nexus and
//     prompts, or restarts and prompts, on any session of the account, has it back;
//   - a turn the refusal cut is owed one "go on", due at the refusal plus v1's first recovery backoff (owe,
//     supervisor.cpp:2654-2663) and sent by the timed check once the session may go on with nothing waiting
//     (recover, :2679-2702); any turn that opens first settles it (:2451-2452).
// Kept in memory only, as v1 keeps refused_ and its owed recovery: a server restart forgets it (hub.h:1415).
// The model is models/AppDriversSignIn.tla, bound to this code by tests/sign_in_walk.cpp.
//
// The account checks (row 2.5 part 3; login_words.h says each answer's meaning). v1 makes them before a turn's prompt
// is sent:
//   - Codex reads its account in its boot, after initialize and before the thread (v1 backends.py:1736-1745):
//     codex_account_answered below. Signed out, the driver is ended and the session held, its queued prompts kept:
//     the login landing starts a new driver, which reads the account again. The boot is models/CodexBoot.tla, bound to
//     this code by tests/codex_boot_walk.cpp.
//   - Muse's account/read and usage/refresh (muse_account.py:444-457) are steps of its start in the same way
//     (muse_host.cpp), read by codex_account_answered.
//   - Grok's _x.ai/billing (backends.py:2252-2253) is the adapter's (adapters.cpp, account checks), made as its session
//     opens: the first prompt is written once the session is open, so the check runs beside that one turn. A check that fails, or is not answered in v1's 45 s, fails the turn and ends its driver there and then:
//     no second prompt ever goes to an account that did not pass, and the next one starts a driver that is checked.
#include "sessions.h"

#include "login_words.h"

#include "common/stop_rule.h"

#include <algorithm>

namespace nexus::app::drivers {

bool DriverSessionManager::account_signed_out(std::string_view account) const {
    return !account.empty() && signed_out_.count(std::string(account)) > 0;
}

bool DriverSessionManager::held_for_sign_in(const Runtime& rt) const {
    return rt.snap.sign_in_held || account_signed_out(rt.snap.config.account);
}

bool DriverSessionManager::held_for_sign_in(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it != sessions_.end() && held_for_sign_in(it->second);
}

void DriverSessionManager::hold_for_sign_in(Runtime& rt, std::uint64_t failed_turn, std::uint64_t now_ms) {
    rt.snap.sign_in_held = true;
    rt.snap.driver_down = true;
    rt.refused_login = rt.proc != nullptr;
    if (failed_turn != 0) {
        if (!rt.go_on_owed) rt.go_on_due_ms = now_ms + kSignInGoOnBackoffMs;
        rt.go_on_owed = true;
    }
    if (rt.snap.config.account.empty()) return;
    // v1 Hub::needsSignIn (hub.cpp:4132-4133, 4164-4165): what was known of the account's usage goes.
    (void)usage_book_.forget(rt.snap.config.account);
    signed_out_.insert(rt.snap.config.account);
    last_refusal_[rt.snap.config.account] = ++login_seq_;
}

bool DriverSessionManager::person_first_while_signed_out(Runtime& rt) {
    auto& q = rt.snap.queue;
    const auto person = std::find_if(q.begin(), q.end(), [](const SessionSnapshot::QueuedPrompt& p) {
        return !p.is_peer && !p.is_wake;
    });
    if (person == q.end()) return false;
    if (person != q.begin()) {
        // The person's prompt goes ahead of the mail the account holds; the rest keep their order.
        std::rotate(q.begin(), person, person + 1);
        (void)persist_session(rt.snap);
    }
    return true;
}

void DriverSessionManager::lift_hold_for_person(Runtime& rt) {
    if (!rt.snap.sign_in_held) return;
    // v1's supervisor on the person's prompt (supervisor.cpp:927-932): held_ and signInHeld_ cleared, and advance()
    // starts a driver. The account stays signed out: other AIs' mail and wakes stay held. driver_down stays for the
    // person's start below, which checks the credits as for any down driver.
    rt.snap.sign_in_held = false;
    rt.snap.turn_errored = false;
    // With a turn still open its driver stays, and is not down: what waits goes at the turn's end.
    if (rt.snap.open_turn != 0) rt.snap.driver_down = false;
    end_refused_driver(rt);
    (void)persist_session(rt.snap);
}

bool DriverSessionManager::driver_older_than_refusal(const Runtime& rt) const {
    const auto last = last_refusal_.find(rt.snap.config.account);
    return last != last_refusal_.end() && rt.started_seq < last->second;
}

bool DriverSessionManager::login_proved_by(const Runtime& rt, const proto::Done& done) const {
    // A turn its harness answered by itself (a slash command of its own) reached no provider: no output tokens.
    const bool no_model = done.usage && done.usage->output && *done.usage->output == 0;
    return !no_model && account_signed_out(rt.snap.config.account) && !driver_older_than_refusal(rt);
}

void DriverSessionManager::end_refused_driver(Runtime& rt) {
    // A refusal that named no turn left the open one going (sessions.cpp, an error without a turn): never cut it here.
    // The driver is replaced at the next turn.
    if (rt.snap.open_turn != 0) return;
    // Muse still owes the answer to a session/setModel: a turn that opened on this host would be ended by it (muse_host.cpp).
    const bool unusable = rt.refused_login || (rt.proc && rt.muse_model_req != 0);
    if (!unusable && !(rt.proc && rt.snap.child_count == 0 && driver_older_than_refusal(rt))) return;
    rt.refused_login = false;
    if (rt.proc) {
        (void)rt.proc->terminate(true);
        rt.proc.reset();
    }
    rt.started_key.clear();
    // Its child agents end with it, and the AI is told with its next prompt, as when any other driver's end cuts work
    // (v1 supervisor.cpp:1841-1860).
    const bool had_children = rt.snap.child_count > 0;
    if (rt.snap.driver_alive) reset_dead_driver(rt);
    if (!had_children || faults_.drop_turn_return_on_crash) return;
    if (rt.snap.return_owed == 0) ++rt.snap.return_owed;
    // Its login was refused, or Muse did not answer a change of its model (muse_host.cpp): the words fit both.
    rt.snap.last_return_notice = "RETURNED: your driver was replaced before this turn, and your child agents ended with it.";
}

Status DriverSessionManager::go_on_if_due(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.go_on_owed || now_ms < rt.go_on_due_ms || held_for_sign_in(rt)) return Status::ok();
    if (rt.snap.open_turn != 0 || !rt.snap.queue.empty() || rt.snap.driver_down || rt.closing_since_ms ||
        rt.restart || rt.start_owed || waits_to_start(rt) || rt.snap.await_person || !stop_rule::opensByItself(rt.snap.stopped_by_person) ||
        !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        return Status::ok();
    }
    return open_turn_internal(rt, std::string(kSignInGoOn), true, now_ms, nullptr);
}

Status DriverSessionManager::end_unchecked_driver(Runtime& rt, const proto::Error& why, bool had_turn) {
    // A driver that failed its check while it started is a failed start: another AI's mail starts it kMaxFailedStarts
    // times and no more (peer_start.h). A turn that ended, or a missing login, is none (count_failed_start).
    count_failed_start(rt, why.cause);
    if (rt.proc) (void)rt.proc->terminate(true);
    reset_dead_driver(rt);
    rt.codex_boot_reaping = rt.proc != nullptr;     // whichever harness it is: a new driver waits for the old one's end
    (void)reap_failed_codex_boot(rt);
    rt.snap.driver_down = true;
    if (!had_turn) {
        // Its turn had ended already: the failure is still said, and what is queued stays queued.
        rt.snap.last_turn_errored = true;
        rt.snap.last_error_code = why.code == proto::ErrorCode::NoCredential ? "no_credential" : "harness";
        rt.snap.last_error_message = scrub_text(why.cause);
    }
    Status ps = persist_session(rt.snap);
    // A /restart whose fresh driver this was has failed (restart.cpp), as with a failed boot.
    if (rt.restart) fail_pending_restart(rt.snap.config.ai_name, why.cause);
    return ps;
}

bool DriverSessionManager::account_check_overdue(Runtime& rt, std::uint64_t now_ms) {
    constexpr std::uint64_t kAccountCheckMs = 45'000;   // v1's deadline of one request (driver.py Rpc)
    const std::uint64_t open = rt.adapter->open_account_check();
    if (open == 0 || open != rt.account_check || now_ms < rt.account_check_since_ms) {
        rt.account_check = open;
        rt.account_check_since_ms = now_ms;
        return false;
    }
    if (now_ms - rt.account_check_since_ms < kAccountCheckMs) return false;
    rt.account_check = 0;
    const std::optional<std::uint64_t> turn =
        rt.snap.open_turn != 0 ? std::optional<std::uint64_t>(rt.snap.open_turn) : std::nullopt;
    (void)apply_driver_message(rt, proto::DriverMessage(rt.adapter->account_check_unanswered(turn)), now_ms);
    return true;
}

Status DriverSessionManager::codex_account_answered(Runtime& rt, const JsonValue& reply, std::uint64_t now_ms) {
    const bool muse = rt.snap.config.harness == Harness::Muse;
    const auto refused = muse ? muse_account_answer(rt.muse_check, reply, std::nullopt)
                              : codex_account_answer(reply, std::nullopt);
    if (!refused) return Status::ok();  // a paid ChatGPT account, or Muse's check passed: the boot goes on
    if (refused->code != proto::ErrorCode::NoCredential) {
        return fail_codex_boot(rt, muse ? refused->cause : refused->cause + " Restart the driver to retry.");
    }
    // The login cannot be used: no thread, no prompt (v1 raises before thread/start). The driver ends as a failed
    // boot does (its queued prompts stay), and the session and its account are held until the login lands.
    // Held first: a missing login is its own hold, never a failed start (count_failed_start).
    hold_for_sign_in(rt, 0, now_ms);
    rt.refused_login = false;  // fail_codex_boot ends this driver
    (void)fail_codex_boot(rt, refused->cause);
    rt.snap.last_error_code = "no_credential";
    return persist_session(rt.snap);
}

std::string_view DriverSessionManager::codex_boot_state(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return {};
    const Runtime& rt = it->second;
    if (!rt.proc || rt.codex_boot_reaping || !rt.snap.driver_alive) return "none";
    switch (rt.codex_boot) {
        case Runtime::CodexBoot::Initialize: return "initialize";
        case Runtime::CodexBoot::ReadAccount: return "account";
        case Runtime::CodexBoot::OpenThread: return "thread";
        case Runtime::CodexBoot::Settle: return "settle";
        case Runtime::CodexBoot::Ready: break;
    }
    return "ready";
}

} // namespace nexus::app::drivers
