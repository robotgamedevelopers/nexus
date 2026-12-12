// The server's durable state (store.h): the sessions, the next session id and each client's applied counter, over one
// journal.

#include "store/store.h"

#include <algorithm>
#include <chrono>
#include <limits>

namespace nexus::store {

namespace {

// The entry kinds the unframed formats had: Person 0, AI 1, Notice 2. A later kind (Tool 3) comes only in a framed
// format, and a framed format may hold kinds this build does not know: they are kept as they are, and the server shows
// them as notices (server/durable.cpp).
constexpr std::uint8_t kUnframedKinds = 3;

void put_entry(Writer& w, const Entry& e) {
    Writer frame;
    frame.u8(e.kind);
    frame.u8(e.closed ? 1 : 0);
    frame.str(e.text);
    // When the entry was stored (at_ms) is the last field of each kind's tail: the fields before it are written, at
    // their defaults when unset, so that it stands after them (docs/formats.md, "An entry's time"). A reader from
    // before it counts it as skipped.
    const bool timed = e.at_ms != 0;
    if (e.account_email_end != 0 || e.detail_start != 0 || e.answer || e.compaction || (timed && e.kind == 2)) {
        // A notice's tail: where its highlighted email ends, then (when set) where its technical detail starts, then
        // (when set) a byte 1 saying it answers the person's own command, then (when set) a byte 1 saying it is a
        // compaction (docs/formats.md). A reader from before detail_start, answer or compaction takes what it knows
        // and counts the rest as skipped.
        frame.u32(e.account_email_end);
        if (e.detail_start != 0 || e.answer || e.compaction || timed) frame.u32(e.detail_start);
        if (e.answer || e.compaction || timed) frame.u8(e.answer ? 1 : 0);
        if (e.compaction || timed) frame.u8(e.compaction ? 1 : 0);
        if (timed) frame.u64(e.at_ms);
    } else if (e.kind == 5 && (!e.bus_prompt.empty() || e.peer || timed)) {
        // A bus message's tail: its original envelope, then (when set) a byte 1 saying it is peer talk.
        frame.str(e.bus_prompt);
        if (e.peer || timed) frame.u8(e.peer ? 1 : 0);
        if (timed) frame.u64(e.at_ms);
    } else if (e.kind == 1 && (e.continues || e.peer || timed)) {
        // An AI entry's tail: 1 when its text goes on the block before it (else 0), then (when set) a byte 1 saying it
        // is peer talk (docs/formats.md). A reader from before either counts what it does not know as skipped.
        frame.u8(e.continues ? 1 : 0);
        if (e.peer || timed) frame.u8(e.peer ? 1 : 0);
        if (timed) frame.u64(e.at_ms);
    } else if (e.kind == 3 && (e.peer || timed)) {
        // A tool line's tail: a byte 1 saying it is peer talk (docs/formats.md). A reader from before it counts the
        // byte as skipped.
        frame.u8(e.peer ? 1 : 0);
        if (timed) frame.u64(e.at_ms);
    } else if (e.kind == 0 && timed) {
        // The person's entry's tail: its time alone.
        frame.u64(e.at_ms);
    }
    w.bytes(frame.out());
}

// Older entry frames end at the text. Each kind owns its optional tail.
bool get_entry(Reader& r, Entry& e, std::uint64_t* skipped) {
    const Bytes frame = r.bytes();
    Reader in(frame);
    e.kind = in.u8();
    const std::uint8_t closed = in.u8();
    e.text = in.str();
    e.closed = closed == 1;
    if (e.kind == 2 && in.ok() && !in.done()) {
        e.account_email_end = in.u32();
        if (in.ok() && !in.done()) e.detail_start = in.u32();
        if (in.ok() && !in.done()) e.answer = in.u8() == 1;
        if (in.ok() && !in.done()) e.compaction = in.u8() == 1;
    } else if (e.kind == 5 && in.ok() && !in.done()) {
        e.bus_prompt = in.str();
        if (in.ok() && !in.done()) e.peer = in.u8() == 1;
    } else if (e.kind == 1 && in.ok() && !in.done()) {
        e.continues = in.u8() == 1;
        if (in.ok() && !in.done()) e.peer = in.u8() == 1;
    } else if (e.kind == 3 && in.ok() && !in.done()) {
        e.peer = in.u8() == 1;
    }
    // Its time, last of the tail of every kind that has one (put_entry).
    if (e.kind <= 3 || e.kind == 5) {
        if (in.ok() && !in.done()) e.at_ms = in.u64();
    }
    if (in.ok() && !in.done() && skipped != nullptr) {
        ++*skipped;
    }
    return in.ok() && closed <= 1;
}

// An entry of an unframed format, whose kinds are only the first three.
bool get_unframed_entry(Reader& r, Entry& e) {
    e.kind = r.u8();
    const std::uint8_t closed = r.u8();
    e.text = r.str();
    e.closed = closed == 1;
    return closed <= 1 && e.kind < kUnframedKinds;
}

void put_driver(Writer& w, const Driver& d) {
    w.u64(d.next_turn);
    w.u64(d.open_turn);
    w.str(d.session);
    w.u32(std::uint32_t(d.waiting.size()));
    for (const std::string& p : d.waiting) {
        w.str(p);
    }
}

void get_driver(Reader& r, Driver& d) {
    d.next_turn = r.u64();
    d.open_turn = r.u64();
    d.session = r.str();
    d.waiting.clear();
    std::uint32_t n = r.u32();
    for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
        d.waiting.push_back(r.str());
    }
}

void put_info(Writer& w, const Info& i) {
    w.str(i.ai_name);
    w.str(i.harness);
    w.str(i.account);
    w.str(i.model);
    w.str(i.effort);
}

void get_info(Reader& r, Info& i) {
    i.ai_name = r.str();
    i.harness = r.str();
    i.account = r.str();
    i.model = r.str();
    i.effort = r.str();
}

// What the framed formats append, at the end of a frame (store.h): a driver's summary flag and its session's directory,
// and an info's instance. A frame written before they were has none of them, and each reads as its default: no
// summary owed, the directory unknown (the driver resumes its session), and the AI's default instance.
void put_driver_tail(Writer& w, const Driver& d) {
    w.u8(d.summary ? 1 : 0);
    w.str(d.session_dir);
}

bool get_driver_tail(Reader& r, Driver& d) {
    d.summary = false;
    d.session_dir.clear();
    if (r.done()) {
        return true;
    }
    const std::uint8_t summary = r.u8();
    d.summary = summary == 1;
    d.session_dir = r.str();
    return summary <= 1;
}

void put_info_tail(Writer& w, const Info& i) {
    w.str(i.instance);
}

void get_info_tail(Reader& r, Info& i) {
    i.instance = r.done() ? std::string() : r.str();
}

// An optional tagged extension at the end of the driver record or session snapshot frame. A legacy ID has no
// recorded owner. Only an explicit empty owner identifies a session created by the accountless harness.
constexpr std::uint8_t kSessionAccount = 0xA1;

void put_session_account(Writer& w, const Driver& d) {
    if (d.session_account) {
        w.u8(kSessionAccount);
        w.str(*d.session_account);
    }
}

void get_session_account(Reader& r, Driver& d) {
    if (!r.done()) {
        Reader extension = r;
        if (extension.u8() == kSessionAccount) {
            d.session_account = extension.str();
            r = extension;
        }
    }
}

// Only interrupted turns have a checkpoint. Tagged tails keep previous snapshots and journal frames readable.
constexpr std::uint8_t kContinuation = 0xA3;

void put_continuation(Writer& w, const Driver& d) {
    if (d.continuation_prompt.empty()) {
        return;
    }
    w.u8(kContinuation);
    w.str(d.continuation_prompt);
    w.u32(std::uint32_t(d.exhausted_accounts.size()));
    for (const auto& account : d.exhausted_accounts) {
        w.str(account);
    }
    w.u8(d.model_limit_pending ? 1 : 0);
}

void get_continuation(Reader& r, Driver& d) {
    Reader extension = r;
    if (r.done() || extension.u8() != kContinuation) {
        return;
    }
    d.continuation_prompt = extension.str();
    const auto count = extension.u32();
    for (std::uint32_t i = 0; i < count && extension.ok(); ++i) {
        d.exhausted_accounts.push_back(extension.str());
    }
    d.model_limit_pending = extension.u8() != 0;
    r = extension;
}

// Optional trailing tag: the AI was working when the driver was committed. Last in a SetDriver change (after the
// continuation) and last in a session's snapshot frame (after the closed tag), so an older reader skips it as any
// trailing extension and loses nothing before it. Absent, it was not working (every older record).
constexpr std::uint8_t kWorking = 0xA6;

void put_working(Writer& w, const Driver& d) {
    if (d.working) {
        w.u8(kWorking);
    }
}

void get_working(Reader& r, Driver& d) {
    Reader extension = r;
    if (!r.done() && extension.u8() == kWorking) {
        d.working = true;
        r = extension;
    }
}

// Native goal provenance is independent of prompt text, including identical neighboring prompts.
constexpr std::uint8_t kGoalCommands = 0xA7;
constexpr std::uint8_t kQueuedGoals = 0xA8;
void put_goal_commands(Writer& w, const Driver& d) {
    if (d.waiting_goals.empty() && !d.goal_turn && d.queued_goals.empty()) return;
    w.u8(kGoalCommands);
    w.u8(d.goal_turn);
    w.u32(std::uint32_t(d.waiting_goals.size()));
    for (auto pos : d.waiting_goals) w.u32(std::uint32_t(pos));
    if (!d.queued_goals.empty()) {
        w.u8(kQueuedGoals);
        w.u32(std::uint32_t(d.queued_goals.size()));
        for (auto pos : d.queued_goals) w.u32(std::uint32_t(pos));
    }
}

bool get_goal_commands(Reader& r, Driver& d) {
    Reader extension = r;
    if (r.done() || extension.u8() != kGoalCommands) return true;
    const auto turn = extension.u8();
    const auto count = extension.u32();
    if (turn > 1 || count > d.waiting.size()) return false;
    d.goal_turn = turn != 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto pos = extension.u32();
        if (pos >= d.waiting.size() || (i && pos <= d.waiting_goals.back())) return false;
        d.waiting_goals.push_back(pos);
    }
    r = extension;
    if (!r.ok() || extension.done() || extension.u8() != kQueuedGoals) return r.ok();
    const auto queued = extension.u32();
    for (std::uint32_t i = 0; i < queued && extension.ok(); ++i) {
        const auto pos = extension.u32();
        if (i && pos <= d.queued_goals.back()) return false;
        d.queued_goals.push_back(pos);
    }
    r = extension;
    return r.ok();
}

// Optional framed tail, last in a SetDriver change and last in a session's snapshot frame (after the clean tag): the ids
// of the Nexus AIs' messages written in the open turn (sync::DriverState::turnMail), in the record that opened it or
// wrote into it. Old readers skip it; no tag, none.
constexpr std::uint8_t kTurnMail = 0xAA;
void put_turn_mail(Writer& w, const Driver& d) {
    if (d.turn_mail.empty()) return;
    w.u8(kTurnMail);
    w.u32(std::uint32_t(d.turn_mail.size()));
    for (const auto& id : d.turn_mail) w.str(id);
}
void get_turn_mail(Reader& r, Driver& d) {
    Reader extension = r;
    if (r.done() || extension.u8() != kTurnMail) return;
    const auto count = extension.u32();
    for (std::uint32_t i = 0; i < count && extension.ok(); ++i) d.turn_mail.push_back(extension.str());
    r = extension;
}

// Optional trailing tag. Older records and snapshots retain their named account as a pin.
constexpr std::uint8_t kAutoAccount = 0xA2;

void put_auto_account(Writer& w, const Info& info) {
    if (info.auto_account)
        w.u8(kAutoAccount);
}

void get_auto_account(Reader& r, Info& info) {
    Reader extension = r;
    if (!r.done() && extension.u8() == kAutoAccount) {
        info.auto_account = true;
        r = extension;
    }
}

// Optional framed tail: old readers skip it, old records mean no goal.
constexpr std::uint8_t kSessionGoal = 0xA4;
void put_goal(Writer& w, const Info& info) {
    if (info.goal.empty()) return;
    w.u8(kSessionGoal);
    w.str(info.goal);
    w.u64(info.goal_next_ms);
}
void get_goal(Reader& r, Info& info) {
    Reader extension = r;
    if (!r.done() && extension.u8() == kSessionGoal) {
        info.goal = extension.str();
        info.goal_next_ms = extension.u64();
        r = extension;
    }
}

// Optional trailing tag, after every other: the session is closed (store.h). Old readers skip it; no tag, still open.
constexpr std::uint8_t kSessionClosed = 0xA5;
void put_closed(Writer& w, const Info& info) {
    if (info.closed) w.u8(kSessionClosed);
}
void get_closed(Reader& r, Info& info) {
    Reader extension = r;
    if (!r.done() && extension.u8() == kSessionClosed) {
        info.closed = true;
        r = extension;
    }
}

// Optional framed tail, after every other in a SetInfo change and at the end of a session's snapshot frame: the
// session's names (the person's, the harness's, the first prompt's). Old readers skip it; no tag, no names.
constexpr std::uint8_t kSessionNames = 0xA9;
void put_names(Writer& w, const Info& info) {
    if (info.name.empty() && info.harness_name.empty() && info.prompt_name.empty()) return;
    w.u8(kSessionNames);
    w.str(info.name);
    w.str(info.harness_name);
    w.str(info.prompt_name);
}
void get_names(Reader& r, Info& info) {
    Reader extension = r;
    if (!r.done() && extension.u8() == kSessionNames) {
        info.name = extension.str();
        info.harness_name = extension.str();
        info.prompt_name = extension.str();
        r = extension;
    }
}

// Optional trailing tag, last of a SetDriver change and of a session's snapshot frame but for the archive's 0xAC (after
// 0xAA): what became of the session's last driver's work, owed to the AI until its driver confirms it received it. The driver-alive flag
// (u8), the lines (u32 count, each str), the notice's id (u64), the turn that carried it (u64, 0: not yet written) and
// why it is sent again (u8: 0 not, 1 a restart, 2 its driver ended), then newer evidence about its lines seen while
// it was in flight (u32 count, each str). Absent: no driver alive, nothing owed, no notice
// ever (every older record). Older readers skip it.
constexpr std::uint8_t kEndedWork = 0xAE;
void put_ended_work(Writer& w, const Driver& d) {
    if (d.ended_work.empty() && !d.driver_live && d.ended_work_id == 0 && d.ended_work_later.empty()) return;
    w.u8(kEndedWork);
    w.u8(d.driver_live ? 1 : 0);
    w.u32(std::uint32_t(d.ended_work.size()));
    for (const auto& line : d.ended_work) w.str(line);
    w.u64(d.ended_work_id);
    w.u64(d.ended_work_turn);
    w.u8(d.ended_work_repeat);
    w.u32(std::uint32_t(d.ended_work_later.size()));
    for (const auto& line : d.ended_work_later) w.str(line);
}
bool get_ended_work(Reader& r, Driver& d) {
    Reader extension = r;
    if (r.done() || extension.u8() != kEndedWork) return true;
    const auto live = extension.u8();
    if (live > 1) return false;
    d.driver_live = live != 0;
    const auto count = extension.u32();
    for (std::uint32_t i = 0; i < count && extension.ok(); ++i) d.ended_work.push_back(extension.str());
    d.ended_work_id = extension.u64();
    d.ended_work_turn = extension.u64();
    d.ended_work_repeat = extension.u8();
    if (d.ended_work_repeat > 2) return false;
    const auto later = extension.u32();
    for (std::uint32_t i = 0; i < later && extension.ok(); ++i) d.ended_work_later.push_back(extension.str());
    r = extension;
    return r.ok();
}

// Optional trailing tag, after the names in a SetInfo change and at the end of a session's snapshot frame: the session
// is clean (0xAB, no payload). Old readers skip it; no tag, not clean: an older session reads dirty, so Command-W asks.
constexpr std::uint8_t kSessionClean = 0xAB;
void put_clean(Writer& w, const Info& info) {
    if (info.clean) w.u8(kSessionClean);
}
void get_clean(Reader& r, Info& info) {
    Reader extension = r;
    if (!r.done() && extension.u8() == kSessionClean) {
        info.clean = true;
        r = extension;
    }
}

// Optional trailing tag, after every other in a SetInfo change and at the end of a session's snapshot frame (after the
// names and the clean tag 0xAB, which a build from before this one reads in that order): the session was archived
// (Command-W), not closed for good, and may be loaded (Command-L); u64 when, in ms of the server's wall clock (0: not
// known). It rides only with the closed tag 0xA5, so an older reader, which skips
// it, reads the session as closed and writes it no more; this build reads the pair as archived. A load writes the
// info with neither (store.h, docs/formats.md "Archived sessions").
constexpr std::uint8_t kSessionArchived = 0xAC;
void put_archived(Writer& w, const Info& info) {
    if (!info.closed || !info.archived) return;
    w.u8(kSessionArchived);
    w.u64(info.archived_ms);
}
void get_archived(Reader& r, Info& info) {
    Reader extension = r;
    if (!r.done() && extension.u8() == kSessionArchived) {
        info.archived_ms = extension.u64();
        info.archived = info.closed;   // without the closed tag it means nothing: the session is open
        if (!info.archived) info.archived_ms = 0;
        r = extension;
    }
}

// Whether an append of an entry of this kind (the store's own numbers, sync::EntryKind) leaves a session clean: an AI's
// entry (1), a notice (2) and a tool's (3), which the person typed none of (Glenn, 2026-12-05: "when I cmd-w on a
// session, "Let's begin" is marking it dirty, and it shouldn't :)"; Command-N's opening prompt keeps no entry, and the
// AI's answer to it is no work of the person's). The person's prompt (0), a cleared context (4), a bus message (5), and
// any kind this store does not know, make it dirty.
constexpr bool keepsClean(std::uint8_t kind) {
    return kind == 1 || kind == 2 || kind == 3;
}

// A change's fields: an append's entry, an enqueue's prompt, a driver, an info; a dequeue has none.
void put_change(Writer& w, const Change& c) {
    if (c.kind == Change::Kind::Append) {
        put_entry(w, c.entry);
    } else if (c.kind == Change::Kind::Enqueue) {
        w.str(c.prompt);
    } else if (c.kind == Change::Kind::SetDriver) {
        put_driver(w, c.driver);
        put_driver_tail(w, c.driver);
        put_session_account(w, c.driver);
        put_continuation(w, c.driver);
        put_working(w, c.driver);
        put_goal_commands(w, c.driver);
        put_turn_mail(w, c.driver);
        put_ended_work(w, c.driver);
    } else if (c.kind == Change::Kind::SetInfo) {
        put_info(w, c.info);
        put_info_tail(w, c.info);
        put_auto_account(w, c.info);
        put_goal(w, c.info);
        put_closed(w, c.info);
        put_names(w, c.info);
        put_clean(w, c.info);
        put_archived(w, c.info);
    }
}

Bytes encode_record(std::uint64_t session, std::span<const Change> changes, const std::string& client,
                    std::uint64_t num) {
    Writer w;
    w.u8(kRecordFormat);
    w.u8(kRecordReader);
    w.u64(session);
    w.u32(std::uint32_t(changes.size()));
    for (const Change& c : changes) {
        w.u8(std::uint8_t(c.kind));
        Writer frame;
        put_change(frame, c);
        w.bytes(frame.out());
    }
    w.str(client);
    w.u64(num);
    return std::move(w.out());
}

Status unreadable(const std::string& dir, const std::string& what, const std::string& why = std::string()) {
    return Status::failed("store " + dir + ": " + what + (why.empty() ? std::string() : " (" + why + ")") +
                          " is not one this store writes (a newer nexus-server's, or damaged after its checksum was "
                          "taken); run the nexus-server that wrote it, or move " + dir + " aside to start empty");
}

// A framed record or snapshot that declares it needs a reader of a format this build does not know.
Status tooNew(const std::string& dir, const std::string& what, unsigned format, unsigned reader, unsigned ours) {
    return Status::failed("store " + dir + ": " + what + " is in format " + std::to_string(format) + ", which only a "
                          "nexus-server that reads format " + std::to_string(reader) + " or later can read, and this "
                          "one reads up to " + std::to_string(ours) + "; run the newer nexus-server that wrote it");
}

} // namespace

Store::Store(Fs& fs, std::string dir, const StoreOptions& options)
    : dir_(std::move(dir)), options_(options), journal_(fs, dir_) {
    if (options_.test_max_payload != 0) {
        journal_.test_max_payload(options_.test_max_payload);
    }
}

Status Store::open(Fs& fs, const std::string& dir, const StoreOptions& options, std::unique_ptr<Store>& out,
                   OpenReport* report) {
    std::unique_ptr<Store> s(new Store(fs, dir, options));
    // The lock, on the directory itself, before anything in it is read or written (the directory made first if it is
    // not there: a make_dir changes nothing a store holds). From here on the directory is the hold's, not its name's.
    Status st = fs.make_dir(dir);
    if (!st.is_ok()) {
        return st;
    }
    if (options.inherited_lock >= 0) {
        st = fs.adopt_lock(dir, options.inherited_lock, s->lock_);
        if (!st.is_ok()) {
            return Status::failed("store " + dir + ": its lock was not taken back from the exec: " + st.message());
        }
    } else if (!options.test_unlocked) {
        st = fs.lock(dir, LockMode::Exclusive, s->lock_);
        if (st.code() == Status::Code::Busy) {
            return Status::busy("store " + dir + " is open in another process, which holds its lock (on the directory "
                                "itself): " + st.message());
        }
        if (!st.is_ok()) {
            return Status::failed("store " + dir + ": its lock cannot be taken: " + st.message());
        }
    }
    Journal::Recovery rec;
    st = s->journal_.open(rec);
    if (!st.is_ok()) {
        return st;
    }
    if (rec.snapshot_seq > 0 && !(st = s->replay_snapshot(rec.snapshot)).is_ok()) {
        return st;
    }
    for (std::size_t i = 0; i < rec.records.size(); ++i) {
        if (!(st = s->replay_record(rec.records[i], rec.snapshot_seq + i + 1)).is_ok()) {
            return st;
        }
    }
    // An older format, migrated as it was read: written in this one before any step, so that nothing later depends on
    // reading the older one again.
    // A migration that cannot be written (Refused: nothing changed on disk) leaves the store readable as it is and
    // takes no steps (read_only_): its next open reads the older format again.
    if (s->legacy_read_) {
        st = s->compact_journal();
        if (st.code() == Status::Code::Refused) {
            s->read_only_ = "its AI tabs were read as sessions, but they cannot be written in the sessions format (" +
                st.message() + "), so the store is open to read only";
        } else if (!st.is_ok()) {
            return Status::failed("store " + dir + ": its AI tabs were read as sessions, but writing them in the "
                                  "sessions format failed (" + st.message() + "); the store is as it was, so run "
                                  "nexus-server again once the disk takes writes");
        } else {
            s->legacy_.clear();
        }
    }
    if (report != nullptr) {
        report->fresh = s->journal_.last_seq() == 0;
        report->records = rec.records.size();
        report->cut_bytes = rec.cut_bytes;
        report->aside = rec.aside;
        report->aside_records = rec.aside_records;
        report->aside_last = rec.aside_last;
        report->from_snapshot = rec.from_snapshot;
        report->migrated = s->migrated_;
        report->skipped = s->skipped_;
    }
    out = std::move(s);
    return Status::ok();
}

namespace {

Status copy_under_shared_lock(Fs& fs, const std::string& dir, MemFs& copy,
                              const std::function<std::uint64_t()>& now_ms) {
    std::function<std::uint64_t()> now = now_ms;
    if (!now) {
        now = [] {
            return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        };
    }
    std::vector<std::string> names;
    Status st = fs.list(dir, names);
    if (st.code() == Status::Code::NotFound) {
        return Status::not_found("no store in " + dir);
    }
    if (!st.is_ok()) {
        return st;
    }
    std::unique_ptr<FileLock> lock;
    st = fs.lock(dir, LockMode::Shared, lock);
    if (st.code() == Status::Code::Busy) {
        return Status::busy("store " + dir + " is open in a running nexus-server, which holds its lock; it is not "
                            "read while a server writes it (`nexus-server stop` stops the server)");
    }
    if (st.code() == Status::Code::Refused) {
        return Status::busy("store " + dir + " has a nexus-server starting on it (it waits for the store's lock, and "
                            "a reader gives way to it), so it was not read; try again once the server serves, or "
                            "after `nexus-server stop`");
    }
    if (!st.is_ok()) {
        return Status::failed("store " + dir + ": its lock cannot be taken: " + st.message());
    }
    const std::uint64_t start = now();
    if (!(st = copy.make_dir(dir)).is_ok()) {
        return st;
    }
    const Status late = Status::failed("store " + dir + ": its copy took longer than " +
                                       std::to_string(kReaderCopyLimitMs) + " ms under its shared lock, so it was "
                                       "given up and the lock let go, so that no starting server waits on this "
                                       "reader; nothing was read (check the disk, then try again)");
    for (const char* name : {"log", "snapshot", "snapshot.tmp", "log.new"}) {
        const std::string path = dir + "/" + name;
        std::uint64_t size = 0;
        st = fs.size(path, size);
        if (st.code() == Status::Code::NotFound) {
            continue;
        }
        if (!st.is_ok() || !(st = copy.create(path)).is_ok()) {
            return st;
        }
        for (std::uint64_t off = 0; off < size;) {
            if (now() - start > kReaderCopyLimitMs) {
                return late;
            }
            Bytes bytes;
            if (!(st = fs.read(path, off, kReaderChunkBytes, bytes)).is_ok()) {
                return st;
            }
            if (bytes.empty()) {
                break;
            }
            if (!(st = copy.append(path, bytes)).is_ok()) {
                return st;
            }
            off += bytes.size();
        }
        if (now() - start > kReaderCopyLimitMs) {
            return late;
        }
        if (!(st = copy.sync(path)).is_ok()) {
            return st;
        }
    }
    return copy.sync_dir(dir);
}

} // namespace

Status Store::inspect(Fs& fs, const std::string& dir, MemFs& copy, std::unique_ptr<Store>& out, OpenReport* report,
                      const std::function<std::uint64_t()>& now_ms) {
    const Status st = copy_under_shared_lock(fs, dir, copy, now_ms);
    if (!st.is_ok()) {
        return st;
    }
    return open(copy, dir, StoreOptions{}, out, report);
}

Status Store::inspect_readers(Fs& fs, const std::string& dir, StoreReaders& out,
                              const std::function<std::uint64_t()>& now_ms) {
    out = StoreReaders{};
    MemFs copy;
    Status st = copy_under_shared_lock(fs, dir, copy, now_ms);
    if (st.code() == Status::Code::NotFound) {
        return Status::ok();
    }
    if (!st.is_ok()) {
        return st;
    }
    Journal j(copy, dir);
    Journal::Recovery rec;
    st = j.open(rec);
    if (!st.is_ok()) {
        return st;
    }
    if (rec.snapshot_seq > 0) {
        if (rec.snapshot.empty() || rec.snapshot[0] == 0) {
            return unreadable(dir, "its snapshot");
        }
        const std::uint8_t fmt = rec.snapshot[0];
        if (fmt >= 4 && rec.snapshot.size() < 2) {
            return unreadable(dir, "its snapshot");
        }
        out.snapshot_reader = fmt >= 4 ? rec.snapshot[1] : fmt;
        if (out.snapshot_reader == 0 || out.snapshot_reader > fmt) {
            return unreadable(dir, "its snapshot");
        }
        out.snapshot_seq = rec.snapshot_seq;
        out.exists = true;
    }
    for (std::size_t i = 0; i < rec.records.size(); ++i) {
        const Bytes& r = rec.records[i];
        const std::uint64_t seq = rec.snapshot_seq + i + 1;
        const std::string what = "record " + std::to_string(seq) + " of its journal";
        if (r.empty() || r[0] == 0) {
            return unreadable(dir, what);
        }
        const std::uint8_t fmt = r[0];
        if (fmt >= 3 && r.size() < 2) {
            return unreadable(dir, what);
        }
        const std::uint32_t reader = fmt >= 3 ? r[1] : fmt;
        if (reader == 0 || reader > fmt) {
            return unreadable(dir, what);
        }
        out.exists = true;
        if (reader > out.record_reader) {
            out.record_reader = reader;
            out.record_seq = seq;
        }
    }
    return Status::ok();
}

const Session* Store::session(std::uint64_t id) const {
    auto it = sessions_.find(id);
    return it == sessions_.end() ? nullptr : &it->second;
}

std::uint64_t Store::applied(const std::string& client) const {
    auto it = applied_.find(client);
    return it == applied_.end() ? 0 : it->second;
}

std::vector<std::pair<std::string, std::uint64_t>> Store::applied_from(const std::string& prefix) const {
    std::vector<std::pair<std::string, std::uint64_t>> out;
    for (auto it = applied_.lower_bound(prefix); it != applied_.end() && it->first.starts_with(prefix); ++it)
        out.emplace_back(it->first, it->second);
    return out;
}

void Store::apply(std::uint64_t session, std::span<const Change> changes, const std::string& client,
                  std::uint64_t num) {
    if (!changes.empty()) {
        const bool made = sessions_.find(session) == sessions_.end();
        if (made) {
            // refusal() let it be made only as the next. Past the highest id the next stays there: a session at it
            // (made by an older server) is read, and no session is made after it (commit).
            if (session != std::numeric_limits<std::uint64_t>::max()) {
                next_session_ = session + 1;
            }
        }
        Session& t = sessions_[session];
        bool dirtied = false;
        for (std::size_t i = 0; i < changes.size(); ++i) {
            const Change& c = changes[i];
            if (c.kind == Change::Kind::Append) {
                t.transcript.push_back(c.entry);
                dirtied = dirtied || !keepsClean(c.entry.kind);
            } else if (c.kind == Change::Kind::Enqueue) {
                t.queue.push_back(c.prompt);
                dirtied = true;
            } else if (c.kind == Change::Kind::Dequeue) {
                t.queue.erase(t.queue.begin());     // commit and replay refuse a dequeue from an empty queue
            } else if (c.kind == Change::Kind::SetInfo) {
                // Clean is the store's to keep (store.h Info::clean): set only by the info that makes the session.
                const bool clean = made && i == 0 ? c.info.clean : t.info.clean;
                t.info = c.info;
                t.info.clean = clean;
            } else {
                t.driver = c.driver;
            }
        }
        if (dirtied || t.info.closed) {
            t.info.clean = false;
        }
    }
    if (!client.empty()) {
        applied_[client] = num;
    }
}

// Why a step of `changes` to `session` cannot be taken, or empty when it can: a session neither held nor made by the
// step as the next, or a dequeue that finds the queue empty at its point of the step.
std::string Store::refusal(std::uint64_t session, std::span<const Change> changes) const {
    if (changes.empty()) {
        return session == 0 ? std::string() : "a step with no change names session " + std::to_string(session);
    }
    if (session == 0) {
        return "a change names no session";
    }
    const Session* t = this->session(session);
    if (t == nullptr && session != next_session_) {
        return "session " + std::to_string(session) + " is not held, and the next one made is " +
            std::to_string(next_session_);
    }
    if (t == nullptr && changes.front().kind != Change::Kind::SetInfo) {
        return "session " + std::to_string(session) + " is not held, and the step does not make it";
    }
    std::size_t queued = t == nullptr ? 0 : t->queue.size();
    for (const Change& c : changes) {
        if (c.kind == Change::Kind::Enqueue) {
            ++queued;
        } else if (c.kind == Change::Kind::Dequeue) {
            if (queued == 0) {
                return "session " + std::to_string(session) + ": a dequeue from a queue with nothing left in it";
            }
            --queued;
        } else if (c.kind == Change::Kind::SetDriver && !c.driver.queued_goals.empty() &&
                   c.driver.queued_goals.back() >= queued) {
            return "a native goal position lies outside the held queue";
        }
    }
    return std::string();
}

Status Store::commit(std::uint64_t session, std::span<const Change> changes, const std::string& client,
                     std::uint64_t num) {
    if (failed_ || journal_.failed()) {
        return Status::failed("store " + dir_ + ": an earlier write or sync failed" +
                              (cause_.empty() ? std::string() : " (" + cause_ + ")") + ", so what is on disk is "
                              "unknown; restart the server to reopen the store from what is durable");
    }
    if (changes.empty() && client.empty()) {
        return Status::refused("store " + dir_ + ": a step with no change and no client changes nothing");
    }
    const std::string refused = refusal(session, changes);
    if (!refused.empty()) {
        return Status::refused("store " + dir_ + ": " + refused);
    }
    // A client's counter never wraps: past the highest number its next action would be 0.
    if (!read_only_.empty()) {
        return Status::refused("store " + dir_ + ": " + read_only_);
    }
    // Ids never wrap: a session made takes the next id to one past it, and past the highest that is 0, which no open
    // reads back. Checked here, on the steps this server takes, never on replay: a record an older server wrote is
    // read as it is (refusal() is the rule both share).
    if (!changes.empty() && session == std::numeric_limits<std::uint64_t>::max() && this->session(session) == nullptr) {
        return Status::refused("store " + dir_ + ": session " + std::to_string(session) + " is the highest session "
                               "id, so it is not made: no session can be made after it");
    }
    if (!client.empty() && applied(client) == std::numeric_limits<std::uint64_t>::max()) {
        return Status::refused("store " + dir_ + ": client " + client + " has applied up to " +
                               std::to_string(applied(client)) + ", the highest action number, so it can take no "
                               "more actions");
    }
    if (!client.empty() && num != applied(client) + 1) {
        return Status::refused("store " + dir_ + ": client " + client + " has applied up to " +
                               std::to_string(applied(client)) + ", so its next action is " +
                               std::to_string(applied(client) + 1) + ", not " + std::to_string(num));
    }
    Status s = journal_.append(encode_record(session, changes, client, num));
    // Refused (the highest record number, a record too long): nothing was kept or written, and the store goes on.
    if (s.code() == Status::Code::Refused) {
        return s;
    }
    if (s.is_ok() && !batching_) {
        s = held_alive();
    }
    if (s.is_ok() && !batching_) {
        s = journal_.sync();
    }
    if (!s.is_ok()) {
        failed_ = true;
        cause_ = s.message();
        return s;
    }
    apply(session, changes, client, num);
    if (batching_) {
        return Status::ok();    // durable, and compacted if need be, at flush()
    }
    // The step is durable whatever compaction does: a failure here only stops later steps.
    compact_if_due();
    return Status::ok();
}

Status Store::flush() {
    batching_ = false;
    if (failed_ || journal_.failed()) {
        return Status::failed("store " + dir_ + ": an earlier write or sync failed" +
                              (cause_.empty() ? std::string() : " (" + cause_ + ")") + ", so what is on disk is "
                              "unknown; restart the server to reopen the store from what is durable");
    }
    // The directory still named (one fstat per batch), then SyncFile("log") once, for every record the batch appended (a
    // no-op when it appended none).
    Status s = held_alive();
    if (s.is_ok()) {
        s = journal_.sync();
    }
    if (!s.is_ok()) {
        failed_ = true;
        cause_ = s.message();
        return s;
    }
    // The batch is durable whatever compaction does: a failure here only stops later steps.
    compact_if_due();
    return Status::ok();
}

// A compaction once the log is past compact_bytes. Refused (a snapshot too long for its format): nothing changed on
// disk, so the store goes on with the log as it is, says so once (take_note), and tries again only once the log has
// grown by another compact_bytes. Failed: what is on disk is unknown, and every later step is refused.
void Store::compact_if_due() {
    if (journal_.log_bytes() <= std::max(options_.compact_bytes, compact_at_)) {
        return;
    }
    const Status s = compact_journal();
    if (s.code() == Status::Code::Refused) {
        compact_at_ = journal_.log_bytes() + options_.compact_bytes;
        note_ = s.message();
    } else if (!s.is_ok()) {
        failed_ = true;
        cause_ = "compacting the log: " + s.message();
    } else {
        compact_at_ = 0;
    }
}

// The store's snapshot, written by compaction; Refused, nothing changed, when a snapshot cannot hold the store: with a
// session at the highest id its next id would be 0, which no open reads back, so the log keeps every step instead.
Status Store::compact_journal() {
    if (sessions_.count(std::numeric_limits<std::uint64_t>::max()) != 0) {
        return Status::refused("store " + dir_ + ": it holds session " + std::to_string(std::numeric_limits<std::uint64_t>::max()) + ", the "
                               "highest session id, which a snapshot cannot hold, so the log is not compacted; the "
                               "snapshot and the log stay as they are, readable");
    }
    return journal_.compact(encode_snapshot());
}

// The session an older format's AI tab became; with `make`, a tab not seen before becomes the next session. Ids never
// wrap: a tab past the highest id gets 0 (no id is left; the caller refuses the record).
std::uint64_t Store::legacy_session(const std::string& tab, bool make) {
    auto it = legacy_.find(tab);
    if (it != legacy_.end()) {
        return it->second;
    }
    if (!make) {
        return 0;
    }
    if (next_session_ == std::numeric_limits<std::uint64_t>::max() && sessions_.count(next_session_) != 0) {
        return 0;
    }
    const std::uint64_t id = next_session_;
    if (next_session_ != std::numeric_limits<std::uint64_t>::max()) {
        ++next_session_;
    }
    Session& s = sessions_[id];
    s.info.ai_name = tab;
    s.info.harness = options_.legacy_harness;
    legacy_[tab] = id;
    ++migrated_;
    return id;
}

Status Store::replay_record(std::span<const std::uint8_t> rec, std::uint64_t seq) {
    const std::string what = "record " + std::to_string(seq) + " of its journal";
    Reader r(rec);
    const std::uint8_t format = r.u8();
    if (format == 0) {
        return unreadable(dir_, what);
    }
    const bool framed = format >= 3;
    if (framed) {
        // A framed format names the oldest one its reader must know: a later one this build can read says so.
        const std::uint8_t reader = r.u8();
        if (reader > options_.max_record_reader) {
            return tooNew(dir_, what, format, reader, options_.max_record_reader);
        }
    }
    std::uint64_t session = 0;
    std::string tab;
    if (format >= 2) {
        session = r.u64();
    } else {
        tab = r.str();
    }
    std::uint32_t n = r.u32();
    std::uint32_t skipped_changes = 0;
    std::vector<Change> changes;
    for (std::uint32_t i = 0; i < n && r.ok(); ++i) {
        Change c;
        const std::uint8_t kind = r.u8();
        Bytes frame;
        if (framed) {
            frame = r.bytes();
        }
        Reader framedIn(frame);
        Reader& in = framed ? framedIn : r;
        if (kind == std::uint8_t(Change::Kind::Append)) {
            c.kind = Change::Kind::Append;
            if (framed ? !get_entry(in, c.entry, &skipped_) : !get_unframed_entry(in, c.entry)) {
                return unreadable(dir_, what, "an entry of kind " + std::to_string(c.entry.kind) + ", which format " +
                    std::to_string(format) + " does not have, or a bad closed flag");
            }
        } else if (kind == std::uint8_t(Change::Kind::Enqueue)) {
            c.kind = Change::Kind::Enqueue;
            c.prompt = in.str();
        } else if (kind == std::uint8_t(Change::Kind::SetDriver)) {
            c.kind = Change::Kind::SetDriver;
            get_driver(in, c.driver);
            if (framed && !get_driver_tail(in, c.driver)) {
                return unreadable(dir_, what, "a driver's summary flag is neither 0 nor 1");
            }
            if (framed) {
                get_session_account(in, c.driver);
                get_continuation(in, c.driver);
                get_working(in, c.driver);
                if (!get_goal_commands(in, c.driver)) return unreadable(dir_, what, "invalid native goal positions");
                get_turn_mail(in, c.driver);
                if (!get_ended_work(in, c.driver)) return unreadable(dir_, what, "a driver's ended work is unreadable");
            }
        } else if (kind == std::uint8_t(Change::Kind::Dequeue)) {
            c.kind = Change::Kind::Dequeue;
        } else if (kind == std::uint8_t(Change::Kind::SetInfo) && format >= 2) {
            c.kind = Change::Kind::SetInfo;
            get_info(in, c.info);
            if (framed) {
                get_info_tail(in, c.info);
                get_auto_account(in, c.info);
                get_goal(in, c.info);
                get_closed(in, c.info);
                get_names(in, c.info);
                get_clean(in, c.info);
                get_archived(in, c.info);
            }
        } else if (framed) {
            ++skipped_;
            ++skipped_changes;
            continue;   // a change a later format adds: skipped, its frame read past
        } else {
            return unreadable(dir_, what, "a change of kind " + std::to_string(kind));
        }
        if (framed && !framedIn.ok()) {
            return unreadable(dir_, what);
        }
        if (framed && !framedIn.done()) {
            ++skipped_;
        }
        changes.push_back(std::move(c));
    }
    std::string client = r.str();
    std::uint64_t num = r.u64();
    // An unframed record ends there; a framed one may go on with what a later format adds, which is skipped.
    if (!r.ok() || (!framed && !r.done())) {
        return unreadable(dir_, what);
    }
    if (framed && !r.done()) {
        ++skipped_;
    }
    if (format == 1) {
        // An AI tab's record: its tab is a session, made (as the next) if no snapshot or record named it before.
        legacy_read_ = true;
        if (!changes.empty() && tab.empty()) {
            return unreadable(dir_, what);
        }
        if (!changes.empty()) {
            session = legacy_session(tab, true);
            if (session == 0) {
                return unreadable(dir_, what, "AI tab " + tab + " is new past the highest session id, so no id is "
                                  "left for it");
            }
        }
    }
    // When every change in a framed record was of a kind a later server added, `changes` is empty even though the
    // record named a session: the session must already be held, and any client counter on the record still advances.
    if (framed && !options_.test_refuse_unknown_change && n > 0 && skipped_changes == n) {
        if (session == 0 || this->session(session) == nullptr) {
            return unreadable(dir_, what, "session " + std::to_string(session) + " is not held");
        }
        apply(0, changes, client, num);
        return Status::ok();
    }
    const std::string refused = refusal(session, changes);
    if (!refused.empty()) {
        return unreadable(dir_, what, refused);
    }
    apply(session, changes, client, num);
    return Status::ok();
}

Bytes Store::encode_snapshot() const {
    Writer w;
    w.u8(kSnapshotFormat);
    w.u8(kSnapshotReader);
    w.u64(next_session_);
    w.u32(std::uint32_t(sessions_.size()));
    for (const auto& [id, t] : sessions_) {
        Writer frame;
        frame.u64(id);
        put_info(frame, t.info);
        frame.u32(std::uint32_t(t.transcript.size()));
        for (const Entry& e : t.transcript) {
            put_entry(frame, e);
        }
        frame.u32(std::uint32_t(t.queue.size()));
        for (const std::string& q : t.queue) {
            frame.str(q);
        }
        put_driver(frame, t.driver);
        put_driver_tail(frame, t.driver);
        put_info_tail(frame, t.info);
        put_session_account(frame, t.driver);
        put_continuation(frame, t.driver);
        put_auto_account(frame, t.info);
        put_goal(frame, t.info);
        put_closed(frame, t.info);
        put_working(frame, t.driver);
        put_goal_commands(frame, t.driver);
        put_names(frame, t.info);
        put_clean(frame, t.info);
        put_turn_mail(frame, t.driver);
        put_ended_work(frame, t.driver);
        put_archived(frame, t.info);    // last: a build from before it reads the rest first
        w.bytes(frame.out());
    }
    w.u32(std::uint32_t(applied_.size()));
    for (const auto& [client, num] : applied_) {
        w.str(client);
        w.u64(num);
    }
    return std::move(w.out());
}

Status Store::replay_snapshot(std::span<const std::uint8_t> snap) {
    const std::string what = "its snapshot";
    Reader r(snap);
    const std::uint8_t format = r.u8();
    if (format == 0) {
        return unreadable(dir_, what);
    }
    const bool framed = format >= 4;
    if (framed) {
        const std::uint8_t reader = r.u8();
        if (reader > options_.max_snapshot_reader) {
            return tooNew(dir_, what, format, reader, options_.max_snapshot_reader);
        }
    }
    const bool bySession = format >= 3;
    if (bySession) {
        next_session_ = r.u64();
        if (next_session_ == 0) {
            return unreadable(dir_, what);
        }
    } else {
        legacy_read_ = true;
    }
    std::uint32_t count = r.u32();
    for (std::uint32_t i = 0; i < count && r.ok(); ++i) {
        Bytes frame;
        if (framed) {
            frame = r.bytes();
        }
        Reader framedIn(frame);
        Reader& in = framed ? framedIn : r;
        std::uint64_t id = 0;
        Info info;
        if (bySession) {
            id = in.u64();
            get_info(in, info);
            if (id == 0 || id >= next_session_ || sessions_.count(id) != 0) {
                return unreadable(dir_, what);
            }
        } else {
            const std::string tab = in.str();
            if (legacy_.count(tab) != 0) {
                return unreadable(dir_, what);
            }
            id = legacy_session(tab, true);     // in the order written: by name, so ids 1, 2, ... in name order
            if (id == 0) {
                return unreadable(dir_, what, "AI tab " + tab + " is past the highest session id");
            }
            info = sessions_[id].info;
        }
        Session& t = sessions_[id];
        t.info = std::move(info);
        std::uint32_t entries = in.u32();
        for (std::uint32_t k = 0; k < entries && in.ok(); ++k) {
            Entry e;
            if (framed ? !get_entry(in, e, &skipped_) : !get_unframed_entry(in, e)) {
                return unreadable(dir_, what, "session " + std::to_string(id) + " has an entry of kind " +
                    std::to_string(e.kind) + ", which format " + std::to_string(format) + " does not have, or a bad "
                    "closed flag");
            }
            t.transcript.push_back(std::move(e));
        }
        std::uint32_t prompts = in.u32();
        for (std::uint32_t k = 0; k < prompts && in.ok(); ++k) {
            t.queue.push_back(in.str());
        }
        if (format != 1) {
            get_driver(in, t.driver);
        }
        if (framed) {
            if (!get_driver_tail(in, t.driver)) {
                return unreadable(dir_, what, "session " + std::to_string(id) + " has a summary flag neither 0 nor 1");
            }
            get_info_tail(in, t.info);
            get_session_account(in, t.driver);
            get_continuation(in, t.driver);
            get_auto_account(in, t.info);
            get_goal(in, t.info);
            get_closed(in, t.info);
            get_working(in, t.driver);
            if (!get_goal_commands(in, t.driver) ||
                (!t.driver.queued_goals.empty() && t.driver.queued_goals.back() >= t.queue.size()))
                return unreadable(dir_, what, "invalid native goal positions");
            get_names(in, t.info);
            get_clean(in, t.info);
            get_turn_mail(in, t.driver);
            if (!get_ended_work(in, t.driver))
                return unreadable(dir_, what, "session " + std::to_string(id) + " has unreadable ended work");
            get_archived(in, t.info);
        }
        // A framed session may go on with what a later format adds, which is skipped.
        if (framed && !framedIn.ok()) {
            return unreadable(dir_, what);
        }
        if (framed && !framedIn.done()) {
            ++skipped_;
        }
    }
    std::uint32_t clients = r.u32();
    for (std::uint32_t i = 0; i < clients && r.ok(); ++i) {
        std::string c = r.str();
        applied_[c] = r.u64();
    }
    if (!r.ok() || (!framed && !r.done())) {
        return unreadable(dir_, what);
    }
    if (framed && !r.done()) {
        ++skipped_;
    }
    return Status::ok();
}

} // namespace nexus::store
