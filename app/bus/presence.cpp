#include "presence.h"

#include "addressing.h"

#include <algorithm>
#include <array>
#include <iterator>

namespace nexus::app::bus {

namespace {

std::string back_text(std::uint64_t reset_at_s) {
    return reset_at_s == 0 ? "no reset time known" : "back " + utc_time(reset_at_s * 1000ull);
}

// A friend going offline (driver down, signed out, off duty), coming back, or restarted to recover it: the changes
// that repeat when it goes down again and again.
bool offline(const FriendEvent& e) { return e.kind == NoteKind::SessionBroke || e.kind == NoteKind::OffDuty; }
bool outage(const FriendEvent& e) {
    return offline(e) || e.kind == NoteKind::Online || e.kind == NoteKind::Restart;
}

// Why it went offline, without the time `who` puts first ("driver down since <UTC>: <why>" says <why>; the line gives
// the time it came).
std::string why(const std::string& cause) {
    constexpr std::string_view since = "driver down since ";
    if (cause.rfind(since, 0) != 0) return cause;
    const auto colon = cause.find("Z: ", since.size());
    return colon == std::string::npos ? std::string("driver down") : cause.substr(colon + 3);
}

// The one line for `about`'s outages among `events` (outage), when it went offline twice or more or was restarted
// twice or more; empty otherwise. `current`: its latest reading, if any.
std::string outages_line(const std::vector<FriendEvent>& events, const std::string& about, const FriendStatus* current) {
    std::size_t downs = 0, backs = 0, restarts = 0;
    const FriendEvent *first = nullptr, *last = nullptr;
    for (const auto& e : events) {
        if (e.about != about || !outage(e)) continue;
        if (offline(e)) {
            ++downs;
            if (!first) first = &e;
            last = &e;
        }
        backs += e.kind == NoteKind::Online;
        restarts += e.kind == NoteKind::Restart;
    }
    if (downs < 2 && restarts < 2) return {};
    std::string line = display_ai_name(about);
    if (downs != 0) {
        line += downs == backs ? " went offline and came back " + std::to_string(downs) + " times"
                               : " went offline " + std::to_string(downs) + (downs == 1 ? " time" : " times") +
                                     " and came back " + std::to_string(backs) + (backs == 1 ? " time" : " times");
        line += " since your last turn (";
        if (downs > 1) line += "first at " + utc_time(first->since) + ": " + why(first->cause) + "; last ";
        line += "at " + utc_time(last->since) + ": " + why(last->cause) + ")";
    } else {
        line += "'s driver was restarted " + std::to_string(restarts) + " times since your last turn";
    }
    if (restarts != 0 && downs != 0)
        line += "; its driver was restarted to recover it " + std::to_string(restarts) +
                (restarts == 1 ? " time" : " times") + ", so its background work may be gone";
    else if (restarts != 0)
        line += " to recover it, so its background work may be gone";
    if (current && (friend_down_or_signed_out(*current) || current->off_duty || current->out_of_credits))
        line += "; offline now (" + (!current->offline.empty() ? current->offline
                                     : current->off_duty        ? std::string("off duty")
                                     : current->out_of_credits   ? std::string("out of credits")
                                                               : std::string("driver down")) + ")";
    else if (current)
        line += "; online now";
    return line + ".";
}


bool held_ready(const FriendNotes::Held& held, std::uint64_t now_ms) {
    for (const auto& e : held.events) {
        if (e.immediate) return true;
    }
    return now_ms >= held.first + kCoalesceMs;
}

const FriendStatus* named(const std::vector<FriendStatus>& all, const std::string& name) {
    for (const auto& f : all)
        if (f.name == name) return &f;
    return nullptr;
}

bool running(const FriendStatus& f) { return f.state == "working"; }

std::string flip_line(const FriendEvent& e) {
    if (e.flips <= 1) return e.line;
    return e.about + " is " + (e.kind == NoteKind::Working ? "working" : "idle") + " since " + utc_time(e.since) +
        " (it went between working and idle " + std::to_string(e.flips) + " times since your last turn).";
}

KindsOff muted_kinds(const BusState& state, const std::map<std::string, RuntimeAvailability>& availability,
                     const std::string& ai) {
    const auto saved = state.kinds_off_by_ai.find(ai);
    if (saved != state.kinds_off_by_ai.end()) return saved->second;
    const auto runtime = availability.find(ai);
    return runtime == availability.end() ? 0 : runtime->second.kinds_off;
}

std::string live_line(const FriendEvent& event, const std::vector<FriendStatus>& friends) {
    if (!event.children_at_event) return flip_line(event);
    const auto current = std::find_if(friends.begin(), friends.end(),
                                      [&](const FriendStatus& f) { return f.name == event.about; });
    if (current == friends.end() || current->children.size() == *event.children_at_event) return flip_line(event);

    const std::string original = children_count_text(*event.children_at_event);
    const auto at = event.line.find("; " + original);
    if (at == std::string::npos) return flip_line(event);
    std::string line = event.line;
    line.replace(at + 2, original.size(), children_count_text(current->children.size()) +
                 " now (" + original + " at " + utc_time(event.since) + ")");
    return line;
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

std::string program_label(std::string_view command) {
    // Port of v1 drivers/claude programLabel (#1313): the program its command runs — first word, past
    // `VAR=value` settings and `env`/`nohup`/`exec`/`time`, past a leading `cd <dir> &&` or `;`, its
    // directory left out. Arguments are never read beyond that, so a command holding a secret is safe.
    std::string one(command);
    for (char& c : one) if (c == '\n' || c == '\t' || c == '\r') c = ' ';
    std::vector<std::string> words;
    for (std::size_t i = 0; i < one.size();) {
        while (i < one.size() && one[i] == ' ') ++i;
        std::size_t j = i;
        while (j < one.size() && one[j] != ' ') ++j;
        if (j > i) words.push_back(one.substr(i, j - i));
        i = j;
    }
    const auto is_assignment = [](const std::string& w) {
        const std::size_t eq = w.find('=');
        if (eq == std::string::npos || eq == 0) return false;
        for (std::size_t k = 0; k < eq; ++k) {
            const char c = w[k];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (k > 0 && c >= '0' && c <= '9')))
                return false;
        }
        return true;
    };
    std::size_t i = 0;
    for (;;) {
        if (i >= words.size()) break;
        const std::string& w = words[i];
        if (is_assignment(w) || w == "env" || w == "nohup" || w == "exec" || w == "time") { ++i; continue; }
        if (w == "cd" && i + 2 < words.size() && (words[i + 2] == "&&" || words[i + 2] == ";")) { i += 3; continue; }
        if (w == "cd" && i + 1 < words.size() && !words[i + 1].empty() && words[i + 1].back() == ';') { i += 2; continue; }
        break;
    }
    std::string program = i < words.size() ? words[i] : "";
    if (const std::size_t slash = program.rfind('/'); slash != std::string::npos) program = program.substr(slash + 1);
    bool ok = !program.empty() && program.size() <= 40;
    for (char c : program) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '+' || c == '-')) ok = false;
    }
    return ok ? "background program: " + program : "background program";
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
    return f.state != "configured" && !f.out_of_credits &&
           ((f.least_left && *f.least_left == 0) || f.offline.rfind("0% credits left", 0) == 0);
}

bool friend_unavailable(const FriendStatus& f) {
    return f.out_of_credits || friend_zero_credits(f) || friend_down_or_signed_out(f) || f.off_duty || f.blocked;
}

std::string friend_unavailable_line(const FriendStatus& f, std::string_view duty_text) {
    const std::string name = display_ai_name(f.name);
    const std::string kids = children_count_text(f.children.size());
    if (f.out_of_credits) {
        return name + " offline for credits; " + kids + (f.account.empty() ? "" : ", on " + f.account) + ", " +
            back_text(f.reset_at) + ".";
    }
    if (f.state == "down") {
        return name + " offline (driver down); " + kids + (f.offline.empty() ? "" : " (" + f.offline + ")") + ".";
    }
    if (friend_signed_out(f)) {
        return name + " offline (" + f.offline + "); " + kids + ".";
    }
    if (friend_zero_credits(f)) {
        return name + " has 0% of its credits left" + (f.account.empty() ? "" : " on " + f.account) + "; " + kids + ".";
    }
    if (f.off_duty) {
        return name + " is " + (duty_text.empty() ? std::string("off duty") : std::string(duty_text)) + "; " + kids + ".";
    }
    if (f.blocked) {
        return name + " is waiting on a prompt; " + kids + ".";
    }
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
        "working", "turn-ended", "session-broke", "off-duty", "stopped", "credits", "credits-low", "online", "account", "model",
        "goal", "compaction", "ai-added", "ai-removed", "restart", "delivery",
        "wake-from-others", "blocked"
    }};
    const auto idx = static_cast<std::size_t>(kind);
    return idx < kNames.size() ? kNames[idx] : "";
}

std::optional<NoteKind> kind_named(std::string_view name) {
    for (std::size_t i = 0; i < static_cast<std::size_t>(NoteKind::Count); ++i) {
        const auto k = static_cast<NoteKind>(i);
        if (name == kind_name(k)) return k;
    }
    return std::nullopt;
}

std::string stopped_hold_reason(std::string_view ai_name) {
    const std::string name(ai_name);
    return "STOPPED: the person stopped " + name + ", so nexus holds every message and wake for " + name +
           " and opens no turn for it; nexus gives it to " + name + " once the person prompts " + name +
           ". There is no need to send it again.";
}

std::string compute_hold_reason(const BusState& state, const SessionEndpoint& sess,
                                const std::map<std::string, RuntimeAvailability>& avail_map,
                                std::uint64_t now_ms, bool from_timer,
                                std::string_view timer_author, bool older_held) {
    const std::string ai_low = ascii_lower(sess.ai_name);
    // Stopped by the person (app/common/stop_rule.h opensByItself; v1 Hub::holdReason, Glenn, 2026-12-09: "I don't
    // want other AIs to wake up that AI on messaging"): held, never lost, until the person prompts it, its sender told
    // so. First of every reason: no other lifts it.
    if (state.stopped.count(ai_low) != 0) return stopped_hold_reason(sess.ai_name);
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
    if (from_timer && !timer_author.empty() && ascii_lower(timer_author) != ai_low &&
        (muted_kinds(state, avail_map, ai_low) & bit(NoteKind::WakeFromOthers)) != 0) {
        return sess.ai_name + " disabled wake-from-others; held until next turn.";
    }
    if (older_held) return "older messages to " + sess.ai_name + " wait ahead of it; delivered in order.";
    return {};
}

std::vector<FriendEvent> FriendNotes::changes(const std::vector<FriendStatus>& before,
                                              const std::vector<FriendStatus>& after) {
    std::vector<FriendEvent> out;
    const auto say = [&](NoteKind kind, const std::string& about, std::string line) {
        FriendEvent event;
        event.kind = kind;
        event.about = about;
        event.line = std::move(line);
        out.push_back(std::move(event));
    };
    for (const auto& now : after) {
        const auto& a = now.name;
        const FriendStatus* was = named(before, a);
        if (!was) {
            std::string line = "New AI joined: " + a;
            std::string what;
            if (!now.harness.empty()) what += "harness " + now.harness;
            if (!now.model.empty()) what += (what.empty() ? "" : ", ") + std::string("model ") + now.model;
            say(NoteKind::AiAdded, a, line + (what.empty() ? "" : " (" + what + ")") + ". Say hello.");
            continue;
        }
        // The person's stop, and its end at the person's prompt (Hub::stopped; AGENTS.md "Stay stopped"), before
        // the turn that prompt opens.
        if (was->state != "stopped" && now.state == "stopped")
            say(NoteKind::Stopped, a,
                a + " is stopped: nexus holds what you send it until the person prompts it; do not wait on it.");
        if (was->state == "stopped" && now.state != "stopped")
            say(NoteKind::Stopped, a, a + " was prompted again: its stop is over.");
        // Working and turn-ended: the strip going from grey to working and back (never its pips: a child coming or
        // going is no change here). An AI the person stopped is stopped, never idle: its stop is told above, and a turn
        // the stop ends is no turn ending (models/FriendPush.tla StopNotTurnEnded).
        if (!running(*was) && running(now)) {
            say(NoteKind::Working, a, a + " started working.");
            out.back().flip = true;
        }
        if (running(*was) && now.state == "idle") {
            say(NoteKind::TurnEnded, a, a + " finished its turn and is at rest.");
            out.back().flip = true;
        }
        if (!friend_down_or_signed_out(*was) && friend_down_or_signed_out(now)) {
            say(NoteKind::SessionBroke, a, friend_unavailable_line(now));
            out.back().cause = now.offline.empty() ? now.state == "down" ? "driver down" : "signed out" : now.offline;
            out.back().immediate = true;
            out.back().children_at_event = now.children.size();
        }
        if (!was->off_duty && now.off_duty) {
            say(NoteKind::OffDuty, a, friend_unavailable_line(now));
            out.back().cause = "off duty";
            out.back().immediate = true;
            out.back().children_at_event = now.children.size();
        }
        const auto low = std::pair{a, now.account};
        if (!was->out_of_credits && now.out_of_credits) {
            if (!zero_told_.count(low)) {
                say(NoteKind::Credits, a, friend_unavailable_line(now));
                out.back().immediate = true;
                out.back().children_at_event = now.children.size();
            }
            if (now.least_left && *now.least_left == 0) zero_said_.insert(low);
        }
        if (now.least_left && *now.least_left == 0 && !now.out_of_credits && !zero_said_.count(low)) {
            zero_said_.insert(low);
            zero_told_.insert(low);
            low_said_.insert(low);
            say(NoteKind::Credits, a,
                display_ai_name(a) + " has 0% of its credits left" + (now.account.empty() ? "" : " on " + now.account) +
                    "; " + children_count_text(now.children.size()) + ".");
            out.back().immediate = true;
            out.back().children_at_event = now.children.size();
        } else if (!now.out_of_credits && ((now.least_left && *now.least_left > 0) || was->out_of_credits)) {
            zero_said_.erase(low);
            zero_told_.erase(low);
        }
        const bool was_hard_out = was->out_of_credits || friend_down_or_signed_out(*was) || was->off_duty;
        const bool now_hard_out = now.out_of_credits || friend_down_or_signed_out(now) || now.off_duty;
        // A broken AI the person stopped is not back: it is stopped (told above).
        if (was_hard_out && !now_hard_out && now.state != "configured" && now.state != "stopped") {
            say(NoteKind::Online, a,
                display_ai_name(a) + (was->out_of_credits ? " is back online (has credits again)." : " is back online."));
            out.back().immediate = true;
        }
        if (now.least_left && *now.least_left < kLowCreditsPercent && !now.out_of_credits && !low_said_.count(low)) {
            low_said_.insert(low);
            say(NoteKind::CreditsLow, a, a + " has " + std::to_string(*now.least_left) + "% of its credits left" +
                (now.account.empty() ? "" : " on " + now.account) + ".");
        } else if (now.least_left && *now.least_left >= kLowCreditsPercent) {
            low_said_.erase(low);
        }
        if (!was->account.empty() && !now.account.empty() && was->account != now.account)
            say(NoteKind::Account, a, a + " switched to account " + now.account + ".");
        if (was->state != "configured" && (was->model != now.model || was->effort != now.effort)) {
            std::string line = a + " now runs ";
            if (was->model != now.model) line += now.model.empty() ? "its default model" : now.model;
            if (was->model != now.model && was->effort != now.effort) line += ", ";
            if (was->effort != now.effort) line += "effort " + (now.effort.empty() ? std::string("default") : now.effort);
            say(NoteKind::Model, a, line + ".");
        }
        if (!was->blocked && now.blocked) {
            say(NoteKind::Blocked, a,
                display_ai_name(a) + " is waiting on a prompt; " + children_count_text(now.children.size()) + ".");
            out.back().immediate = true;
        }
        if (was->blocked && !now.blocked && now.state != "configured") {
            say(NoteKind::Blocked, a, display_ai_name(a) + " is past its prompt.");
            out.back().immediate = true;
        }
        if (was->state != "configured" && was->goal != now.goal)
            say(NoteKind::Goal, a, now.goal.empty() ? a + "'s goal was cleared." : a + " set its goal: " + now.goal);
        if (now.context_resets > was->context_resets)
            say(NoteKind::Compaction, a, a + "'s context was compacted or cleared: it may have lost what it knew.");
        if (now.restarts_today > was->restarts_today)
            say(NoteKind::Restart, a, a + "'s driver was restarted to recover it: its background work may be gone.");
    }
    for (const auto& was : before)
        if (!named(after, was.name)) say(NoteKind::AiRemoved, was.name, was.name + " was removed from this nexus.");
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
            if (f.least_left && *f.least_left < kLowCreditsPercent) low_said_.insert(key);
            if (f.least_left && *f.least_left == 0) zero_said_.insert(key);
        }
        read_ = true;
    }

    for (const auto& u : stuck) {
        if (stuck_said_.insert(u.id).second) {
            FriendEvent ev;
            ev.kind = NoteKind::Delivery;
            ev.about = u.recipient;
            ev.only = u.sender;
            ev.line = "Your message " + u.id + " to " + u.recipient + " has not reached its turn after 10 minutes.";
            events.push_back(std::move(ev));
        }
    }
    for (const auto& l : landed) {
        if (stuck_said_.erase(l.id) > 0) {
            FriendEvent ev;
            ev.kind = NoteKind::Delivery;
            ev.about = l.recipient;
            ev.only = l.sender;
            ev.line = "Your message " + l.id + " to " + l.recipient + " has now reached its turn.";
            events.push_back(std::move(ev));
        }
    }

    for (auto it = stuck_said_.begin(); it != stuck_said_.end();) {
        if (std::none_of(stuck.begin(), stuck.end(), [&](const Undelivered& m) { return m.id == *it; }))
            it = stuck_said_.erase(it);
        else
            ++it;
    }
    for (const auto& event : events) {
        if (event.kind == NoteKind::AiRemoved) forget(event.about);
        for (const auto& f : after) {
            const std::string& to = f.name;
            if (to == event.about && event.kind != NoteKind::Delivery) continue;
            if (!event.only.empty() && to != event.only) continue;
            const bool muted = off && (off(to) & bit(event.kind)) != 0;
            const bool relied_hard_offline =
                (event.kind == NoteKind::SessionBroke || event.kind == NoteKind::OffDuty ||
                 event.kind == NoteKind::Blocked) && relies_on && relies_on(to, event.about);
            if (muted && !relied_hard_offline) continue;
            if (event.kind == NoteKind::AiAdded) {
                joined_[to].push_back(event);
                continue;
            }
            Held& h = held_[to];
            if (h.events.empty()) h.first = now_ms;
            FriendEvent kept = event;
            kept.since = now_ms;
            if (kept.flip) {
                kept.flips = 1;
                const auto earlier = std::find_if(h.events.begin(), h.events.end(), [&](const FriendEvent& e) {
                    return e.flip && e.about == kept.about;
                });
                if (earlier != h.events.end()) {
                    kept.flips += earlier->flips;
                    h.events.erase(earlier);
                }
            }
            if (h.events.size() >= kMaxHeldNotes) {
                h.events.erase(h.events.begin());
                ++h.dropped;
            }
            h.events.push_back(std::move(kept));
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
        const auto& events = hit->second.events;
        for (auto it = events.begin(); it != events.end(); ++it) {
            if (outage(*it)) {
                const auto summary = outages_line(events, it->about, named(last_, it->about));
                if (!summary.empty()) {
                    const bool later = std::any_of(std::next(it), events.end(), [&](const FriendEvent& e) {
                        return e.about == it->about && outage(e);
                    });
                    if (!later) block += "\n- " + summary;
                    continue;
                }
            }
            block += "\n- " + live_line(*it, last_);
        }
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

void FriendNotes::returned(std::uint64_t now_ms, const std::string& sender, const std::string& to) {
    auto& held = held_[sender];
    if (held.events.empty()) held.first = now_ms;
    auto it = std::find_if(held.events.begin(), held.events.end(), [&](const FriendEvent& e) {
        return e.kind == NoteKind::AiRemoved && e.about == to;
    });
    if (it == held.events.end()) {
        FriendEvent event;
        event.kind = NoteKind::AiRemoved;
        event.about = to;
        event.since = now_ms;
        held.events.push_back(std::move(event));
        it = std::prev(held.events.end());
    }
    it->immediate = true;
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
        if (m.from_timer) continue;  // timed messages are nexus_bus_status scheduled's, and come as their own turn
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
        if (m.from_timer) continue;
        if (m.stage == MessageStage::Held || m.stage == MessageStage::Queued ||
            m.stage == MessageStage::TakenPending || m.stage == MessageStage::WakeFailed) {
            sent_pending.push_back(m.to_ai + " (" + m.id + ", " + message_stage_name(m.stage) + "): " + m.subject);
        }
    }

    std::vector<std::string> unavailable;
    const KindsOff muted = muted_kinds(state, avail_map, ascii_lower(sess->ai_name));
    for (const auto& f : friends) {
        if (ascii_lower(f.name) == ascii_lower(sess->ai_name) || !friend_unavailable(f)) continue;
        const bool relied = relies_on && relies_on(sess->ai_name, f.name);
        const bool hard = f.out_of_credits || friend_zero_credits(f) || friend_down_or_signed_out(f) || f.blocked;
        const NoteKind k = (f.out_of_credits || friend_zero_credits(f)) ? NoteKind::Credits
            : friend_down_or_signed_out(f) ? NoteKind::SessionBroke : f.blocked ? NoteKind::Blocked : NoteKind::OffDuty;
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
