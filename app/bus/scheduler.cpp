#include "scheduler.h"

#include "addressing.h"

#include <algorithm>
#include <limits>
#include <set>

namespace nexus::app::bus {

namespace {

std::optional<std::uint64_t> parse_single_wake_time(std::string_view at, std::string_view in,
                                                  std::uint64_t now_ms, Status& err) {
    if (at.empty() == in.empty()) {
        err = Status::Refused("bad_schedule", "give exactly one of `at` (UTC) or `in` (duration)",
                              "pass at=\"YYYY-MM-DDTHH:MM:SSZ\" or in=\"30m\"");
        return std::nullopt;
    }
    std::uint64_t due = 0;
    if (!at.empty()) {
        const auto p = parse_utc(at);
        if (!p) {
            err = Status::Refused("bad_utc", "invalid UTC time '" + std::string(at) + "'",
                                  "use YYYY-MM-DDTHH:MM[:SS]Z");
            return std::nullopt;
        }
        due = *p;
    } else {
        const auto d = parse_duration(in);
        if (!d) {
            err = Status::Refused("bad_duration", "invalid duration '" + std::string(in) + "'",
                                  "use <n><s|m|h|d>, e.g. 40m or 1h30m");
            return std::nullopt;
        }
        if (*d > std::numeric_limits<std::uint64_t>::max() - now_ms) {
            err = Status::Refused("schedule_out_of_range", "wake exceeds the clock range",
                                  "choose a shorter delay");
            return std::nullopt;
        }
        due = now_ms + *d;
    }
    if (due <= now_ms || due - now_ms > kMaxWakeAheadMs) {
        err = Status::Refused("schedule_out_of_range", "wake must be strictly in the future and within 30 days",
                              "choose a time between now+1s and now+30d");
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

Status parse_wake_schedule(std::string_view at, std::string_view in, std::string_view every,
                           std::string_view key, std::uint64_t now_ms, WakeScheduleSpec& out) {
    out = WakeScheduleSpec{};
    if (!key.empty() && !wake_key_valid(key)) {
        return Status::Refused("bad_key", "wake key must be 1..64 chars of [a-z0-9-] not starting with '-'",
                               "use a slug such as ci-watch");
    }
    if (every.empty()) {
        if (!key.empty() && at.empty() && in.empty()) {
            return Status::Refused("key_requires_schedule", "wake `key` requires `at`, `in`, or `every`",
                                   "supply a due time or repeat interval");
        }
        Status err;
        const auto due = parse_single_wake_time(at, in, now_ms, err);
        if (!due) return err;
        out.due_at_ms = *due;
        out.every_ms = 0;
        return Status::Ok();
    }
    const auto period = parse_duration(every);
    if (!period) {
        return Status::Refused("bad_every", "invalid repeat duration '" + std::string(every) + "'",
                               "use e.g. 5m, 1h, 1d (between 5m and 30d)");
    }
    if (*period < kMinEveryMs || *period > kMaxEveryMs) {
        return Status::Refused("every_out_of_range",
                               "repeating timer `every` must be between 5m and 30d",
                               "choose a period >= 5m and <= 30d");
    }
    if (key.empty()) {
        return Status::Refused("every_requires_key",
                               "a repeating timer (`every`) requires a `key` slug so updates replace rather than stack",
                               "pass key=\"<slug>\"");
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
    if (!utf8_valid(req.subject) || !utf8_valid(req.body) || !bus_subject_one_line(req.subject)) {
        return fail(Status::Refused("bad_text", "scheduled subject must be one line and text must be valid UTF-8",
                                    "remove control characters from subject and ensure valid UTF-8"));
    }
    if (req.subject.empty() && req.body.empty()) {
        return fail(Status::Refused("empty_message", "scheduled wake requires subject or body", "provide text"));
    }
    if (utf8_chars(req.subject) + utf8_chars(req.body) > kMaxNoteChars) {
        return fail(Status::Refused("too_long", "scheduled wake exceeds 4000 characters combined",
                                    "shorten subject or body to <= 4000 characters"));
    }

    WakeScheduleSpec sched;
    if (const Status st = parse_wake_schedule(req.at, req.in, req.every, req.key, now_ms, sched); !st.ok) {
        return fail(st);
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
        if (!resolved.error.ok) return fail(resolved.error);
        if (resolved.kind == ResolvedTarget::Kind::OutsideBridge) {
            return fail(Status::Refused("scheduled_outside_unsupported",
                                        "timed messages only go to AIs/sessions inside this nexus",
                                        "address an active nexus AI or session"));
        }
        target_ai = resolved.ai_name;
        if (resolved.kind == ResolvedTarget::Kind::Session) {
            target_identity = session_identity(state, resolved.session_id);
        }
    }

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
    std::size_t existing_by_author = 0;
    for (const auto& w : state.wakes) {
        if (ascii_lower(w.author_ai) == owner) {
            if (same_timer(w) && replaced_id.empty()) {
                replaced_id = w.id;
            } else {
                ++existing_by_author;
            }
        }
    }
    if (existing_by_author >= kMaxOpenWakesPerAuthor) {
        return fail(Status::Refused("wake_limit", "author already has 50 pending scheduled wakes",
                                    "cancel old wakes or replace an existing key"));
    }

    if (!replaced_id.empty() && fault != BusFault::StackScheduled) {
        state.wakes.erase(std::remove_if(state.wakes.begin(), state.wakes.end(), same_timer), state.wakes.end());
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
    rc.summary = "scheduled " + wk.id + " for " + wk.target_ai + " at " + utc_time(wk.due_at_ms);
    if (wk.every_ms > 0) rc.summary += " (every " + duration_text(wk.every_ms) + ", key=" + wk.key + ")";
    if (!replaced_id.empty() && fault != BusFault::StackScheduled) {
        rc.summary += " (replaced " + replaced_id + ")";
    }
    return rc;
}

Status cancel_wake(BusState& state, std::string_view actor_ai, std::string_view wake_id, std::string& summary_out) {
    const std::string low_actor = ascii_lower(actor_ai);
    for (auto it = state.wakes.begin(); it != state.wakes.end(); ++it) {
        if (it->id != wake_id) continue;
        if (ascii_lower(it->author_ai) != low_actor && ascii_lower(it->target_ai) != low_actor) {
            return Status::Refused("forbidden", "only sender or recipient may cancel wake " + std::string(wake_id),
                                   "cancel from author or target AI");
        }
        summary_out = "cancelled " + it->id + " (was due " + utc_time(it->due_at_ms) + ")";
        state.wakes.erase(it);
        return Status::Ok();
    }
    return Status::Refused("not_found", "no pending wake named '" + std::string(wake_id) + "'",
                           "check scheduled wakes with scheduled");
}

std::vector<ScheduledWake> collect_due_wakes(const BusState& state, std::uint64_t now_ms) {
    std::vector<ScheduledWake> due;
    for (const auto& w : state.wakes) {
        if (w.due_at_ms <= now_ms) due.push_back(w);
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
        if (ascii_lower(w.author_ai) == low && ascii_lower(w.target_ai) == low) {
            if (earliest == 0 || w.due_at_ms < earliest) earliest = w.due_at_ms;
        }
    }
    return earliest;
}

std::string format_scheduled_list(const BusState& state, std::string_view ai_name, std::uint64_t caller_session) {
    const std::string low = ascii_lower(ai_name);
    std::vector<const ScheduledWake*> visible;
    for (const auto& w : state.wakes) {
        if (ascii_lower(w.author_ai) == low || ascii_lower(w.target_ai) == low) visible.push_back(&w);
    }
    if (visible.empty()) return "No timed messages pending.";
    std::stable_sort(visible.begin(), visible.end(), [](const ScheduledWake* a, const ScheduledWake* b) {
        return a->due_at_ms < b->due_at_ms;
    });

    std::string out = "Pending " + std::to_string(visible.size());
    for (const auto* wake : visible) {
        const auto& w = *wake;
        const bool authored = ascii_lower(w.author_ai) == low;
        const bool self = authored && ascii_lower(w.target_ai) == low;
        out += "\n" + w.id + "  " + utc_time(w.due_at_ms);
        if (self) out += "  to yourself";
        else if (authored) out += "  to " + w.target_ai;
        else out += "  from " + w.author_ai;
        if (!w.target_identity.empty()) out += "  " + w.target_identity;
        if (w.every_ms > 0) out += "  every " + duration_text(w.every_ms);
        if (!w.key.empty()) out += "  key " + w.key;
        if (self && caller_session != 0 && w.author_session != 0 && w.author_session != caller_session)
            out += "  set in another session";

        // Match the legacy 100-character preview without splitting a UTF-8 character.
        std::string_view subject(w.subject);
        subject = subject.substr(0, subject.find('\n'));
        const bool shorten = utf8_chars(subject) > 100;
        if (shorten) {
            std::size_t chars = 0;
            for (std::size_t i = 0; i < subject.size(); ++i) {
                if ((static_cast<unsigned char>(subject[i]) & 0xc0u) != 0x80u && ++chars > 97) {
                    subject = subject.substr(0, i);
                    break;
                }
            }
        }
        out += "  ";
        out.append(subject.data(), subject.size());
        if (shorten) out += "...";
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

    std::size_t open_count = 0;
    for (const auto& n : state.board) {
        if (n.taken_by.empty() && ascii_lower(n.author_ai) == ascii_lower(author->name)) ++open_count;
    }
    if (open_count >= kMaxOpenBoardPerAuthor) {
        return fail(Status::Refused("board_limit", "author already has 50 open board notes",
                                    "take old notes before posting new ones"));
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
    for (auto& n : state.board) {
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
        n.taken_by = ai->name;
        n.taken_at_ms = now_ms;
        rc.status = Status::Ok();
        rc.note = n;
        return rc;
    }
    rc.status = Status::Refused("not_found", "no board note '" + std::string(note_id) + "'", "list notes with board");
    return rc;
}

void drop_old_taken_notes(BusState& state, std::uint64_t now_ms) {
    state.board.erase(
        std::remove_if(state.board.begin(), state.board.end(),
                       [&](const BoardNote& n) {
                           return !n.taken_by.empty() && now_ms > n.taken_at_ms + kTakenKeptMs;
                       }),
        state.board.end());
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
