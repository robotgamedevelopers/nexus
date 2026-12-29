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

bool held_ready(const FriendNotes::Held& held, std::uint64_t now_ms) {
    for (const auto& e : held.events) {
        if (e.immediate) return true;
    }
    return now_ms >= held.first + kCoalesceMs;
}

const FriendStatus* named(const std::vector<FriendStatus>& all, const std::string& name) {
    for (const auto& f : all) {
        if (f.name == name) return &f;
    }
    return nullptr;
}

// A held flip as the note says it: its own line when it is the only one, else where the friend is now, since when, and
// how often it went between working and idle.
std::string flip_line(const FriendEvent& e) {
    if (e.flips <= 1) return e.line;
    return e.about + " is " + (e.kind == NoteKind::Working ? "working" : "idle") + " since " + utc_time(e.since) +
           " (it went between working and idle " + std::to_string(e.flips) + " times since your last turn).";
}

// The changes that repeat when a friend goes down again and again: going offline, coming back, a restart to recover it.
bool offline(const FriendEvent& e) { return e.kind == NoteKind::SessionBroke || e.kind == NoteKind::OffDuty; }
bool outage(const FriendEvent& e) {
    return offline(e) || e.kind == NoteKind::Online || e.kind == NoteKind::Restart;
}

// Why it went offline, without the time who puts first ("driver down since <UTC>: <why>" says <why>).
std::string why_of(const std::string& cause) {
    constexpr std::string_view since = "driver down since ";
    if (cause.compare(0, since.size(), since) != 0) return cause;
    const auto colon = cause.find("Z: ", since.size());
    return colon == std::string::npos ? std::string("driver down") : cause.substr(colon + 3);
}

// The one line for a friend's outages among `events`, when it went offline or was restarted twice or more; else empty.
std::string outages_line(const std::vector<FriendEvent>& events, const std::string& about,
                         const FriendStatus* current) {
    std::size_t downs = 0, backs = 0, restarts = 0;
    const FriendEvent* first = nullptr;
    const FriendEvent* last = nullptr;
    for (const auto& e : events) {
        if (e.about != about || !outage(e)) continue;
        if (offline(e)) {
            ++downs;
            if (first == nullptr) first = &e;
            last = &e;
        }
        if (e.kind == NoteKind::Online) ++backs;
        if (e.kind == NoteKind::Restart) ++restarts;
    }
    if (downs < 2 && restarts < 2) return {};
    const auto times = [](std::size_t n) { return std::to_string(n) + (n == 1 ? " time" : " times"); };
    std::string line = display_ai_name(about);
    if (downs != 0) {
        line += downs == backs ? " went offline and came back " + std::to_string(downs) + " times"
                               : " went offline " + times(downs) + " and came back " + times(backs);
        line += " since your last turn (";
        if (downs > 1) line += "first at " + utc_time(first->at) + ": " + why_of(first->cause) + "; last ";
        line += "at " + utc_time(last->at) + ": " + why_of(last->cause) + ")";
    } else {
        line += "'s driver was restarted " + std::to_string(restarts) + " times since your last turn";
    }
    if (restarts != 0 && downs != 0) {
        line += "; its driver was restarted to recover it " + times(restarts) + ", so its background work may be gone";
    } else if (restarts != 0) {
        line += " to recover it, so its background work may be gone";
    }
    if (current != nullptr && (friend_down_or_signed_out(*current) || current->off_duty || current->out_of_credits)) {
        line += "; offline now (" + (!current->offline.empty() ? current->offline
                                     : current->off_duty       ? std::string("off duty")
                                     : current->out_of_credits ? std::string("out of credits")
                                                               : std::string("driver down")) + ")";
    } else if (current != nullptr) {
        line += "; online now";
    }
    return line + ".";
}

// A count of children said when the line came is said as it reads now, with the first count beside it when they differ.
std::string live_line(const FriendEvent& event, const FriendStatus* current) {
    if (!event.children_at_event || current == nullptr || current->children.size() == *event.children_at_event) {
        return flip_line(event);
    }
    const std::string original = children_count_text(*event.children_at_event);
    const auto at = event.line.find("; " + original);
    if (at == std::string::npos) return flip_line(event);
    std::string line = event.line;
    line.replace(at + 2, original.size(), children_count_text(current->children.size()) +
                 " now (" + original + " at " + utc_time(event.at) + ")");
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

bool friend_working(const FriendStatus& f) { return f.state == "working" || f.state == "stalled"; }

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
    if (friend_signed_out(f)) return name + " offline (" + f.offline + "); " + kids + ".";
    if (friend_zero_credits(f)) {
        return name + " has 0% of its credits left" + (f.account.empty() ? "" : " on " + f.account) + "; " + kids + ".";
    }
    if (f.off_duty) {
        return name + " is " + (duty_text.empty() ? std::string("off duty") : std::string(duty_text)) + "; " + kids + ".";
    }
    if (f.blocked) return name + " is waiting on a prompt; " + kids + ".";
    return {};
}

std::string reset_text(std::uint64_t reset_at_s) {
    if (reset_at_s == 0 || reset_at_s > (std::uint64_t{1} << 53)) return "no reset time known";
    const std::string utc = utc_time(reset_at_s * 1000ull);  // 2026-12-24T21:05:00Z
    return utc.substr(0, 10) + " " + utc.substr(11, 5) + " UTC";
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
        "wake-from-others", "blocked", "stalled"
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

KindsOff kinds_off_of(const std::map<std::string, RuntimeAvailability>& avail_map, std::string_view ai_name) {
    const auto it = avail_map.find(ascii_lower(ai_name));
    return it == avail_map.end() ? 0 : it->second.kinds_off;
}

std::string friend_notes_block(const std::vector<std::string>& notes) {
    if (notes.empty()) return {};
    std::string block(kFriendNotesHeading);
    for (const auto& note : notes) block += "\n\n" + note;
    return block;
}

std::string friend_wake_prompt(const std::vector<std::string>& notes) {
    if (notes.empty()) return {};
    std::string prompt = "nexus friend status (from nexus itself; no reply is needed)";
    for (const auto& note : notes) prompt += "\n\n" + note;
    return prompt;
}

std::string friend_wake_shown(const std::vector<std::string>& notes) {
    std::string shown = "friends\n";
    for (std::size_t i = 0; i < notes.size(); ++i) shown += (i == 0 ? "" : "\n\n") + notes[i];
    return shown;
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
                                std::string_view timer_author, bool older_held, bool cut_replay) {
    const std::string ai_low = ascii_lower(sess.ai_name);
    // Stopped by the person (app/common/stop_rule.h opensByItself; v1 Hub::holdReason, Glenn, 2026-12-09: "I don't
    // want other AIs to wake up that AI on messaging"): held, never lost, until the person prompts it, its sender told
    // so. First of every reason: no other lifts it.
    if (state.stopped.count(ai_low) != 0 || state.await_person.count(ai_low) != 0)
        return stopped_hold_reason(sess.ai_name);
    if (const auto pit = state.presences.find(ai_low); pit != state.presences.end() && pit->second.duty == Duty::Off) {
        return sess.ai_name + " is " + presence_line(pit->second, now_ms) + "; nexus gives it to " +
               sess.ai_name + " when " + sess.ai_name + " is back on duty.";
    }
    if (const auto ait = avail_map.find(ai_low); ait != avail_map.end()) {
        const RuntimeAvailability& av = ait->second;
        // v1 Hub::holdReason's words (src/sync/hub.cpp:2091-2095, :2101-2103).
        if (av.signed_out) {
            return sess.ai_name + "'s account " + (av.account.empty() ? std::string() : av.account + " ") +
                   "is signed out; nexus gives it to " + sess.ai_name + " when it is signed in.";
        }
        if (av.out_of_credits || (av.least_left && *av.least_left == 0)) {
            return sess.ai_name + "'s account is out of credits until its reset time, or its provider asked it to wait "
                   "after a rate limit; nexus gives it to " + sess.ai_name + " then.";
        }
        if (av.blocked) return sess.ai_name + " is waiting on a person prompt; nexus gives it once unblocked.";
        if (!av.driver_down_why.empty()) return sess.ai_name + "'s driver is down (" + av.driver_down_why + "); held until ready.";
        if (av.machine_disconnected) return sess.ai_name + "'s machine is disconnected; held until connected.";
        if (!cut_replay && av.person_queued > 0)
            return sess.ai_name + " has queued person prompts ahead; delivered after them.";
    }
    if (from_timer && !timer_author.empty() && ascii_lower(timer_author) != ai_low &&
        (kinds_off_of(avail_map, ai_low) & bit(NoteKind::WakeFromOthers)) != 0) {
        return sess.ai_name + " disabled wake-from-others; held until next turn.";
    }
    if (older_held) return "older messages to " + sess.ai_name + " wait ahead of it; delivered in order.";
    return {};
}

// v1.0.80 FriendNotes::changes (src/sync/friend_notes.cpp:188-333), line for line.
std::vector<FriendEvent> FriendNotes::changes(const std::vector<FriendStatus>& before,
                                              const std::vector<FriendStatus>& after) {
    std::vector<FriendEvent> out;
    const auto say = [&](NoteKind kind, const std::string& about, std::string line) -> FriendEvent& {
        FriendEvent ev;
        ev.kind = kind;
        ev.about = about;
        ev.line = std::move(line);
        out.push_back(std::move(ev));
        return out.back();
    };
    // Told at once, with the count of children its line says.
    const auto say_hard = [&](NoteKind kind, const FriendStatus& now, std::string line) -> FriendEvent& {
        FriendEvent& ev = say(kind, now.name, std::move(line));
        ev.immediate = true;
        ev.children_at_event = now.children.size();
        return ev;
    };
    for (const auto& now : after) {
        const std::string& a = now.name;
        const FriendStatus* was = named(before, a);
        if (was == nullptr) {
            std::string what;
            if (!now.harness.empty()) what += "harness " + now.harness;
            if (!now.model.empty()) what += (what.empty() ? "" : ", ") + std::string("model ") + now.model;
            say(NoteKind::AiAdded, a, "New AI joined: " + a + (what.empty() ? "" : " (" + what + ")") + ". Say hello.");
            continue;
        }
        // The person's stop and its end, before the turn their prompt opens.
        if (was->state != "stopped" && now.state == "stopped") {
            say(NoteKind::Stopped, a,
                a + " is stopped: nexus holds what you send it until the person prompts it; do not wait on it.");
        }
        if (was->state == "stopped" && now.state != "stopped") {
            say(NoteKind::Stopped, a, a + " was prompted again: its stop is over.");
        }
        // A stopped AI is stopped, never idle: a turn the stop ends is no turn ending (FriendPush.tla StopNotTurnEnded).
        if (!friend_working(*was) && friend_working(now)) say(NoteKind::Working, a, a + " started working.").flip = true;
        if (friend_working(*was) && now.state == "idle") {
            say(NoteKind::TurnEnded, a, a + " finished its turn and is at rest.").flip = true;
        }
        if (!friend_down_or_signed_out(*was) && friend_down_or_signed_out(now)) {
            say_hard(NoteKind::SessionBroke, now, friend_unavailable_line(now)).cause =
                !now.offline.empty() ? now.offline : now.state == "down" ? "driver down" : "signed out";
        }
        if (!was->off_duty && now.off_duty) {
            say_hard(NoteKind::OffDuty, now, friend_unavailable_line(now)).cause = "off duty";
        }
        const auto key = std::make_pair(a, now.account);
        const bool zero = now.least_left && *now.least_left == 0;
        if (!was->out_of_credits && now.out_of_credits) {
            if (zero_told_.count(key) == 0) say_hard(NoteKind::Credits, now, friend_unavailable_line(now));
            if (zero) zero_said_.insert(key);
        }
        if (zero && !now.out_of_credits && zero_said_.count(key) == 0) {
            zero_said_.insert(key);
            zero_told_.insert(key);
            low_said_.insert(key);
            say_hard(NoteKind::Credits, now,
                     display_ai_name(a) + " has 0% of its credits left" +
                         (now.account.empty() ? "" : " on " + now.account) + "; " +
                         children_count_text(now.children.size()) + ".");
        } else if (!now.out_of_credits && ((now.least_left && *now.least_left > 0) || was->out_of_credits)) {
            zero_said_.erase(key);
            zero_told_.erase(key);
        }
        const auto hard_out = [](const FriendStatus& f) {
            return f.out_of_credits || friend_down_or_signed_out(f) || f.off_duty;
        };
        // A broken AI the person stopped is not back: it is stopped, told above.
        if (hard_out(*was) && !hard_out(now) && now.state != "configured" && now.state != "stopped") {
            say(NoteKind::Online, a,
                display_ai_name(a) + (was->out_of_credits ? " is back online (has credits again)." : " is back online."))
                .immediate = true;
        }
        if (now.least_left && *now.least_left < kLowCreditsPercent && !now.out_of_credits && low_said_.count(key) == 0) {
            low_said_.insert(key);
            say(NoteKind::CreditsLow, a, a + " has " + std::to_string(*now.least_left) + "% of its credits left" +
                                             (now.account.empty() ? "" : " on " + now.account) + ".");
        } else if (now.least_left && *now.least_left >= kLowCreditsPercent) {
            low_said_.erase(key);
        }
        if (!was->account.empty() && !now.account.empty() && was->account != now.account) {
            say(NoteKind::Account, a, a + " switched to account " + now.account + ".");
        }
        if (was->state != "configured" && (was->model != now.model || was->effort != now.effort)) {
            std::string line = a + " now runs ";
            if (was->model != now.model) line += now.model.empty() ? "its default model" : now.model;
            if (was->model != now.model && was->effort != now.effort) line += ", ";
            if (was->effort != now.effort) line += "effort " + (now.effort.empty() ? std::string("default") : now.effort);
            say(NoteKind::Model, a, line + ".");
        }
        if (!was->blocked && now.blocked) {
            say_hard(NoteKind::Blocked, now, display_ai_name(a) + " is waiting on a prompt; " +
                                                 children_count_text(now.children.size()) + ".");
        }
        if (was->blocked && !now.blocked && now.state != "configured") {
            say(NoteKind::Blocked, a, display_ai_name(a) + " is past its prompt.").immediate = true;
        }
        if (was->state != "configured" && was->goal != now.goal) {
            say(NoteKind::Goal, a, now.goal.empty() ? a + "'s goal was cleared." : a + " set its goal: " + now.goal);
        }
        if (now.context_resets > was->context_resets) {
            say(NoteKind::Compaction, a, a + "'s context was compacted or cleared: it may have lost what it knew.");
        }
        if (now.restarts_today > was->restarts_today) {
            say(NoteKind::Restart, a, a + "'s driver was restarted to recover it: its background work may be gone.");
        }
        // A stalled turn, to each admin AI alone, at once, and waking it: an admin can restart it.
        const bool stalled = now.state == "stalled";
        if (stalled == (was->state == "stalled")) continue;
        const std::string since = now.stalled_since_ms ? utc_time(*now.stalled_since_ms) : std::string("it opened");
        const std::string restart = "nexus_bus_status restart with name " + a + " restarts it as the person's stop does.";
        for (const auto& admin : after) {
            if (admin.name == a || std::find(admin.seat.begin(), admin.seat.end(), "admin") == admin.seat.end()) continue;
            FriendEvent& ev = say(NoteKind::Stalled, a,
                stalled && now.stalled_held
                    ? display_ai_name(a) + " is stalled: its harness has taken in none of the " +
                          std::to_string(now.unconsumed) + " message(s) written into its running turn since " + since +
                          ", though it still works, so it has not read them and they wait for a next turn. " + restart
                : stalled
                    ? display_ai_name(a) + " is stalled: its turn has shown no output since " + since + ", and " +
                          std::to_string(now.unconsumed) + " message(s) delivered into it since wait unanswered. " + restart
                    : display_ai_name(a) + " is no longer stalled (" +
                          (now.state == "working" ? "its turn answers again" : "now " + now.state) + ").");
            ev.only = admin.name;
            ev.immediate = true;
        }
    }
    for (const auto& was : before) {
        if (named(after, was.name) == nullptr) {
            say(NoteKind::AiRemoved, was.name, was.name + " was removed from this nexus.");
        }
    }
    return out;
}

void FriendNotes::observe(std::uint64_t now_ms, const std::vector<FriendStatus>& after,
                          const std::vector<Undelivered>& stuck,
                          const std::function<KindsOff(const std::string&)>& off,
                          const std::vector<Undelivered>& landed,
                          const std::function<bool(const std::string&, const std::string&)>& relies_on) {
    std::vector<FriendEvent> events;
    if (read_) {
        events = changes(last_, after);
    } else {
        // The first reading tells nothing of the friends it finds: credits already low or at 0% are not news.
        for (const auto& f : after) {
            const auto key = std::make_pair(f.name, f.account);
            if (f.least_left && *f.least_left < kLowCreditsPercent) low_said_.insert(key);
            if (f.least_left && *f.least_left == 0) zero_said_.insert(key);
        }
        // But of an AI the bus did not know before this run, it does: v1 adds an AI to a running server, v2 finds it
        // when it reads its roster at start.
        if (!new_at_start_.empty()) {
            std::vector<FriendStatus> known;
            for (const auto& f : after) {
                if (new_at_start_.count(f.name) == 0) known.push_back(f);
            }
            events = changes(known, after);
        }
        read_ = true;
    }
    const auto delivery = [&](const Undelivered& m, const char* tail) {
        FriendEvent ev;
        ev.kind = NoteKind::Delivery;
        ev.about = m.recipient;
        ev.only = m.sender;
        ev.line = "Your message " + m.id + " to " + m.recipient + tail;
        events.push_back(std::move(ev));
    };
    for (const auto& m : stuck) {
        if (stuck_said_.insert(m.id).second) delivery(m, " has not reached its turn after 10 minutes.");
    }
    for (const auto& m : landed) {
        if (stuck_said_.erase(m.id) > 0) delivery(m, " has now reached its turn.");
    }
    // Ids no longer stuck are forgotten, so the set stays as small as what is stuck.
    for (auto it = stuck_said_.begin(); it != stuck_said_.end();) {
        const bool still = std::any_of(stuck.begin(), stuck.end(), [&](const Undelivered& m) { return m.id == *it; });
        it = still ? std::next(it) : stuck_said_.erase(it);
    }

    for (const auto& event : events) {
        if (event.kind == NoteKind::AiRemoved) forget(event.about);
        for (const auto& f : after) {
            const std::string& to = f.name;
            if (to == event.about && event.kind != NoteKind::Delivery) continue;  // never to the AI it is about
            if (!event.only.empty() && to != event.only) continue;
            const bool muted = off && (off(to) & bit(event.kind)) != 0;
            const bool relied_hard_offline =
                (event.kind == NoteKind::SessionBroke || event.kind == NoteKind::OffDuty ||
                 event.kind == NoteKind::Blocked) &&
                relies_on && relies_on(to, event.about);
            if (muted && !relied_hard_offline) continue;  // filtered before it is held
            if (event.kind == NoteKind::AiAdded) {
                joined_[to].push_back(event);
                continue;
            }
            Held& h = held_[to];
            if (h.events.empty()) h.first = now_ms;
            FriendEvent kept = event;
            kept.at = now_ms;
            if (kept.flip) {
                // The friend's latest flip stands for every one held for this recipient (FriendPush.tla Hold).
                kept.since = now_ms;
                kept.flips = 1;
                const auto earlier = std::find_if(h.events.begin(), h.events.end(), [&](const FriendEvent& e) {
                    return e.flip && e.about == kept.about;
                });
                if (earlier != h.events.end()) {
                    kept.flips += earlier->flips;
                    h.events.erase(earlier);
                }
            }
            h.events.push_back(std::move(kept));
            if (h.events.size() > kMaxHeldNotes) {
                h.events.erase(h.events.begin());
                ++h.dropped;
            }
        }
    }
    last_ = after;
}

std::vector<std::string> FriendNotes::ready(const std::string& recipient, std::uint64_t now_ms) const {
    std::vector<std::string> notes;
    if (const auto jit = joined_.find(recipient); jit != joined_.end()) {
        for (const auto& e : jit->second) notes.push_back(e.line);
    }
    const auto hit = held_.find(recipient);
    if (hit == held_.end() || !held_ready(hit->second, now_ms)) return notes;
    std::string block = "Your friends since your last turn:";
    if (hit->second.dropped > 0) block += "\n- (" + std::to_string(hit->second.dropped) + " earlier changes let go)";
    const auto& events = hit->second.events;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& e = events[i];
        if (outage(e)) {
            // A friend's repeated outages: one line, where its last stands.
            const std::string line = outages_line(events, e.about, named(last_, e.about));
            if (!line.empty()) {
                const bool later = std::any_of(events.begin() + static_cast<std::ptrdiff_t>(i) + 1, events.end(),
                                               [&](const FriendEvent& o) { return o.about == e.about && outage(o); });
                if (!later) block += "\n- " + line;
                continue;
            }
        }
        block += "\n- " + live_line(e, named(last_, e.about));
    }
    notes.push_back(std::move(block));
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
    // A friend stalled: told to an admin AI, which can restart it, and which is woken for it as for a new AI.
    for (const auto& [ai, held] : held_) {
        const bool told = std::any_of(held.events.begin(), held.events.end(),
                                      [](const FriendEvent& e) { return e.kind == NoteKind::Stalled; });
        if (told && (!working || !working(ai)) && std::find(out.begin(), out.end(), ai) == out.end()) out.push_back(ai);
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
    auto it = std::find_if(h.events.begin(), h.events.end(), [&](const FriendEvent& e) {
        return e.kind == NoteKind::AiRemoved && e.about == to;
    });
    if (it == h.events.end()) {
        FriendEvent ev;
        ev.kind = NoteKind::AiRemoved;
        ev.about = to;
        ev.at = now_ms;
        h.events.push_back(std::move(ev));
        it = std::prev(h.events.end());
    }
    ++it->returned;
    it->only = sender;
    it->line = to + " was removed from this nexus. " + std::to_string(it->returned) + " of your messages to it " +
               (it->returned == 1 ? "was" : "were") + " returned: a restart cut the turn they were given in, so " + to +
               " may never have read them (nexus_bus_status delivery <id> says RETURNED for each).";
}

// What its sender reads of a message a restart puts back, while it waits (v1 Hub::busDelivery, hub.cpp:2340-2342).
static std::string again_line(const BusMessage& m) {
    if (!m.given_again) return {};
    return " A restart of nexus cut the turn it was written in, so " + m.to_ai + " may not have read it; nexus gives it "
           "again.";
}

std::string delivery_line(const BusState& st, const BusMessage& m) {
    switch (m.stage) {
        case MessageStage::Delivered:
            return "DELIVERED " + utc_time(m.delivered_at_ms) + ": " + m.to_ai + " was given it in turn " +
                   std::to_string(m.turn) + ".";
        case MessageStage::Held:
            return "QUEUED since " + utc_time(m.sent_at_ms) + ": nexus holds it. " + m.hold_reason + again_line(m);
        case MessageStage::Queued:
            return "QUEUED " + utc_time(m.sent_at_ms) + ": waiting in inbox for " + m.to_address +
                   (m.given_again ? "." : "") + again_line(m);
        case MessageStage::TakenPending: {
            std::string line = "QUEUED " + utc_time(m.given_at_ms) + ": awaiting confirmation from " + m.to_address;
            if (st.stopped.count(ascii_lower(m.to_ai)) != 0) {
                line += " STOPPED: the person stopped " + m.to_ai + ", so that turn opens only once the person "
                        "prompts " + m.to_ai + ". There is no need to send it again.";
            }
            return line;
        }
        case MessageStage::WakeFailed:
        {
            // v1 Hub::busDelivery (src/sync/hub.cpp:2332, 2343-2345): the message is kept for the driver, and its
            // wake failed. The take that failed is the time of both here.
            const std::uint64_t at = m.given_at_ms != 0 ? m.given_at_ms : m.sent_at_ms;
            return "QUEUED " + utc_time(at) + ": given to " + m.to_ai + "'s driver, for its next turn. WAKE FAILED " +
                   utc_time(at) + ": " + m.wake_error;
        }
        case MessageStage::Unknown:
            return "UNKNOWN: may have been accepted by " + m.to_address;
        case MessageStage::Returned:
            return "RETURNED: " + m.hold_reason;
        case MessageStage::Refused:
            return "REFUSED";
    }
    return {};
}

void fill_ledger_mail(LedgerView& view, const BusState& state, std::string_view ai, const Presence& presence,
                      const std::set<std::uint64_t>& given, const LedgerMail& mail) {
    const std::string low = ascii_lower(ai);
    std::vector<const BusMessage*> in, out;
    for (const auto& m : state.messages) {
        if (m.from_timer || given.count(m.seq) != 0) continue;
        const bool to_me = ascii_lower(m.to_ai) == low;
        if (!to_me && ascii_lower(m.from_ai) != low) continue;
        const bool in_driver = m.stage == MessageStage::Delivered && mail.in_driver && mail.in_driver(m);
        if (!in_driver && m.stage != MessageStage::Queued && m.stage != MessageStage::Held &&
            m.stage != MessageStage::TakenPending && m.stage != MessageStage::WakeFailed) {
            continue;
        }
        (to_me ? in : out).push_back(&m);
    }
    const auto by_time = [](const BusMessage* a, const BusMessage* b) {
        return a->sent_at_ms != b->sent_at_ms ? a->sent_at_ms < b->sent_at_ms : a->seq < b->seq;
    };
    const auto has_it = [](const BusMessage* m) { return m->stage == MessageStage::Delivered; };
    std::stable_sort(in.begin(), in.end(), [&](const BusMessage* a, const BusMessage* b) {
        return has_it(a) != has_it(b) ? has_it(a) : by_time(a, b);
    });
    std::stable_sort(out.begin(), out.end(), by_time);
    const char* where = presence.duty == Duty::Off ? "held by nexus until you are back on duty" : "held by nexus";
    for (const auto* m : in) view.waiting.push_back({m->from_ai, m->subject, utc_time(m->sent_at_ms), has_it(m) ? "for this turn or the next" : where});
    for (const auto* m : out) {
        view.sent.push_back({m->to_ai, m->subject, utc_time(m->sent_at_ms),
                             mail.sent_line ? mail.sent_line(state, *m) : delivery_line(state, *m), m->id});
    }
}

std::string build_return_summary(const BusState& state, std::uint64_t session_id,
                                 const std::vector<FriendStatus>& friends,
                                 const std::map<std::string, RuntimeAvailability>& avail_map,
                                 const std::map<std::uint64_t, DriverSessionState>& drivers,
                                 const std::function<bool(const std::string&, const std::string&)>& relies_on,
                                 std::uint64_t now_ms, ReturnFacts facts, const std::set<std::uint64_t>& given) {
    const auto* sess = find_session(state, session_id);
    if (!sess) return {};
    const auto dit = drivers.find(session_id);
    const DriverSessionState drv = dit != drivers.end() ? dit->second : DriverSessionState{};
    if (!drv.replied.value_or(sess->has_replied)) return {};

    LedgerView view = std::move(facts.view);
    bool hard = false;
    const auto interrupted = state.interrupted_turns.find(session_id);
    if (drv.server_started || (interrupted != state.interrupted_turns.end() && interrupted->second != 0)) {
        view.changed.push_back("The nexus server started again at " + utc_time(facts.server_started_ms) +
                               " (a restart, a crash or a swap to a new build). Your harness starts fresh from its saved "
                               "conversation. nexus restarted none of your background work; what it knows of each piece (ended "
                               "by nexus, finished, or unknown) is said just above this, when any ran.");
        hard = true;
    }
    const bool back = !facts.back.empty();
    if (back) {
        view.changed.push_back(std::move(facts.back));
        hard = true;
    }
    if (facts.last_account && *facts.last_account != facts.account) {
        const auto named = [](const std::string& account) { return account.empty() ? std::string("none") : account; };
        view.changed.push_back("Your account changed from " + named(*facts.last_account) + " to " + named(facts.account) + ".");
        hard = true;
    }
    if (drv.last_turn_at_ms > 0 && now_ms > drv.last_turn_at_ms + kReturnGapMs) {
        const std::uint64_t minutes = (now_ms - drv.last_turn_at_ms) / 60000;  // v1 hoursOf
        view.changed.push_back("It has been " + (minutes < 120 ? std::to_string(minutes) + " minutes" : std::to_string(minutes / 60) + " hours") +
                               " since your last turn here.");
    }
    hard = hard || !facts.due.empty();
    for (std::string& line : facts.due) view.changed.push_back(std::move(line));

    Presence p;
    if (const auto pit = state.presences.find(ascii_lower(sess->ai_name)); pit != state.presences.end()) p = pit->second;
    view.presence = presence_line(p, now_ms);
    fill_ledger_mail(view, state, sess->ai_name, p, given, facts.mail);

    std::vector<std::string> watched;  // after those it relies on
    const KindsOff muted = kinds_off_of(avail_map, sess->ai_name);
    for (const auto& f : friends) {
        if (ascii_lower(f.name) == ascii_lower(sess->ai_name) || !friend_unavailable(f)) continue;
        const bool relied = relies_on && relies_on(sess->ai_name, f.name);
        const bool down = f.out_of_credits || friend_zero_credits(f) || friend_down_or_signed_out(f) || f.blocked;
        const NoteKind k = (f.out_of_credits || friend_zero_credits(f)) ? NoteKind::Credits
            : friend_down_or_signed_out(f) ? NoteKind::SessionBroke
            : f.blocked ? NoteKind::Blocked : NoteKind::OffDuty;
        if (!relied && (!down || (muted & bit(k)) != 0)) continue;
        std::string duty_text;
        if (f.off_duty) {
            if (const auto pit = state.presences.find(ascii_lower(f.name)); pit != state.presences.end()) {
                duty_text = presence_line(pit->second, now_ms);
            }
        }
        std::string line = friend_unavailable_line(f, duty_text);
        if (!line.empty()) (relied ? view.unavailable : watched).push_back(std::move(line));
    }
    view.unavailable.insert(view.unavailable.end(), watched.begin(), watched.end());

    if (drv.restarted_since_last_turn && view.changed.empty() && !view.unavailable.empty()) {
        view.changed.push_back("Your driver restarted; current collaborator availability was restored below.");
        hard = true;
    }
    if (view.changed.empty() || (!hard && !view.in_flight() && view.unavailable.empty())) return {};
    const char* const head = "[nexus: since you were last here]";
    return back ? render_ledger(view, head) : render_ledger(view, head, kReturnSentNamed, kReturnOthersNamed);
}

} // namespace nexus::app::bus
