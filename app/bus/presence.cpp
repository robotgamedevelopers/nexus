#include "presence.h"

#include "addressing.h"
#include "notify.h"

#include <algorithm>
#include <array>
#include <iterator>

namespace nexus::app::bus {

namespace {

std::string back_text(std::uint64_t reset_at_s) {
    return reset_at_s == 0 ? "no reset time known" : "back " + utc_time(reset_at_s * 1000ull);
}

bool held_ready(const FriendNotes::Held& held, std::uint64_t now_ms) {
    for (const auto& e : held.events) {
        if (e.immediate) return true;
    }
    return now_ms >= held.first + kCoalesceMs;
}

std::string flip_line(const FriendEvent& e) {
    if (e.flips <= 1) return e.line;
    // Where the friend is now, since when, and how often it went between working and idle (v1 flipLine).
    return e.about + " is " + (e.kind == NoteKind::Working ? "working" : "idle") + " since " + utc_time(e.since) +
           " (it went between working and idle " + std::to_string(e.flips) + " times since your last turn).";
}

bool is_word_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '-';
}

} // namespace

const char* duty_name(Duty d) {
    switch (d) {
        case Duty::On: return "on duty";
        case Duty::Available: return "available";
        case Duty::Off: return "off duty";
    }
    return "on duty";
}

std::optional<Duty> duty_named(std::string_view word) {
    const std::string w = ascii_lower(word);
    if (w == "on" || w == "on duty") return Duty::On;
    if (w == "available") return Duty::Available;
    if (w == "off" || w == "off duty") return Duty::Off;
    return std::nullopt;
}

std::string presence_line(const Presence& p, std::uint64_t now_ms) {
    std::string out = duty_name(p.duty);
    if (p.until_ms != 0) {
        out += (now_ms > p.until_ms ? " (said until " : " until ") + utc_time(p.until_ms) +
               (now_ms > p.until_ms ? ")" : "");
    }
    if (!p.note.empty()) out += " (\"" + p.note + "\")";
    return out;
}

std::string display_ai_name(std::string_view name) {
    std::string out(name);
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

std::string children_count_text(std::size_t count) {
    if (count == 0) return "zero children running";
    if (count == 1) return "1 child running";
    return std::to_string(count) + " children running";
}

bool friend_signed_out(const FriendStatus& f) {
    return f.state != "configured" && f.offline.rfind("signed out", 0) == 0;
}

bool friend_blocked(const FriendStatus& f) {
    return f.state == "down" || friend_signed_out(f) || f.blocked;
}

bool friend_down_or_signed_out(const FriendStatus& f) {
    return f.state == "down" || friend_signed_out(f);
}

bool friend_zero_credits(const FriendStatus& f) {
    return f.least_left.has_value() && *f.least_left == 0;
}

bool friend_unavailable(const FriendStatus& f) {
    return f.out_of_credits || friend_zero_credits(f) || friend_blocked(f) || f.off_duty;
}

std::string friend_unavailable_line(const FriendStatus& f, std::string_view duty_text) {
    const std::string name = display_ai_name(f.name);
    const std::string kids = children_count_text(f.children.size());
    if (f.out_of_credits || friend_zero_credits(f)) {
        return name + " offline for credits; " + kids + (f.account.empty() ? "" : ", on " + f.account) + ", " +
               back_text(f.reset_at) + ".";
    }
    if (f.state == "down") {
        return name + " offline (driver down); " + kids + (f.offline.empty() ? "" : " (" + f.offline + ")") + ".";
    }
    if (friend_signed_out(f)) return name + " offline (" + f.offline + "); " + kids + ".";
    if (f.off_duty) {
        return name + " is " + (duty_text.empty() ? std::string("off duty") : std::string(duty_text)) + "; " + kids + ".";
    }
    if (f.blocked) return name + " is waiting on a prompt; " + kids + "."; // v1 friendUnavailableLine
    return {};
}

bool relies_on_mention(std::string_view text, std::string_view collaborator) {
    if (text.empty() || collaborator.empty() || text.size() < collaborator.size()) return false;
    const std::string low_t = ascii_lower(text);
    const std::string low_c = ascii_lower(collaborator);
    for (std::size_t i = 0; i + low_c.size() <= low_t.size(); ++i) {
        if (low_t.compare(i, low_c.size(), low_c) != 0) continue;
        const bool left_ok = (i == 0 || !is_word_char(low_t[i - 1]));
        const bool right_ok = (i + low_c.size() == low_t.size() || !is_word_char(low_t[i + low_c.size()]));
        if (left_ok && right_ok) return true;
    }
    return false;
}

const char* kind_name(NoteKind kind) {
    static constexpr std::array<const char*, static_cast<std::size_t>(NoteKind::Count)> kNames{{
        "working", "turn-ended", "session-broke", "off-duty", "stopped", "credits", "credits-low", "online",
        "account", "model", "goal", "compaction", "ai-added", "ai-removed", "restart", "delivery",
        "wake-from-others", "blocked"
    }};
    const auto idx = static_cast<std::size_t>(kind);
    return idx < kNames.size() ? kNames[idx] : "";
}

std::optional<NoteKind> kind_named(std::string_view name) {
    const std::string low = ascii_lower(name);
    for (std::size_t i = 0; i < static_cast<std::size_t>(NoteKind::Count); ++i) {
        const auto k = static_cast<NoteKind>(i);
        if (low == kind_name(k)) return k;
    }
    return std::nullopt;
}

std::string compute_hold_reason(const BusState& state, const SessionEndpoint& sess,
                                const std::map<std::string, RuntimeAvailability>& avail_map,
                                std::uint64_t now_ms, bool from_timer,
                                std::string_view timer_author, bool older_held) {
    const std::string ai_low = ascii_lower(sess.ai_name);
    if (const auto pit = state.presences.find(ai_low); pit != state.presences.end() && pit->second.duty == Duty::Off) {
        return sess.ai_name + " is " + presence_line(pit->second, now_ms) + "; nexus gives it to " +
               sess.ai_name + " when " + sess.ai_name + " is back on duty.";
    }
    if (const auto ait = avail_map.find(ai_low); ait != avail_map.end()) {
        const RuntimeAvailability& av = ait->second;
        if (av.signed_out) return sess.ai_name + "'s account is signed out; nexus gives it when signed in.";
        if (av.out_of_credits || (av.least_left && *av.least_left == 0)) {
            return sess.ai_name + "'s account is out of credits (" + back_text(av.reset_at_s) + "); nexus gives it then.";
        }
        if (av.blocked) return sess.ai_name + " is waiting on a person prompt; nexus gives it once unblocked.";
        if (!av.driver_down_why.empty()) return sess.ai_name + "'s driver is down (" + av.driver_down_why + "); held until ready.";
        if (av.machine_disconnected) return sess.ai_name + "'s machine is disconnected; held until connected.";
        if (av.person_queued > 0) return sess.ai_name + " has queued person prompts ahead; delivered after them.";
    }
    if (from_timer && !timer_author.empty() && ascii_lower(timer_author) != ai_low) {
        const auto ait = avail_map.find(ai_low);
        const KindsOff off = (ait != avail_map.end() ? ait->second.kinds_off : 0) | notify_off(state, ai_low);
        if ((off & bit(NoteKind::WakeFromOthers)) != 0) {
            return sess.ai_name + " disabled wake-from-others; held until next turn.";
        }
    }
    if (older_held) return "older messages to " + sess.ai_name + " wait ahead of it; delivered in order.";
    return {};
}

std::vector<FriendEvent> FriendNotes::changes(const std::vector<FriendStatus>& before,
                                              const std::vector<FriendStatus>& after) {
    std::vector<FriendEvent> out;
    auto say = [&](NoteKind kind, const std::string& about, std::string line, bool flip = false, bool imm = false) {
        FriendEvent ev;
        ev.kind = kind;
        ev.about = about;
        ev.line = std::move(line);
        ev.flip = flip;
        ev.immediate = imm;
        out.push_back(std::move(ev));
    };

    for (const auto& now : after) {
        const FriendStatus* was = nullptr;
        for (const auto& b : before) {
            if (b.name == now.name) { was = &b; break; }
        }
        if (!was) {
            say(NoteKind::AiAdded, now.name, now.name + " joined nexus.", false, true);
            continue;
        }
        // The person's stop, and its end at the person's prompt (v1 Hub::stopped), before the turn that prompt
        // opens. An AI the person stopped is stopped, never idle: a turn the stop ends is no turn ending.
        if (was->state != "stopped" && now.state == "stopped") {
            say(NoteKind::Stopped, now.name,
                now.name + " is stopped: nexus holds what you send it until the person prompts it; do not wait on it.",
                false, true);
        }
        if (was->state == "stopped" && now.state != "stopped") {
            say(NoteKind::Stopped, now.name, now.name + " was prompted again: its stop is over.", false, true);
        }
        // Working and turn-ended: the strip going from grey to working and back (never a child's pip).
        if (was->state != "working" && now.state == "working") {
            say(NoteKind::Working, now.name, now.name + " started working.", true, false);
        } else if (was->state == "working" && now.state == "idle") {
            say(NoteKind::TurnEnded, now.name, now.name + " finished its turn and is at rest.", true, false);
        }

        if (!friend_down_or_signed_out(*was) && friend_down_or_signed_out(now)) {
            say(NoteKind::SessionBroke, now.name, friend_unavailable_line(now), false, true);
        }
        if (!was->off_duty && now.off_duty) {
            say(NoteKind::OffDuty, now.name, friend_unavailable_line(now), false, true);
        }
        if (!was->blocked && now.blocked && !friend_down_or_signed_out(now)) {
            say(NoteKind::Blocked, now.name, friend_unavailable_line(now), false, true);
        }
        if (was->blocked && !now.blocked && now.state != "configured" && !friend_down_or_signed_out(now)) {
            say(NoteKind::Blocked, now.name, display_ai_name(now.name) + " is past its prompt.", false, true);
        }

        const auto key = std::make_pair(now.name, now.account);
        const bool was_zero = friend_zero_credits(*was);
        const bool now_zero = friend_zero_credits(now);
        if (!was->out_of_credits && now.out_of_credits && !zero_told_.count(key)) {
            say(NoteKind::Credits, now.name, friend_unavailable_line(now), false, true);
        } else if (!was_zero && now_zero && !zero_said_.count(key)) {
            zero_said_.insert(key);
            zero_told_.insert(key);
            say(NoteKind::Credits, now.name, friend_unavailable_line(now), false, true);
        }
        // Back from a hard outage; a blocked AI past its prompt is told by Blocked, and a broken AI the person
        // stopped is not back: it is stopped (told above).
        const auto hard_out = [](const FriendStatus& f) {
            return f.out_of_credits || friend_zero_credits(f) || friend_down_or_signed_out(f) || f.off_duty;
        };
        if (hard_out(*was) && !hard_out(now) && now.state != "configured" && now.state != "stopped") {
            zero_said_.erase(key);
            zero_told_.erase(key);
            say(NoteKind::Online, now.name,
                display_ai_name(now.name) + (was->out_of_credits ? " is back online (has credits again)." : " is back online."),
                false, true);
        }
        if (now.least_left && *now.least_left < kLowCreditsPercent && *now.least_left > 0 &&
            !now.out_of_credits && !low_said_.count(key)) {
            low_said_.insert(key);
            say(NoteKind::CreditsLow, now.name,
                now.name + " is low on credits (" + std::to_string(*now.least_left) + "% left).", false, false);
        } else if (now.least_left && *now.least_left >= kLowCreditsPercent) {
            low_said_.erase(key);
        }
        // The provider-side changes v1 tells (src/sync/friend_notes.cpp): account, model and effort, goal,
        // compaction, and a recovery restart.
        if (!was->account.empty() && !now.account.empty() && was->account != now.account) {
            say(NoteKind::Account, now.name, now.name + " switched to account " + now.account + ".");
        }
        if (was->state != "configured" && (was->model != now.model || was->effort != now.effort)) {
            std::string line = now.name + " now runs ";
            if (was->model != now.model) line += now.model.empty() ? "its default model" : now.model;
            if (was->model != now.model && was->effort != now.effort) line += ", ";
            if (was->effort != now.effort) line += "effort " + (now.effort.empty() ? std::string("default") : now.effort);
            say(NoteKind::Model, now.name, line + ".");
        }
        if (was->state != "configured" && was->goal != now.goal) {
            say(NoteKind::Goal, now.name,
                now.goal.empty() ? now.name + "'s goal was cleared." : now.name + " set its goal: " + now.goal);
        }
        if (now.context_resets > was->context_resets) {
            say(NoteKind::Compaction, now.name,
                now.name + "'s context was compacted or cleared: it may have lost what it knew.");
        }
        if (now.restarts_today > was->restarts_today) {
            say(NoteKind::Restart, now.name,
                now.name + "'s driver was restarted to recover it: its background work may be gone.");
        }
    }

    for (const auto& was : before) {
        const bool still_here = std::any_of(after.begin(), after.end(),
                                            [&](const FriendStatus& f) { return f.name == was.name; });
        if (!still_here) say(NoteKind::AiRemoved, was.name, was.name + " was removed from this nexus.");
    }
    return out;
}

void FriendNotes::observe(std::uint64_t now_ms, const std::vector<FriendStatus>& after,
                          const std::vector<Undelivered>& stuck,
                          const std::function<KindsOff(const std::string&)>& off,
                          const std::vector<Undelivered>& landed,
                          const std::function<bool(const std::string&, const std::string&)>& relies_on) {
    std::vector<FriendEvent> events = read_ ? changes(last_, after) : std::vector<FriendEvent>{};
    if (!read_) {
        for (const auto& f : after) {
            const auto key = std::make_pair(f.name, f.account);
            if (f.least_left && *f.least_left < kLowCreditsPercent && !f.out_of_credits) low_said_.insert(key);
            if (friend_zero_credits(f)) zero_said_.insert(key);
        }
        read_ = true;
    }

    for (const auto& u : stuck) {
        if (stuck_said_.insert(u.id).second) {
            FriendEvent ev;
            ev.kind = NoteKind::Delivery;
            ev.about = u.recipient;
            ev.only = u.sender;
            ev.line = "Your message " + u.id + " to " + u.recipient + " has been queued over 10m without landing.";
            events.push_back(std::move(ev));
        }
    }
    for (const auto& l : landed) {
        if (stuck_said_.erase(l.id) > 0) {
            FriendEvent ev;
            ev.kind = NoteKind::Delivery;
            ev.about = l.recipient;
            ev.only = l.sender;
            ev.line = "Your earlier message " + l.id + " to " + l.recipient + " landed.";
            events.push_back(std::move(ev));
        }
    }

    for (const auto& event : events) {
        if (event.kind == NoteKind::AiRemoved) forget(event.about); // v1 observe: nothing is held for it any more
        for (const auto& f : after) {
            const std::string& to = f.name;
            if (to == event.about && event.kind != NoteKind::Delivery) continue;
            if (!event.only.empty() && to != event.only) continue;
            const bool muted = off && (off(to) & bit(event.kind)) != 0;
            // A friend it relies on going offline or blocked is told even when that kind is off (v1 observe).
            const bool relied_hard_offline =
                (event.kind == NoteKind::SessionBroke || event.kind == NoteKind::OffDuty ||
                 event.kind == NoteKind::Blocked) &&
                relies_on && relies_on(to, event.about);
            if (muted && !relied_hard_offline) continue;
            if (event.kind == NoteKind::AiAdded) {
                joined_[to].push_back(event);
                continue;
            }
            Held& h = held_[to];
            if (h.events.empty()) h.first = now_ms;
            if (event.flip) {
                bool replaced = false;
                for (auto& existing : h.events) {
                    if (existing.flip && existing.about == event.about) {
                        existing.kind = event.kind;
                        existing.line = event.line;
                        existing.since = now_ms;
                        existing.flips += 1;
                        replaced = true;
                        break;
                    }
                }
                if (replaced) continue;
                FriendEvent copy = event;
                copy.since = now_ms;
                copy.flips = 1;
                if (h.events.size() >= kMaxHeldNotes) {
                    h.events.erase(h.events.begin());
                    ++h.dropped;
                }
                h.events.push_back(std::move(copy));
                continue;
            }
            // A removal whose returned mail is already told (returned() came first, as remove_ai does) is that line.
            if (event.kind == NoteKind::AiRemoved &&
                std::any_of(h.events.begin(), h.events.end(), [&](const FriendEvent& e) {
                    return e.kind == NoteKind::AiRemoved && e.about == event.about;
                })) {
                continue;
            }
            if (h.events.size() >= kMaxHeldNotes) {
                h.events.erase(h.events.begin());
                ++h.dropped;
            }
            h.events.push_back(event);
        }
    }
    last_ = after;
}

std::vector<std::string> FriendNotes::ready(const std::string& recipient, std::uint64_t now_ms) const {
    std::vector<std::string> notes;
    if (const auto jit = joined_.find(recipient); jit != joined_.end()) {
        for (const auto& e : jit->second) notes.push_back(e.line);
    }
    if (const auto hit = held_.find(recipient); hit != held_.end() && held_ready(hit->second, now_ms)) {
        std::string block = "Your friends since your last turn:";
        if (hit->second.dropped > 0) {
            block += "\n- (" + std::to_string(hit->second.dropped) + " earlier changes let go)";
        }
        for (const auto& e : hit->second.events) block += "\n- " + flip_line(e);
        notes.push_back(std::move(block));
    }
    return notes;
}

void FriendNotes::given(const std::string& recipient, std::uint64_t now_ms) {
    joined_.erase(recipient);
    if (const auto hit = held_.find(recipient); hit != held_.end() && held_ready(hit->second, now_ms)) {
        held_.erase(hit);
    }
}

std::vector<std::string> FriendNotes::to_wake(const std::function<bool(const std::string&)>& working) const {
    std::vector<std::string> out;
    for (const auto& [ai, evs] : joined_) {
        if (!evs.empty() && (!working || !working(ai))) out.push_back(ai);
    }
    return out;
}

void FriendNotes::turned_off(const std::string& recipient, KindsOff off) {
    if ((off & bit(NoteKind::AiAdded)) != 0) joined_.erase(recipient);
    const auto hit = held_.find(recipient);
    if (hit == held_.end()) return;
    auto& evs = hit->second.events;
    evs.erase(std::remove_if(evs.begin(), evs.end(),
                             [&](const FriendEvent& e) { return (off & bit(e.kind)) != 0; }),
              evs.end());
    if (evs.empty()) held_.erase(hit);
}

void FriendNotes::forget(const std::string& recipient) {
    joined_.erase(recipient);
    held_.erase(recipient);
}

// v1 FriendNotes::returned: one ai-removed line per removed AI for the sender, its removal and the count of its
// messages returned (the removal's own line, when held, becomes this one).
void FriendNotes::returned(std::uint64_t now_ms, const std::string& sender, const std::string& to) {
    Held& h = held_[sender];
    if (h.events.empty()) h.first = now_ms;
    auto it = std::find_if(h.events.begin(), h.events.end(),
                           [&](const FriendEvent& e) { return e.kind == NoteKind::AiRemoved && e.about == to; });
    if (it == h.events.end()) {
        FriendEvent ev;
        ev.kind = NoteKind::AiRemoved;
        ev.about = to;
        h.events.push_back(std::move(ev));
        it = std::prev(h.events.end());
    }
    ++it->returned;
    it->only = sender;
    it->line = to + " was removed from this nexus. " + std::to_string(it->returned) + " of your messages to it " +
               (it->returned == 1 ? "was" : "were") + " returned: a restart cut the turn they were given in, so " + to +
               " may never have read them (nexus_bus_status delivery <id> says RETURNED for each).";
}

std::string build_return_summary(const BusState& state, std::uint64_t session_id,
                                 const std::vector<FriendStatus>& friends,
                                 const std::map<std::string, RuntimeAvailability>& avail_map,
                                 const std::map<std::uint64_t, DriverSessionState>& drivers,
                                 const std::function<bool(const std::string&, const std::string&)>& relies_on,
                                 bool woke_from_off_duty, std::uint64_t now_ms) {
    const auto* sess = find_session(state, session_id);
    if (!sess || !sess->has_replied) return {}; // Fresh session gets zero summary (docs/coming-back.md).

    const auto dit = drivers.find(session_id);
    const bool restarted = (state.interrupted_turns.count(session_id) && state.interrupted_turns.at(session_id) > 0) ||
                           (dit != drivers.end() && dit->second.restarted_since_last_turn);
    const bool long_gap = (dit != drivers.end() && dit->second.last_turn_at_ms > 0 &&
                           now_ms > dit->second.last_turn_at_ms &&
                           (now_ms - dit->second.last_turn_at_ms) > kReturnGapMs);

    std::vector<std::string> changed;
    if (restarted) changed.push_back("nexus restarted or your driver started fresh while you were away.");
    if (woke_from_off_duty) changed.push_back("you resumed from off duty.");
    if (long_gap) changed.push_back("it has been " + duration_text(now_ms - dit->second.last_turn_at_ms) + " since your last turn.");

    std::vector<std::string> waiting_lines;
    std::map<std::string, std::uint64_t> prev_from_sender;
    for (const auto& m : state.messages) {
        if (m.to_session != session_id) continue;
        if (m.stage != MessageStage::Held && m.stage != MessageStage::Queued && m.stage != MessageStage::WakeFailed) {
            continue;
        }
        std::string line = m.from_ai + " (" + m.id + "): " + m.subject + " (sent " + utc_time(m.sent_at_ms) + ")";
        if (const auto pit = prev_from_sender.find(m.from_ai); pit != prev_from_sender.end()) {
            line += " [follows " + m.from_ai + "'s message of " + utc_time(pit->second) + "]";
        }
        prev_from_sender[m.from_ai] = m.sent_at_ms;
        waiting_lines.push_back(std::move(line));
    }

    std::vector<std::string> sent_pending;
    for (const auto& m : state.messages) {
        if (ascii_lower(m.from_ai) != ascii_lower(sess->ai_name)) continue;
        if (m.stage == MessageStage::Held || m.stage == MessageStage::Queued ||
            m.stage == MessageStage::TakenPending || m.stage == MessageStage::WakeFailed) {
            sent_pending.push_back(m.to_ai + " (" + m.id + ", " + message_stage_name(m.stage) + "): " + m.subject);
        }
    }

    std::vector<std::string> unavailable;
    const KindsOff muted = [&]() -> KindsOff {
        const auto ait = avail_map.find(ascii_lower(sess->ai_name));
        return (ait != avail_map.end() ? ait->second.kinds_off : 0) | notify_off(state, sess->ai_name);
    }();
    for (const auto& f : friends) {
        if (ascii_lower(f.name) == ascii_lower(sess->ai_name) || !friend_unavailable(f)) continue;
        const bool relied = relies_on && relies_on(sess->ai_name, f.name);
        const bool hard = f.out_of_credits || friend_zero_credits(f) || friend_down_or_signed_out(f) || f.blocked;
        const NoteKind k = (f.out_of_credits || friend_zero_credits(f)) ? NoteKind::Credits
            : friend_down_or_signed_out(f) ? NoteKind::SessionBroke
            : f.blocked ? NoteKind::Blocked : NoteKind::OffDuty;
        if (!relied && (!hard || (muted & bit(k)) != 0)) continue;
        std::string duty_text;
        if (f.off_duty) {
            if (const auto pit = state.presences.find(ascii_lower(f.name)); pit != state.presences.end()) {
                duty_text = presence_line(pit->second, now_ms);
            }
        }
        unavailable.push_back(friend_unavailable_line(f, duty_text));
    }

    const std::size_t person_q = [&]() -> std::size_t {
        const auto ait = avail_map.find(ascii_lower(sess->ai_name));
        return ait != avail_map.end() ? ait->second.person_queued : 0;
    }();
    const bool anything = !waiting_lines.empty() || !sent_pending.empty() || !unavailable.empty() || person_q > 0;
    if (!restarted && !woke_from_off_duty && !anything) return {};

    Presence p;
    if (const auto pit = state.presences.find(ascii_lower(sess->ai_name)); pit != state.presences.end()) p = pit->second;

    std::string out = "[nexus: since you were last here]";
    if (!changed.empty()) {
        out += "\nWhat changed while you were away:";
        for (const auto& c : changed) out += "\n- " + c;
    }
    if (!unavailable.empty()) {
        out += "\nCollaborator availability:";
        for (const auto& u : unavailable) out += "\n- " + u;
    }
    if (!sent_pending.empty()) {
        out += "\nWhat you sent that is not yet given:";
        for (std::size_t i = 0; i < sent_pending.size() && i < kMaxReturnMail; ++i) {
            out += "\n- " + sent_pending[i];
        }
    }
    if (!waiting_lines.empty() || person_q > 0) {
        out += "\nWaiting for you:";
        for (std::size_t i = 0; i < waiting_lines.size() && i < kMaxReturnMail; ++i) {
            out += "\n- " + waiting_lines[i];
        }
        if (person_q > 0) out += "\n- " + std::to_string(person_q) + " queued person prompt(s).";
    }
    out += "\nYour presence: " + presence_line(p, now_ms);
    return out;
}

} // namespace nexus::app::bus
