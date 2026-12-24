#include "presence.h"

#include "addressing.h"

#include <algorithm>
#include <array>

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
    const std::string tail = (e.kind == NoteKind::Working) ? "started working again" : "stopped working again";
    return e.about + " " + tail + " (" + std::to_string(e.flips) + " changes since " + utc_time(e.since) + ").";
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

// A friend going offline, coming back, or restarted to recover it: what repeats when it goes down again and again.
bool outage(const FriendEvent& e) {
    return !e.cause.empty() || e.kind == NoteKind::Online || e.kind == NoteKind::Restart;
}

// v1 friend_notes.cpp why: "driver down since <UTC>: <why>" says <why>; the line gives the time it came.
std::string outage_why(const std::string& cause) {
    constexpr std::string_view since = "driver down since ";
    if (cause.compare(0, since.size(), since) != 0) return cause;
    const auto colon = cause.find("Z: ", since.size());
    return colon == std::string::npos ? std::string("driver down") : cause.substr(colon + 3);
}

// v1 friend_notes.cpp outagesLine: the one line for `about`'s outages, when it went offline twice or more or was
// restarted twice or more; empty otherwise.
std::string outages_line(const std::vector<FriendEvent>& events, const std::string& about,
                         const std::vector<FriendStatus>& friends) {
    std::size_t downs = 0, backs = 0, restarts = 0;
    const FriendEvent *first = nullptr, *last = nullptr;
    for (const auto& e : events) {
        if (e.about != about || !outage(e)) continue;
        if (!e.cause.empty()) {
            ++downs;
            if (first == nullptr) first = &e;
            last = &e;
        }
        backs += e.kind == NoteKind::Online ? 1u : 0u;
        restarts += e.kind == NoteKind::Restart ? 1u : 0u;
    }
    if (downs < 2 && restarts < 2) return {};
    const auto times = [](std::size_t n) { return std::to_string(n) + (n == 1 ? " time" : " times"); };
    std::string line = display_ai_name(about);
    if (downs != 0) {
        line += downs == backs ? " went offline and came back " + times(downs)
                               : " went offline " + times(downs) + " and came back " + times(backs);
        line += " since your last turn (";
        if (downs > 1) line += "first at " + utc_time(first->since) + ": " + outage_why(first->cause) + "; last ";
        line += "at " + utc_time(last->since) + ": " + outage_why(last->cause) + ")";
        if (restarts != 0) {
            line += "; its driver was restarted to recover it " + times(restarts) + ", so its background work may be gone";
        }
    } else {
        line += "'s driver was restarted " + times(restarts) +
                " since your last turn to recover it, so its background work may be gone";
    }
    const auto now = std::find_if(friends.begin(), friends.end(), [&](const FriendStatus& f) { return f.name == about; });
    if (now != friends.end()) {
        if (friend_down_or_signed_out(*now) || now->off_duty || now->out_of_credits) {
            line += "; offline now (" + (!now->offline.empty() ? now->offline
                                         : now->off_duty       ? std::string("off duty")
                                         : now->out_of_credits ? std::string("out of credits")
                                                               : std::string("driver down")) + ")";
        } else {
            line += "; online now";
        }
    }
    return line + ".";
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
    if (f.blocked) return name + " blocked waiting on a person prompt; " + kids + ".";
    if (f.off_duty) {
        return name + " is " + (duty_text.empty() ? std::string("off duty") : std::string(duty_text)) + "; " + kids + ".";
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
        "working", "stopped", "credits", "credits-low", "online", "account", "model",
        "human", "goal", "compaction", "ai-added", "ai-removed", "restart", "delivery",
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
        if (from_timer && !timer_author.empty() && ascii_lower(timer_author) != ai_low &&
            (av.kinds_off & bit(NoteKind::WakeFromOthers)) != 0) {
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
    auto say_unavailable = [&](NoteKind kind, const FriendStatus& status) {
        say(kind, status.name, friend_unavailable_line(status), false, true);
        out.back().children_at_event = status.children.size();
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
        if (was->state != "working" && now.state == "working") {
            say(NoteKind::Working, now.name, now.name + " started working.", true, false);
        } else if (was->state == "working" && now.state == "idle") {
            say(NoteKind::Stopped, now.name, now.name + " stopped working.", true, false);
        }

        if (!friend_blocked(*was) && friend_blocked(now)) {
            say_unavailable(now.blocked && !friend_down_or_signed_out(now) ? NoteKind::Blocked : NoteKind::Stopped,
                            now);
            if (friend_down_or_signed_out(now)) {
                out.back().cause = !now.offline.empty() ? now.offline : now.state == "down" ? "driver down" : "signed out";
            }
        }
        if (!was->off_duty && now.off_duty) {
            say_unavailable(NoteKind::Stopped, now);
            out.back().cause = "off duty";
        }

        if (now.restarts_today > was->restarts_today) {
            say(NoteKind::Restart, now.name,
                now.name + "'s driver was restarted to recover it: its background work may be gone.");
        }

        const auto key = std::make_pair(now.name, now.account);
        const bool was_zero = friend_zero_credits(*was);
        const bool now_zero = friend_zero_credits(now);
        if (!was->out_of_credits && now.out_of_credits && !zero_told_.count(key)) {
            say_unavailable(NoteKind::Credits, now);
        } else if (!was_zero && now_zero && !zero_said_.count(key)) {
            zero_said_.insert(key);
            zero_told_.insert(key);
            say_unavailable(NoteKind::Credits, now);
        }
        if (friend_unavailable(*was) && !friend_unavailable(now) && now.state != "configured") {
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
    }

    for (const auto& was : before) {
        const bool still_here = std::any_of(after.begin(), after.end(),
                                            [&](const FriendStatus& f) { return f.name == was.name; });
        if (!still_here) say(NoteKind::AiRemoved, was.name, was.name + " left nexus.", false, true);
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
        for (const auto& f : after) {
            const std::string& to = f.name;
            if (to == event.about && event.kind != NoteKind::Delivery) continue;
            if (!event.only.empty() && to != event.only) continue;
            const bool muted = off && (off(to) & bit(event.kind)) != 0;
            const bool relied_hard_offline = (event.kind == NoteKind::Stopped && !event.flip &&
                                              relies_on && relies_on(to, event.about));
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
            if (h.events.size() >= kMaxHeldNotes) {
                h.events.erase(h.events.begin());
                ++h.dropped;
            }
            h.events.push_back(event);
            h.events.back().since = now_ms;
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
        for (std::size_t i = 0; i < events.size(); ++i) {
            const FriendEvent& e = events[i];
            if (outage(e)) {
                // A friend's repeated outages: one line, where its last stands.
                const std::string line = outages_line(events, e.about, last_);
                if (!line.empty()) {
                    const bool later = std::any_of(events.begin() + static_cast<std::ptrdiff_t>(i) + 1, events.end(),
                                                   [&](const FriendEvent& o) { return o.about == e.about && outage(o); });
                    if (!later) block += "\n- " + line;
                    continue;
                }
            }
            block += "\n- " + live_line(e, last_);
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
    Held& h = held_[sender];
    if (h.events.empty()) h.first = now_ms;
    for (auto& existing : h.events) {
        if (existing.kind == NoteKind::Delivery && existing.about == to && existing.returned > 0) {
            ++existing.returned;
            existing.line = std::to_string(existing.returned) + " messages to " + to + " were returned after removal.";
            return;
        }
    }
    FriendEvent ev;
    ev.kind = NoteKind::Delivery;
    ev.about = to;
    ev.only = sender;
    ev.returned = 1;
    ev.immediate = true;
    ev.line = "1 message to " + to + " was returned after removal.";
    h.events.push_back(std::move(ev));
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
    const KindsOff muted = [&]() -> KindsOff {
        const auto ait = avail_map.find(ascii_lower(sess->ai_name));
        return ait != avail_map.end() ? ait->second.kinds_off : 0;
    }();
    for (const auto& f : friends) {
        if (ascii_lower(f.name) == ascii_lower(sess->ai_name) || !friend_unavailable(f)) continue;
        const bool relied = relies_on && relies_on(sess->ai_name, f.name);
        const bool hard = f.out_of_credits || friend_zero_credits(f) || friend_down_or_signed_out(f) || f.blocked;
        const NoteKind k = (f.out_of_credits || friend_zero_credits(f)) ? NoteKind::Credits
            : (f.blocked && !friend_down_or_signed_out(f)) ? NoteKind::Blocked : NoteKind::Stopped;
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
