// nexus engine, layer A6: jobs, timers, reserve slots, ledger, housekeeping & audit log (docs/design/nexus-2-layers.md A6).
// Plain C++17 over core layer 1 (platform) and core layer 5 (held); held to its rules by app/jobs/models/AppJobs.tla
// and bound to it by app/jobs/tests/jobs_walk.cpp (AppJobsTrace.tla). Zero UI, zero Prax.
#pragma once

#include <cstdint>
#include <array>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "held/held.h"
#include "nexus/vault/redactor.h"
#include "platform/platform.h"

namespace nexus::app::jobs {

using core::platform::Code;
using core::platform::ExitStatus;
using core::platform::Handle;
using core::platform::Status;

// ---- Clock & Capability Seams ----

class Clock {
public:
    virtual ~Clock() = default;
    virtual std::int64_t now_seconds() = 0;
};

class ManualClock : public Clock {
public:
    explicit ManualClock(std::int64_t start = 1700000000) : now_(start) {}
    std::int64_t now_seconds() override { return now_; }
    void set(std::int64_t ts) { now_ = ts; }
    void advance(std::int64_t delta) { now_ += delta; }

private:
    std::int64_t now_;
};

Clock& system_clock();

class CapabilityChecker {
public:
    virtual ~CapabilityChecker() = default;
    [[nodiscard]] virtual bool granted(const std::string& principal, const std::string& capability) const = 0;
};

// ---- Unified Append-Only Audit Log ----

enum class AuditKind {
    job_spawn = 1,
    job_exit,
    job_cancel,
    job_adopt,
    timer_post,
    timer_fire,
    timer_cancel,
    own_declare,
    own_release,
    reserve_acquire,
    reserve_renew,
    reserve_release,
    reserve_busy,
    reserve_set,
    housekeep_step,
    capability_refused,
    ended_notice,
    engine_restart,
};

const char* audit_kind_name(AuditKind kind);

struct AuditRecord {
    std::uint64_t seq = 0;
    std::int64_t timestamp = 0;
    AuditKind kind = AuditKind::job_spawn;
    std::string actor;
    std::string subject;
    std::string outcome;
    std::string detail;
};

class AuditSink {
public:
    virtual ~AuditSink() = default;
    virtual Status append(const AuditRecord& record) = 0;
    virtual std::vector<AuditRecord> all() const = 0;
};

class MemoryAuditSink : public AuditSink {
public:
    Status append(const AuditRecord& record) override;
    std::vector<AuditRecord> all() const override { return records_; }

private:
    std::vector<AuditRecord> records_;
};

class FileAuditSink : public AuditSink {
public:
    explicit FileAuditSink(std::string path);
    Status append(const AuditRecord& record) override;
    std::vector<AuditRecord> all() const override;

private:
    std::string path_;
    mutable std::vector<AuditRecord> cache_;
};

class AuditLog {
public:
    using ScrubFn = std::function<std::string(std::string_view)>;

    explicit AuditLog(Clock& clock, AuditSink* sink = nullptr);
    void set_scrubber(ScrubFn fn);
    Status record(AuditKind kind, const std::string& actor, const std::string& subject,
                  const std::string& outcome, const std::string& detail = {});
    std::uint64_t count() const { return next_seq_ - 1; }
    std::vector<AuditRecord> entries() const;

private:
    Clock& clock_;
    MemoryAuditSink fallback_sink_;
    AuditSink* sink_;
    std::uint64_t next_seq_ = 1;
    ScrubFn scrubber_;
};

// ---- Wall Boundary (Layer A5 trait) ----

struct WallSpec {
    bool admin_unwalled = false;  // Allowed ONLY for principals with "jobs.unwalled" capability.
    std::string profile_id;       // Mandatory A5 wall profile for every non-admin job.
    std::vector<std::string> rw_paths;
    std::vector<std::string> ro_paths;
    bool allow_network = false;
};

class WallEnforcer {
public:
    virtual ~WallEnforcer() = default;
    virtual Status wrap(const WallSpec& spec, core::held::SpawnRequest& request) = 0;
};

// ---- Lent channel roles ----
// Held lends a job's channels in SpawnRequest order, and each lent handle keeps the name its channel was spawned
// with. The engine selects channels by that name, never by position: only "stdout" and "stderr" are drained into
// the job log, and the wall plan channel (the memfd nexus-wall-exec reads with --plan-fd) is closed in the engine
// the moment it is lent. The walled child shares that channel's open file description, so any engine read would
// move the child's offset and eat its plan; closing the engine's copy makes such a read impossible, not merely
// avoided. A future channel (a dial fd, say) is kept for its owner and is never drained by accident.
inline constexpr std::string_view kStdinChannel = "stdin";
inline constexpr std::string_view kStdoutChannel = "stdout";
inline constexpr std::string_view kStderrChannel = "stderr";
inline constexpr std::string_view kWallPlanChannel = "wall-plan";

// One drained output: its index among the lent handles and the log stream it is written as (1 stdout, 2 stderr).
struct OutputChannel {
    std::size_t index = 0;
    std::size_t stream = 0;
};

// The outputs to drain, chosen by channel name from the lent channel names in lend order.
std::vector<OutputChannel> output_channels(const std::vector<std::string>& channel_names);
// Whether the engine keeps its lent copy of a channel; false for the wall plan.
bool engine_keeps_channel(std::string_view channel_name);

// One round-robin drain over the selected outputs, with no descriptors of its own: read(index, buf, cap, got)
// reads one lent handle without blocking (Code::busy when nothing is ready, got 0 at EOF), sink(stream, bytes,
// n) takes the bytes kept. Reads at most call_limit bytes, keeps bytes_drained within max_bytes and discards the
// rest; on a final drain it probes each output still open for one more byte. Returns whether bytes were dropped
// (the log is truncated). Only the indices in outputs are ever read.
using DrainRead = std::function<Status(std::size_t index, char* buf, std::size_t cap, std::size_t& got)>;
using DrainSink = std::function<void(std::size_t stream, const char* bytes, std::size_t n)>;
struct DrainBudget {
    std::size_t max_bytes = 16u * 1024u * 1024u;
    std::size_t call_limit = 64u * 1024u;
};
bool drain_outputs(const std::vector<OutputChannel>& outputs, bool final_drain, const DrainBudget& budget,
                   std::size_t& bytes_drained, const DrainRead& read, const DrainSink& sink);

// ---- Ended-Work Durable Outcome Notices (v1.0.35 EndedWork.tla parity) ----

inline constexpr std::size_t kMaxEndedWorkLines = 16;

enum class EndedOutcome { ended = 1, finished_on_own, asked_unknown, left_running, driver_unknown };
const char* ended_outcome_name(EndedOutcome outcome);

struct EndedWorkLine {
    std::string label;
    std::int64_t pid = 0;
    EndedOutcome outcome = EndedOutcome::ended;
    std::int64_t at_unix = 0;
    std::int64_t verified_at_unix = 0;
    bool is_update = false;
    std::string detail;
};

struct EndedSessionState {
    std::string session_id;
    bool live = false;
    std::uint64_t next_notice_seq = 1;
    std::uint64_t active_notice_id = 0;
    std::uint64_t carried_notice_id = 0;
    bool arrived = false;
    bool repeated = false;
    std::vector<EndedWorkLine> pending_lines;
    std::vector<EndedWorkLine> updates;
    std::vector<EndedWorkLine> later_updates;
    std::size_t overflow_count = 0;
};

class EndedWorkStore {
public:
    virtual ~EndedWorkStore() = default;
    virtual Status load_all(std::vector<EndedSessionState>& out) = 0;
    virtual Status upsert(const EndedSessionState& state) = 0;
};

class MemoryEndedWorkStore : public EndedWorkStore {
public:
    Status load_all(std::vector<EndedSessionState>& out) override;
    Status upsert(const EndedSessionState& state) override;

private:
    std::vector<EndedSessionState> states_;
};

class EndedWorkTracker {
public:
    explicit EndedWorkTracker(Clock& clock, AuditLog& audit, EndedWorkStore* store = nullptr);
    [[nodiscard]] Status load();
    [[nodiscard]] Status start_session(const std::string& session_id);
    [[nodiscard]] Status note_session_ended(const std::string& session_id, const std::vector<EndedWorkLine>& lines);
    [[nodiscard]] Status restore_after_restart();
    // Preserves live = true for sessions reattached across an intentional Engine swap while marking only un-adopted live sessions driver_unknown.
    [[nodiscard]] Status adopt_across_swap(const std::set<std::string>& adopted_live_sessions);
    [[nodiscard]] Status record_newer_evidence(const std::string& session_id, EndedWorkLine update);
    // Three-step notice lifecycle: write_notice -> mark_pipe_arrived -> confirm_notice.
    [[nodiscard]] Status write_notice(const std::string& session_id, std::uint64_t& out_notice_id, std::string& out_block,
                        bool& out_has_notice);
    [[nodiscard]] Status mark_pipe_arrived(const std::string& session_id);
    [[nodiscard]] Status confirm_notice(const std::string& session_id, std::uint64_t notice_id);
    bool inspect(const std::string& session_id, EndedSessionState& out) const;
    std::vector<EndedSessionState> all() const { return sessions_; }

private:
    Clock& clock_;
    AuditLog& audit_;
    MemoryEndedWorkStore fallback_store_;
    EndedWorkStore* store_;
    std::vector<EndedSessionState> sessions_;

    EndedSessionState* find(const std::string& session_id);
    const EndedSessionState* find(const std::string& session_id) const;
    EndedSessionState& get_or_create(const std::string& session_id);
    Status persist(const EndedSessionState& st);
};

// ---- Walled Held-Process Job Runner ----

class LogRing {
public:
    explicit LogRing(std::size_t capacity_bytes = 65536) : capacity_(capacity_bytes) {}
    void append(const std::string& chunk);
    std::string snapshot() const { return data_; }
    std::size_t total_bytes() const { return total_; }
    std::size_t dropped_bytes() const { return dropped_; }

private:
    std::size_t capacity_;
    std::string data_;
    std::size_t total_ = 0;
    std::size_t dropped_ = 0;
};

enum class JobState { running = 1, exited, cancelled, lost, starting };
const char* job_state_name(JobState state);
bool read_process_start_time(std::int64_t pid, std::uint64_t& out) noexcept;
bool read_process_pgid(std::int64_t pid, std::int64_t& out) noexcept;

struct JobSpec {
    std::string principal;
    std::string name;
    std::string session_id;
    std::vector<std::string> argv;
    bool inherit_environment = true;
    std::vector<std::string> environment;
    std::string directory;
    WallSpec wall;
    std::size_t log_capacity_bytes = 65536;
    std::size_t max_drain_bytes = 16u * 1024u * 1024u;
    std::string log_file_path;
};

struct JobRecord {
    std::uint64_t id = 0;
    core::held::HeldId held_id = 0;
    std::string held_token;
    std::int64_t pid = 0;
    std::uint64_t proc_start_time = 0;
    std::int64_t pgid = 0;
    std::int64_t started_unix = 0;
    std::int64_t ended_unix = 0;
    std::string principal;
    std::string name;
    std::string session_id;
    WallSpec wall;
    JobState state = JobState::running;
    bool has_exit_status = false;
    ExitStatus exit_status;
    bool log_truncated = false;
    std::string log_file_path;
};

class JobStore {
public:
    virtual ~JobStore() = default;
    virtual Status load(std::uint64_t& next_id, std::vector<JobRecord>& records) = 0;
    virtual Status save_next_id(std::uint64_t next_id) = 0;
    virtual Status upsert(const JobRecord& record) = 0;
};

class MemoryJobStore : public JobStore {
public:
    Status load(std::uint64_t& next_id, std::vector<JobRecord>& records) override;
    Status save_next_id(std::uint64_t next_id) override;
    Status upsert(const JobRecord& record) override;

private:
    std::uint64_t next_id_ = 1;
    std::vector<JobRecord> records_;
};

class JobManager {
public:
    JobManager(core::held::Manager& held, Clock& clock, AuditLog& audit, JobStore* store = nullptr,
               CapabilityChecker* caps = nullptr, WallEnforcer* wall = nullptr,
               EndedWorkTracker* ended_work = nullptr,
               const vault::Redactor* redactor = nullptr);
    ~JobManager();

    [[nodiscard]] Status submit(const JobSpec& spec, JobRecord& out);
    [[nodiscard]] Status poll(std::uint64_t job_id, JobRecord& out);
    [[nodiscard]] Status poll_all();
    [[nodiscard]] Status cancel(std::uint64_t job_id, JobRecord& out);
    // Adopts running/exited jobs across an Engine swap without auto-restarting ended jobs.
    [[nodiscard]] Status adopt_swap();
    // Drains all available EOF bytes on lent output handles after exit/cancel or explicit chunk append.
    [[nodiscard]] Status drain_exited_logs(std::uint64_t job_id);
    Status append_log(std::uint64_t job_id, const std::string& bytes, int stream = 0);
    std::string tail_log(std::uint64_t job_id) const;
    std::vector<Handle*> lent_handles(std::uint64_t job_id);
    // The job's stdout and stderr, chosen by channel name, with the log stream each is written as. The only
    // handles a caller may read; never index lent_handles() by position to find them.
    struct OutputHandle {
        Handle* handle = nullptr;
        int stream = 0;
    };
    std::vector<OutputHandle> output_handles(std::uint64_t job_id);
    [[nodiscard]] Status get(std::uint64_t job_id, JobRecord& out) const;
    std::vector<JobRecord> list() const;

private:
    struct Entry {
        JobRecord record;
        LogRing ring;
        std::vector<Handle> lent_handles;  // in lend order; the wall plan's slot is closed (engine_keeps_channel)
        std::array<std::unique_ptr<vault::StreamRedactor>, 3> stream_redactors;
        std::size_t max_drain_bytes = 16u * 1024u * 1024u;
        std::size_t bytes_drained = 0;
        std::vector<std::string> lent_names;  // channel name of each lent handle
        std::vector<OutputChannel> outputs;   // output_channels(lent_names)
    };

    core::held::Manager& held_;
    Clock& clock_;
    AuditLog& audit_;
    MemoryJobStore fallback_store_;
    JobStore* store_;
    CapabilityChecker* caps_;
    WallEnforcer* wall_;
    EndedWorkTracker* ended_work_;
    vault::Redactor default_redactor_;
    const vault::Redactor* redactor_;
    std::uint64_t next_id_ = 1;
    std::vector<Entry> entries_;

    Entry* find(std::uint64_t id);
    const Entry* find(std::uint64_t id) const;
    Status lend_into(Entry& e);
    const vault::Redactor& active_redactor() const;
    void write_redacted_bytes(Entry& e, const std::string& bytes, std::size_t stream = 0);
    void flush_redactor(Entry& e);
    void drain_handles(Entry& e, bool final_drain = true);
    void record_end_line(const Entry& e, EndedOutcome outcome);
};

// ---- Timers & Repeating Ticks (RepeatWakes.tla parity) ----

inline constexpr std::int64_t kMinTimerPeriodSeconds = 300;        // 5 minutes
inline constexpr std::int64_t kMaxTimerPeriodSeconds = 30 * 86400; // 30 days

struct TimerSpec {
    std::string owner;
    std::string key;
    std::string target;
    std::string message;
    std::int64_t at_unix = 0;       // absolute due time (>0)
    std::int64_t in_seconds = 0;    // relative delta from clock.now_seconds() (>0)
    std::int64_t every_seconds = 0; // repeating period in [300, 2592000] (0 = one-shot)
};

struct TimerEntry {
    std::uint64_t id = 0;
    std::string owner;
    std::string key;
    std::string target;
    std::string message;
    std::int64_t start_unix = 0;
    std::int64_t period_seconds = 0;
    std::int64_t next_due_unix = 0;
    bool cancelled = false;
    bool replaced = false;
};

struct TimerReceipt {
    std::uint64_t timer_id = 0;
    std::int64_t due_unix = 0;
};

class TimerStore {
public:
    virtual ~TimerStore() = default;
    virtual Status load(std::uint64_t& next_id, std::vector<TimerEntry>& timers,
                        std::vector<TimerReceipt>& receipts) = 0;
    virtual Status save_meta(std::uint64_t next_id) = 0;
    virtual Status upsert_timer(const TimerEntry& timer) = 0;
    virtual Status record_receipt(const TimerReceipt& receipt) = 0;
};

class MemoryTimerStore : public TimerStore {
public:
    Status load(std::uint64_t& next_id, std::vector<TimerEntry>& timers,
                std::vector<TimerReceipt>& receipts) override;
    Status save_meta(std::uint64_t next_id) override;
    Status upsert_timer(const TimerEntry& timer) override;
    Status record_receipt(const TimerReceipt& receipt) override;

private:
    std::uint64_t next_id_ = 1;
    std::vector<TimerEntry> timers_;
    std::vector<TimerReceipt> receipts_;
};

// First cadence slot strictly after `now_unix` (`start + ((now - start) / period + 1) * period`).
[[nodiscard]] std::int64_t next_timer_due(std::int64_t start_unix, std::int64_t period_seconds, std::int64_t now_unix);

class TimerWheel {
public:
    TimerWheel(Clock& clock, AuditLog& audit, TimerStore* store = nullptr);
    Status load();
    [[nodiscard]] Status post(const TimerSpec& spec, TimerEntry& out);
    [[nodiscard]] Status cancel(std::uint64_t id);
    [[nodiscard]] Status cancel_key(const std::string& owner, const std::string& key);
    // Evaluates timers for `owner`. Never delivers when `turn_open == true`; collapses missed repeating ticks into 1.
    [[nodiscard]] Status step(const std::string& owner, bool turn_open, std::vector<TimerEntry>& delivered);
    std::vector<TimerEntry> list(const std::string& owner = {}) const;

private:
    Clock& clock_;
    AuditLog& audit_;
    MemoryTimerStore fallback_store_;
    TimerStore* store_;
    std::uint64_t next_id_ = 1;
    std::vector<TimerEntry> timers_;
    std::vector<TimerReceipt> receipts_;

    bool has_receipt(std::uint64_t timer_id, std::int64_t due_unix) const;
};

// ---- Owned-Work Ledger (nexus_own & SSH job hooks parity) ----

inline constexpr std::size_t kMaxOwnedDeclarations = 32;
inline constexpr std::size_t kMaxOwnedWhatBytes = 200;
inline constexpr std::size_t kMaxOwnedHowToStopBytes = 400;

struct OwnedEntry {
    std::string id;  // own-<n>
    std::string owner;
    std::string what;
    std::int64_t declared_unix = 0;
    std::int64_t until_unix = 0;
    std::string how_to_stop;
    std::string ssh_host;
    std::string ssh_job;
    bool past_until = false;
    // Kept after release so the id is not reused and a second release can say it was released already.
    bool released = false;
};

class OwnedStore {
public:
    virtual ~OwnedStore() = default;
    virtual Status load(std::uint64_t& next_id, std::vector<OwnedEntry>& entries) = 0;
    virtual Status save_meta(std::uint64_t next_id) = 0;
    virtual Status upsert(const OwnedEntry& entry) = 0;
    virtual Status remove(const std::string& owner, const std::string& id) = 0;
};

class MemoryOwnedStore : public OwnedStore {
public:
    Status load(std::uint64_t& next_id, std::vector<OwnedEntry>& entries) override;
    Status save_meta(std::uint64_t next_id) override;
    Status upsert(const OwnedEntry& entry) override;
    Status remove(const std::string& owner, const std::string& id) override;

private:
    std::uint64_t next_id_ = 1;
    std::vector<OwnedEntry> entries_;
};

// Parses `+<n>m`, `+<n>h`, or UTC RFC3339 `YYYY-MM-DDTHH:MM:SSZ`. Empty spec sets `out_unix = 0`.
[[nodiscard]] Status parse_until_spec(const std::string& spec, std::int64_t now_unix, std::int64_t& out_unix);

class OwnedLedger {
public:
    OwnedLedger(Clock& clock, AuditLog& audit, OwnedStore* store = nullptr);
    Status load();
    [[nodiscard]] Status declare(const std::string& owner, const std::string& what, const std::string& until_spec,
                   const std::string& how_to_stop, OwnedEntry& out);
    [[nodiscard]] Status release(const std::string& owner, const std::string& id);
    std::vector<OwnedEntry> list(const std::string& owner) const;
    // Automatic hooks for nexus_ssh in-flight jobs (docs/coming-back.md "Jobs on other machines").
    Status note_ssh_job_started(const std::string& owner, const std::string& host, const std::string& job_id,
                                const std::string& command_preview, OwnedEntry& out);
    Status note_ssh_job_finished(const std::string& owner, const std::string& host, const std::string& job_id);
    std::string format_summary_section(const std::string& owner) const;
    // Wall time the declarations were stamped with. nexus_own reads this, not the broker's audit clock.
    std::int64_t now_seconds() const { return clock_.now_seconds(); }
    // Active and released rows. A released id stays so it is never given out again.
    const OwnedEntry* find_any(const std::string& owner, const std::string& id) const;

private:
    Clock& clock_;
    AuditLog& audit_;
    MemoryOwnedStore fallback_store_;
    OwnedStore* store_;
    std::uint64_t next_id_ = 1;
    std::vector<OwnedEntry> entries_;
};


// ---- nexus_own words (v1 ledger) and ended-work notices the tool can release ----

inline constexpr std::string_view kEndedWorkUpdateMark =
    " (an update: newer evidence than an earlier notice gave)";

enum class StoreKind { Absent, Missing, Known };

struct OwnMail {
    std::string who;
    std::string sent;
    std::string subject;
    std::string where;
    std::string id;
};

// Facts the engine can actually read. Absent: this world has no such section (the parity
// fixture). Missing: v1 would show it and this server has no store, so the list says so.
// Known: render what was read, including an empty store (the section is omitted).
struct OwnLedgerFacts {
    StoreKind conversations = StoreKind::Absent;
    std::vector<std::string> working;
    std::vector<std::string> others;
    std::vector<std::string> unknown_activity;
    StoreKind messages = StoreKind::Absent;
    std::vector<OwnMail> waiting;
    std::vector<OwnMail> sent;
    bool person_queue_known = true;
    std::size_t person_queued = 0;
    bool presence_known = true;
    std::string presence = "on duty";
    bool presence_off = false;
};

struct EndedNotice {
    std::string ai;
    std::uint64_t session = 0;
    std::uint64_t id = 0;
    std::uint64_t next_id = 0;
    std::vector<std::string> lines;
    std::vector<std::string> later;
};

class EndedNoticeStore {
public:
    virtual ~EndedNoticeStore() = default;
    virtual Status load(std::vector<EndedNotice>& out) = 0;
    virtual Status save(const std::vector<EndedNotice>& notices) = 0;
};

class MemoryEndedNoticeStore : public EndedNoticeStore {
public:
    Status load(std::vector<EndedNotice>& out) override;
    Status save(const std::vector<EndedNotice>& notices) override;

private:
    std::vector<EndedNotice> notices_;
};

struct EndedNoticeView {
    std::uint64_t session = 0;
    std::uint64_t id = 0;
    std::vector<std::string> lines;
};

struct EndedRelease {
    bool found = false;
    std::string text;
};

// Notices planted where nexus_own can see them. Not EndedWorkTracker: those lines are a different shape.
class EndedNoticeBoard {
public:
    explicit EndedNoticeBoard(EndedNoticeStore* store = nullptr);
    Status load();
    Status plant(const std::string& ai, const std::string& session, std::uint64_t notice,
                 const std::vector<std::string>& lines, const std::vector<std::string>& later,
                 std::uint64_t next_turn);
    std::vector<EndedNoticeView> visible(const std::string& ai) const;
    EndedRelease release(const std::string& ai, std::uint64_t notice);

private:
    MemoryEndedNoticeStore fallback_;
    EndedNoticeStore* store_;
    std::vector<EndedNotice> notices_;
    Status persist();
};

struct OwnCall {
    std::string action;
    bool has_what = false;
    std::string what;
    bool has_id = false;
    std::string id;
    bool has_until = false;
    std::string until;
    bool has_how = false;
    std::string how_to_stop;
    bool bad_type = false;
    bool unknown_key = false;
};

struct OwnAnswer {
    bool ok = false;
    std::string text;
};

// v1 nexus_own words. Identity is `owner` from the connection. `facts` supplies conversations,
// mail and presence; declarations and ended-work notices come from the ledger and the board.
OwnAnswer answer_own(OwnedLedger& ledger, EndedNoticeBoard& notices, const std::string& owner,
                     const OwnCall& call, const OwnLedgerFacts& facts = {});

// ---- Host Pool Reservations (nova-reserve + Reserve.tla parity) ----

inline constexpr int kReserveNoSlotExit = 75;
inline constexpr int kMaxReserveCapacity = 1024;
inline constexpr int kMinReserveMinutes = 1;
inline constexpr int kMaxReserveMinutes = 120;

struct ReserveLease {
    std::string owner;
    std::string token;
    std::int64_t expires_unix = 0;
    int slots = 1;
    bool exclusive = false;
    bool job = false;
};

struct ReserveRequest {
    std::string action;  // "status", "acquire", "renew", "release", "set"
    std::string owner;
    std::string principal;
    int slots = 1;
    bool has_slots = false;
    bool exclusive = false;
    bool has_exclusive = false;
    int minutes = 15;
    bool has_minutes = false;
    std::string lease;
    bool job = false;
};

struct ReserveReply {
    std::string state;  // "status", "held", "busy", "released", "no_lease", "configured"
    std::string pool;
    int capacity = 1;
    int available = 1;
    int exit_code_hint = 0;  // 75 when busy/no slot
    bool has_lease = false;
    ReserveLease your_lease;
};

class ReserveStore {
public:
    virtual ~ReserveStore() = default;
    virtual Status load(int& capacity, std::vector<ReserveLease>& leases) = 0;
    virtual Status save(int capacity, const std::vector<ReserveLease>& leases) = 0;
};

class MemoryReserveStore : public ReserveStore {
public:
    Status load(int& capacity, std::vector<ReserveLease>& leases) override;
    Status save(int capacity, const std::vector<ReserveLease>& leases) override;

private:
    int capacity_ = 1;
    std::vector<ReserveLease> leases_;
};

class ReservePool {
public:
    ReservePool(Clock& clock, AuditLog& audit, ReserveStore* store = nullptr, CapabilityChecker* caps = nullptr);
    Status load();
    [[nodiscard]] Status execute(const ReserveRequest& request, ReserveReply& reply);
    // Zero steady-state heap allocation slot availability check.
    [[nodiscard]] bool check_slot(std::string_view owner, int want_slots, bool exclusive,
                                  int& out_available, bool* out_held_by_owner = nullptr) noexcept;
    int capacity() const { return capacity_; }
    std::vector<ReserveLease> active_leases();

private:
    Clock& clock_;
    AuditLog& audit_;
    MemoryReserveStore fallback_store_;
    ReserveStore* store_;
    CapabilityChecker* caps_;
    int capacity_ = 1;
    std::uint64_t token_seq_ = 0;
    std::vector<ReserveLease> leases_;

    void expire_leases(std::int64_t now);
    int used_slots() const;
    int free_slots() const;
    std::string next_token();
};

// ---- Safe Housekeeping (housekeep-run, SEC-06 O_NOFOLLOW, BUG-10 PID+start-time, mdworker) ----

enum class HkKind { Build, NodeModules, Cache, Temp, Tlc, Spill, Job, Clone, Leftover };
const char* hk_kind_name(HkKind kind);

struct HkFacts {
    bool exists = false;
    bool busy = false;
    bool symlink_or_escape = false;
    bool cmake_cache = false;
    std::string cmake_home;
    bool cachedir_tag = false;
    bool go_cache = false;
    bool is_git = false;
    bool keep_mark = false;
    bool lock_beside = false;
    bool clean_git = false;
    bool pushed_git = false;
    bool job_collected = false;
    std::int64_t collected_at = 0;
    std::int64_t newest_mtime = 0;
    std::int64_t bytes = 0;
    std::string resolved;
};

struct HkSettings {
    bool dry_run = false;
    std::int64_t quiet_seconds = 24 * 3600;
    std::int64_t clone_quiet_seconds = 7 * 86400;
    std::int64_t cache_max_bytes = 20LL * (1LL << 30);
    std::int64_t job_keep_seconds = 86400;
    bool remove_build = true;
    bool remove_node_modules = true;
    bool remove_cache = true;
    bool remove_temp = true;
    bool remove_tlc = true;
    bool remove_spill = true;
    bool remove_jobs = true;
    bool remove_clones = false;
    std::string home;
    std::vector<std::string> roots;
    std::vector<std::string> temps;
    std::vector<std::string> temp_prefixes = {"nx-work-", "nexus-bus-", "nexus-discovery-", "nexus-module."};
    std::string jobs_dir;
    std::vector<std::string> keep;
    int max_depth = 8;
};

struct HkEntryResult {
    std::string path;
    HkKind kind = HkKind::Temp;
    std::string outcome;  // "removed", "would remove", "listed", "kept", "failed"
    std::string reason;
    std::int64_t bytes = 0;
};

struct HkAdoptRecord {
    std::int64_t pid = 0;
    std::int64_t started_unix = 0;
    std::string reason;
};

class HousekeepFs {
public:
    virtual ~HousekeepFs() = default;
    virtual std::vector<std::string> dirs(const std::string& dir) = 0;
    virtual HkFacts facts(const std::string& path, bool deep, bool with_git) = 0;
    virtual bool set_aside(const std::string& path, const std::string& aside_path, std::string& why) = 0;
    virtual bool erase(const std::string& path, std::string& why) = 0;
};

// POSIX symlink-safe (openat + O_NOFOLLOW + fstatat) FS with Spotlight mdworker exclusion on macOS.
std::unique_ptr<HousekeepFs> make_posix_housekeep_fs(std::vector<std::string> busy_paths = {},
                                                     std::vector<std::string> roots = {});

// True iff `path` violates docs/housekeeping.md root floor (/, $HOME, ancestors, ~/.nexus, ~/.ssh, ~/Library, etc.).
bool is_protected_root(const std::string& path, const std::string& home);
bool is_mdworker_program_path(const std::string& program_path);

// BUG-10: OS process start time in Unix seconds (nullopt if unavailable).
bool process_start_unix_seconds(std::int64_t pid, std::int64_t& out_start_unix);
// Verifies recorded PID + start time (+/- 2s tolerance) and liveness before adopting an existing housekeeping run.
bool verify_housekeep_adopt(const HkAdoptRecord& recorded, bool is_live_child, bool has_actual_start,
                            std::int64_t actual_start_unix, std::string& reason_out);

class Housekeeper {
public:
    Housekeeper(Clock& clock, AuditLog& audit, HousekeepFs& fs);
    Status run(const HkSettings& settings, const std::string& reason, std::vector<HkEntryResult>& results);

private:
    Clock& clock_;
    AuditLog& audit_;
    HousekeepFs& fs_;
};

}  // namespace nexus::app::jobs
