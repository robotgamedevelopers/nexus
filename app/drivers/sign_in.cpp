// A refused login on the server (roadmap row 2.5, t-sp-sign-in), as v1.0.80 holds it:
//   - a driver's NoCredential holds its session (v1 supervisor.cpp:1428-1442: held_, signInHeld_): nothing but the
//     person's prompt or the login landing opens a turn of it. Its driver is left running: v1 ends it, but v2 cannot
//     yet start a driver for another AI's message (row 2.6), so an ended one would strand the mail the sign-in
//     releases. No turn opens on it all the same: it was started with the old login, so the next turn ends it and
//     starts a fresh one (end_refused_driver); so for every driver of the account older than the refusal, but one
//     with sub-agents running, which did not refuse itself;
//   - a start that finds no login for its account at all holds the same way (login_missing): the person's prompt that asked
//     for it waits at the front of the queue, and goes when the account signs in;
//   - the account is signed out for this run (v1 Hub::reportSignedIn, hub.cpp:4111-4158, refused_): no session on it
//     takes another AI's prompt or a wake, so their senders keep them (holdReason, hub.cpp:2091-2095; deliverNote,
//     hub.cpp:1900-1912), and none queued before the refusal opens a turn; the person's own queued prompts go first;
//   - the login landing signs the account in again, and every session on it opens at most one turn
//     (clear_account_sign_in_hold, in sessions.cpp; v1 Drivers::signedIn, drivers.cpp:1678-1688, and writeNext,
//     supervisor.cpp:2378-2379);
//   - the person's prompt lifts the session's own hold and a fresh driver starts for it (v1's supervisor,
//     supervisor.cpp:927-932), which holds again if the login is still missing. v1's hub refuses it first on the AI's
//     primary chat (hub.cpp:2770-2776), whose sign-in card is the way out; here the prompt tries the login
//     once more, and the sign-in is offered beside it;
//   - a driver started after its account's last refusal whose model answers a whole turn proves the login: the account is
//     signed in (login_proved_by; v1's hub on the fresh driver's own report of its login, supervisor.cpp:1323,
//     drivers.cpp:3370, which v2's drivers do not make for every harness). A person who signs in outside nexus and
//     prompts, or restarts and prompts, on any session of the account, has it back;
//   - a turn the refusal cut is owed one "go on", due at the refusal plus v1's first recovery backoff (owe,
//     supervisor.cpp:2654-2663) and sent by the timed check once the session may go on with nothing waiting
//     (recover, :2679-2702); any turn that opens first settles it (:2451-2452).
//   - a Claude account whose login the server renews (set_login_renewer): a refused token is no lost login (v1 hub
//     checkLoginWith, server.cpp:959-973). The session waits (waits_for_login: prompts queue in their order, wakes are
//     kept, no turn opens) with nobody asked to sign in, until the renewal's answer: login_renewed lets it go on, on a
//     fresh driver; login_lost holds it as any refused login. The same wait covers a renewal under way, which ends the
//     token it replaces, and a start that finds the stored token ended.
// Kept in memory only, as v1 keeps refused_ and its owed recovery: a server restart forgets it (hub.h:1415).
// The model is models/AppDriversSignIn.tla, bound to this code by tests/sign_in_walk.cpp.
// The waits for a renewal are app/engine/models/ClaudeLoginWait.tla, bound by app/tests/claude_login_wait_walk.cpp.
#include "sessions.h"

#include "common/stop_rule.h"

#include <algorithm>

namespace nexus::app::drivers {

bool DriverSessionManager::account_signed_out(std::string_view account) const {
    return !account.empty() && signed_out_.count(std::string(account)) > 0;
}

bool DriverSessionManager::held_for_sign_in(const Runtime& rt) const {
    return rt.snap.sign_in_held || account_signed_out(rt.snap.config.account);
}

bool DriverSessionManager::waits_for_login(const Runtime& rt, bool person) const {
    if (!login_renewer_.ready || rt.snap.config.harness != Harness::Claude || rt.snap.config.account.empty()) return false;
    LoginRenewer::Turn turn;
    turn.starting = !rt.snap.driver_alive || rt.proc == nullptr || rt.refused_login || driver_older_than_refusal(rt);
    turn.refused = rt.refused_login || rt.go_on_owed;
    turn.person = person;
    return !login_renewer_.ready(rt.snap.config, turn);
}

void DriverSessionManager::start_owed_driver(Runtime& rt) {
    if (!rt.start_owed || rt.snap.open_turn != 0 || rt.snap.driver_down || held_for_sign_in(rt)) return;
    if (rt.snap.driver_alive && rt.proc != nullptr) {
        rt.start_owed = false;
        return;
    }
    if (waits_for_login(rt, false)) return;
    rt.start_owed = false;
    if (Status ss = start_driver(rt.snap.config.session_id); !ss.is_ok()) {
        rt.start_owed = ss.message() == kLoginRenewing;
        log_line("session " + rt.snap.config.session_id + ": its driver did not start with its login: " + ss.message());
    }
}

bool DriverSessionManager::hold_for_renewal(Runtime& rt, std::uint64_t failed_turn, std::uint64_t now_ms) {
    if (!login_renewer_.refused || rt.snap.config.harness != Harness::Claude || rt.snap.config.account.empty()) return false;
    if (account_signed_out(rt.snap.config.account)) return false;
    // A driver older than a renewal or a sign-in was refused on a token replaced since: the stored one was not.
    if (!driver_older_than_refusal(rt) && !login_renewer_.refused(rt.snap.config.account)) return false;
    rt.refused_login = rt.proc != nullptr;
    if (failed_turn != 0) {
        if (!rt.go_on_owed) rt.go_on_due_ms = now_ms + kSignInGoOnBackoffMs;
        rt.go_on_owed = true;
    }
    return true;
}

std::vector<DriverSessionManager::LoginUse> DriverSessionManager::claude_login_uses() const {
    std::vector<LoginUse> uses;
    for (const auto& [sid, rt] : sessions_) {
        const SessionConfig& cfg = rt.snap.config;
        if (cfg.harness != Harness::Claude || cfg.account.empty()) continue;
        auto it = std::find_if(uses.begin(), uses.end(), [&](const LoginUse& u) { return u.account == cfg.account; });
        if (it == uses.end()) it = uses.insert(uses.end(), LoginUse{cfg.account, cfg.binary, false, false});
        const bool alive = rt.snap.driver_alive && rt.proc != nullptr;
        if (alive && !it->alive) it->binary = cfg.binary;
        it->alive = it->alive || alive;
        it->busy = it->busy || (alive && !rt.refused_login && (rt.snap.open_turn != 0 || rt.snap.child_count != 0));
    }
    return uses;
}

std::vector<std::string> DriverSessionManager::login_renewed(const std::string& account, bool renewed,
                                                             std::uint64_t now_ms) {
    if (renewed) last_refusal_[account] = ++login_seq_;
    std::vector<std::string> released = clear_account_sign_in_hold(account, now_ms);
    for (auto& [sid, rt] : sessions_) {
        if (rt.snap.config.account == account) start_owed_driver(rt);
    }
    return released;
}

void DriverSessionManager::login_free(const std::string& account, std::uint64_t now_ms) {
    std::vector<std::string> waiting;
    for (const auto& [sid, rt] : sessions_) {
        if (rt.snap.config.account == account && rt.snap.open_turn == 0 && !held_for_sign_in(rt) &&
            (!rt.snap.queue.empty() || rt.snap.wake_pending || rt.start_owed)) {
            waiting.push_back(sid);
        }
    }
    for (const std::string& sid : waiting) {
        Runtime& rt = sessions_.at(sid);
        (void)drain_queue_internal(rt, now_ms);
        if (rt.snap.open_turn == 0 && rt.snap.wake_pending && rt.snap.queue.empty() && !rt.snap.driver_down) {
            (void)send_automated_wake(sid, std::string(kLoginWake), now_ms);
        }
        start_owed_driver(rt);
    }
}

void DriverSessionManager::login_lost(const std::string& account, std::uint64_t now_ms) {
    (void)now_ms;
    if (account.empty()) return;
    signed_out_.insert(account);
    last_refusal_[account] = ++login_seq_;
    for (auto& [sid, rt] : sessions_) {
        if (rt.snap.config.account != account || rt.snap.open_turn != 0) continue;
        rt.snap.sign_in_held = true;
        rt.snap.driver_down = true;
        (void)persist_session(rt.snap);
    }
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
    if (!rt.refused_login && !(rt.proc && rt.snap.child_count == 0 && driver_older_than_refusal(rt))) return;
    rt.refused_login = false;
    if (rt.proc) {
        (void)rt.proc->terminate(true);
        rt.proc.reset();
    }
    rt.started_key.clear();
    if (rt.snap.driver_alive) reset_dead_driver(rt);
}

Status DriverSessionManager::go_on_if_due(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.go_on_owed || now_ms < rt.go_on_due_ms || held_for_sign_in(rt)) return Status::ok();
    if (rt.snap.open_turn != 0 || !rt.snap.queue.empty() || rt.snap.driver_down || rt.closing_since_ms ||
        rt.restart_pending || !stop_rule::opensByItself(rt.snap.stopped_by_person) ||
        !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        return Status::ok();
    }
    // Last: for a driver yet to start it reads the vault.
    if (waits_for_login(rt, false)) return Status::ok();
    Status os = open_turn_internal(rt, std::string(kSignInGoOn), true, now_ms, nullptr);
    if (!os.is_ok()) rt.go_on_due_ms = now_ms + kSignInGoOnBackoffMs;
    return os;
}

} // namespace nexus::app::drivers
