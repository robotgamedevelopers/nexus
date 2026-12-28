#include "scheduler.h"

#include "addressing.h"

#include <algorithm>
#include <charconv>
#include <iterator>
#include <limits>
#include <set>

namespace nexus::app::bus {

namespace {

// v1's words throughout (src/sync/notes.cpp wakeTime, wakeSchedule, postWake; drivers/claude/src/bus-sender.ts).
std::optional<std::uint64_t> parse_single_wake_time(std::string_view at, std::string_view in,
                                                  std::uint64_t now_ms, Status& err) {
    if (!at.empty() && !in.empty()) {
        err = Status::Refused("bad_schedule", "Give at or in, not both.");
        return std::nullopt;
    }
    if (at.empty() && in.empty()) {
        err = Status::Refused("bad_schedule", "Give at (a UTC time) or in (a duration).");
        return std::nullopt;
    }
    std::uint64_t due = 0;
    if (!at.empty()) {
        // v1 parseUtc takes a space for the T as well.
        std::string text(at);
        if (text.size() > 10 && text[10] == ' ') text[10] = 'T';
        const auto p = parse_utc(text);
        if (!p) {
            err = Status::Refused("bad_utc",
                                  "Give `at` as a UTC time, such as 2026-12-02T16:45Z (the Z is required: times are UTC).");
            return std::nullopt;
        }
        if (*p <= now_ms) {
            err = Status::Refused("schedule_out_of_range",
                                  "That time, " + utc_time(*p) + ", has passed; it is " + utc_time(now_ms) + " now.");
            return std::nullopt;
        }
        due = *p;
    } else {
        const auto d = parse_duration(in);
        if (!d || *d == 0) {
            err = Status::Refused("bad_duration", "Give `in` as a duration, such as 40m, 2h, 1h30m or 3d.");
            return std::nullopt;
        }
        if (*d > std::numeric_limits<std::uint64_t>::max() - now_ms) {
            err = Status::Refused("schedule_out_of_range", "wake exceeds the clock range",
                                  "choose a shorter delay");
            return std::nullopt;
        }
        due = now_ms + *d;
    }
    if (due - now_ms > kMaxWakeAheadMs) {
        err = Status::Refused("schedule_out_of_range", "A wake can be set at most 30 days ahead, so before " +
                                                           utc_time(now_ms + kMaxWakeAheadMs) + ".");
        return std::nullopt;
    }
    return due;
}

bool valid_attachment_name(std::string_view name) {
    if (name.empty() || name.size() > 255 || name == "." || name == "..") return false;
    if (!utf8_valid(name)) return false;
    for (char c : name) {
        const auto uc = static_cast<unsigned char>(c);
        if (uc < 0x20 || uc == 0x7f || c == '/' || c == '\\') return false;
    }
    return true;
}

std::string first_line_preview(std::string_view text) {
    const auto nl = text.find('\n');
    std::string_view line = (nl == std::string_view::npos) ? text : text.substr(0, nl);
    if (line.size() > 72) return std::string(line.substr(0, 69)) + "...";
    return std::string(line);
}

bool bare_ai_address(std::string_view raw) {
    std::string_view t = raw;
    if (t.size() >= 6 && ascii_lower(t.substr(0, 6)) == "nexus/") t.remove_prefix(6);
    // Bare AI names never match <guid>.<id>, <ai>.<id>, or <ai>-<slug> when resolved cleanly;
    // callers resolve exact AI match via find_ai(state, t).
    return t.find('.') == std::string_view::npos;
}

} // namespace

std::string wake_occurrence_id(const ScheduledWake& w) { return w.id + "@" + std::to_string(w.due_at_ms); }

namespace {

bool is_occurrence_of(const BusMessage& m, std::string_view wake_id) {
    return m.from_timer && m.id.size() > wake_id.size() && m.id.compare(0, wake_id.size(), wake_id) == 0 &&
           m.id[wake_id.size()] == '@';
}

bool waiting_stage(MessageStage st) {
    switch (st) {
        case MessageStage::Queued:
        case MessageStage::Held:
        case MessageStage::TakenPending:
        case MessageStage::WakeFailed:
            return true;
        case MessageStage::Delivered:
        case MessageStage::Unknown:
        case MessageStage::Returned:
        case MessageStage::Refused:
            return false;
    }
    return false;
}

// v1 firstLine: the first line, cut at 97 characters with "..." past 100.
std::string first_line_of(std::string_view text) {
    const auto nl = text.find('\n');
    std::string line(nl == std::string_view::npos ? text : text.substr(0, nl));
    if (utf8_chars(line) > 100) {
        std::size_t count = 0, i = 0;
        for (; i < line.size(); ++i) {
            if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80 && ++count > 97) break;
        }
        line = line.substr(0, i) + "...";
    }
    return line;
}

} // namespace

bool occurrence_undelivered(const BusState& state, std::string_view wake_id) {
    for (const auto& m : state.messages) {
        if (is_occurrence_of(m, wake_id) && waiting_stage(m.stage)) return true;
    }
    return false;
}

std::size_t retract_undelivered_occurrences(BusState& state, std::string_view wake_id) {
    for (std::size_t i = 0; i < state.messages.size(); ++i) {
        const BusMessage& m = state.messages[i];
        if (m.stage == MessageStage::TakenPending && is_occurrence_of(m, wake_id))
            state.messages.edit(i).hold_reason = kCancelledDuringDelivery;
    }
    return state.messages.erase_if([&](const BusMessage& m) {
        return is_occurrence_of(m, wake_id) && (m.stage == MessageStage::Queued || m.stage == MessageStage::Held ||
                                                m.stage == MessageStage::WakeFailed);
    });
}

bool wake_spent(const BusState& state, const ScheduledWake& w) {
    return w.every_ms == 0 && state.fired_occurrences.count(wake_occurrence_id(w)) != 0 &&
           !occurrence_undelivered(state, w.id);
}

std::optional<std::size_t> repeating_timer_for(const BusState& state, const BusMessage& m) {
    if (!m.from_timer) return std::nullopt;
    for (std::size_t i = 0; i < state.wakes.size(); ++i) {
        if (state.wakes[i].every_ms > 0 && is_occurrence_of(m, state.wakes[i].id)) return i;
    }
    return std::nullopt;
}

std::size_t sweep_spent_wakes(BusState& state) {
    return state.wakes.erase_if([&](const ScheduledWake& w) { return wake_spent(state, w); });
}

const ScheduledWake* overdue_wake(const BusState& state, const BusMessage& m, std::uint64_t now_ms) {
    if (!m.from_timer) return nullptr;
    const auto at = m.id.find('@');
    if (at == std::string::npos) return nullptr;
    const std::string_view wake_id(m.id.data(), at);
    for (const auto& w : state.wakes) {
        if (w.id != wake_id) continue;
        if (w.every_ms != 0 || w.due_at_ms > now_ms || now_ms - w.due_at_ms < kOverdueMs) return nullptr;
        return &w;
    }
    return nullptr;
}

namespace {

// The due time an occurrence's id carries ("<wake id>@<ms>"); 0 when it carries none.
std::uint64_t occurrence_due(const BusMessage& m) {
    const auto at = m.id.rfind('@');
    std::uint64_t due = 0;
    if (at != std::string::npos) (void)std::from_chars(m.id.data() + at + 1, m.id.data() + m.id.size(), due);
    return due;
}

// The overdue timed messages of one turn: for the AI (each item its envelope), or as the person sees them (`shown`:
// each item its subject and text, under a line that names its author and id; v1 src/sync/notes.cpp overdueDisplay).
std::string overdue_text(const std::vector<std::pair<const ScheduledWake*, std::string>>& items, std::uint64_t now_ms,
                         bool shown) {
    const std::size_t n = items.size();
    std::string out =
        n == 1 ? std::string("A timed message came due while you were away or busy. It is marked OVERDUE with the time "
                             "it was due, how late it is and when it was set, then its subject and text as its author "
                             "wrote them; weigh whether it is still wanted now.")
               : std::to_string(n) + " timed messages came due while you were away or busy. nexus gives them here "
                                     "together, in one turn, earliest first, each marked OVERDUE with the time it was "
                                     "due, how late it is and when it was set, then its subject and text as its author "
                                     "wrote them; weigh whether each is still wanted now.";
    for (std::size_t i = 0; i < n; ++i) {
        const ScheduledWake& w = *items[i].first;
        std::string late = duration_text(now_ms >= w.due_at_ms ? now_ms - w.due_at_ms : 0);
        // Minutes are enough to say how late it is.
        if (const auto cut = late.find_last_of("dhm"); cut != std::string::npos && late.back() == 's') late.resize(cut + 1);
        out += "\n\n" + (n == 1 ? std::string() : "[" + std::to_string(i + 1) + " of " + std::to_string(n) + "] ") +
               "OVERDUE: due " + utc_time(w.due_at_ms) + " (" + late + " ago; set " + utc_time(w.posted_at_ms) + ")" +
               (shown ? ", from " + w.author_ai + " (id " + w.id + ")\n\n" : std::string("\n")) + items[i].second;
    }
    return out;
}

}  // namespace

std::string overdue_prompt(const std::vector<std::pair<const ScheduledWake*, std::string>>& items, std::uint64_t now_ms) {
    return overdue_text(items, now_ms, false);
}

std::vector<std::string> shown_messages(const BusState& state, const std::vector<std::size_t>& batch,
                                        const std::vector<const ScheduledWake*>& overdue, std::uint64_t now_ms) {
    std::vector<std::string> out;
    if (!overdue.empty()) {
        // Of one author, that author's; of several, nexus's (each names its own below).
        const std::string& first = overdue.front()->author_ai;
        const bool one = std::all_of(overdue.begin(), overdue.end(),
                                     [&](const ScheduledWake* w) { return w->author_ai == first; });
        std::vector<std::pair<const ScheduledWake*, std::string>> items;
        for (const ScheduledWake* w : overdue) items.emplace_back(w, w->subject + "\n\n" + w->body);
        out.push_back("nexus/" + (one ? first : std::string("nexus")) + "\n" + overdue_text(items, now_ms, true));
    }
    for (std::size_t i = overdue.size(); i < batch.size(); ++i) {
        const BusMessage& m = state.messages[batch[i]];
        const std::string text = m.subject.empty() ? m.body : m.subject + "\n\n" + m.body;
        if (m.from_timer) {
            const ScheduledWake* wake = nullptr;
            for (const auto& w : state.wakes) {
                if (is_occurrence_of(m, w.id)) wake = &w;
            }
            std::string head;
            if (wake != nullptr && wake->every_ms > 0) {
                head = "Timer, due " + utc_time(occurrence_due(m)) + ", every " + duration_text(wake->every_ms) +
                       " (key " + wake->key + ")\n\n";
            } else if (wake != nullptr) {
                head = "Note, set for " + utc_time(occurrence_due(m)) + "\n\n";
            }
            out.push_back("nexus/" + m.from_ai + "\n" + head + text);
        } else if (m.upstream_id.empty()) {
            out.push_back("nexus/" + m.from_ai + "\n" + text);
        } else if (ascii_lower(m.from_ai) != ascii_lower(m.to_ai)) {
            out.push_back(m.from_ai + "\n" + m.body);
        }
    }
    return out;
}

std::string schedule_receipt_text(const ScheduledWake& w, std::string_view replaced_id) {
    const bool self = ascii_lower(w.author_ai) == ascii_lower(w.target_ai);
    const std::string to = self ? ", to yourself" : ", to " + (w.target_identity.empty() ? w.target_ai : w.target_identity);
    const std::string replaced = replaced_id.empty() ? std::string() : ", replacing " + std::string(replaced_id);
    if (w.every_ms > 0) {
        return "Scheduled timer " + w.id + " first at " + utc_time(w.due_at_ms) + ", then every " +
               duration_text(w.every_ms) + to + replaced + " (key " + w.key +
               "). Each arrives as a turn (never inside one); times missed while busy or down come as one. "
               "nexus_bus_status scheduled lists it; cancel with id " + w.id +
               " stops it for good, and the same key again replaces it.";
    }
    return "Scheduled " + w.id + " for " + utc_time(w.due_at_ms) + to +
           (replaced_id.empty() ? std::string() : replaced + " (key " + w.key + ")") +
           ". It arrives as a turn then (never inside one). nexus_bus_status scheduled lists it; cancel with id " +
           w.id + " takes it back.";
}

Status parse_wake_schedule(std::string_view at, std::string_view in, std::string_view every,
                           std::string_view key, std::uint64_t now_ms, WakeScheduleSpec& out) {
    out = WakeScheduleSpec{};
    if (!key.empty() && every.empty() && at.empty() && in.empty()) {
        return Status::Refused("key_requires_schedule", "A key names a timed message; give at, in or every with it.");
    }
    if (!every.empty() && key.empty()) {
        return Status::Refused("every_requires_key",
                               "A timer needs a key (a slug, such as daily-review), so that setting it again replaces "
                               "it rather than stacking a second one.");
    }
    if (!at.empty() && !in.empty()) return Status::Refused("bad_schedule", "Give at or in, not both.");
    if (!key.empty() && !wake_key_valid(key)) {
        return Status::Refused("bad_key",
                               "A wake's key is a slug: a-z, 0-9 and -, at most 64 characters, not starting with -.");
    }
    if (every.empty()) {
        Status err;
        const auto due = parse_single_wake_time(at, in, now_ms, err);
        if (!due) return err;
        out.due_at_ms = *due;
        out.every_ms = 0;
        return Status::Ok();
    }
    const auto period = parse_duration(every);
    if (!period || *period == 0) {
        return Status::Refused("bad_every", "Give `every` as a duration, such as 30m, 6h, 1d or 7d.");
    }
    if (*period < kMinEveryMs || *period > kMaxEveryMs) {
        return Status::Refused("every_out_of_range",
                               "A timer repeats every 5m at the least and every 30d at the most; " +
                                   std::string(every) + " is " + (*period < kMinEveryMs ? "shorter" : "longer") + ".");
    }
    // The default first firing is one interval ahead, with the same bounds as an explicit delay.
    if (at.empty() && in.empty()) in = every;
    Status err;
    const auto due = parse_single_wake_time(at, in, now_ms, err);
    if (!due) return err;
    out.due_at_ms = *due;
    out.every_ms = *period;
    return Status::Ok();
}

ScheduleReceipt schedule_wake(BusState& state, const ScheduleRequest& req, std::uint64_t now_ms,
                              BusFault fault) {
    ScheduleReceipt rc;
    auto fail = [&](Status st) {
        rc.status = std::move(st);
        return rc;
    };
    const auto* author = find_ai(state, req.author_ai);
    if (!author || author->removed) {
        return fail(Status::Refused("unknown_author", "author AI is unknown or removed", "use active AI"));
    }
    // A late tool call must not recreate a wake that the person's stop just cancelled.
    // Check the author inside the same store transaction that publishes the schedule.
    if (state.stopped.count(ascii_lower(author->name)) != 0) {
        return fail(Status::Refused("sender_stopped",
            "Send from a live nexus session, after its last turn and not while it is being stopped."));
    }
    // Target resolution (#1016 §3.6):
    // Bare peer AI resolves to its continuing session at FIRE time;
    // named session addresses resolve to permanent identity at SET time.
    const std::string_view raw_to = req.to.empty() ? std::string_view(author->name) : std::string_view(req.to);
    std::string target_identity;
    std::string target_ai;
    bool is_bare = false;

    std::string_view stripped = raw_to;
    if (stripped.size() >= 6 && ascii_lower(stripped.substr(0, 6)) == "nexus/") stripped.remove_prefix(6);
    const auto* direct_ai = bare_ai_address(raw_to) ? find_ai(state, stripped) : nullptr;
    if (direct_ai) {
        if (direct_ai->removed) {
            return fail(Status::Refused("removed_ai", "recipient AI '" + direct_ai->name + "' was removed",
                                        "choose an active AI"));
        }
        is_bare = true;
        target_ai = direct_ai->name;
    } else {
        const ResolvedTarget resolved = resolve_target(state, raw_to);
        if (!resolved.error.ok) {
            return fail(Status::Refused(resolved.error.code, "A timed message goes to yourself or to one AI of this nexus; " +
                                                                 std::string(stripped) +
                                                                 " is not one (nexus_bus_status who lists them)."));
        }
        if (resolved.kind == ResolvedTarget::Kind::OutsideBridge) {
            return fail(Status::Refused("scheduled_outside_unsupported",
                                        "A timed message goes to yourself or to one AI of this nexus; " +
                                            std::string(stripped) + " is not one (nexus_bus_status who lists them)."));
        }
        target_ai = resolved.ai_name;
        if (resolved.kind == ResolvedTarget::Kind::Session) {
            target_identity = session_identity(state, resolved.session_id);
        }
    }

    if (req.subject.empty() || !bus_subject_one_line(req.subject)) {
        return fail(Status::Refused("bad_text", "Give a single-line subject."));
    }
    WakeScheduleSpec sched;
    if (const Status st = parse_wake_schedule(req.at, req.in, req.every, req.key, now_ms, sched); !st.ok) {
        return fail(st);
    }
    if (!utf8_valid(req.subject) || !utf8_valid(req.body)) {
        return fail(Status::Refused("bad_text", "A timed message's text is UTF-8."));
    }
    if (utf8_chars(req.subject) + utf8_chars(req.body) > kMaxNoteChars) {
        return fail(Status::Refused("too_long", "A timed message is at most 4000 characters, subject and text."));
    }

    // A key names one wake of its author's; of a wake an AI sets for itself, one per session it comes back to, so
    // that two sessions of one AI keep their timers apart (v1 postWake's comesTo; AGENTS.md "Sessions").
    // As in v1 postWake, a self-wake comes back to its originating tab.
    // Its permanent identity also forwards to the continuing tab after archive.
    const auto owner = ascii_lower(author->name);
    const auto return_session = ascii_lower(target_ai) == owner ? req.from_session : 0;
    if (is_bare && return_session != 0) {
        target_identity = session_identity(state, return_session);
        is_bare = false;
    }
    const auto same_timer = [&](const ScheduledWake& w) {
        const auto existing_session = ascii_lower(w.target_ai) == owner ? w.author_session : 0;
        return !req.key.empty() && w.key == req.key && ascii_lower(w.author_ai) == owner &&
               existing_session == return_session;
    };

    std::string replaced_id;
    for (const auto& w : state.wakes) {
        if (same_timer(w) && !wake_spent(state, w)) {
            replaced_id = w.id;
            break;
        }
    }

    if (!replaced_id.empty() && fault != BusFault::StackScheduled) {
        (void)retract_undelivered_occurrences(state, replaced_id);
        state.wakes.erase_if([&](const ScheduledWake& w) { return w.id == replaced_id; });
    }

    ScheduledWake wk;
    wk.id = "nw-" + state.epoch + "-" + std::to_string(state.next_note_id++);
    wk.author_ai = author->name;
    wk.to_raw = std::string(raw_to);
    wk.target_identity = target_identity;
    wk.target_ai = target_ai;
    wk.target_is_bare_ai = is_bare;
    wk.author_session = req.from_session;
    wk.posted_at_ms = now_ms;
    wk.due_at_ms = sched.due_at_ms;
    wk.start_at_ms = sched.due_at_ms;
    wk.every_ms = sched.every_ms;
    wk.subject = req.subject;
    wk.body = req.body;
    wk.key = req.key;
    state.wakes.push_back(wk);

    rc.status = Status::Ok();
    rc.id = wk.id;
    rc.replaced_id = replaced_id;
    rc.due_at_ms = wk.due_at_ms;
    rc.every_ms = wk.every_ms;
    rc.summary = schedule_receipt_text(wk, fault != BusFault::StackScheduled ? std::string_view(replaced_id)
                                                                             : std::string_view());
    return rc;
}

Status cancel_wake(BusState& state, std::string_view actor_ai, std::string_view wake_id, std::string& summary_out) {
    const std::string low_actor = ascii_lower(actor_ai);
    const std::string not_yours = "No pending timed message " + std::string(wake_id) +
                                  " of yours: it was delivered, cancelled, or is not yours "
                                  "(nexus_bus_status scheduled lists yours).";
    for (auto it = state.wakes.begin(); it != state.wakes.end(); ++it) {
        if (it->id != wake_id) continue;
        if (wake_spent(state, *it)) break;
        if (ascii_lower(it->author_ai) != low_actor && ascii_lower(it->target_ai) != low_actor) {
            return Status::Refused("forbidden", not_yours, "cancel from author or target AI");
        }
        summary_out = "Cancelled " + it->id + ".";
        const std::string id = it->id;
        state.wakes.erase(it);
        (void)retract_undelivered_occurrences(state, id);
        return Status::Ok();
    }
    return Status::Refused("not_found", not_yours, "check scheduled wakes with scheduled");
}

std::vector<ScheduledWake> collect_due_wakes(const BusState& state, std::uint64_t now_ms) {
    std::vector<ScheduledWake> due;
    for (const auto& w : state.wakes) {
        if (w.due_at_ms <= now_ms && state.fired_occurrences.count(wake_occurrence_id(w)) == 0) due.push_back(w);
    }
    std::stable_sort(due.begin(), due.end(), [](const ScheduledWake& a, const ScheduledWake& b) {
        return a.due_at_ms < b.due_at_ms;
    });
    return due;
}

std::uint64_t waiting_until_ms(const BusState& state, std::string_view ai_name) {
    const std::string low = ascii_lower(ai_name);
    std::uint64_t earliest = 0;
    for (const auto& w : state.wakes) {
        if (w.every_ms != 0) continue; // repeating timers do not turn waiting pip on continuously
        if (wake_spent(state, w)) continue;
        if (ascii_lower(w.author_ai) == low && ascii_lower(w.target_ai) == low) {
            if (earliest == 0 || w.due_at_ms < earliest) earliest = w.due_at_ms;
        }
    }
    return earliest;
}

// The time a timer is listed at: while an occurrence of it waits to be given, that one's (v1 wakeDelivered moves a
// timer on only once a turn has taken it), though its cadence here has gone on.
static std::uint64_t listed_due_ms(const BusState& state, const ScheduledWake& w) {
    if (w.every_ms == 0) return w.due_at_ms;
    for (const auto& m : state.messages) {
        if (m.stage != MessageStage::Held && m.stage != MessageStage::Queued && m.stage != MessageStage::WakeFailed) continue;
        if (!is_occurrence_of(m, w.id)) continue;
        std::uint64_t due = 0;
        const char* end = m.id.data() + m.id.size();
        const auto r = std::from_chars(m.id.data() + w.id.size() + 1, end, due);
        if (r.ec == std::errc{} && r.ptr == end) return due;
    }
    return w.due_at_ms;
}

std::string format_scheduled_list(const BusState& state, std::string_view ai_name, std::uint64_t caller_session) {
    const std::string low = ascii_lower(ai_name);
    std::vector<std::pair<std::uint64_t, const ScheduledWake*>> mine;
    for (const auto& w : state.wakes) {
        if (ascii_lower(w.author_ai) != low && ascii_lower(w.target_ai) != low) continue;
        if (wake_spent(state, w)) continue;
        mine.emplace_back(listed_due_ms(state, w), &w);
    }
    if (mine.empty()) return "No timed messages pending.";
    std::stable_sort(mine.begin(), mine.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::string out = "Pending " + std::to_string(mine.size());
    for (const auto& [due, w] : mine) {
        const bool by_me = ascii_lower(w->author_ai) == low;
        const bool to_me = ascii_lower(w->target_ai) == low;
        const std::string target = w->target_identity.empty() ? w->target_ai : w->target_identity;
        out += "\n" + w->id + "  " + utc_time(due) + "  " +
               (by_me ? (to_me ? std::string("to yourself") : "to " + target) : "from " + w->author_ai);
        if (w->every_ms > 0) out += "  every " + duration_text(w->every_ms);
        if (!w->key.empty()) out += "  key " + w->key;
        if (caller_session != 0 && w->author_session != 0 && w->author_session != caller_session && by_me && to_me) {
            out += "  set in another session";
        }
        out += "  " + first_line_of(w->subject);
    }
    return out;
}

bool board_can_see(const BoardNote& note, std::string_view ai_name) {
    if (note.to_ai.empty()) return true;
    const std::string low = ascii_lower(ai_name);
    return ascii_lower(note.author_ai) == low || ascii_lower(note.to_ai) == low;
}

bool board_can_take(const BoardNote& note, std::string_view ai_name) {
    return board_can_see(note, ai_name);
}

BoardPostReceipt post_board_note(BusState& state, const BoardPostRequest& req, std::uint64_t now_ms) {
    BoardPostReceipt rc;
    auto fail = [&](Status st) { rc.status = std::move(st); return rc; };

    const auto* author = find_ai(state, req.author_ai);
    if (!author || author->removed) {
        return fail(Status::Refused("unknown_author", "posting AI is unknown or removed", "use an active AI"));
    }
    std::string target_ai;
    if (!req.to_ai.empty()) {
        const auto* target = find_ai(state, req.to_ai);
        if (!target || target->removed) {
            return fail(Status::Refused("unknown_recipient", "board note recipient '" + req.to_ai + "' is unknown or removed",
                                        "omit `to` for shared board or specify an active nexus AI"));
        }
        target_ai = target->name;
    }
    if (!utf8_valid(req.text) || req.text.empty()) {
        return fail(Status::Refused("bad_text", "board note text must be non-empty UTF-8", "provide UTF-8 text"));
    }
    if (utf8_chars(req.text) > kMaxNoteChars) {
        return fail(Status::Refused("too_long", "board note exceeds 4000 UTF-8 characters", "shorten text to <= 4000 chars"));
    }
    if (req.files.size() > kMaxFilesPerNote) {
        return fail(Status::Refused("too_many_files", "board note carries at most 20 attachments", "reduce file count"));
    }
    std::uint64_t total_bytes = 0;
    std::set<std::string> seen_names;
    for (const auto& f : req.files) {
        if (!valid_attachment_name(f.name)) {
            return fail(Status::Refused("bad_attachment_name", "invalid attachment filename '" + f.name + "'",
                                        "use plain filenames without paths"));
        }
        if (!seen_names.insert(ascii_lower(f.name)).second) {
            return fail(Status::Refused("duplicate_attachment", "duplicate attachment filename '" + f.name + "'",
                                        "give each attachment a unique filename"));
        }
        if (f.size_bytes > kMaxFileBytes) {
            return fail(Status::Refused("file_too_large", "attachment '" + f.name + "' exceeds 10 MiB limit",
                                        "keep each attachment <= 10 MiB"));
        }
        if (total_bytes + f.size_bytes > kMaxNoteBytes) {
            return fail(Status::Refused("attachments_too_large", "total attachment bytes exceed 50 MiB limit",
                                        "keep combined attachments <= 50 MiB"));
        }
        total_bytes += f.size_bytes;
    }

    BoardNote bn;
    bn.id = "nb-" + state.epoch + "-" + std::to_string(state.next_note_id++);
    bn.author_ai = author->name;
    bn.to_ai = target_ai;
    bn.posted_at_ms = now_ms;
    bn.text = req.text;
    bn.files = req.files;
    state.board.push_back(bn);

    rc.status = Status::Ok();
    rc.id = bn.id;
    return rc;
}

Status read_board_note(const BusState& state, std::string_view ai_name, std::string_view note_id,
                       BoardNote& out, std::string& formatted_out) {
    for (const auto& n : state.board) {
        if (n.id != note_id) continue;
        if (!board_can_see(n, ai_name)) {
            return Status::Refused("forbidden", "note '" + std::string(note_id) + "' is not visible to " + std::string(ai_name),
                                   "check notes visible on your board");
        }
        out = n;
        formatted_out = n.id + " by " + n.author_ai + " (" + utc_time(n.posted_at_ms) + ")";
        if (!n.to_ai.empty()) {
            formatted_out += (ascii_lower(n.to_ai) == ascii_lower(n.author_ai)) ? " [private]" : " [to " + n.to_ai + "]";
        }
        if (!n.taken_by.empty()) {
            formatted_out += " [taken by " + n.taken_by + " at " + utc_time(n.taken_at_ms) + "]";
        }
        formatted_out += "\n" + n.text;
        for (const auto& f : n.files) {
            formatted_out += "\nattachment: " + f.name + " (" + std::to_string(f.size_bytes) + " bytes)";
        }
        return Status::Ok();
    }
    return Status::Refused("not_found", "no board note '" + std::string(note_id) + "'", "list notes with board");
}

BoardTakeReceipt take_board_note(BusState& state, std::string_view ai_name, std::string_view note_id,
                                 std::uint64_t now_ms) {
    BoardTakeReceipt rc;
    const auto* ai = find_ai(state, ai_name);
    if (!ai || ai->removed) {
        rc.status = Status::Refused("unknown_ai", "taker AI is unknown or removed", "use an active AI");
        return rc;
    }
    for (std::size_t i = 0; i < state.board.size(); ++i) {
        const BoardNote& n = state.board[i];
        if (n.id != note_id) continue;
        if (!board_can_take(n, ai->name)) {
            rc.status = Status::Refused("forbidden", "cannot take note '" + std::string(note_id) + "'",
                                        "only shared notes or notes to/from you may be taken");
            return rc;
        }
        if (!n.taken_by.empty()) {
            rc.already_taken_by = n.taken_by;
            rc.already_taken_at_ms = n.taken_at_ms;
            rc.status = Status::Refused("already_taken",
                                        "already taken by " + n.taken_by + " at " + utc_time(n.taken_at_ms),
                                        "claim another open note from board");
            return rc;
        }
        BoardNote& taken = state.board.edit(i);
        taken.taken_by = ai->name;
        taken.taken_at_ms = now_ms;
        rc.status = Status::Ok();
        rc.note = taken;
        return rc;
    }
    rc.status = Status::Refused("not_found", "no board note '" + std::string(note_id) + "'", "list notes with board");
    return rc;
}

std::vector<BoardNote> drop_old_taken_notes(BusState& state, std::uint64_t now_ms) {
    const auto old = [&](const BoardNote& n) { return !n.taken_by.empty() && now_ms > n.taken_at_ms + kTakenKeptMs; };
    std::vector<BoardNote> out;
    std::copy_if(state.board.begin(), state.board.end(), std::back_inserter(out), old);
    if (!out.empty()) state.board.erase_if(old);
    return out;
}

std::vector<BoardNote> list_visible_board_notes(const BusState& state, std::string_view ai_name, bool include_taken) {
    std::vector<BoardNote> out;
    for (auto it = state.board.rbegin(); it != state.board.rend(); ++it) {
        if (!board_can_see(*it, ai_name)) continue;
        if (!include_taken && !it->taken_by.empty()) continue;
        out.push_back(*it);
        if (!include_taken && out.size() >= kBoardShown) break;
    }
    return out;
}

std::string format_board_text(const BusState& state, std::string_view ai_name, bool include_taken) {
    const std::string low = ascii_lower(ai_name);
    std::vector<const BoardNote*> shared, for_you, priv, posted_other;
    std::size_t total_open = 0;

    for (auto it = state.board.rbegin(); it != state.board.rend(); ++it) {
        const BoardNote& n = *it;
        if (!board_can_see(n, ai_name)) continue;
        if (!n.taken_by.empty() && !include_taken) continue;
        if (n.taken_by.empty()) ++total_open;
        // Select the newest visible open notes before grouping by audience.
        if (!include_taken && total_open > kBoardShown) continue;
        if (n.to_ai.empty()) shared.push_back(&n);
        else if (ascii_lower(n.to_ai) == low && ascii_lower(n.author_ai) == low) priv.push_back(&n);
        else if (ascii_lower(n.to_ai) == low) for_you.push_back(&n);
        else posted_other.push_back(&n);
    }

    std::size_t shown = 0;
    std::string out;
    auto emit_section = [&](const char* title, const std::vector<const BoardNote*>& vec) {
        if (vec.empty()) return;
        std::string sec;
        for (const auto* n : vec) {
            sec += "\n  " + n->id + "\t" + utc_time(n->posted_at_ms) + "\t" + n->author_ai;
            if (!n->to_ai.empty()) sec += " -> " + n->to_ai;
            if (!n->taken_by.empty()) sec += "\t[taken by " + n->taken_by + " at " + utc_time(n->taken_at_ms) + "]";
            if (!n->files.empty()) {
                sec += "\t[" + std::to_string(n->files.size()) + (n->files.size() == 1 ? " file]" : " files]");
            }
            sec += "\t" + first_line_preview(n->text);
            ++shown;
        }
        if (!sec.empty()) {
            if (!out.empty()) out += "\n";
            out += std::string(title) + ":" + sec;
        }
    };

    emit_section("Shared", shared);
    emit_section("For you", for_you);
    emit_section("Private", priv);
    emit_section("Posted by you for others", posted_other);
    if (out.empty()) return "Board is empty.";
    if (!include_taken && total_open > shown) {
        out += "\n(" + std::to_string(total_open - shown) + " more open notes not shown)";
    }
    return out;
}

} // namespace nexus::app::bus
