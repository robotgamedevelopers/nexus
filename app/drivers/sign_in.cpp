// A refused login on the server (roadmap row 2.5, t-sp-sign-in), as v1.0.80 holds it:
//   - a driver's NoCredential holds its session (v1 supervisor.cpp:1428-1442: held_, signInHeld_): it opens no turn
//     until the login lands, and the person's prompt there is refused (v1's hub refuses it on the AI's primary
//     session, hub.cpp:2775-2776). Its driver is left running: v1 ends it, but v2 cannot yet start a driver for
//     another AI's message (row 2.6), so an ended one would strand the mail the sign-in releases;
//   - the account is signed out for this run (v1 Hub::reportSignedIn, hub.cpp:4111-4158, refused_): no session on it
//     takes another AI's prompt or a wake, so their senders keep them (holdReason, hub.cpp:2091-2095; deliverNote,
//     hub.cpp:1900-1912), and none queued before the refusal opens a turn; the person's own queued prompts go first;
//   - the login landing signs the account in again, and every session on it opens at most one turn
//     (clear_account_sign_in_hold, in sessions.cpp; v1 Drivers::signedIn, drivers.cpp:1678-1688, and writeNext,
//     supervisor.cpp:2378-2379);
//   - a turn the refusal cut is owed one "go on", due at the refusal plus v1's first recovery backoff (owe,
//     supervisor.cpp:2654-2663) and sent by the timed check once the session may go on with nothing waiting
//     (recover, :2679-2702); any turn that opens first settles it (:2451-2452).
// Kept in memory only, as v1 keeps refused_ and its owed recovery: a server restart forgets it (hub.h:1415).
// The model is models/AppDriversSignIn.tla, bound to this code by tests/sign_in_walk.cpp.
//
// The account checks v1 makes before a turn (row 2.5 part 3; login_words.h says each answer's meaning):
//   - Codex reads its account in its boot, after initialize and before the thread (v1 backends.py:1743-1752):
//     codex_account_answered below. Signed out, the driver is ended and the session held, its queued prompts kept:
//     the login landing starts a new driver, which reads the account again. The boot is models/CodexBoot.tla, bound to
//     this code by tests/codex_boot_walk.cpp.
//   - Muse's account/read and usage/refresh (muse_account.py:444-457) and Grok's _x.ai/billing (backends.py:2250-2253)
//     are the adapter's (adapters.cpp, account checks): their refusal is a NoCredential like any other.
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

void DriverSessionManager::hold_for_sign_in(Runtime& rt, std::uint64_t failed_turn, std::uint64_t now_ms) {
    rt.snap.sign_in_held = true;
    rt.snap.driver_down = true;
    if (failed_turn != 0) {
        if (!rt.go_on_owed) rt.go_on_due_ms = now_ms + kSignInGoOnBackoffMs;
        rt.go_on_owed = true;
    }
    if (!rt.snap.config.account.empty()) signed_out_.insert(rt.snap.config.account);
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

Status DriverSessionManager::go_on_if_due(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.go_on_owed || now_ms < rt.go_on_due_ms || held_for_sign_in(rt)) return Status::ok();
    if (rt.snap.open_turn != 0 || !rt.snap.queue.empty() || rt.snap.driver_down || rt.closing_since_ms ||
        rt.restart_pending || !stop_rule::opensByItself(rt.snap.stopped_by_person) ||
        !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        return Status::ok();
    }
    return open_turn_internal(rt, std::string(kSignInGoOn), true, now_ms, nullptr);
}

Status DriverSessionManager::codex_account_answered(Runtime& rt, const JsonValue& reply, std::uint64_t now_ms) {
    const auto refused = codex_account_answer(reply, std::nullopt);
    if (!refused) return Status::ok();  // a paid ChatGPT account: the boot opens the thread
    if (refused->code != proto::ErrorCode::NoCredential) {
        return fail_codex_boot(rt, refused->cause + " Restart the driver to retry.");
    }
    // The login cannot be used: no thread, no prompt (v1 raises before thread/start). The driver ends as a failed
    // boot does (its queued prompts stay), and the session and its account are held until the login lands.
    (void)fail_codex_boot(rt, refused->cause);
    hold_for_sign_in(rt, 0, now_ms);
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
        case Runtime::CodexBoot::Ready: break;
    }
    return "ready";
}

} // namespace nexus::app::drivers
