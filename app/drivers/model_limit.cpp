#include "model_limit.h"

#include "sessions.h"

#include <algorithm>
#include <utility>

namespace nexus::app::drivers {

namespace {

void note_spent(SessionSnapshot& snap) {
    auto& limit = snap.model_limit;
    limit.request = snap.next_turn;
    limit.account = snap.config.account;
    auto& spent = limit.spent_accounts;
    if (std::find(spent.begin(), spent.end(), limit.account) == spent.end()) spent.push_back(limit.account);
}

} // namespace

void note_model_limit(SessionSnapshot& snap) {
    if (snap.config.account.empty()) return;    // v1 holds nothing for a session with no account
    auto& limit = snap.model_limit;
    limit.waiting = true;
    limit.moving = false;
    limit.cut = true;
    limit.said = false;
    note_spent(snap);
}

void note_account_limit(SessionSnapshot& snap, bool cut) {
    if (snap.config.account.empty()) return;
    snap.model_limit.moving = true;
    snap.model_limit.cut = snap.model_limit.cut || cut;
    note_spent(snap);
}

bool limit_holds(const SessionSnapshot& snap) {
    return awaits_choice(snap) || (snap.model_limit.moving && snap.model_limit.account == snap.config.account);
}

bool awaits_choice(const SessionSnapshot& snap) {
    return snap.model_limit.waiting && snap.model_limit.account == snap.config.account;
}

bool goes_on(std::string_view prompt) {
    using M = DriverSessionManager;
    return prompt == M::kSignInGoOn || prompt == M::kSignInRestored || prompt == M::kCreditsReset || prompt == M::kModelChosen;
}

bool names_a_models_limit(std::string_view said) {
    std::string words;
    for (const char c : said.substr(0, 4096)) words += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    for (const std::string_view own : {"'s", "\xe2\x80\x99s"}) {  // "Fable's weekly limit"
        for (std::size_t at = 0; (at = words.find("fable" + std::string(own), at)) != std::string::npos; at += 5) words.erase(at + 5, own.size());
    }
    for (const std::string_view sign : {"fable limit", "fable usage limit", "fable weekly limit", "fable credit limit", "out of fable",
                                        "limit for fable", "limit for claude fable", "limit for claude-fable", "limit reached for fable",
                                        "limit reached for claude fable", "limit reached for claude-fable",
                                        "switch to another model", "switch to a different model"}) {
        if (words.find(sign) != std::string::npos) return true;
    }
    return false;
}

bool DriverSessionManager::take_model_choice(Runtime& rt) {
    if (!awaits_choice(rt.snap)) return false;
    auto& limit = rt.snap.model_limit;
    limit.waiting = false;
    owe_cut_work(rt, /*fresh=*/false);
    // This account may be offered again: it is another model's limit that would come next (v1 hub.cpp:3154).
    auto& spent = limit.spent_accounts;
    spent.erase(std::remove(spent.begin(), spent.end(), limit.account), spent.end());
    // The person's act, as their prompt: a driver a restart left down starts again.
    if (!rt.snap.sign_in_held && !rt.snap.credits.out()) rt.snap.driver_down = false;
    return true;
}

void DriverSessionManager::owe_cut_work(Runtime& rt, bool fresh) {
    if (!std::exchange(rt.snap.model_limit.cut, false)) return;
    const auto& request = rt.snap.request;
    if (fresh && !request.text.empty()) {
        rt.snap.queue.push_front(request);
    } else {
        rt.snap.queue.push_front(SessionSnapshot::QueuedPrompt{std::string(kSignInGoOn), false, /*is_wake=*/true});
    }
}

std::vector<std::string> DriverSessionManager::limits_reached() {
    std::vector<std::string> out;
    for (auto& [id, rt] : sessions_) {
        if (!limit_holds(rt.snap) || rt.limit_left || rt.snap.open_turn != 0) continue;
        // Asked once: a tab is closed for good (bus.h archive_session), and the question reads the whole bus.
        if (session_is_live(id)) out.push_back(id);
        else rt.limit_left = true;
    }
    return out;
}

Status DriverSessionManager::limit_left(const std::string& session_id, std::uint64_t now_ms, std::string_view words) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    Runtime& rt = it->second;
    auto& limit = rt.snap.model_limit;
    if (awaits_choice(rt.snap)) {
        rt.limit_left = true;  // the person's to choose, and the session says so once
        if (limit.said || words.empty()) return Status::ok();
        limit.said = true;
        const auto before = rt.snap.transcript.size();
        rt.snap.transcript.push_back(SessionSnapshot::TranscriptItem{SessionSnapshot::TranscriptItem::Kind::Notice, 0, scrub_text(words)});
        Status ps = persist_session(rt.snap);
        if (!ps.is_ok()) {
            rt.snap.transcript.resize(before);
            limit.said = false;
        }
        return ps;
    }
    if (!limit.moving) return Status::ok();
    if (now_ms > 0) last_now_ms_ = now_ms;
    const ModelLimit before = limit;
    const bool was_down = rt.snap.driver_down;
    limit.moving = false;
    limit.cut = false;  // the limit's own word to go on at the reset stands for it
    // The next limit may choose any account again: one that is out by then is the credits book's to say (v1
    // clearContinuation, supervisor.cpp:513-518).
    limit.spent_accounts.clear();
    // With a reset time or without, nothing goes by itself to be refused in its turn: what waits goes behind the person's
    // next prompt (v1 rotationExhausted, supervisor.cpp:541-544).
    rt.snap.driver_down = true;
    Status ps = persist_session(rt.snap);
    if (!ps.is_ok()) {
        limit = before;
        rt.snap.driver_down = was_down;
    }
    return ps;
}

Status DriverSessionManager::switch_model_after_limit(const std::string& session_id, const std::string& model,
                                                      const std::string& line, std::size_t line_mark, std::uint64_t now_ms) {
    const auto it = sessions_.find(session_id);
    if (it == sessions_.end()) return Status::not_found("unknown session: " + session_id);
    if (now_ms > 0) last_now_ms_ = now_ms;
    auto& snap = it->second.snap;
    if (!awaits_choice(snap)) return Status::refused("no model's limit waits");
    // Once until a turn is answered: Claude may refuse the model, and the session is then on the old one again.
    if (snap.model_limit.switched) return Status::refused("the server has switched this limit's model already");
    // The line, the mark and the switch are one write (v1 switchModelAfterLimit, hub.cpp:5594-5598).
    const auto before = snap.transcript.size();
    if (!line.empty()) snap.transcript.push_back(switch_notice(line, line_mark));
    snap.model_limit.switched = true;
    Status ss = set_model_or_effort(session_id, /*model=*/true, model);
    if (!ss.is_ok()) {
        snap.transcript.resize(before);
        snap.model_limit.switched = false;
    }
    return ss;
}

void DriverSessionManager::go_on_after_choice(const std::string& session_id, Runtime& rt) {
    // The choice is made and stored; what it lets go stays held, in the store, when it cannot go now.
    Status gone = drain_queue_internal(rt, last_now_ms_);
    if (gone.is_ok() && rt.snap.open_turn == 0 && rt.snap.wake_pending && !rt.snap.driver_down && !rt.snap.sign_in_held &&
        !rt.snap.stopped_by_person) {
        gone = send_automated_wake(session_id, std::string(kModelChosen), last_now_ms_);
    }
    if (!gone.is_ok()) log_line("nexus drivers[" + session_id + "]: what waited for the model's choice waits on: " + gone.message());
}

} // namespace nexus::app::drivers
