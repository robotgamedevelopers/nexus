#include "sync/friend_notes.h"

#include <algorithm>
#include <iterator>

#include "sync/bus_peer.h"

namespace nexus::sync {

namespace {

constexpr const char* kNames[] = {"working", "turn-ended", "session-broke", "off-duty", "stopped", "credits",
                                  "credits-low", "online", "account", "model", "goal", "compaction", "ai-added",
                                  "ai-removed", "restart", "delivery", "wake-from-others", "blocked", "stalled"};
static_assert(std::size(kNames) == static_cast<std::size_t>(NoteKind::Count));

const FriendStatus* named(const std::vector<FriendStatus>& all, const std::string& name) {
    for (const auto& f : all)
        if (f.name == name) return &f;
    return nullptr;
}

bool running(const FriendStatus& f) { return friendWorking(f); }

// A time as the notes say it, in UTC: "2026-12-05T13:05:12Z".
std::string utc(std::uint64_t unixMs) { return busSentLine(unixMs).substr(6); }

// A held flip as the note says it: its own line when it is the only one, else where the friend is now, since when,
// and how often it went between working and idle.
std::string flipLine(const FriendEvent& e) {
    if (e.flips <= 1) return e.line;
    return e.about + " is " + (e.kind == NoteKind::Working ? "working" : "idle") + " since " + utc(e.since) +
        " (it went between working and idle " + std::to_string(e.flips) + " times since your last turn).";
}

// When credits come back, as the harness gave it.
std::string back(std::uint64_t resetAt) {
    return resetAt == 0 ? "no reset time known" : "back " + utc(resetAt * 1000);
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
    if (!cause.starts_with(since)) return cause;
    const auto colon = cause.find("Z: ", since.size());
    return colon == std::string::npos ? std::string("driver down") : cause.substr(colon + 3);
}

// The one line for `about`'s outages among `events` (outage), when it went offline twice or more or was restarted
// twice or more; empty otherwise. `current`: its latest reading, if any.
std::string outagesLine(const std::vector<FriendEvent>& events, const std::string& about, const FriendStatus* current) {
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
    std::string line = displayAiName(about);
    if (downs != 0) {
        line += downs == backs ? " went offline and came back " + std::to_string(downs) + " times"
                               : " went offline " + std::to_string(downs) + (downs == 1 ? " time" : " times") +
                                     " and came back " + std::to_string(backs) + (backs == 1 ? " time" : " times");
        line += " since your last turn (";
        if (downs > 1) line += "first at " + utc(first->at) + ": " + why(first->cause) + "; last ";
        line += "at " + utc(last->at) + ": " + why(last->cause) + ")";
    } else {
        line += "'s driver was restarted " + std::to_string(restarts) + " times since your last turn";
    }
    if (restarts != 0 && downs != 0)
        line += "; its driver was restarted to recover it " + std::to_string(restarts) +
                (restarts == 1 ? " time" : " times") + ", so its background work may be gone";
    else if (restarts != 0)
        line += " to recover it, so its background work may be gone";
    if (current && (friendDownOrSignedOut(*current) || current->offDuty || current->outOfCredits))
        line += "; offline now (" + (!current->offline.empty() ? current->offline
                                     : current->offDuty        ? std::string("off duty")
                                     : current->outOfCredits   ? std::string("out of credits")
                                                               : std::string("driver down")) + ")";
    else if (current)
        line += "; online now";
    return line + ".";
}

// A held line as it is given: a count of children said when it came is said as `who` reads it now (the same friends()
// reading, FriendNotes::last_), with the count it said and when, when the two differ; never a frozen count given as
// the present one.
std::string liveLine(const FriendEvent& e, const FriendStatus* current) {
    if (!e.children || !current || current->children.size() == *e.children) return flipLine(e);
    const std::string said = "; " + childrenCountText(*e.children);
    const auto at = e.line.find(said);
    if (at == std::string::npos) return flipLine(e);
    std::string line = e.line;
    line.replace(at, said.size(), "; " + childrenCountText(current->children.size()) + " now (" +
                 childrenCountText(*e.children) + " at " + utc(e.at) + ")");
    return line;
}

bool heldReady(const FriendNotes::Held& held, std::uint64_t now) {
    return std::any_of(held.events.begin(), held.events.end(), [](const FriendEvent& e) { return e.immediate; }) ||
           now >= held.first + kCoalesceMs;
}

} // namespace

bool friendWorking(const FriendStatus& f) { return f.state == "working" || f.state == "stalled"; }

std::string displayAiName(std::string_view name) {
    std::string out(name);
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

std::string childrenCountText(std::size_t count) {
    if (count == 0) return "zero children running";
    if (count == 1) return "1 child running";
    return std::to_string(count) + " children running";
}

bool friendSignedOut(const FriendStatus& f) {
    return f.state != "configured" && f.offline.starts_with("signed out");
}

bool friendDownOrSignedOut(const FriendStatus& f) {
    return f.state == "down" || friendSignedOut(f);
}

bool friendZeroCredits(const FriendStatus& f) {
    return f.state != "configured" && !f.outOfCredits &&
           ((f.leastLeft && *f.leastLeft == 0) || f.offline.starts_with("0% credits left"));
}

bool friendUnavailable(const FriendStatus& f) {
    return f.outOfCredits || friendZeroCredits(f) || friendDownOrSignedOut(f) || f.offDuty || f.blocked;
}

std::string friendUnavailableLine(const FriendStatus& f, std::string_view dutyText) {
    const std::string name = displayAiName(f.name);
    const std::string kids = childrenCountText(f.children.size());
    if (f.outOfCredits) {
        return name + " offline for credits; " + kids + (f.account.empty() ? "" : ", on " + f.account) + ", " +
            back(f.resetAt) + ".";
    }
    if (f.state == "down") {
        return name + " offline (driver down); " + kids + (f.offline.empty() ? "" : " (" + f.offline + ")") + ".";
    }
    if (friendSignedOut(f)) {
        return name + " offline (" + f.offline + "); " + kids + ".";
    }
    if (friendZeroCredits(f)) {
        return name + " has 0% of its credits left" + (f.account.empty() ? "" : " on " + f.account) + "; " + kids + ".";
    }
    if (f.offDuty) {
        return name + " is " + (dutyText.empty() ? std::string("off duty") : std::string(dutyText)) + "; " + kids + ".";
    }
    if (f.blocked) {
        return name + " is waiting on a prompt; " + kids + ".";
    }
    return {};
}

const char* kindName(NoteKind kind) {
    const auto i = static_cast<std::size_t>(kind);
    return i < std::size(kNames) ? kNames[i] : "";
}

std::optional<NoteKind> kindNamed(const std::string& name) {
    for (std::size_t i = 0; i < std::size(kNames); ++i)
        if (name == kNames[i]) return static_cast<NoteKind>(i);
    return std::nullopt;
}

std::vector<FriendEvent> FriendNotes::changes(const std::vector<FriendStatus>& before,
                                              const std::vector<FriendStatus>& after) {
    std::vector<FriendEvent> out;
    const auto say = [&](NoteKind kind, const std::string& about, std::string line) {
        out.push_back({kind, about, std::move(line)});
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
        if (!friendDownOrSignedOut(*was) && friendDownOrSignedOut(now)) {
            say(NoteKind::SessionBroke, a, friendUnavailableLine(now));
            out.back().immediate = true;
            out.back().children = now.children.size();
            out.back().cause = now.offline.empty() ? now.state == "down" ? "driver down" : "signed out" : now.offline;
        }
        if (!was->offDuty && now.offDuty) {
            say(NoteKind::OffDuty, a, friendUnavailableLine(now));
            out.back().immediate = true;
            out.back().children = now.children.size();
            out.back().cause = "off duty";
        }
        const auto low = std::pair{a, now.account};
        if (!was->outOfCredits && now.outOfCredits) {
            if (!zeroTold_.contains(low)) {
                say(NoteKind::Credits, a, friendUnavailableLine(now));
                out.back().immediate = true;
                out.back().children = now.children.size();
            }
            if (now.leastLeft && *now.leastLeft == 0) zeroSaid_.insert(low);
        }
        if (now.leastLeft && *now.leastLeft == 0 && !now.outOfCredits && !zeroSaid_.contains(low)) {
            zeroSaid_.insert(low);
            zeroTold_.insert(low);
            lowSaid_.insert(low);
            say(NoteKind::Credits, a,
                displayAiName(a) + " has 0% of its credits left" + (now.account.empty() ? "" : " on " + now.account) +
                    "; " + childrenCountText(now.children.size()) + ".");
            out.back().immediate = true;
            out.back().children = now.children.size();
        } else if (!now.outOfCredits && ((now.leastLeft && *now.leastLeft > 0) || was->outOfCredits)) {
            zeroSaid_.erase(low);
            zeroTold_.erase(low);
        }
        const bool wasHardOut = was->outOfCredits || friendDownOrSignedOut(*was) || was->offDuty;
        const bool nowHardOut = now.outOfCredits || friendDownOrSignedOut(now) || now.offDuty;
        // A broken AI the person stopped is not back: it is stopped (told above).
        if (wasHardOut && !nowHardOut && now.state != "configured" && now.state != "stopped") {
            say(NoteKind::Online, a,
                displayAiName(a) + (was->outOfCredits ? " is back online (has credits again)." : " is back online."));
            out.back().immediate = true;
        }
        if (now.leastLeft && *now.leastLeft < kLowCreditsPercent && !now.outOfCredits && !lowSaid_.contains(low)) {
            lowSaid_.insert(low);
            say(NoteKind::CreditsLow, a, a + " has " + std::to_string(*now.leastLeft) + "% of its credits left" +
                (now.account.empty() ? "" : " on " + now.account) + ".");
        } else if (now.leastLeft && *now.leastLeft >= kLowCreditsPercent) {
            lowSaid_.erase(low);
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
                displayAiName(a) + " is waiting on a prompt; " + childrenCountText(now.children.size()) + ".");
            out.back().immediate = true;
            out.back().children = now.children.size();
        }
        if (was->blocked && !now.blocked && now.state != "configured") {
            say(NoteKind::Blocked, a, displayAiName(a) + " is past its prompt.");
            out.back().immediate = true;
        }
        if (was->state != "configured" && was->goal != now.goal)
            say(NoteKind::Goal, a, now.goal.empty() ? a + "'s goal was cleared." : a + " set its goal: " + now.goal);
        if (now.contextResets > was->contextResets)
            say(NoteKind::Compaction, a, a + "'s context was compacted or cleared: it may have lost what it knew.");
        if (now.restartsToday > was->restartsToday)
            say(NoteKind::Restart, a, a + "'s driver was restarted to recover it: its background work may be gone.");
        // A stalled turn (Hub::setStalled; rough edge re-f0f12c10), to each admin AI alone, at once, and waking it:
        // the admin is the one that can restart it (nexus_bus_status restart).
        const bool stalledNow = now.state == "stalled", stalledWas = was->state == "stalled";
        if (stalledNow != stalledWas)
            for (const auto& admin : after) {
                if (admin.name == a ||
                        std::find(admin.seat.begin(), admin.seat.end(), "admin") == admin.seat.end())
                    continue;
                say(NoteKind::Stalled, a, stalledNow && now.stalledHeld
                    ? displayAiName(a) + " is stalled: its harness has taken in none of the " +
                          std::to_string(now.unconsumed) + " message(s) written into its running turn since " +
                          (now.stalledSinceMs ? utc(*now.stalledSinceMs) : std::string("it opened")) + ", though it "
                          "still works, so it has not read them and they wait for a next turn. "
                          "nexus_bus_status restart with name " + a + " restarts it as the person's stop does."
                    : stalledNow
                    ? displayAiName(a) + " is stalled: its turn has shown no output since " +
                          (now.stalledSinceMs ? utc(*now.stalledSinceMs) : std::string("it opened")) + ", and " +
                          std::to_string(now.unconsumed) + " message(s) delivered into it since wait unanswered. "
                          "nexus_bus_status restart with name " + a + " restarts it as the person's stop does."
                    : displayAiName(a) + " is no longer stalled (" + (now.state == "working" ? "its turn answers again"
                                                                     : "now " + now.state) + ").");
                out.back().only = admin.name;
                out.back().immediate = true;
            }
    }
    for (const auto& was : before)
        if (!named(after, was.name)) say(NoteKind::AiRemoved, was.name, was.name + " was removed from this nexus.");
    return out;
}

void FriendNotes::observe(std::uint64_t now, const std::vector<FriendStatus>& after,
                          const std::vector<Undelivered>& stuck,
                          const std::function<KindsOff(const std::string&)>& off,
                          const std::vector<Undelivered>& landed,
                          const std::function<bool(const std::string&, const std::string&)>& reliesOn) {
    std::vector<FriendEvent> events = read_ ? changes(last_, after) : std::vector<FriendEvent>{};
    if (!read_) {
        // The first reading: credits already low or at 0% are not news.
        for (const auto& f : after) {
            if (f.leastLeft && *f.leastLeft < kLowCreditsPercent) lowSaid_.insert({f.name, f.account});
            if (f.leastLeft && *f.leastLeft == 0) zeroSaid_.insert({f.name, f.account});
        }
    }
    for (const auto& m : stuck)
        if (stuckSaid_.insert(m.id).second)
            events.push_back({NoteKind::Delivery, m.recipient, "Your message " + m.id + " to " + m.recipient +
                " has not reached its turn after 10 minutes.", m.sender});
    for (const auto& m : landed)
        if (stuckSaid_.erase(m.id))
            events.push_back({NoteKind::Delivery, m.recipient, "Your message " + m.id + " to " + m.recipient +
                " has now reached its turn.", m.sender});
    // Ids no longer stuck are forgotten, so the set stays as small as what is stuck.
    std::erase_if(stuckSaid_, [&](const std::string& id) {
        return std::none_of(stuck.begin(), stuck.end(), [&](const Undelivered& m) { return m.id == id; });
    });
    for (const auto& event : events) {
        if (event.kind == NoteKind::AiRemoved) forget(event.about);
        for (const auto& f : after) {
            const auto& to = f.name;
            if (to == event.about && event.kind != NoteKind::Delivery) continue;   // never to the AI it is about
            if (!event.only.empty() && to != event.only) continue;
            const bool muted = off && (off(to) & bit(event.kind)) != 0;
            const bool reliedHardOffline =
                (event.kind == NoteKind::SessionBroke || event.kind == NoteKind::OffDuty ||
                 event.kind == NoteKind::Blocked) &&
                reliesOn && reliesOn(to, event.about);
            if (muted && !reliedHardOffline) continue;                             // filtered before it is held
            if (event.kind == NoteKind::AiAdded) {
                joined_[to].push_back(event);
                continue;
            }
            auto& held = held_[to];
            if (held.events.empty()) held.first = now;
            FriendEvent kept = event;
            kept.at = now;
            if (kept.flip) {
                // The friend's latest flip stands for every one held for this recipient (models/FriendPush.tla Hold).
                kept.since = now;
                kept.flips = 1;
                const auto earlier = std::find_if(held.events.begin(), held.events.end(), [&](const FriendEvent& e) {
                    return e.flip && e.about == kept.about;
                });
                if (earlier != held.events.end()) {
                    kept.flips += earlier->flips;
                    held.events.erase(earlier);
                }
            }
            held.events.push_back(std::move(kept));
            if (held.events.size() > kMaxHeld) {
                held.events.erase(held.events.begin());
                ++held.dropped;
            }
        }
    }
    last_ = after;
    read_ = true;
}

std::vector<std::string> FriendNotes::ready(const std::string& recipient, std::uint64_t now) const {
    std::vector<std::string> notes;
    if (const auto it = joined_.find(recipient); it != joined_.end())
        for (const auto& e : it->second) notes.push_back(e.line);
    if (const auto it = held_.find(recipient); it != held_.end() && heldReady(it->second, now)) {
        std::string note = "Your friends since your last turn:";
        if (it->second.dropped) note += "\n- (" + std::to_string(it->second.dropped) + " earlier changes let go)";
        const auto& events = it->second.events;
        for (std::size_t i = 0; i < events.size(); ++i) {
            const auto& e = events[i];
            if (outage(e)) {
                // A friend's repeated outages: one line, where its last stands.
                const std::string line = outagesLine(events, e.about, named(last_, e.about));
                if (!line.empty()) {
                    const bool later = std::any_of(events.begin() + static_cast<std::ptrdiff_t>(i) + 1, events.end(),
                        [&](const FriendEvent& o) { return o.about == e.about && outage(o); });
                    if (!later) note += "\n- " + line;
                    continue;
                }
            }
            note += "\n- " + liveLine(e, named(last_, e.about));
        }
        notes.push_back(std::move(note));
    }
    return notes;
}

void FriendNotes::given(const std::string& recipient, std::uint64_t now) {
    joined_.erase(recipient);
    if (const auto it = held_.find(recipient); it != held_.end() && heldReady(it->second, now))
        held_.erase(it);
}

void FriendNotes::returned(std::uint64_t now, const std::string& sender, const std::string& to) {
    auto& held = held_[sender];
    if (held.events.empty()) held.first = now;
    auto it = std::find_if(held.events.begin(), held.events.end(), [&](const FriendEvent& e) {
        return e.kind == NoteKind::AiRemoved && e.about == to;
    });
    if (it == held.events.end()) {
        held.events.push_back(FriendEvent{NoteKind::AiRemoved, to, {}, sender});
        it = std::prev(held.events.end());
    }
    ++it->returned;
    it->only = sender;
    it->line = to + " was removed from this nexus. " + std::to_string(it->returned) + " of your messages to it " +
               (it->returned == 1 ? "was" : "were") + " returned: a restart cut the turn they were given in, so " + to +
               " may never have read them (nexus_bus_status delivery <id> says RETURNED for each).";
}

std::vector<std::string> FriendNotes::toWake(const std::function<bool(const std::string&)>& working) const {
    std::vector<std::string> out;
    for (const auto& [to, events] : joined_)
        if (!events.empty() && !working(to)) out.push_back(to);
    // A friend stalled: told to an admin AI that can restart it, which is woken for it as for a new AI.
    for (const auto& [to, held] : held_)
        if (std::any_of(held.events.begin(), held.events.end(), [](const FriendEvent& e) {
                return e.kind == NoteKind::Stalled;
            }) && !working(to) && std::find(out.begin(), out.end(), to) == out.end())
            out.push_back(to);
    return out;
}

void FriendNotes::turnedOff(const std::string& recipient, KindsOff off) {
    if (auto it = held_.find(recipient); it != held_.end()) {
        std::erase_if(it->second.events, [&](const FriendEvent& e) { return (off & bit(e.kind)) != 0; });
        if (it->second.events.empty()) held_.erase(it);
    }
    if (off & bit(NoteKind::AiAdded)) joined_.erase(recipient);
}

void FriendNotes::forget(const std::string& recipient) {
    held_.erase(recipient);
    joined_.erase(recipient);
}

} // namespace nexus::sync
