// What the AIs of this nexus know of each other: the friend readings and notes, the kinds each AI turned off, and
// nexus_bus_status who. v1.0.80: src/sync/hub.cpp Hub::busStatus (notify, status, who), friends, sentLines,
// undelivered, observeFriends, wakeFriends, notesGivable. BusEngine's other half is bus.cpp.
#include "bus.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace nexus::app::bus {
namespace {

// One line of a table: no tab, no newline.
std::string cell(std::string text) {
    for (char& c : text) {
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    }
    return text;
}

bool undelivered_stage(MessageStage s) {
    return s == MessageStage::Queued || s == MessageStage::Held || s == MessageStage::TakenPending ||
           s == MessageStage::WakeFailed;
}

std::string time_or(std::uint64_t ms, const char* unknown) { return ms == 0 ? std::string(unknown) : utc_time(ms); }

}  // namespace

// The bus as last decoded, without a copy where the kept one is current; null when the store cannot be read.
const BusState* BusEngine::read_unlocked(BusState& scratch) const {
    if (store_.supports_keyed() && cache_current_unlocked()) return &cache_.st;
    return load_checked_unlocked(scratch).ok ? &scratch : nullptr;
}

bool BusEngine::session_archived(std::uint64_t session_id) const {
    std::lock_guard<std::mutex> lock(mu_);
    BusState scratch;
    const BusState* st = read_unlocked(scratch);
    const auto* sess = st == nullptr ? nullptr : find_session(*st, session_id);
    return sess != nullptr && sess->archived;
}

// What the bus itself knows of a friend, over what the engine read of its drivers.
void BusEngine::complete_friend(const BusState& st, FriendStatus& f) const {
    const std::string low = ascii_lower(f.name);
    if (const auto it = said_.find(low); it != said_.end()) {
        f.note = it->second.text;
        f.taking = it->second.taking;
    }
    const auto presence = st.presences.find(low);
    f.off_duty = f.off_duty || (presence != st.presences.end() && presence->second.duty == Duty::Off);
    // The person's stop: stopped whatever runs, for as long as it has been held (0: since when is not known).
    if (const auto stop = st.stopped.find(low); stop != st.stopped.end()) {
        f.state = "stopped";
        f.since_ms.reset();
        if (stop->second != 0) f.since_ms = stop->second;
    } else if (st.await_person.count(low) != 0) {
        // Restarted by the person and ready: its mail is still held until they prompt it, so its stop is not over.
        f.state = "stopped";
        f.since_ms.reset();
    }
    for (const auto& m : st.messages) {
        if (m.from_timer || m.stage == MessageStage::Held || !undelivered_stage(m.stage)) continue;
        const bool outside_peer = !m.upstream_id.empty() && m.upstream_id.rfind(kOwnUpstreamPrefix, 0) != 0;
        if (ascii_lower(m.to_ai) == low && (find_ai(st, m.from_ai) != nullptr || outside_peer)) ++f.waiting;
    }
    if (const auto ow = outside_waiting_.find(low); ow != outside_waiting_.end()) {
        f.waiting += ow->second.size();
    }
}

// Every AI of this nexus, in the engine's order and then the bus's; one the engine has no reading of has not started.
std::vector<FriendStatus> BusEngine::all_friends(const BusState& st, const std::vector<FriendStatus>& read) const {
    std::vector<FriendStatus> out;
    std::set<std::string> seen;
    const auto add = [&](FriendStatus f) {
        const auto* ai = find_ai(st, f.name);
        if (ai == nullptr || ai->removed || !seen.insert(ascii_lower(ai->name)).second) return;
        f.name = ai->name;
        complete_friend(st, f);
        out.push_back(std::move(f));
    };
    for (const auto& f : read) add(f);
    for (const auto& ai : st.ais) {
        FriendStatus f;
        f.name = ai.name;
        f.offline = "never started";
        add(std::move(f));
    }
    return out;
}

void BusEngine::new_at_start(std::set<std::string> ais) {
    std::lock_guard<std::mutex> lock(mu_);
    friend_notes_.new_at_start(std::move(ais));
}

bool BusEngine::friends_due(bool changed) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    friends_dirty_ = friends_dirty_ || changed;
    if (!friends_read_at_ || now_ms < *friends_read_at_) return true;
    return now_ms >= *friends_read_at_ + kFriendsHeartbeatMs ||
           (friends_dirty_ && now_ms >= *friends_read_at_ + kFriendsEveryMs);
}

bool BusEngine::friends_changed(bool changed) {
    std::lock_guard<std::mutex> lock(mu_);
    friends_dirty_ = friends_dirty_ || changed;
    return friends_dirty_ && friends_read_at_.has_value();
}

// v1 Hub::undelivered: the messages from another AI not yet in their recipient's turn, each stuck once kStuckMs has
// passed since it was first seen so, and those told stuck that have since reached one.
void BusEngine::read_undelivered(const BusState& st, std::uint64_t now_ms, std::vector<Undelivered>& stuck,
                                 std::vector<Undelivered>& landed) {
    std::set<std::string> waiting;
    for (const auto& m : st.messages) {
        if (m.from_timer) continue;
        if (undelivered_stage(m.stage)) {
            waiting.insert(m.id);
            const std::uint64_t first = stuck_seen_.try_emplace(m.id, now_ms).first->second;
            if (now_ms >= first + kStuckMs) stuck.push_back(Undelivered{m.id, m.from_ai, m.to_ai});
        } else if (m.stage == MessageStage::Delivered && stuck_told_.count(m.id) != 0) {
            landed.push_back(Undelivered{m.id, m.from_ai, m.to_ai});
        }
    }
    for (auto it = stuck_seen_.begin(); it != stuck_seen_.end();) {
        it = waiting.count(it->first) != 0 ? std::next(it) : stuck_seen_.erase(it);
    }
    // One that went another way (returned, its session gone) is told by what took it, not here.
    stuck_told_.clear();
    for (const auto& m : stuck) stuck_told_.insert(m.id);
}

void BusEngine::update_friends(const std::vector<FriendStatus>& read) {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    BusState scratch;
    const BusState* st = read_unlocked(scratch);
    if (st == nullptr) return;   // read again at the next pass: nothing is told from a store that cannot be read
    friends_read_at_ = now_ms;
    friends_dirty_ = false;
    std::vector<Undelivered> stuck, landed;
    read_undelivered(*st, now_ms, stuck, landed);
    friend_notes_.observe(
        now_ms, all_friends(*st, read), stuck, [&](const std::string& ai) { return kinds_off_of(avail_, ai); },
        landed, [&](const std::string& recipient, const std::string& about) {
            return (relies_on_fn_ && relies_on_fn_(recipient, about)) || relies_on_by_mail(*st, recipient, about);
        });
}

BusEngine::FriendNotesReady BusEngine::friend_notes_ready(std::string_view ai_name) const {
    FriendNotesReady out;
    out.at_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    out.notes = friend_notes_.ready(std::string(ai_name), out.at_ms);
    return out;
}

void BusEngine::friend_notes_given(std::string_view ai_name, std::uint64_t at_ms) {
    std::lock_guard<std::mutex> lock(mu_);
    friend_notes_.given(std::string(ai_name), at_ms);
}

std::vector<std::string> BusEngine::take_ready_friend_notes(std::string_view ai_name) {
    auto ready = friend_notes_ready(ai_name);
    if (!ready.notes.empty()) friend_notes_given(ai_name, ready.at_ms);
    return std::move(ready.notes);
}

std::vector<BusEngine::FriendWake> BusEngine::friend_wakes() const {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    std::vector<FriendWake> out;
    const auto turn_open = [&](std::uint64_t session) {
        const auto it = drivers_.find(session);
        return it != drivers_.end() && it->second.turn_open;
    };
    BusState scratch;
    const BusState* st = nullptr;
    const auto names = friend_notes_.to_wake([](const std::string&) { return false; });
    if (names.empty() || (st = read_unlocked(scratch)) == nullptr || st->read_only) return out;
    for (const auto& name : names) {
        const auto* ai = find_ai(*st, name);
        const auto sid = ai == nullptr || ai->removed ? std::nullopt : continuing_session_id(*st, ai->ai_uid);
        const auto* sess = sid ? find_session(*st, *sid) : nullptr;
        if (sess == nullptr || sess->archived) continue;
        // Never while any turn of it runs, nor behind what already waits for it, nor while something holds its mail.
        const bool working = std::any_of(st->sessions.begin(), st->sessions.end(), [&](const SessionEndpoint& s) {
            return s.ai_uid == ai->ai_uid && !s.archived && turn_open(s.id);
        });
        const auto ow = outside_waiting_.find(ascii_lower(ai->name));
        const bool stream_waiting = ow != outside_waiting_.end() && !ow->second.empty();
        const bool waiting = stream_waiting || std::any_of(st->messages.begin(), st->messages.end(), [&](const BusMessage& m) {
            return m.to_session == *sid && undelivered_stage(m.stage);
        });
        if (working || waiting || person_queued(*sid) != 0 ||
            !compute_hold_reason(*st, *sess, avail_, now_ms).empty()) {
            continue;
        }
        const auto notes = friend_notes_.ready(name, now_ms);
        if (notes.empty()) continue;
        out.push_back(FriendWake{*sid, name, primary_address(*st, *sess), friend_wake_prompt(notes), friend_wake_shown(notes), now_ms});
    }
    return out;
}

void BusEngine::set_said(std::string ai_name, SaidStatus said) {
    std::lock_guard<std::mutex> lock(mu_);
    said_[ascii_lower(ai_name)] = std::move(said);
    friends_dirty_ = true;
}

BusEngine::SaidStatus BusEngine::said_status(std::string_view ai_name) const {
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = said_.find(ascii_lower(ai_name));
    return it == said_.end() ? SaidStatus{} : it->second;
}

KindsOff BusEngine::notify_off(std::string_view ai_name) const {
    std::lock_guard<std::mutex> lock(mu_);
    return kinds_off_of(avail_, ai_name);
}

void BusEngine::set_muted(std::map<std::string, KindsOff> kept, KeepMutedFn keep) {
    std::lock_guard<std::mutex> lock(mu_);
    muted_ = std::move(kept);
    keep_muted_fn_ = std::move(keep);
    for (const auto& [ai, off] : muted_) avail_[ai].kinds_off = off;
}

Status BusEngine::set_notify_off(std::string_view ai_name, KindsOff off) {
    const std::string low = ascii_lower(ai_name);
    std::lock_guard<std::mutex> lock(mu_);
    BusState scratch;
    const BusState* st = read_unlocked(scratch);
    if (st == nullptr) return Status::Refused("store_read", "the bus cannot be read", "retry");
    const auto* ai = find_ai(*st, ai_name);
    if (ai == nullptr || ai->removed) {
        return Status::Refused("unknown_ai", "AI '" + std::string(ai_name) + "' not found", "use active AI");
    }
    const std::string name = ai->name;
    if (keep_muted_fn_) {
        if (const Status kept = keep_muted_fn_(low, off); !kept.ok) return kept;
    }
    muted_[low] = off;
    avail_[low].kinds_off = off;
    friend_notes_.turned_off(name, off);
    return Status::Ok();
}

std::string BusEngine::notify(std::string_view ai_name, const std::string* on, const std::string* off) {
    KindsOff now_off = notify_off(ai_name);
    const auto each_kind = [](const auto& fn) {
        for (unsigned i = 0; i < static_cast<unsigned>(NoteKind::Count); ++i) fn(static_cast<NoteKind>(i));
    };
    const auto add = [](std::string& list, NoteKind kind) {
        list += (list.empty() ? "" : ", ") + std::string(kind_name(kind));
    };
    if (on != nullptr || off != nullptr) {
        const std::string& list = on != nullptr ? *on : *off;
        KindsOff named = 0;
        for (std::size_t at = 0; at <= list.size();) {
            const auto comma = std::min(list.find(',', at), list.size());
            std::string kind = list.substr(at, comma - at);
            kind.erase(0, kind.find_first_not_of(' '));
            kind.erase(kind.find_last_not_of(' ') + 1);
            const auto k = kind_named(kind);
            if (!k) {
                std::string kinds;
                each_kind([&](NoteKind one) { add(kinds, one); });
                return "No kind named \"" + kind + "\". The kinds: " + kinds + ".";
            }
            named |= bit(*k);
            at = comma + 1;
        }
        const KindsOff next = on != nullptr ? (now_off & ~named) : (now_off | named);
        if (const Status kept = set_notify_off(ai_name, next); !kept.ok) return "Not kept: " + kept.message;
        now_off = next;
    }
    std::string on_list, off_list;
    each_kind([&](NoteKind kind) { add((now_off & bit(kind)) != 0 ? off_list : on_list, kind); });
    return "Friend notes you get: " + (on_list.empty() ? std::string("none") : on_list) + ".\nOff: " +
           (off_list.empty() ? std::string("none") : off_list) + ".";
}

void BusEngine::set_outside_names_fn(OutsideNamesFn fn) {
    std::lock_guard<std::mutex> lock(mu_);
    outside_names_fn_ = std::move(fn);
}

// v1 Hub::sentLines: what `sender` sent `to`, newest first, each with where it is. A reply to it answers it, which is
// proof it was read, whatever else it shows.
std::vector<std::string> BusEngine::sent_lines(const BusState& st, std::string_view sender, std::string_view to,
                                               std::size_t most) const {
    const std::string from_low = ascii_lower(sender), to_low = ascii_lower(to);
    std::map<std::string, const BusMessage*> answered;
    std::vector<const BusMessage*> sent;
    for (const auto& m : st.messages) {
        if (m.from_timer) continue;
        const std::string from = ascii_lower(m.from_ai), at = ascii_lower(m.to_ai);
        if (from == from_low && at == to_low) sent.push_back(&m);
        else if (from == to_low && at == from_low && !m.reply_to.empty()) answered[m.reply_to] = &m;
    }
    std::sort(sent.begin(), sent.end(), [](const BusMessage* a, const BusMessage* b) { return a->seq > b->seq; });
    std::vector<std::string> out;
    const std::string name(to);
    for (const BusMessage* m : sent) {
        if (out.size() == most) break;
        std::string line = m->id + "\tsent " + time_or(m->sent_at_ms, "at a time not known");
        if (const auto reply = answered.find(m->id); reply != answered.end()) {
            out.push_back(line + "; answered by " + reply->second->id + " sent " +
                          time_or(reply->second->sent_at_ms, "at a time not known"));
            continue;
        }
        constexpr const char* kThen = "a time not known (before the server last started)";
        // One whose wake failed is still the bus's: its driver was not there to be given it.
        const bool given = m->given_at_ms != 0 && m->stage != MessageStage::Held && m->stage != MessageStage::Queued &&
                           m->stage != MessageStage::WakeFailed;
        line += given ? "; given to the driver at " + utc_time(m->given_at_ms)
                      : "; held by Nexus, not yet given to " + name + "'s driver";
        if (m->stage == MessageStage::WakeFailed) line += "; WAKE FAILED at " + time_or(m->given_at_ms, kThen);
        switch (m->stage) {
            case MessageStage::Delivered: line += "; delivered in a turn at " + time_or(m->delivered_at_ms, kThen); break;
            case MessageStage::Returned: line += "; RETURNED: " + cell(m->hold_reason); break;
            case MessageStage::Refused: line += "; REFUSED"; break;
            case MessageStage::Unknown: line += "; it may or may not have reached a turn"; break;
            case MessageStage::Queued:
            case MessageStage::Held:
            case MessageStage::TakenPending:
            case MessageStage::WakeFailed: line += "; not yet in a turn"; break;
        }
        out.push_back(std::move(line));
    }
    return out;
}

// One AI in full (who <name>), after its head line.
void BusEngine::who_in_full(const BusState& st, const FriendStatus& f, std::string_view caller, std::uint64_t now_ms,
                            const std::map<std::uint64_t, TabSettings>& settings,
                            const std::function<void(const std::string&)>& line) const {
    const auto row = [&](const std::string& text) { line(f.name + "\t" + text); };
    const auto or_word = [](const std::string& text, const char* word) { return text.empty() ? std::string(word) : cell(text); };
    if (f.state == "stopped") row("stopped\tnexus holds messages and wakes for it until the person prompts it");
    row("goal\t" + or_word(f.goal, "none"));
    row("model\t" + or_word(f.model, "default") + "\teffort " + or_word(f.effort, "default"));
    const auto* ai = find_ai(st, f.name);
    std::vector<const SessionEndpoint*> tabs;
    for (const auto& s : st.sessions) {
        if (ai != nullptr && s.ai_uid == ai->ai_uid && !s.archived) tabs.push_back(&s);
    }
    std::sort(tabs.begin(), tabs.end(), [](const auto* a, const auto* b) { return a->id < b->id; });
    for (const auto* s : tabs) {
        const auto setting = settings.find(s->id);
        const TabSettings runs = setting == settings.end() ? TabSettings{} : setting->second;
        const std::string title = !runs.title.empty() ? runs.title : s->slug;
        row("session\tnexus-" + f.name + "-" + std::to_string(s->id) + "\t" + or_word(title, "new session") +
            "\tmodel " + or_word(runs.model, "default") + "\teffort " + or_word(runs.effort, "default") +
            pip_text(st, *s, now_ms, runs.down, runs.waits));
    }
    std::string credits = f.out_of_credits ? "out of credits, back " + reset_text(f.reset_at) : std::string{};
    for (const auto& window : f.credits) credits += (credits.empty() ? "" : ", ") + window;
    row("account\t" + or_word(f.account, "none") + "\tcredits " + (credits.empty() ? "not known" : credits));
    row("tool\t" + or_word(f.tool, "none") +
        (f.tool_since_ms && now_ms >= *f.tool_since_ms
             ? "\tfor " + std::to_string((now_ms - *f.tool_since_ms) / 1000) + "s" : std::string{}));
    row("waiting\t" + std::to_string(f.waiting) + " messages from other AIs");
    row("restarts today\t" + std::to_string(f.restarts_today));
    row("last driver end\t" + or_word(f.last_end, "none since this server started"));
    row("says\t" + or_word(f.note, "nothing") + "\t" +
        (f.taking.empty() ? "not said if taking new work" : f.taking + " for new work"));
    std::string seat;
    for (const auto& name : f.seat) seat += (seat.empty() ? "" : ", ") + name;
    row("seat\t" + (seat.empty() ? "no grants" : seat));
    row("sub-agents\tat most " + std::to_string(f.max_subagents) + " at once\t" + std::to_string(f.children.size()) +
        " children running now");
    for (const auto& sent : sent_lines(st, caller, f.name, 5)) row("from you\t" + sent);
}

namespace {

// Per session that started them, one line per label with how many run under it; those with none, one line and a count.
void child_lines(const FriendStatus& f, const std::function<void(const std::string&)>& line) {
    std::vector<std::uint64_t> sessions;
    for (const auto id : f.child_sessions) {
        if (std::find(sessions.begin(), sessions.end(), id) == sessions.end()) sessions.push_back(id);
    }
    for (const auto id : sessions) {
        const std::string in = "\tin nexus-" + f.name + "-" + std::to_string(id);
        std::vector<std::pair<std::string, std::size_t>> labels;
        std::size_t unlabelled = 0;
        for (std::size_t i = 0; i < f.children.size() && i < f.child_sessions.size(); ++i) {
            if (f.child_sessions[i] != id) continue;
            const std::string label = cell(f.children[i]);
            if (label.find_first_not_of(' ') == std::string::npos) {
                ++unlabelled;
                continue;
            }
            const auto same = std::find_if(labels.begin(), labels.end(), [&](const auto& l) { return l.first == label; });
            if (same == labels.end()) labels.emplace_back(label, 1);
            else ++same->second;
        }
        for (const auto& [label, n] : labels) {
            line(f.name + "\tchild\t" + label + (n > 1 ? " (" + std::to_string(n) + " running)" : "") + in);
        }
        if (unlabelled == 1) line(f.name + "\tchild\tunlabelled" + in);
        if (unlabelled > 1) {
            line(f.name + "\tchild\t" + std::to_string(unlabelled) +
                 " unlabelled: background programs, or sub-agents their harness gave no label" + in);
        }
    }
}

}  // namespace

std::string BusEngine::who_for(std::string_view caller, std::string_view asked, const std::vector<FriendStatus>& read,
                               const std::map<std::uint64_t, TabSettings>& settings) const {
    const std::uint64_t now_ms = clock_.now_ms();
    std::lock_guard<std::mutex> lock(mu_);
    BusState st;
    if (const Status ls = load_checked_unlocked(st); !ls.ok) return "ERROR [" + ls.code + "]: " + ls.message;
    const bool live_only = asked == "live", offline_only = asked == "offline";
    const std::string named = live_only || offline_only ? std::string{} : ascii_lower(asked);
    std::string result;
    const std::function<void(const std::string&)> line = [&](const std::string& text) {
        result += (result.empty() ? "" : "\n") + text;
    };
    auto friends = all_friends(st, read);
    std::stable_partition(friends.begin(), friends.end(), [](const FriendStatus& f) { return f.offline.empty(); });
    for (const auto& f : friends) {
        if (!named.empty() && ascii_lower(f.name) != named) continue;
        if ((live_only && !f.offline.empty()) || (offline_only && f.offline.empty())) continue;
        std::string head = f.name + "\t" + f.state + "\tpips " + std::to_string(f.pips);
        if (f.since_ms && now_ms >= *f.since_ms) head += "\tfor " + std::to_string((now_ms - *f.since_ms) / 1000) + "s";
        if (!f.offline.empty()) {
            head = f.name + "\toffline\t" + cell(f.offline) + "\t" +
                   (f.last_online_ms ? "last online " + utc_time(*f.last_online_ms)
                                     : "not online since this server started " + utc_time(started_ms_));
        }
        if (f.state == "stalled" && f.stalled_since_ms) {
            head += (f.stalled_held ? "\tnot taken in since " : "\tquiet since ") + utc_time(*f.stalled_since_ms) +
                    "\tunconsumed " + std::to_string(f.unconsumed);
        }
        if (!f.offline.empty() && f.state == "stopped") head += "\tstopped";
        if (f.blocked) head += "\tblocked on prompt";
        if (const auto p = st.presences.find(ascii_lower(f.name));
            p != st.presences.end() && (p->second.duty != Duty::On || p->second.until_ms != 0 || !p->second.note.empty())) {
            head += "\t" + presence_line(p->second, now_ms);
        }
        line(head);
        if (!named.empty()) who_in_full(st, f, caller, now_ms, settings, line);
        child_lines(f, line);
    }
    // The AIs outside nexus a send reaches: the caller's own roster, less this nexus's AIs.
    std::set<std::string> outside;
    if (outside_names_fn_) outside = outside_names_fn_(std::string(caller));
    if (const auto* mine = find_ai(st, caller); mine != nullptr) {
        outside.insert(mine->outside_endpoints.begin(), mine->outside_endpoints.end());
    }
    const auto ours = [&](std::string_view name) {
        const auto* ai = find_ai(st, name);
        return ai != nullptr && !ai->removed;
    };
    if (!live_only && !offline_only) {
        for (const auto& name : outside) {
            if (ours(name) || (!named.empty() && ascii_lower(name) != named)) continue;
            constexpr std::string_view suffix = "-code";  // <ai>-code is that AI's own session outside nexus
            const std::string self = name.size() > suffix.size() &&
                                             name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0
                                         ? name.substr(0, name.size() - suffix.size()) : std::string{};
            line(name + "\toutside nexus" + (named.empty() ? "" : "; nexus holds no status for it") +
                 (!self.empty() && ours(self) ? "\t" + self + "'s own session outside nexus" : ""));
        }
    }
    if (result.empty()) {
        if (!named.empty()) {
            return "No AI named " + std::string(asked) +
                   " is in this nexus or your message bus roster. nexus_bus_status who lists them.";
        }
        result = live_only ? "No nexus AI is online." : "No nexus AI is offline.";
    }
    return "As of " + utc_time(now_ms) + "\n" + result;
}

}  // namespace nexus::app::bus
