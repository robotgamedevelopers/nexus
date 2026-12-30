// Engine Layer A10: Session Activity & State Cursor (docs/ui-spec/06-knight-rider-bar.md, R239).
// Computes authoritative server Activity and window CursorState/CursorLook for every AI session,
// retaining pulsing blue (Busy/Working -> CursorLook::Pulse) whenever any turn, driver, child agent,
// queued prompt/continuation/wakeable bus message, scheduled self-wake or retry wake, unreleased
// nexus_own declaration, running/uncollected nexus_ssh job, or active /goal loop is pending,
// and persisting/loading durable wait records eagerly across restarts and Engine swaps via A2 Store.
#pragma once

#include "store.h"
#include "sync.h"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::sync {

class WindowSync;

inline constexpr const char* kKindSessionWaits = "session_waits";
inline constexpr const char* kKindSessionCursor = "session_cursor";
inline constexpr const char* kKindSessionMeter = "session_meter";
inline constexpr const char* kKindSessionAgents = "session_agents";
inline constexpr const char* kKindSessionTranscript = "session_transcript";
inline constexpr std::uint64_t kQuietMs = 6000;

enum class LinkPhase : std::uint8_t {
    Connecting,
    Connected,
    Failed,
};

enum class Activity : std::uint8_t {
    Idle,
    Busy,
    Working,
    Down,
};

enum class CursorState : std::uint8_t {
    None,
    Busy,
    Working,
    Idle,
    Down,
    Lost,
};

enum class CursorLook : std::uint8_t {
    None,
    Grey,
    Pulse,
    Red,
    Outline,
};

const char* activity_name(Activity a) noexcept;
const char* cursor_state_name(CursorState s) noexcept;
const char* cursor_look_name(CursorLook l) noexcept;

struct WakeRecord {
    std::string id;
    std::string author;
    std::string to;
    std::uint64_t session = 0;      // 0 targets AI primary session
    std::uint64_t every_ms = 0;     // 0 means one-shot self-wake (in/at)
    bool retry_pending = false;
    bool delivered = false;
};

struct OwnershipRecord {
    std::string id;
    std::string ai;
    std::uint64_t session = 0;      // 0 targets AI primary session
    std::string what;
    bool released = false;
};

struct SshJobRecord {
    std::string id;
    std::uint64_t session = 0;
    bool finished = false;
    bool collected = false;
};

inline constexpr std::uint32_t kDefaultMaxSubagents = 1024u;
inline constexpr std::uint32_t kMostMaxSubagents = 1024u;
inline constexpr std::uint32_t kMuseMostCapacity = 64u;
inline constexpr std::size_t kMaxChildLabels = 1024u;
inline constexpr std::uint32_t kMaxChildAgents = 4096u;
inline constexpr std::uint32_t kMaxActiveAgents = kMaxChildAgents + 1u;

struct SessionActivityInputs {
    std::uint64_t session_id = 0;
    std::string ai;

    // 1. Live turn, starting/recovering driver, harness busy, child agents / background programs.
    bool open_turn = false;
    bool driver_starting = false;
    bool recovery_owed = false;
    bool harness_busy = false;
    std::uint32_t child_agents = 0;

    // 2. Queued prompts, saved continuations, deliverable wakeable bus messages.
    bool queued_prompts = false;
    bool queued_continuations = false;
    bool queued_wakeable_bus = false;

    // 5 (session field). Active /goal continuation loop.
    std::string goal;

    // It waits on work it set going itself: a one-shot wake it set for itself, or an unreleased nexus_own declaration, a
    // nexus_ssh job's among them (v1 Hub::setWaiting, asked of the bus and the ledger as Drivers::waitingInSession does).
    bool waiting = false;

    // Fault / hold / limit states (Red = Down unless live work opens or running).
    bool held = false;
    bool broken_config = false;
    bool crashed = false;
    bool turn_errored = false;
    bool model_limit_pending = false;

    // Account credits exhaustion (raw_credits_out stays stable for friend notes while trying).
    std::string account;
    bool credits_out = false;

    // Stopped by the person (app/common/stop_rule.h): only what runs shows at work; what waits shows grey.
    bool stopped = false;
};

struct PendingWaitLedger {
    std::vector<WakeRecord> wakes;
    std::vector<OwnershipRecord> ownerships;
    std::vector<SshJobRecord> ssh_jobs;
    std::map<std::string, std::uint64_t> primary_sessions;
    std::set<std::uint64_t> open_sessions;
    // Account -> reset_at (unix seconds) persisted in CreditsBook across cold restarts and swap handovers (v1.0.44).
    std::map<std::string, std::uint64_t> credits_book;
    bool eager_notes_loaded = false;
};

struct SessionCursorRecord {
    std::uint64_t session_id = 0;
    std::string ai;
    Activity activity = Activity::Idle;
    std::uint32_t active_agents = 0;
    bool credits_out = false;
};

struct QuotaWindow {
    std::string label;
    int remaining_percent = -1;
    std::uint64_t resets_in_sec = 0;
};

// Live ACP SessionMeter + cumulative token counts + optional provider quota windows (R244).
struct SessionMeter {
    std::uint64_t session_id = 0;
    std::string harness;
    std::string account;
    std::string model;
    std::uint64_t context_used = 0;
    std::uint64_t context_size = 0;
    std::uint64_t input_tokens = 0;
    std::uint64_t output_tokens = 0;
    std::uint64_t cached_read_tokens = 0;
    std::uint64_t cached_write_tokens = 0;
    std::vector<QuotaWindow> quota_windows;
    // The session's cost so far (v1.0.80 SessionUsage::costUsd), in ten-thousandths of a US dollar, the unit
    // v1's /usage state carries it in (src/sync/hub.cpp, Hub's SessionUsageInfo::costTenThousandths).
    // Record format 2 on; a format-1 record has none.
    bool has_cost = false;
    std::uint64_t cost_ten_thousandths = 0;

    std::uint64_t total_cached_tokens() const noexcept {
        return cached_read_tokens + cached_write_tokens;
    }
    bool has_context() const noexcept { return context_size > 0 || context_used > 0; }
    bool has_tokens() const noexcept {
        return input_tokens > 0 || output_tokens > 0 || cached_read_tokens > 0 || cached_write_tokens > 0;
    }
};

struct ChildAgentRun {
    std::string label;
    std::string model;
    std::string effort;
    bool operator==(const ChildAgentRun& o) const noexcept { return label == o.label && model == o.model && effort == o.effort; }
};

// Replicated per-session /agents breakdown (v1.0.44 78d29433: child_count keeps true total > kMaxChildLabels so
// overflow children stay `—` instead of synthesizing extra parent rows).
struct SessionAgentsRecord {
    std::uint64_t session_id = 0;
    std::string harness;
    std::string parent_model;
    std::string parent_effort;
    std::uint32_t total_agents = 0;
    std::uint32_t child_count = 0;
    std::vector<ChildAgentRun> children;
    bool operator==(const SessionAgentsRecord& o) const noexcept {
        return session_id == o.session_id && harness == o.harness && parent_model == o.parent_model &&
               parent_effort == o.parent_effort && total_agents == o.total_agents && child_count == o.child_count &&
               children == o.children;
    }
};

// Resolves target_session for an AI: an open non-zero target session resolves to itself;
// 0 or an absent/closed session falls back to primary_session.
std::uint64_t wake_session(std::uint64_t primary_session,
                           std::uint64_t target_session,
                           const std::set<std::uint64_t>& open_sessions) noexcept;

// True iff any active trying condition (open_turn, harness_busy, child_agents, starting, runnable recovery, queued) holds.
bool has_active_trying(const SessionActivityInputs& in) noexcept;

// True iff any pending wait condition (1)-(5) applies to this session.
bool has_pending_wait(const SessionActivityInputs& in, const PendingWaitLedger& ledger) noexcept;

// Computes authoritative server Activity per R032/R033/R239: Idle iff stopped and waiting on nothing.
Activity compute_activity(const SessionActivityInputs& in, const PendingWaitLedger& ledger) noexcept;

// Computes active agent lamp count for the working bar (0 when Idle/Down).
std::uint32_t compute_active_agents(const SessionActivityInputs& in, Activity act) noexcept;

bool link_lost(LinkPhase phase, std::uint64_t heard_ms_ago) noexcept;
CursorState cursor_from(LinkPhase phase, std::uint64_t heard_ms_ago, const Activity* activity) noexcept;
CursorState with_credits(CursorState state, bool credits_out) noexcept;
bool shows_out_of_credits(CursorState state, bool credits_out) noexcept;
CursorLook cursor_look(CursorState state) noexcept;

CursorState compute_cursor_state(LinkPhase phase,
                                 std::uint64_t heard_ms_ago,
                                 const SessionActivityInputs& in,
                                 const PendingWaitLedger& ledger,
                                 bool has_session_state = true) noexcept;

// Binary serialization helpers for A2 Store ("session_cursor", "session_agents", and "session_waits" records).
store::Bytes encode_session_cursor_record(const SessionCursorRecord& rec);
[[nodiscard]] bool decode_session_cursor_record(store::ByteSpan data, SessionCursorRecord& out);
store::Bytes encode_session_agents_record(const SessionAgentsRecord& rec);
[[nodiscard]] bool decode_session_agents_record(store::ByteSpan data, SessionAgentsRecord& out);
store::Bytes encode_session_meter_record(const SessionMeter& meter);
bool decode_session_meter_record(store::ByteSpan data, SessionMeter& out);

// Replicated window-side lookup from WindowSync's A2 replica ("session_cursor" and "session_agents" kinds).
std::optional<SessionCursorRecord> read_replicated_session_cursor(const WindowSync& win, std::uint64_t session_id);
// Live sessions of one AI in descending creation ID, including reopened sessions in their original place.
std::vector<SessionCursorRecord> read_replicated_live_sessions(const WindowSync& win, std::string_view ai);
std::optional<SessionAgentsRecord> read_replicated_session_agents(const WindowSync& win, std::uint64_t session_id);
std::optional<SessionMeter> read_replicated_session_meter(const WindowSync& win, std::uint64_t session_id);
CursorState replicated_cursor_of(const WindowSync& win,
                                 std::uint64_t session_id,
                                 LinkPhase phase,
                                 std::uint64_t heard_ms_ago,
                                 std::uint32_t* out_active_agents = nullptr);

// Server-side durable wait & cursor coordinator backed by A2 Store.
// Eagerly loads durable wakes, ownerships, ssh jobs, and session states at open() before any tool call,
// and updates both durable waits and replicated "session_cursor" records atomically per mutation.
class SessionCursorEngine {
public:
    explicit SessionCursorEngine(store::Store& store);

    // Eagerly loads all persisted wait/session state from store_ (before any tool call).
    // When reset_ephemeral is true (simulating process restart/handover reopen), transient in-memory
    // process fields (open_turn, driver_starting, harness_busy, child_agents, turn_errored, crashed)
    // are cleared while durable pending waits, wakes, ownerships, uncollected ssh jobs, queued items,
    // goals, model_limit_pending, and credits_out are retained verbatim.
    [[nodiscard]] Status open(bool reset_ephemeral = false);
    bool eager_notes_loaded() const;

    [[nodiscard]] Status register_session(const std::string& ai, std::uint64_t session_id, bool is_primary);
    [[nodiscard]] Status close_session(std::uint64_t session_id);
    // Refused (NotFound) for a session that is not open: a late update never reopens a closed session.
    [[nodiscard]] Status set_session_state(const SessionActivityInputs& in);
    [[nodiscard]] Status set_session_meter(const SessionMeter& meter);
    // No usage known: the record goes (v1 erases an empty SessionUsage, src/sync/hub.cpp:3312).
    [[nodiscard]] Status clear_session_meter(std::uint64_t session_id);
    // Stop and stay stopped (app/common/stop_rule.h; v1 #1272, #1295). blank_slate: the person's stop of `ai`: each
    // of its open sessions stopped (only what runs shows at work: the grey pip), its self-wakes dropped and its
    // declarations released. prompted_by_person: the person's prompt ends the stop. A state update keeps the stop.
    [[nodiscard]] Status blank_slate(const std::string& ai);
    [[nodiscard]] Status prompted_by_person(const std::string& ai);
    bool stopped(const std::string& ai) const;
    // v1.0.44: records `account` in persisted CreditsBook and marks all sibling sessions on `account` out of credits.
    [[nodiscard]] Status set_account_credits_out(const std::string& account, std::uint64_t reset_at);
    std::optional<std::uint64_t> account_credits_until(const std::string& account) const;
    // v1.0.43 (NeverOutWithCredits): clears credits_out & CreditsBook across all sibling sessions sharing `account`.
    [[nodiscard]] Status clear_account_credits_out(const std::string& account);
    // Friend-list raw credits readout (does not flap when a turn tries to run while credits_out).
    bool friend_raw_credits_out(const std::string& ai) const;
    // v1.0.44 (78d29433): updates replicated per-session /agents table state (children capped at kMaxChildLabels=1024).
    [[nodiscard]] Status set_session_agents(const SessionAgentsRecord& rec);
    // No agents at work: the record goes (v1 Hub::setChildren with a count of 0 erases the children).
    [[nodiscard]] Status clear_session_agents(std::uint64_t session_id);
    std::optional<SessionAgentsRecord> agents_for(std::uint64_t session_id) const;
    std::optional<SessionMeter> meter_for(std::uint64_t session_id) const;

    [[nodiscard]] Status schedule_wake(const WakeRecord& wake);
    [[nodiscard]] Status set_wake_retry(const std::string& wake_id, bool retry_pending);
    [[nodiscard]] Status mark_wake_delivered(const std::string& wake_id);

    [[nodiscard]] Status declare_ownership(const OwnershipRecord& own);
    [[nodiscard]] Status release_ownership(const std::string& own_id);

    [[nodiscard]] Status start_ssh_job(const SshJobRecord& job);
    [[nodiscard]] Status finish_ssh_job(const std::string& job_id);
    [[nodiscard]] Status collect_ssh_job(const std::string& job_id);

    Activity activity_for(std::uint64_t session_id) const;
    CursorState cursor_for(std::uint64_t session_id, LinkPhase phase, std::uint64_t heard_ms_ago) const;
    std::optional<SessionCursorRecord> record_for(std::uint64_t session_id) const;
    std::optional<SessionActivityInputs> inputs_for(std::uint64_t session_id) const;
    // The AI's primary session (0 when it has none open), and whether a session is open.
    std::uint64_t primary_of(const std::string& ai) const;
    bool is_open(std::uint64_t session_id) const;

    [[nodiscard]] Status save_handover(store::Bytes& out) const;
    [[nodiscard]] Status restore_handover(store::ByteSpan data);

private:
    store::Status flush_session_unlocked(store::Transaction& tx, const SessionActivityInputs& in);
    Status flush_all_cursors_unlocked();
    // Memory changes only with a commit, so memory and the store never disagree: what was there before the change is
    // put back when its transaction fails.
    struct Before {
        std::map<std::uint64_t, SessionActivityInputs> sessions;
        PendingWaitLedger ledger;
    };
    Status commit_unlocked(Before before, const std::function<store::Status(store::Transaction&)>& write);
    store::Status flush_ai_cursors_unlocked(store::Transaction& tx, const std::string& ai);
    void upsert_wake_unlocked(const WakeRecord& w);
    void upsert_own_unlocked(const OwnershipRecord& o);
    void upsert_ssh_unlocked(const SshJobRecord& j);
    // The lowest open session of `ai`, or 0 when it has none: who becomes primary when the primary closes.
    std::uint64_t pick_primary_unlocked(const std::string& ai) const;

    store::Store& store_;
    mutable std::mutex mu_;
    void apply_credits_book_unlocked(SessionActivityInputs& sess) const;

    PendingWaitLedger ledger_;
    std::map<std::uint64_t, SessionActivityInputs> sessions_;
    std::map<std::uint64_t, SessionMeter> meters_;
    std::map<std::uint64_t, SessionAgentsRecord> agents_;
};


// ---- R245: Knight Rider <= 1/2 Row Width Cap Metadata ----

struct KnightRiderCapMetadata {
    std::uint32_t requested_agents = 0;
    std::uint32_t rendered_lamps = 0;
    std::uint32_t overflow_agents = 0;
    bool clipped = false;
    float bar_width_pt = 0.0f;
    float max_bar_width_pt = 0.0f;
};

[[nodiscard]] KnightRiderCapMetadata compute_knight_rider_cap(std::uint32_t active_agents,
                                                              float row_width_pt,
                                                              float cell_width_pt = 17.3f,
                                                              float gap_pt = 4.0f) noexcept;

[[nodiscard]] KnightRiderCapMetadata replicated_knight_rider_cap(const WindowSync& win,
                                                                 std::uint64_t session_id,
                                                                 LinkPhase phase,
                                                                 std::uint64_t heard_ms_ago,
                                                                 float row_width_pt,
                                                                 CursorState* out_state = nullptr) noexcept;

// ---- R243: Seal Growing Streaming Text Before Command Execution ----

enum class SyncedTranscriptKind : std::uint8_t {
    Person = 0,
    Ai = 1,
    CommandNotice = 2,  // any notice; v1's EntryKind::Notice
    Tool = 3,           // one line for a tool the AI used, "<name>: <what it acts on>"
    Bus = 4,            // another AI's message: its sender on the first line, then what it said
};

struct SyncedTranscriptEntry {
    std::uint64_t entry_seq = 0;
    std::uint64_t turn_id = 0;
    SyncedTranscriptKind kind = SyncedTranscriptKind::Ai;
    bool sealed = true;
    bool continues = false;
    std::string text;
    bool peer = false;
    // Marks of a notice (v1.0.80 src/sync/sessions.h SessionEntry): it answers the person's own command or act; it
    // says the AI's context was compacted; the byte where its technical detail starts; the byte where the account's
    // email ends in a switch notice. Zero: none. Head format 1 carries none of them.
    bool answer = false;
    bool compaction = false;
    std::uint32_t detail_start = 0;
    std::uint32_t account_email_end = 0;
};

[[nodiscard]] store::Bytes encode_synced_transcript(std::uint64_t session_id,
                                                    std::uint64_t open_turn_id,
                                                    const std::vector<SyncedTranscriptEntry>& entries);
[[nodiscard]] bool decode_synced_transcript(store::ByteSpan data,
                                            std::uint64_t& out_session_id,
                                            std::uint64_t& out_open_turn_id,
                                            std::vector<SyncedTranscriptEntry>& out_entries);

// Window-side check verifying R243 (every entry before any CommandNotice is sealed, strictly
// monotonic entry_seq, and post-command streaming resumes as continues=true). Zero-allocation over a
// head in the legacy whole format; a head with entry records (transcript_log.h) is assembled first.
[[nodiscard]] bool verify_replicated_r243_sealed(const WindowSync& win,
                                                 std::uint64_t session_id,
                                                 std::uint32_t* out_entry_count = nullptr) noexcept;

class SessionTranscriptSequencer {
public:
    explicit SessionTranscriptSequencer(store::Store& store);

    [[nodiscard]] Status append_streaming_ai(std::uint64_t session_id,
                                             std::uint64_t turn_id,
                                             std::string_view delta);
    // R243: Atomically seals any growing unsealed AI text chunk BEFORE committing the command notice.
    [[nodiscard]] Status seal_growing_text_before_command(std::uint64_t session_id,
                                                          std::string_view command_notice);
    [[nodiscard]] Status finish_turn(std::uint64_t session_id, std::uint64_t turn_id);
    [[nodiscard]] std::vector<SyncedTranscriptEntry> entries_for(std::uint64_t session_id) const;

private:
    struct SessionState {
        std::uint64_t next_seq = 1;
        std::uint64_t open_turn_id = 0;
        bool next_chunk_continues = false;
        std::vector<SyncedTranscriptEntry> entries;
    };
    store::Status persist_unlocked(store::Transaction& tx, std::uint64_t session_id, const SessionState& st);

    store::Store& store_;
    mutable std::mutex mu_;
    std::map<std::uint64_t, SessionState> states_;
};

}  // namespace nexus::app::sync
