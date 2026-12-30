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
//   - a Claude account whose login the server renews (set_login_refused): a refused token is no lost login (v1 hub
//     checkLoginWith, server.cpp:959-973). Nobody is asked to sign in, the cut turn is owed its "go on", and the next start
//     waits in the start gate (start_gate.cpp) for the renewal's answer: login_renewed lets it go on, on a fresh driver;
//     login_answered asks the gate again; login_lost holds it as any refused login and refuses the start that waited. A
//     driver that runs on a token that was not refused goes on: if the renewal ends that token under it, its turn is cut
//     and goes on the same way.
//   - "authentication required" with no reason is also what Antigravity, Grok and Muse say when their provider could not be
//     reached (v1 drivers/rpc/nexus_rpc/reach.py). It is believed once the provider's sign-in host answers
//     (ask_login_reach): until then its start waits in the gate, a /restart's with it, and with the network's cause found, there or in the refusal's own
//     words, the login is kept, the person told once, and the host asked again at v1's recovery backoff until it
//     answers; then the cut turn and what waited go on. No other session of the account is touched. Model:
//     models/AppDriversLoginReach.tla, bound by tests/login_reach_walk.cpp.
// The hold and retry deadline live in memory. As in v1 (Supervisor::markWorking), a confirmed refusal's
// interrupted work stays owed across a cold start even though the hold is forgotten (hub.h:1415).
// The model is models/AppDriversSignIn.tla, bound to this code by tests/sign_in_walk.cpp.
// The waits for a renewal are app/engine/models/ClaudeLoginWait.tla, bound by app/tests/claude_login_wait_walk.cpp.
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
#include <iterator>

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

bool DriverSessionManager::owes_go_on(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    return it != sessions_.end() && it->second.go_on_owed;
}

// Whether a prompt of the person's waits. It takes the place of a cut turn's "go on", and one typed after it goes behind it.
bool DriverSessionManager::persons_wait(const Runtime& rt) {
    return std::any_of(rt.snap.queue.begin(), rt.snap.queue.end(), [](const auto& q) { return !q.is_peer && !q.is_wake; });
}

bool DriverSessionManager::hold_for_renewal(Runtime& rt, std::uint64_t failed_turn, std::uint64_t now_ms) {
    if (!login_refused_ || rt.snap.config.harness != Harness::Claude || rt.snap.config.account.empty()) return false;
    if (account_signed_out(rt.snap.config.account)) return false;
    // A driver older than a renewal or a sign-in was refused on a token replaced since: the stored one was not.
    if (!driver_older_than_refusal(rt) && !login_refused_(rt.snap.config.account)) return false;
    rt.refused_login = rt.proc != nullptr;
    // A prompt of the person's that waits takes the place of the "go on", as one typed now would (submit_prompt).
    if (failed_turn != 0 && !persons_wait(rt)) {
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

bool DriverSessionManager::login_waited_for(const std::string& account) const {
    return std::any_of(sessions_.begin(), sessions_.end(), [&](const auto& one) {
        const Runtime& rt = one.second;
        return rt.snap.config.account == account && (waits_to_start(rt) || rt.go_on_owed || !rt.snap.queue.empty()) &&
               session_is_live(one.first);
    });
}

std::vector<std::string> DriverSessionManager::login_renewed(const std::string& account, bool renewed,
                                                             std::uint64_t now_ms) {
    if (renewed) last_refusal_[account] = ++login_seq_;
    std::vector<std::string> resumed = clear_account_sign_in_hold(account, now_ms);
    (void)login_answered(account, now_ms);  // and the starts that waited, of a session with nothing queued too
    return resumed;
}

void DriverSessionManager::login_lost(const std::string& account, std::uint64_t now_ms) {
    (void)now_ms;
    if (account.empty()) return;
    signed_out_.insert(account);
    last_refusal_[account] = ++login_seq_;
    (void)usage_book_.forget(account);  // as hold_for_sign_in
    for (auto& [sid, rt] : sessions_) {
        if (rt.snap.config.account != account || rt.snap.open_turn != 0 || !session_is_live(sid)) continue;
        rt.snap.sign_in_held = true;
        rt.snap.driver_down = true;
        if (rt.login_wait) {
            // no-credential: the gate holds a refused start for its sign-in (start_gate.cpp hold_if_no_login),
            // its queue kept and the reason said once. /logout ends its waiting starts through here (login_lost).
            (void)refuse_start(rt, Status::refused("no-credential: the account " + account +
                                                   " is signed out: sign in to it again"));
        } else {
            (void)persist_session(rt.snap);
        }
    }
}

void DriverSessionManager::hold_for_sign_in(Runtime& rt, std::uint64_t failed_turn, std::uint64_t now_ms) {
    rt.snap.sign_in_held = true;
    rt.snap.driver_down = true;
    rt.refused_login = rt.proc != nullptr;
    if (failed_turn != 0 && !persons_wait(rt)) {
        if (!rt.go_on_owed) rt.go_on_due_ms = now_ms + kSignInGoOnBackoffMs;
        rt.go_on_owed = true;
    }
    if (rt.go_on_owed && !persons_wait(rt)) rt.snap.sign_in_go_on_owed = true;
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

bool DriverSessionManager::login_wants_new_driver(const Runtime& rt) const {
    return rt.refused_login || (rt.proc && rt.snap.child_count == 0 && driver_older_than_refusal(rt));
}

bool DriverSessionManager::login_changes(const Runtime& rt) const {
    return rt.proc && rt.snap.child_count == 0 && login_changing_ && rt.snap.config.harness == Harness::Claude &&
           !rt.snap.config.account.empty() && login_changing_(rt.snap.config.account);
}

void DriverSessionManager::end_refused_driver(Runtime& rt, bool adopt) {
    // A refusal that named no turn left the open one going (sessions.cpp, an error without a turn): never cut it here.
    // The driver is replaced at the next turn.
    if (rt.snap.open_turn != 0) return;
    // adopt: Claude began a turn of its own, which goes on where it runs, on a token that has not been refused.
    // Muse still owes the answer to a session/setModel: a turn that opened on this host would be ended by it (muse_host.cpp).
    const bool unusable = login_wants_new_driver(rt) || (rt.proc && rt.muse_model_req != 0);
    if (!unusable && (adopt || !login_changes(rt))) return;
    rt.refused_login = false;
    // Its child agents and background jobs end with it, and the AI is told with its next prompt (driver_ends).
    end_driver_now(rt, last_now_ms_);
    rt.proc.reset();
    rt.started_key.clear();
    if (rt.snap.driver_alive) reset_dead_driver(rt);
}

// The same refusal, or, where the harness wrote the network's cause to its stderr, what that says (reach.py cut).
proto::Error DriverSessionManager::refusal_as_read(const Runtime& rt, const proto::Error& said) const {
    proto::Error out = said;
    if (said.code == proto::ErrorCode::UsageLimit && said.ambiguous && only_fable_is_out(rt)) {
        out.code = proto::ErrorCode::ModelLimit;
        out.resets_at.reset();
        return out;
    }
    // Once only: after a cut, the host's own answer decides, or a line about something else would hide a lost login.
    if (said.code != proto::ErrorCode::NoCredential || !said.ambiguous || !rt.stderr_tail || rt.reach.tries > 0) return out;
    for (const std::string& line : rt.stderr_tail->lines()) {
        if (const auto why = login_network_sign(line)) {
            out.code = proto::ErrorCode::Unreachable;
            out.cause = login_unreachable_text(rt.snap.config.harness, *why);
            break;
        }
    }
    return out;
}

bool DriverSessionManager::ask_login_reach(Runtime& rt, const proto::Error& refusal, std::uint64_t failed_turn,
                                           std::uint64_t now_ms) {
    const SessionConfig& cfg = rt.snap.config;
    if (!refusal.ambiguous || !login_reach_ || !login_host(cfg.harness) || account_signed_out(cfg.account)) return false;
    const std::uint64_t check = ++login_check_seq_;
    // After a cut the host alone decides, as in refusal_as_read: not a line of the harness's log about something else.
    if (!login_reach_(cfg, check, rt.reach.tries > 0 ? 0 : rt.started_ms)) return false;
    rt.reach.check = check;
    rt.reach.cut = false;
    rt.reach.refusal = refusal.cause;
    rt.refused_login = rt.proc != nullptr;  // its session was refused: the next turn starts a fresh one
    if (failed_turn != 0 && !persons_wait(rt)) {
        rt.go_on_owed = true;
        rt.go_on_due_ms = now_ms;
    }
    return true;
}

bool DriverSessionManager::login_cut(Runtime& rt, std::uint64_t failed_turn, std::uint64_t now_ms, bool said_by_harness) {
    rt.reach.check = 0;
    if (said_by_harness && ++rt.reach.said > kMaxCutsSaid) {
        rt.reach.cut = false;
        rt.go_on_owed = false;
        return false;
    }
    rt.reach.cut = true;
    rt.reach.retry_ms = now_ms + kLoginRetryMs[std::min(rt.reach.tries, std::size(kLoginRetryMs) - 1)];
    ++rt.reach.tries;
    if (failed_turn != 0 && !persons_wait(rt)) {
        rt.go_on_owed = true;
        rt.go_on_due_ms = now_ms;
    }
    return true;
}

void DriverSessionManager::start_waits_for_network(Runtime& rt, std::optional<Runtime::PendingRestart> restart) {
    rt.restart = std::move(restart);
    if (rt.restart) {
        rt.restart->since_ms.reset();
        rt.restart->seen = false;
    }
    // Stopped by the person meanwhile: nothing starts it but their next prompt.
    rt.login_wait = rt.restart.has_value() || stop_rule::opensByItself(rt.snap.stopped_by_person);
    rt.snap.driver_down = false;
}

void DriverSessionManager::end_login_cut(Runtime& rt) {
    rt.reach.cut = false;
    rt.reach.check = 0;
    // The start that waited for it asks the gate again now, or ends: nobody answers that wait any more, and a start refused
    // before the gate (the old driver still going) would leave it for ever.
    rt.login_wait = false;
}

// The harness refused its session's request while it booted (advance_codex_boot): the driver ends as a failed boot's does. What
// the refusal means is as for an error: a lost login, held; or, once asked or by its own words, the network's.
Status DriverSessionManager::boot_login_refused(Runtime& rt, const proto::Error& said, std::uint64_t now_ms) {
    const proto::Error refusal = refusal_as_read(rt, said);
    const bool unreachable = refusal.code == proto::ErrorCode::Unreachable;
    const bool kept = unreachable ? login_cut(rt, 0, now_ms, true) : ask_login_reach(rt, refusal, 0, now_ms);
    if (!kept && !unreachable) hold_for_sign_in(rt, 0, now_ms);
    rt.refused_login = false;  // fail_codex_boot ends this driver
    if (!kept) return fail_codex_boot(rt, refusal.cause);
    // Its login is kept: no failed start, nothing is down, and only a cut that is known is told.
    auto restart = std::exchange(rt.restart, std::nullopt);
    (void)fail_codex_boot(rt, refusal.cause);
    start_waits_for_network(rt, std::move(restart));
    rt.snap.last_turn_errored = false;
    rt.snap.last_error_code.clear();
    rt.snap.last_error_message.clear();
    return unreachable ? tell_turn_error(rt, proto::ErrorCode::Unreachable, refusal.cause) : persist_session(rt.snap);
}

Status DriverSessionManager::retry_login_if_due(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.reach.cut || rt.reach.check != 0 || now_ms < rt.reach.retry_ms || rt.snap.open_turn != 0 ||
        !session_is_live(rt.snap.config.session_id)) {
        return Status::ok();
    }
    // Asked whether or not something waits here: another AI's message waits in the bus.
    const std::uint64_t check = ++login_check_seq_;
    if (!login_reach_ || !login_host(rt.snap.config.harness) || !login_reach_(rt.snap.config, check, 0)) {
        return login_reached(rt, now_ms);
    }
    rt.reach.check = check;
    return Status::ok();
}

Status DriverSessionManager::login_reached(Runtime& rt, std::uint64_t now_ms) {
    rt.reach.check = 0;
    if (!reap_failed_codex_boot(rt)) {
        rt.reach.cut = true;  // the refused driver is still going: again at the poll that finds it gone
        rt.reach.retry_ms = now_ms;
        return Status::ok();
    }
    rt.reach.cut = false;
    // A start that waits goes on, though the account was signed out meanwhile (a sibling session's refusal): it runs, or it is
    // refused and says so. Nothing else would ever ask for it, and a restart would be starting for ever.
    if (rt.login_wait && rt.snap.open_turn == 0) {
        const Status ss = start_arrived(rt, now_ms);  // refused, it has said so
        if (store_.failed()) return ss;
        if (!ss.is_ok() || waits_to_start(rt) || rt.snap.open_turn != 0 || !rt.snap.queue.empty()) return Status::ok();
    }
    if (rt.snap.open_turn != 0 || held_for_sign_in(rt)) return Status::ok();
    // An account check that failed ended its driver and marked it down (end_unchecked_driver): that was the network's too.
    if (!rt.snap.credits.held_out(now_ms)) rt.snap.driver_down = false;
    if (!rt.snap.queue.empty()) return drain_queue_internal(rt, now_ms);
    if (rt.go_on_owed) return go_on_if_due(rt, now_ms);
    if (!rt.snap.wake_pending || rt.snap.driver_down) return Status::ok();
    const Status sent = send_automated_wake(rt.snap.config.session_id, std::string(kLoginWake), now_ms);
    return store_.failed() ? sent : Status::ok();
}

Status DriverSessionManager::tell_turn_error(Runtime& rt, proto::ErrorCode code, std::string_view cause) {
    rt.snap.last_turn_errored = true;
    rt.snap.last_error_code = code == proto::ErrorCode::Unreachable ? "unreachable" : "no_credential";
    rt.snap.last_error_message = scrub_text(cause);
    rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::Notice, 0,
                                                                 rt.snap.last_error_message});
    return persist_session(rt.snap);
}

std::string_view DriverSessionManager::login_reach_state(const std::string& session_id) const {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return "ok";
    const Runtime::Reach& reach = it->second.reach;
    return reach.cut ? (reach.check != 0 ? "recheck" : "cut") : reach.check != 0 ? "asking" : "ok";
}

Status DriverSessionManager::login_reach_answer(const std::string& session_id, std::uint64_t check, std::string_view why,
                                                std::uint64_t now_ms) {
    auto it = sessions_.find(session_id);
    if (it == sessions_.end() || it->second.reach.check != check || check == 0) return Status::ok();
    Runtime& rt = it->second;
    const bool again = rt.reach.cut;  // a retry's question: the person has been told
    if (!why.empty()) {
        (void)login_cut(rt, 0, now_ms, false);
        if (again) return Status::ok();
        return tell_turn_error(rt, proto::ErrorCode::Unreachable, login_unreachable_text(rt.snap.config.harness, why));
    }
    if (again) return login_reached(rt, now_ms);
    // The provider answers, and the harness says there is no login: that is believed.
    rt.reach.check = 0;
    const bool cut_turn = rt.go_on_owed;
    hold_for_sign_in(rt, 0, now_ms);
    if (cut_turn) rt.go_on_due_ms = now_ms + kSignInGoOnBackoffMs;
    if (rt.login_wait) {
        // The start that waited for the answer is refused with it, which says so where a restart or a prompt waits.
        const bool restarts = rt.restart.has_value();
        const bool told = restarts || std::any_of(rt.snap.queue.begin(), rt.snap.queue.end(),
                                                  [](const auto& q) { return !q.is_peer && !q.is_wake; });
        (void)refuse_start(rt, Status::refused(rt.reach.refusal));
        if (told) {
            if (!restarts) rt.snap.last_error_code = "no_credential";
            return persist_session(rt.snap);
        }
    }
    return tell_turn_error(rt, proto::ErrorCode::NoCredential, rt.reach.refusal);
}

Status DriverSessionManager::go_on_if_due(Runtime& rt, std::uint64_t now_ms) {
    if (!rt.go_on_owed || now_ms < rt.go_on_due_ms || held_for_sign_in(rt)) return Status::ok();
    if (rt.snap.open_turn != 0 || !rt.snap.queue.empty() || rt.snap.driver_down || rt.closing_since_ms ||
        rt.restart || rt.start_owed || waits_to_start(rt) || rt.snap.await_person || !stop_rule::opensByItself(rt.snap.stopped_by_person) ||
        !rt.snap.credits.can_auto_send(now_ms, rt.snap.config.harness, rt.snap.config.account_has_fallback)) {
        return Status::ok();
    }
    if (network_cut(rt) || rt.codex_boot != Runtime::CodexBoot::Ready || rt.codex_boot_reaping) return Status::ok();
    if (!session_is_live(rt.snap.config.session_id)) return Status::ok();
    // Its driver first, for the start may wait: what is owed then stays owed, and the person's prompt still ends it.
    end_refused_driver(rt);
    if (!rt.proc || !rt.snap.driver_alive) {
        const Status ss = start_for_turn(rt);
        if (!ss.is_ok()) {
            rt.go_on_due_ms = now_ms + kSignInGoOnBackoffMs;
            rt.snap.driver_down = true;
            return store_.failed() ? ss : say_refused_wait(rt, ss);
        }
        if (waits_to_start(rt) || rt.codex_boot != Runtime::CodexBoot::Ready) return ss;
    }
    Status os = open_go_on(rt, std::string(kSignInGoOn), now_ms);
    if (!os.is_ok()) rt.go_on_due_ms = now_ms + kSignInGoOnBackoffMs;
    return os;
}

Status DriverSessionManager::open_go_on(Runtime& rt, std::string words, std::uint64_t now_ms, std::uint64_t* turn_out) {
    if (!rt.snap.goal_clear_owed) {
        const auto word = SessionSnapshot::QueuedPrompt::go_on(words);
        return open_turn_internal(rt, std::move(words), true, now_ms, turn_out, false, &word);
    }
    // Before what waits, as with no clear owed, and behind the clear of the goal the person stopped (drain_queue_internal).
    // One that waits there already is the same one, asked for again.
    if (turn_out) *turn_out = 0;
    words = scrub_text(words);
    auto& queue = rt.snap.queue;
    if (std::none_of(queue.begin(), queue.end(), [&](const auto& q) { return q.goes_on && q.text == words; })) {
        queue.push_front(SessionSnapshot::QueuedPrompt::go_on(std::move(words)));
    }
    return drain_queue_internal(rt, now_ms);
}

Status DriverSessionManager::end_unchecked_driver(Runtime& rt, const proto::Error& why, bool had_turn) {
    // A driver that failed its check while it started is a failed start: another AI's mail starts it kMaxFailedStarts
    // times and no more (peer_start.h). A turn that ended, or a missing login, is none (count_failed_start).
    count_failed_start(rt, why.cause);
    const bool kept = network_cut(rt);  // the network's: the login was not refused (ask_login_reach, login_cut)
    auto restart = kept ? std::exchange(rt.restart, std::nullopt) : std::nullopt;
    end_driver_now(rt, last_now_ms_);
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
    if (kept) start_waits_for_network(rt, std::move(restart));
    Status ps = persist_session(rt.snap);
    // A /restart whose fresh driver this was has failed (restart.cpp), as with a failed boot; one the network cut waits for it.
    if (!kept && rt.restart) fail_pending_restart(rt.snap.config.ai_name, why.cause);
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
