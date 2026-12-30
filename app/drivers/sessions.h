#pragma once

#include "driver_ending.h"
#include "recovery.h"
#include "../store/store.h"
#include "adapters.h"
#include "bus_given.h"
#include "grok_batch.h"
#include "credits.h"
#include "harness_update.h"
#include "memory_loader.h"
#include "meter.h"
#include "muse_boot.h"
#include "usage_book.h"
#include "child_process.h"
#include "protocol.h"
#include "claude_title.h"
#include "session_record.h"
#include "status.h"
#include "stderr_tail.h"
#include "transcript_list.h"
#include "wall_spec.h"

#include <algorithm>
#include <cstdint>
#include <deque>
#include <map>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::drivers {

struct DriverFaultToggles {
    bool allow_overlapping_turns = false;
    bool wake_while_throttled = false;
    bool allow_admin_start_zero_quota = false;
    bool drop_turn_return_on_crash = false;
    bool allow_dirty_instructions = false;
    bool send_cancel_on_person_preempt = false;
    bool allow_unsealed_notice_order = false;
    bool ignore_manage_subagents_kill = false;
    bool unbounded_queue_steers = false;
    // Reversed witness (AppDriversTrace, faulty walk strandchildwake): the children's wake only marks wake_pending.
    bool strand_child_wake = false;
    bool forget_turn_gives = false;
    bool forget_steer_gives = false;
    bool stop_keeps_gives = false;
    bool peer_steer_while_held = false;   // the walk's fault: another AI's steer goes into a held turn
    // owed_work_walk.cpp's faults (AppOwedWork.tla): what a restart left owed waits for a prompt; the AI is told to go on
    // again at every restart that word waits through; background work a restart cut leaves no mark.
    bool owed_never_starts = false;
    bool go_on_twice = false;
    bool forget_children = false;
    // What was left owed opens on a stopped AI; failed starts are not counted out.
    bool owed_starts_stopped = false;
    bool starts_never_held = false;
    // The failures (recovery.cpp): a dead driver or a failed turn is owed nothing; a recovery does not wait; a restart
    // drops the one owed; an idle AI whose driver was alive is down after a restart; a stop has no deadline.
    bool no_recovery = false;
    bool recover_at_once = false;
    bool recover_forever = false;
    bool strand_failed_start = false;  // a start that fails for a prompt leaves it waiting for the next one
    bool forget_go_on = false;
    bool idle_down = false;
    bool hung_stop = false;
};

struct SessionConfig {
    std::string session_id; // local numeric/id part -> global `<server_guid>.<session_id>`
    std::string ai_name;
    Harness harness = Harness::Claude;
    std::string account;
    bool account_has_fallback = false;
    // The account is billed by API key, not a subscription (accounts.json "billing": "api"): it has no included usage,
    // so the usage book keeps no windows for it (v1 Hub::reportQuota, hub.cpp:3853).
    bool api_billed = false;
    std::string binary;
    std::string account_home;
    std::string project_dir;
    // The AI's instance (ais.json) the session belongs to, when it is not its default one: the engine takes its
    // directory from there at each open.
    std::string instance;
    std::string memory_dir;
    // ais.json's "memory": false (v1's --no-memory, src/server/home.cpp addMemory): no memory directory, and the
    // harness's own memory is turned off too (Claude's autoMemoryEnabled, Codex's memories, Grok's GROK_MEMORY).
    bool memory_off = false;
    std::string model;
    std::string effort;
    // No admin field: whether a session's AI is admin (unwalled, and allowed Mock) is never taken from the config or
    // its stored record, only from the server's seat registry through set_admin_authority at each start.
    bool limited = true;
    bool include_project_tools = true;
    bool native_bus_sender = false;
    unsigned max_subagents = kDefaultMaxSubagents;
    std::vector<std::string> read_dirs;
    std::vector<std::string> keep_out;
    std::vector<std::string> deny_write;
    // Outbound TCP ports the walled driver may reach on any host; unset keeps WallOptions' default ({"443"}).
    std::optional<std::vector<std::string>> net_tcp;
};

// A harness with goals of its own, set and cleared by its own command (docs/goals.md, "Per harness").
[[nodiscard]] bool harness_holds_goals(Harness h) noexcept;
inline constexpr std::string_view kGoalClear = "/goal clear";
// Whether the person's stop ends this harness's driver once it is idle. As v1, every one: what a harness keeps for later, a
// timer or a loop, ends only with its process.
[[nodiscard]] constexpr bool stop_ends_driver(Harness) noexcept { return true; }
// How the driver of an AI the person stopped ended (v1 Supervisor::retire), told in last_end.
inline constexpr std::string_view kEndedAfterStop = "ended after the person's stop, to clear its harness's own tasks and timers";

struct SessionSnapshot {
    std::string global_id; // `<server_guid>.<session_id>`
    SessionConfig config;
    std::uint64_t next_turn = 1;
    std::uint64_t open_turn = 0; // 0: no turn open (separate from child_count!)
    std::string vendor_session_id;
    bool driver_alive = false;
    bool durable_live = false; // A2 persisted EndedWork mark
    bool driver_down = false;
    std::int64_t last_driver_pid = 0;
    std::optional<int> last_exit_status;
    bool sign_in_held = false;
    // The nexus_own declarations with a lower number were made before the person cleared this conversation: they hold its
    // cursor blue no more (v1 Hub::conversationStart). 0: never cleared.
    std::uint64_t declared_before = 0;
    bool stopped_by_person = false; // the person's stop (app/common/stop_rule.h): only the person opens a turn
    // A ready /restart cleared the stop. Mail from other AIs stays held until the person's next prompt.
    bool await_person = false;
    // Failed starts (v1 Supervisor::failed_ and held_, supervisor.cpp:1893-1929; app/drivers/peer_start.h): drivers in a
    // row that ended before they finished a turn, and whether nexus has stopped starting this one after
    // kMaxFailedStarts of them. Any prompt, the person's or another AI's, tries again from a count of 0.
    std::uint32_t failed_starts = 0;
    bool starts_held = false;
    // A recovery is owed for work a failure cut (recovery.h): the server after this one tells the AI to go on (v1
    // DriverState::working, supervisor.cpp markWorking).
    bool go_on_owed = false;
    bool sign_in_go_on_owed = false; // work cut by a confirmed login refusal; the login hold itself is transient
    bool wake_pending = false;
    std::string goal;               // what the harness says its goal for the session is (session_goal.cpp); empty: none
    // A goal nexus keeps itself, for a harness with none of its own: when its text goes to the AI again; 0: not one.
    std::uint64_t goal_next_ms = 0;
    // The person's stop ended a goal the harness holds: its clear goes before their next prompt.
    bool goal_clear_owed = false;
    // The driver's own wake (a Wake, or its children ending with wakeRequired) kept through a credits hold, its
    // prompt; sent as that wake once the hold ends, taken by any turn that opens first (v1 Supervisor heldWake_).
    std::string held_wake;
    std::uint32_t child_count = 0; // active background subagents (does NOT make turn_open == true)
    bool stopped_children = false; // /stop covers the reported children even after their turn ends
    std::vector<std::string> child_labels;
    std::vector<std::string> child_models;
    std::vector<std::string> child_efforts;
    std::vector<std::uint8_t> child_programs; // proto::ChildAgents::programs
    struct QueuedPrompt {
        std::string text;
        bool is_peer = false;
        bool is_wake = false;
        // Its transcript entry is written already (row 5.3: a prompt v1 had given its driver, or mail v1 held, which
        // the importer's gate gives this driver once v1 is stopped): its turn opens with no second entry.
        bool shown = false;
        // What the transcript shows of it when its turn opens (submit_prompt's bus_shown). Not given: the prompt
        // itself. Given and empty: nothing, for its entry is there already (a steer given back) or there is none.
        std::optional<std::vector<std::string>> bus_shown{};
        std::vector<std::string> bus_ids{};  // whose each of bus_shown is (TranscriptItem::source)
        // The harness's own goal command (goal_command.cpp): sent as it is, alone, with nothing of nexus's before it.
        bool command = false;
        std::uint64_t give = 0;
        // A bus delivery that carries only timed notes follows timer settlement, even when it uses the peer route.
        bool timer_only = false;
        std::uint64_t replay_order = 0;
        bool resumes_stopped_session = false;
        bool restored_opener = false;  // mail steered into this person's deferred turn follows its opening prompt
        // The request of a turn that a limit ended (limit_moves.cpp): the AI goes on with it where it was cut. One of the
        // harness's own, or nexus's word to go on, says so by itself.
        bool unfinished = false;
        bool goes_on = false;   // a wake that has the AI go on: the clear of a goal the person stopped goes before it
        std::string source{};   // the TranscriptItem::source of its entry, for one shown already; a message's is in its text

        static QueuedPrompt go_on(std::string words) {
            QueuedPrompt p{std::move(words), false, true};
            p.goes_on = true;
            return p;
        }
    };
    std::deque<QueuedPrompt> queue;
    std::uint64_t stopped_open_turn = 0; // a durable /stop whose open turn has not ended yet
    std::uint64_t take_queue_stopped_turn = 0; // an empty Enter interrupted this turn without clearing its queue
    // An already shown person's prompt held behind Claude's own turn or Muse's model change.
    // At the first write boundary only its turn number remains, never an exact retry.
    std::optional<QueuedPrompt> deferred_person_prompt;
    // An accepted self timer or queue-owned peer prompt without a bus attempt waits here before its first write.
    std::optional<QueuedPrompt> deferred_bus_prompt;
    // The same words once written: what the open turn was asked, for a limit that refuses it. Never beside one that is
    // still deferred, which becomes this at its write; meaningless with no turn open.
    std::optional<QueuedPrompt> turn_request;
    std::uint64_t deferred_write_turn = 0;
    bool deferred_write_is_self_timer = false;
    // An attempt belongs to either this turn or its durable queue. Only the former is replayed by the bus.
    std::uint64_t opening_give = 0; // which of the turn's attempts opened it, if any
    std::vector<std::uint64_t> turn_gives;
    std::vector<std::uint64_t> unwritten_turn_gives;
    std::vector<std::uint64_t> cut_gives;
    std::vector<std::uint64_t> unwritten_cut_gives;
    std::uint32_t return_owed = 0; // unconfirmed cut-turn RETURNED / ended-work notices
    bool return_carried = false;   // RETURNED notice sent in current unconfirmed turn
    std::uint32_t return_sent_count = 0;
    std::string last_return_notice;
    // What became of the background work of the driver before this one (ended_work.h, v1's notice ended-work-<n>), owed
    // to the AI at the front of its next prompt. Apart from RETURNED above, which speaks of a cut turn.
    EndedWorkNotice ended;
    std::string instructions_commit_sha;
    std::string instructions_sha256;
    // Grok and Muse: the standing instructions ride the first prompt of a conversation the driver began (row 1.16).
    // Kept with the vendor's session id: a driver that stops between opening the conversation and its first prompt
    // resumes one that never had them.
    bool instructions_owed = false;
    // v1's rules for a harness's conversation (v1.0.80 src/server/supervisor.cpp:2183-2212): the directory it was held
    // in (empty: not known), as the harness keeps it by directory and resumes it only there; and that the next prompt
    // carries a summary of the conversation so far, its harness session having been dropped (fresh_summary.h).
    std::string vendor_session_dir;
    // The directories the session worked in before config.project_dir: a link the AI left in one is still of its making.
    std::vector<std::string> former_dirs;
    // They rode the open turn's prompt. The record is stored before the prompt is written (row 3.8), so a turn cut
    // before its end, by a server that died in between too, owes them again (owe_cut_instructions): told twice does no
    // harm, never told does.
    bool instructions_carried = false;
    void owe_cut_instructions() {
        if (instructions_carried) instructions_owed = true;
        instructions_carried = false;
    }
    // A driver nobody saw end, and the turn it had open if any: ended by a restart of the server, and the AI owed the word
    // of it. recover_from_store does it at a start; the import's gate for a turn v1 had open, so that v2's first start has
    // nothing of it left to write.
    void cut_by_restart();
    // The session goes to another account or harness: its harness conversation stays with the old one, and a summary of it is
    // owed when anything was said.
    void disown_conversation();
    bool loaded_from_dirty_tree = false;
    bool open_turn_is_peer = false;
    bool open_turn_is_wake = false;
    bool turn_errored = false;
    bool turn_answered = false;
    // Last terminal turn outcome. The driver manager owns persistence and lifecycle.
    // Only safe-to-replicate codes and redacted messages belong here.
    bool last_turn_errored = false;
    std::string last_error_code;
    std::string last_error_message;
    bool mcp_wait_active = false;
    std::string mcp_wait_nonce;
    std::string mcp_wait_tool;
    std::uint32_t mcp_preempt_count = 0;
    std::string last_mcp_yield_notice;
    bool last_steer_sent_cancel = false;
    std::string growing_text;
    bool growing_continuing = false;
    struct PendingSteer {
        std::uint64_t steer_id = 0;
        std::string text;
        bool person = true;
        std::optional<std::vector<std::string>> bus_shown{};
        std::uint64_t give = 0;
        // Scrubbed text owned by this pending steer until its write intent commits.
        std::optional<std::string> recovery_text{};
        std::size_t queued_person_parts = 0; // still owned by the original queue until write intent
        std::string queued_person_entry{};    // scrubbed, newly shown text to keep with write intent
        std::vector<std::string> bus_ids{};   // whose each of bus_shown is (TranscriptItem::source)
    };
    std::deque<PendingSteer> pending_steers;
    std::vector<PendingSteer> peer_steers_sent;  // other AIs' messages written into this turn; in memory only
    std::vector<std::uint64_t> in_flight_steers;
    std::vector<std::uint64_t> untaken_steers;
    std::vector<std::uint64_t> delivered_steers;
    std::vector<std::uint64_t> refused_steers;
    bool concurrent_steer_sent = false;
    struct TranscriptItem {
        // v1's EntryKind (src/sync/sessions.h SessionEntry): Tool is one line for a tool the AI used, Bus another AI's
        // message as the person sees it: its sender on the first line ("nexus/<name>" for an AI of this nexus), then
        // what it said.
        enum class Kind { UserPrompt, AiText, Notice, Tool, Bus };
        Kind kind = Kind::Notice;
        std::uint64_t turn = 0;
        std::string text;
        bool peer = false;
        // When it was first stored, in ms of the server's wall clock; 0: not known. Set by the commit that stores it first
        // (SessionRecords::commit), as v1's Hub::storeCommit does, or by the importer (row 5.3) from v1's entry time
        // (v1.0.80 src/store/store.h Entry::at_ms), and kept by every later write of the record. No window is told it.
        std::uint64_t at_ms = 0;
        bool continues = false;     // AiText that goes on the block of the AiText before it, cut there by a message
        bool block_known = false;   // of an AiText v1 stored: `continues` is the whole of it, whatever stands before it
        // Of a Notice, as v1's: it answers the person's own command or act; it says the context was compacted; where
        // its technical detail starts (0: none); where the account's email ends in a switch notice (0: none).
        bool answer = false;
        bool compaction = false;
        std::uint32_t detail_start = 0;
        std::uint32_t account_email_end = 0;
        // Which message or prompt it shows, for words can repeat: of a Bus entry the id its message's envelope names, of a
        // prompt v1 had shown and not yet sent a name of the import's. Empty: not known.
        std::string source{};
        // A usage card a lookup may still write again (update_usage), by its number; 0: not one. In memory only, as the
        // lookup is.
        std::uint64_t usage_card = 0;
        Harness usage_harness = Harness::Mock;  // of a usage card: whose it is, for its lines (format_usage_report)
        // Of a UserPrompt: a goal command shown in the turn it was given into. It is no prompt that the turn was asked.
        bool goal_command = false;
        bool time_unknown = false;  // read from a record that has no time for it: none is made up. In memory only
    };
    TranscriptList<TranscriptItem> transcript;
    // Moves with every message applied and every save: a reader that saw this number and the lengths has seen the texts
    // (engine.cpp projection_stamp). An entry changed in place, its length the same, must move it.
    mutable std::uint64_t revision = 0;
    bool compacting = false;    // the harness compacts the AI's context now; in memory only, as in v1
    // The account the person chose while a turn ran: taken once none is open (session_account.cpp).
    struct NextAccount {
        std::string account;
        Harness harness = Harness::Mock;
        std::string binary;
        std::string account_home;
        std::string model;      // on another harness, chosen since: the session's own are the old one's
        std::string effort;
        bool limited = true;    // SessionConfig's, of this account; one stored without it is limited
        bool api_billed = false;
    };
    std::optional<NextAccount> next_account;
    // The person named the session's account: a limit does not move it (v1 SessionInfo::autoAccount, the other way round).
    bool account_pinned = false;
    // A limit ended the turn (limit_moves.cpp): its request is first in the queue, and no turn opens meanwhile.
    struct Limit {
        enum class Waits : std::uint8_t {
            No,
            Account,    // for the server to choose another account
            Model,      // for the server to choose another model
            Left,       // for the person, an account, the reset or another AI's new message: there was nothing to choose
        } waits = Waits::No;
        bool of_model = false;              // the model's limit, not the account's
        bool request = false;               // the queue's first is what the limit cut: none for a limit of no turn
        bool model_switched = false;        // for this request, once
        std::vector<std::string> tried;     // the accounts that refused this request
        bool chooses() const { return waits == Waits::Account || waits == Waits::Model; }
        bool idle() const { return waits == Waits::No && !model_switched && tried.empty(); }
    } limit;
    std::string account_request;    // the request that last chose an account: one done again changes nothing
    // Closed by the person (session_account.cpp): nothing starts its driver until it is loaded.
    bool closed = false;
    // What the AI is told before its next prompt, shown nowhere, until a turn has carried it; and how much of it the open
    // turn carries.
    std::string note_owed;
    std::uint64_t note_carried = 0;
    // The turn whose own line had them, and the summary below; 0: none. They are owed until the driver speaks of it.
    std::uint64_t told_turn = 0;
    // What a harness that has none of this conversation is told before its first prompt, until it answers the turn that
    // carried it: `summary_text`, or, when that is empty, one made as that prompt goes (fresh_summary.h).
    bool summary_owed = false;
    bool summary_carried = false;       // told_turn's line had it
    std::string summary_text;
    // The account the person sees: the chosen one, even before it is taken.
    // What a driver of it is started with (account_is_now, session_account.cpp).
    SessionConfig shown_config() const;
    const std::string& shown_account() const { return next_account ? next_account->account : config.account; }
    bool harness_changes() const { return next_account && next_account->harness != config.harness; }
    // The harness, model and effort that go with it.
    Harness shown_harness() const { return next_account ? next_account->harness : config.harness; }
    const std::string& shown_model() const { return harness_changes() ? next_account->model : config.model; }
    const std::string& shown_effort() const { return harness_changes() ? next_account->effort : config.effort; }
    std::optional<SessionMeter> meter;
    SessionCredits credits;
    std::vector<std::string> features; // negotiated Hello features (steer, follow-up, settled, limit, check)
    // What friends read of the driver (app/engine/friend_facts.h): in this run's memory only, never in the record.
    std::uint64_t heard = 0;           // counts what the driver said of its own: text, a tool, a child, a turn's end
    std::string tool;                  // the tool its open turn shows last (the name alone), until text or the end
    std::uint64_t tool_at_ms = 0;
    std::string last_end;              // how its last driver ended, and why
    std::uint32_t driver_ends = 0;     // ends told in last_end
};

// A session's durable record (DriverSessionManager::kSessionKind), as the manager writes and reads it: the importer
// (app/migration, row 5.3) writes v1's sessions with these, never by hand.
Bytes encode_session_record(const SessionSnapshot& s);
// `has_transcript`: whether the record had one in it; the store's own is a log (session_record.h).
[[nodiscard]] Status decode_session_record(ByteSpan raw, SessionSnapshot& out, bool* has_transcript = nullptr);
// The session without its transcript, and one entry of it, as the store keeps them.
Bytes encode_session_head(const SessionSnapshot& s);
Bytes encode_transcript_item(const SessionSnapshot::TranscriptItem& item);
[[nodiscard]] Status decode_transcript_item(ByteSpan raw, SessionSnapshot::TranscriptItem& out);

enum class SessionActivity { Working, Busy, Idle, Down };

// What the driver half of the person's blank slate did (DriverSessionManager::blank_slate).
struct DriverBlankSlate {
    std::size_t prompts_dropped = 0;    // the person's queued prompts and queued wakes
    std::size_t steers_dropped = 0;     // the person's steers not yet written into the stopped turn
    std::size_t peer_prompts_kept = 0;  // other AIs' prompts, held until the person prompts
    bool turn_stopped = false;          // an interrupt was written to the harness
};

// Engine Layer A8: Durable Multi-Harness Session Coordinator backed by Engine Layer A2 `app/store`.
class TurnStreamRedactor {
public:
    virtual ~TurnStreamRedactor() = default;
    virtual std::string feed(std::string_view chunk) = 0;
    virtual std::string finish() = 0;
    // Record a cut only if some input is still buffered. After each feed or
    // finish, take the resolved cuts as offsets into that call's output.
    virtual bool mark_cut() = 0;
    virtual std::vector<std::size_t> take_cuts() = 0;
    // Whether the stream is inside something it has not finished deciding on: input still buffered, or a private key
    // block (or a secret token) whose rest it swallows as it comes, buffer empty or not. Text fed now would be read as
    // part of it; a fresh redactor would read it as plain text (row 2.12: a handover waits while this is true).
    virtual bool holds_input() const = 0;
};

// What rides on a turn's prompt after its own words, for the AI alone: sent, never kept in the transcript. taken is
// called once the prompt with it was written to the driver; a turn refused, or whose line has no room for it, leaves
// it with whoever keeps it.
struct TurnRider {
    std::string text;
    std::function<void()> taken;
};
using TurnRiderFn = std::function<TurnRider(const std::string& ai, const std::string& session_id)>;

using TurnRedactorFactory = std::function<std::unique_ptr<TurnStreamRedactor>()>;

struct CorruptSessionRecord {
    std::string key;
    std::string error;
    std::string quarantined_key;
    std::uint64_t quarantined_at_ms = 0;
};

// "2026-12-24T16:00:00Z", as nexus tells an AI a time (driver_jobs.cpp).
std::string utc_of(std::uint64_t now_ms);

struct GrokBatch;

class DriverSessionManager {
public:
    static inline constexpr std::string_view kSessionKind = "driver_session";
    static inline constexpr std::string_view kQuarantinedSessionKind = "driver_session_quarantined";
    // How long, in the caller's now_ms, a driver whose stdout closed may take to exit before it is reset anyway,
    // and the most polls it may take (a bound that holds even if a caller's clock stands still).
    static inline constexpr std::uint64_t kEofReapGraceMs = 250;
    static inline constexpr std::uint32_t kEofReapMaxPolls = 1000;
    // How long a handover waits for a driver's stderr redactor to stop holding input (a key block, a certificate-style
    // block that holds all after it) before it stops that driver instead, as a restart stops one: v1's stop time
    // (src/server/supervisor.h Timing::stop). Never handed over mid-block.
    static inline constexpr std::uint64_t kStderrHoldHandoverMs = 10'000;
    // Each step of a harness's boot (initialize, then the session's open) may take as long as v1 let each of its calls
    // take: 45 s (drivers/rpc/nexus_rpc/driver.py:518, Rpc._call timeout=45). Row 2.3.
    static inline constexpr std::uint64_t kCodexBootStepTimeoutMs = 45'000;
    // TERM, then this long (in the caller's now_ms) before KILL. The loop polls; it does not sleep.
    static inline constexpr std::uint64_t kTermGraceMs = 200;

    struct SeatMcpBinding {
        std::string credential;
        grok_batch::McpCommand mcp_command;
        std::string mcp_socket;
        std::optional<int> dial_fd;
        std::optional<int> owned_child_fd; // closed in parent process immediately after spawn
        std::string mcp_bridge_bin;
        std::string claude_mcp_config_path;
        std::string mcp_config_dir;
    };

    struct SeatMcpProvider {
        std::function<Status(const SessionConfig& cfg, bool admin, bool is_child, SeatMcpBinding& out)> acquire;
        std::function<void(const std::string& session_id, bool is_child)> release;
    };

    using WallWrapper = std::function<Status(const SessionConfig&, const HarnessLaunchOptions&,
                                             std::vector<std::string>&, std::vector<int>&)>;
    using WallEnvWrapper = std::function<Status(const SessionConfig&, const HarnessLaunchOptions&,
                                                std::vector<std::string>&, std::vector<int>&,
                                                std::map<std::string, std::string>&)>;
    // What each start's git is given (GitSettings); not ok: the driver does not start.
    using GitSettingsSource = std::function<Status(const SessionConfig&, bool admin, bool look, GitSettings&)>;  // look: nothing is made
    void set_git_settings_source(GitSettingsSource fn) { git_settings_source_ = std::move(fn); }
    void set_wall_wrapper(WallWrapper fn) {
        wall_wrapper_ = std::move(fn);
        wall_env_wrapper_ = nullptr;
    }
    void set_wall_env_wrapper(WallEnvWrapper fn) {
        wall_env_wrapper_ = std::move(fn);
        wall_wrapper_ = nullptr;
    }
    void set_seat_mcp_provider(SeatMcpProvider provider) { seat_mcp_provider_ = std::move(provider); }
    const SeatMcpBinding* active_seat_mcp(const std::string& session_id) const;
    const SeatMcpBinding* active_child_seat_mcp(const std::string& session_id) const;
    // The batch behind nexus_child_batch: a Grok session's with its project tools, null for any other (grok_batches.cpp).
    grok_batch::GrokBatchRunner* grok_batch_runner(const std::string& session_id);
    Status acquire_child_seat_mcp(const std::string& session_id, SeatMcpBinding& out);
    void release_child_seat_mcp(const std::string& session_id);

    // Claude's sign-in, as v1.0.80 hands it (drivers/claude/src/wall.ts spawnWithToken, account.ts): the account's
    // token reaches Claude on a descriptor, never in its environment or arguments. Asked at every Claude start, before
    // anything is written or spawned. It answers ok with fd_out the read end of a pipe that holds the token and its
    // newline, its write end already closed, close-on-exec (start_driver keeps it open in the child, names it in
    // CLAUDE_CODE_OAUTH_TOKEN_FILE_DESCRIPTOR and closes its own copy once the child is spawned or the start fails),
    // or a refusal, which stops the start: an account with no token is refused (no-credential, as v1), so Claude never
    // starts to find a login of its own. The engine sets it at open (app/engine/claude_token.h). With none set (a
    // manager outside the engine: the drivers' own tests) Claude starts with no descriptor.
    using ClaudeTokenSource = std::function<Status(const SessionConfig&, int& fd_out)>;
    void set_claude_token_source(ClaudeTokenSource fn) { claude_token_source_ = std::move(fn); }

    // The server renews some Claude logins itself (app/engine/claude_renewals.h). A start waits for a renewal in the start
    // gate (set_login_gate, start_gate.cpp), asked with owes_go_on for a session whose own token was refused; this is the
    // refusal's half: a driver's token was refused, and true says that a renewal answers it (login_renewed, login_answered
    // or login_lost bring that), so nobody is asked to sign in before it does.
    using LoginRefused = std::function<bool(const std::string& account)>;
    void set_login_refused(LoginRefused fn) { login_refused_ = std::move(fn); }
    // Whether a renewal of the account's login is out, or about to be: the token its drivers hold may end any moment. A turn
    // then opens on a fresh driver, whose start waits for the answer in the gate.
    using LoginChanging = std::function<bool(const std::string& account)>;
    void set_login_changing(LoginChanging fn) { login_changing_ = std::move(fn); }
    // Whether a turn of the session was cut by a refused login and goes on by itself; the person's prompt ends that.
    bool owes_go_on(const std::string& session_id) const;
    // Asks, off the loop, whether the provider of a harness's login can be reached (v1 reach.py cut): the harness's own log
    // since `since_ms` (0: not looked at), then a connection to the sign-in host. Answered once by login_reach_answer with
    // the same `check`; false when it cannot be asked. With none set, a refusal is believed as it is.
    using LoginReach = std::function<bool(const SessionConfig&, std::uint64_t check, std::uint64_t since_ms)>;
    void set_login_reach(LoginReach fn) { login_reach_ = std::move(fn); }
    // `why`: the network's cause in a few words, or empty when the host answered.
    // For the walk: "ok", "asking", "cut" or "recheck".
    std::string_view login_reach_state(const std::string& session_id) const;
    Status login_reach_answer(const std::string& session_id, std::uint64_t check, std::string_view why, std::uint64_t now_ms);
    // The accounts Claude drivers run on, each with the program they run and whether work holds its token (v1
    // Drivers::accountUse: a turn or a background agent; a driver whose token was refused holds none).
    struct LoginUse {
        std::string account;
        std::string binary;
        bool alive = false;
        bool busy = false;
    };
    std::vector<LoginUse> claude_login_uses() const;
    // Whether an open tab on `account` waits for its login: a start, a cut turn's "go on" or a prompt.
    bool login_waited_for(const std::string& account) const;
    // The account's stored login works: what waited for it goes on. `renewed`: its token is a new one, so a driver
    // started before is replaced at its next turn.
    std::vector<std::string> login_renewed(const std::string& account, bool renewed, std::uint64_t now_ms);
    // The login is lost: the account is signed out, its sessions without an open turn wait for the person, and a start
    // that waited is refused.
    void login_lost(const std::string& account, std::uint64_t now_ms);

    // The admin AI's shell guards (hook_calls.h). With a judge set, an admin Claude driver registers nexus's
    // PreToolUse hook at its start and each hook call it asks is handed to the judge, on the loop; the judge answers
    // later through answer_hook_call, which writes the answer only to the launch that asked, and at most once.
    void set_guard_judge(GuardJudge judge) { guard_judge_ = std::move(judge); }
    Status answer_hook_call(const std::string& session_id, std::uint64_t launch, const std::string& request_id,
                            const std::optional<std::string>& deny_reason);
    // The calls a session's driver asked and nexus has not answered (tests, the walk).
    const HookCallLedger* hook_call_ledger(const std::string& session_id) const;
    // What the conversation says when the person's prompt was kept because no driver could start, given why. The engine
    // answers from Starlark (scripts/views/driver_notices.star). With none set, or no answer, the reason stands alone.
    using StartRefusedWords = std::function<std::string(const std::string& reason)>;
    void set_start_refused_words(StartRefusedWords fn) { start_refused_words_ = std::move(fn); }

    // Whether this build of the library may start a Mock-harness driver for a non-admin session. Only the test
    // variant (nexus_app_drivers_mock_on, compiled with NEXUS_DRIVERS_MOCK_HARNESS=1) answers true: a Mock driver
    // never goes through the wall, so in every other build a non-admin Mock session is refused at start.
    static bool mock_harness_allowed_in_build() noexcept;

    // Whether an AI is admin: the server's authority, asked by ai_name at every start (the engine answers from the
    // vault's seat registry, SeatRecord::is_admin). With none set, every AI is non-admin, so walled or refused.
    using AdminAuthority = std::function<bool(const std::string& ai_name)>;
    // Why a session's driver may not start with what the server's files say now, or empty: asked at each start, before
    // anything is written or spawned (app/engine/tab_start.h).
    using StartRefusal = std::function<std::string(const SessionConfig& cfg)>;
    void set_start_refusal(StartRefusal fn) { start_refusal_ = std::move(fn); }
    void set_admin_authority(AdminAuthority fn) { admin_authority_ = std::move(fn); }
    bool seat_is_admin(const std::string& ai_name) const { return admin_authority_ && admin_authority_(ai_name); }

    // The names of the tools a session's own endpoint serves its harness (the engine: its broker's list for that AI).
    // Grok, Antigravity and Muse ask before each tool call, and only a call to one of these is allowed (row 2.4): with
    // none set, or for a session without project tools, none is.
    using ServedTools = std::function<std::set<std::string>(const SessionConfig&)>;
    void set_served_tools(ServedTools fn) { served_tools_ = std::move(fn); }

    // The engine sets the named environment lookup and the platform roots the driver wall already reads.
    // At each start the manager adds the session's roots and includes the selected Xcode root for Codex's PATH.
    // The lookup runs on the caller's thread and must not block.
    void set_engine_env(EngineEnvLookup lookup, std::vector<std::string> walled_system_reach,
                        std::vector<std::string> walled_codex_sdk_reach = {}) {
        engine_env_ = std::move(lookup);
        walled_system_reach_ = std::move(walled_system_reach);
        walled_codex_sdk_reach_ = std::move(walled_codex_sdk_reach);
    }
    const std::vector<std::string>& walled_system_reach() const { return walled_system_reach_; }

    // The plain sentence for a failure the person is told of (driver_messages.h): the message id, the AI, its harness and
    // the cause in, the words out; empty when there are none, and the technical text then stands alone. The engine
    // answers from scripts/views/driver_messages.star. With none set every failure's own text is shown as it is.
    struct FailureFacts {
        std::string id;
        std::string ai;
        std::string harness;
        std::string cause;
    };
    using FailureWords = std::function<std::string(const FailureFacts&)>;
    void set_failure_words(FailureWords fn) { failure_words_ = std::move(fn); }

    // Where the manager's operational log lines go, one line each without its newline. With none set they go to
    // stderr. A test sets one to read them.
    using DriverLog = std::function<void(std::string_view line)>;
    void set_driver_log(DriverLog fn) { driver_log_ = std::move(fn); }

    // Live tabs only (v1 liveSessionsOf). Unset means every session record is live, which driver unit tests use.
    // The engine answers from the bus: an archived session is a closed tab and /restart skips it.
    using LiveSession = std::function<bool(const std::string& session_id)>;
    void set_live_session(LiveSession fn) { live_session_ = std::move(fn); }

    // The return summary the person's prompt opens a turn with ("" for none), as v1 Supervisor::Config::returnSummary; and
    // that `given`, what of it the prompt had, was written to the driver ("" when there was none to give): one whose line
    // waited and came back unwritten is owed still. A turn of another AI's message has its own
    // from the bus. Never the person's transcript's.
    using ReturnSummary = std::function<std::string(const std::string& session_id)>;
    using ReturnGiven = std::function<void(const std::string& session_id, const std::string& given)>;
    void set_return_summary(ReturnSummary fn, ReturnGiven given) {
        return_summary_ = std::move(fn);
        return_given_ = std::move(given);
    }

    // Whether the person has this AI stopped, as the bus holds it for the whole AI. Unset: each session's own mark is
    // all there is. What a restart left owed is not started while it says so.
    using AiStopped = std::function<bool(const std::string& ai_name)>;
    void set_ai_stopped(AiStopped fn) { ai_stopped_ = std::move(fn); }

    ~DriverSessionManager();
    // End the drivers in parallel with their v1 grace periods (driver_ending.h), then finish all job sweeps.
    // A job found at the end of a driver's grace can take the total to about 6.1 s, plus polling and I/O.
    // Driver output is drained to keep them from blocking. shutdown() follows.
    void end_drivers();
    void end_drivers(const std::function<std::uint64_t()>& now_ms, const std::function<void(int)>& wait_ms);
    // Release owned processes while the redactor and host are still valid.
    // Late starts must remain refusals until the engine constructs a new manager.
    void shutdown();
    // Reads and fits a prompt's pictures off the loop, then calls `done` on it (app/engine/image_fitter.h). A prompt or a
    // steer that names pasted files is not sent before they are read; what waits behind it waits with it. With none set
    // they are read as the line is encoded, and only a PNG can be made smaller. False: it could not be started.
    struct PromptImagesJob {
        std::string prompt;
        std::string cwd;
    };
    using ImageFitter = std::function<bool(PromptImagesJob job, std::function<void(PromptImages)> done)>;
    void set_image_fitter(ImageFitter fitter);
    // The prompt whose pictures are being read, "" when none are (a trace walk's).
    std::string images_awaited(const std::string& session_id) const;

    void set_turn_redactor_factory(TurnRedactorFactory factory);
    // Asked each time a prompt opens a turn: the person's, another AI's, or a wake (v1 gives them on wakes too,
    // src/server/supervisor.cpp:2414). Never on a slash command, on a turn nothing is written for, or on a line that waits.
    void set_turn_rider(TurnRiderFn fn) { turn_rider_ = std::move(fn); }
    // Called with an AI's name and each edit of a script that its harness's own tool has done (file_edit.h).
    using ScriptEditedFn = std::function<void(const std::string& ai, const FileEdit&)>;
    void set_script_edited(ScriptEditedFn fn) { script_edited_ = std::move(fn); }

    using ReplaysOpeningGive = std::function<bool(std::uint64_t attempt, bool unwritten)>;
    static Status open(store::Store& store, ProcessHost& host, std::string server_guid, std::string server_home,
                       std::unique_ptr<DriverSessionManager>& out,
                       DriverFaultToggles faults = {}, std::uint64_t now_ms = 0,
                       const ReplaysOpeningGive& replays_opening_give = {});

    // A successful swap adopts compatible held drivers and stops any remaining held drivers.
    static Status open_for_swap(store::Store& store, ProcessHost& host, std::string server_guid,
                                std::string server_home,
                                const std::map<std::string, HandoverProcessState>& live_handovers,
                                std::unique_ptr<DriverSessionManager>& out,
                                DriverFaultToggles faults = {}, std::uint64_t now_ms = 0,
                                AdminAuthority admin_authority = {}, GuardJudge guard_judge = {},
                                const ReplaysOpeningGive& replays_opening_give = {});
    Status detach_session_for_handover(const std::string& session_id, HandoverProcessState& out);
    Status reattach_held_driver(const std::string& session_id, const HandoverProcessState& state,
                                std::uint64_t now_ms = 0);
    std::int64_t driver_pid(const std::string& session_id) const;
    std::set<std::string> seats_with_live_processes() const;
    // Every session of `ai_name` on `harness`, closed ones too, starts its next conversation afresh: the harness's home
    // it was held in is no longer the AI's. Refused while one of them runs.
    Status forget_conversations(const std::string& ai_name, Harness harness, const std::string& home);

    Status create_or_update_session(const SessionConfig& cfg);
    const SessionSnapshot* session(const std::string& session_id) const;
    // Fail-stop (row 3.8, as v1's src/server/server.cpp:3180): a commit the store failed (an I/O error) leaves it
    // refusing every later commit until it is reopened. The call that met it returns that Failed status having written
    // nothing to a harness, woken no one and told no one of it, with memory as the store has it; the engine then stops
    // without acting on anything since, and starts again from the store. True from that commit on.
    bool store_failed() const { return store_.failed(); }
    const HarnessAdapter* adapter(const std::string& session_id) const;
    std::vector<std::string> session_ids() const;
    // Every directory the AI's sessions work in or worked in before, and their account homes: where it can have put a link.
    std::vector<std::string> written_dirs(std::string_view ai_name) const;
    // Next in key order, wrapping to the beginning. Empty when there are no sessions.
    std::string next_session_id(const std::string& after) const;
    const std::vector<CorruptSessionRecord>& corrupt_sessions() const { return corrupt_sessions_; }

    // Loads standing instructions strictly from HEAD^{commit} + safe MEMORY.md; configures Antigravity room if needed.
    Status load_instructions_and_room(const std::string& session_id, const CommittedInstructionsRequest& req,
                                      const GitRunner& git = nullptr, const RealpathFn& realpath_fn = nullptr);
    // Row 1.16 part 2b: the same with the definition already read (the engine's CommittedDefinitionLoader reads it
    // with git inside the AI's wall): the committed text becomes the base of the session's startup text.
    Status apply_committed_instructions(const std::string& session_id, const CommittedInstructionsResult& res);


    // Row 1.16: v1 resolves an AI's definition at every driver start and refuses the start when it cannot. With a
    // requirement set, start_driver for an AI it names only marks the start as wanting its definition and returns ok
    // with no driver; prompts wait in the session's queue, as for Codex's boot. The engine takes the wanting sessions
    // on its next pass (take_wanted_definitions: never inside the start, since a /restart stops the AI's jobs after
    // its start), reads each definition off the loop, and lands it: the driver then starts on it and the queue goes,
    // or the start is refused with the reason and the queue stays. One landing is good for one start. A person's stop
    // ends the wait. The state machine is app/engine/models/StartDefinition.tla.
    using DefinitionRequired = std::function<bool(const std::string& ai_name)>;
    void set_definition_required(DefinitionRequired fn) { definition_required_ = std::move(fn); }
    std::vector<std::string> take_wanted_definitions();
    Status definition_landed(const std::string& session_id, const Status& read, const CommittedInstructionsResult& result,
                             std::uint64_t now_ms);
    enum class DefinitionWait : std::uint8_t { None = 0, Wanted = 1, Loading = 2, Fresh = 3 };
    DefinitionWait definition_wait(const std::string& session_id) const;
    // The start's second need, its account's login: asked at each start once its definition is there, and again when
    // login_answered says that something of the account has changed. Ready launches; Waits keeps the start waiting, the
    // asked one having to call login_answered(account) when it knows; Refused, with why, ends the start (start_gate.cpp).
    // It must not block: it says what is known now. Mock has no login. With no gate set, nothing is waited for.
    enum class StartAnswer : std::uint8_t { Ready, Waits, Refused };
    using LoginGate = std::function<StartAnswer(const SessionConfig& cfg, std::string& why)>;
    void set_login_gate(LoginGate fn) { login_gate_ = std::move(fn); }
    // No driver starts, whoever asks: an imported server before the person's word (app/engine/import_hold.h).
    void hold_all_starts(bool held);
    // Whether a start of this session would get its wall: as start_driver builds it, and nothing is started or written. Ok for
    // the admin, who has none.
    [[nodiscard]] Status check_wall(const std::string& session_id) const;
    Status login_answered(const std::string& account, std::uint64_t now_ms);
    // Whether the session's start waits for one of its needs now, with no driver.
    bool start_waits(const std::string& session_id) const;
    // Whether a driver started for it now is not ready for a prompt at once: it boots, or its start may have to wait.
    bool starts_before_prompt(const std::string& session_id) const;
    // Whether the idle driver that runs is ended and started again before it is given another prompt: what decided its
    // launch has changed, or it was handed over with its instructions unread.
    bool starts_again_first(const std::string& session_id) const;
    // Whether its tab is open (set_live_session); true with no one to ask.
    bool tab_is_open(const std::string& session_id) const { return session_is_live(session_id); }
    // Every session record that `work` stores goes in one commit, when it returns: at a store of a real size a commit can
    // write the whole of it, and a server's first open may change every tab. A driver started meanwhile commits first.
    Status in_one_commit(const std::function<Status()>& work);

    // Spawns driver process (setting durable_live BEFORE spawn so unseen crash preserves RETURNED).
    // dial_fd: the MCP project bridge's descriptor (v1's --dial-fd); kept across the spawn and the wall.
    Status start_driver(const std::string& session_id, std::vector<int> preserve_fds = {},
                        std::optional<int> dial_fd = std::nullopt);

    // Submits a prompt (user or peer): opens a turn immediately if idle, else appends to queue (`OneTurn`).
    // bus_shown: with another AI's prompt, what the person sees of each message in it (TranscriptItem::Kind::Bus: the
    // sender, a newline, the text), an entry each when the turn opens; empty shows none, and left out shows the prompt.
    Status submit_prompt(const std::string& session_id, std::string prompt, std::uint64_t* turn_out = nullptr,
                         bool is_peer = false, std::uint64_t now_ms = 0,
                         std::optional<std::vector<std::string>> bus_shown = std::nullopt,
                         bool* delivery_uncertain = nullptr);

    // Tracks blocked MCP tool waits for live person-steer preemption on prompt-queuing harnesses (Antigravity).
    Status begin_mcp_wait(const std::string& session_id, std::string call_id, std::string tool_name = "mcp");
    Status finish_mcp_wait(const std::string& session_id, std::string_view call_id);

    enum class SteerFailure { Other, Uncertain, TooLarge };

    // Sends mid-turn steer (`steer` feature); when `person == true` on a prompt-queuing harness blocked in MCP,
    // immediately preempts the MCP wait with a fast yield notice without sending `session/cancel`.
    Status steer_open_turn(const std::string& session_id, std::string text, bool person = true,
                           std::string* yield_notice_out = nullptr, std::uint64_t now_ms = 0,
                           std::optional<std::vector<std::string>> bus_shown = std::nullopt,
                           SteerFailure* failure = nullptr, std::size_t queued_person_parts = 0,
                           std::string queued_person_entry = {});

    static constexpr std::string_view kSplitBeforeQueue = "mixed wake needs separate queue entries";
    static constexpr std::string_view kPromptLineTooLarge = "prompt line exceeds harness max write line bytes";

    // Row 3.8 (BUS-1 restart half): submit_prompt and a peer's steer_open_turn for a prompt the bus hands over. The
    // session record that first takes the prompt (the turn it opens, the steer it is about to send, the queue it joins)
    // is stored in one transaction with the bus attempt (bus_given.h); bus_given reads it back by bus session.
    Status submit_bus_prompt(const std::string& session_id, std::string prompt, const BusGive& give,
                             std::uint64_t* turn_out = nullptr, bool is_peer = true,
                             std::optional<std::vector<std::string>> bus_shown = std::nullopt,
                             bool* delivery_uncertain = nullptr);
    Status steer_bus_turn(const std::string& session_id, std::string text, const BusGive& give,
                          std::optional<std::vector<std::string>> bus_shown = std::nullopt,
                          SteerFailure* failure = nullptr);
    // Takes out of `shown` the entries at `before` (of mail a cut turn was given before, in rising order) that the
    // transcript has: each is shown once (v1 Hub::replayPrompt adds none). One that never got its entry stays. `ids` names
    // each of `shown` and loses the same ones: one whose id an entry has is left out wherever it stands (mail v1 held).
    void leave_out_shown(const std::string& session_id, const std::vector<std::size_t>& before,
                         std::vector<std::string>& shown, std::vector<std::string>* ids = nullptr) const;
    // What the person sends next to this session is the outbox's `request`; empty ends it. person_gave: the session's stored
    // record holds that one, so it is never handed over again (bus_given.h).
    void person_gives(const std::string& session_id, const std::string& request);
    [[nodiscard]] bool person_gave(const std::string& session_id, const std::string& request) const;
    BusGiven bus_given(std::uint64_t bus_session) const;

    // Whether a message of the person's waits behind the open turn of a harness that takes none while it works
    // (Antigravity): a tool the turn waits on is then ended, so that the message runs (v1 driver.py
    // has_pending_person_steer).
    [[nodiscard]] bool person_waits_behind_turn(const std::string& session_id) const;
    // Whether a tool call asked while `turn` was open is the AI's own, so that a message of the person's waits behind it, and no
    // sub-agent's. On Codex and Muse a sub-agent's come over the same connection: their own are those of the open turn, one
    // left from an earlier turn being a sub-agent's (v1 driver.py renew), and Codex says besides whether it is in one. Never on
    // Claude, as in v1 (drivers/claude/src/driver.ts steer): the message is in the turn, and Claude reads it when the call has
    // ended by itself.
    [[nodiscard]] bool turn_waits_on(const std::string& session_id, std::uint64_t turn) const;
    // The person has a message go in now (an empty Enter, a /goal): `end` ends the tool calls the session's AI is in, which
    // hold it up, and says whether it ended one (engine/live_calls.h).
    void set_end_calls(std::function<bool(const std::string& session_id)> end) { end_calls_ = std::move(end); }

    bool has_queued_bus_attempt(std::uint64_t attempt) const;
    std::vector<std::uint64_t> cut_gives(const std::string& session_id) const;
    std::vector<std::uint64_t> unwritten_cut_gives(const std::string& session_id) const;
    Status cut_gives_requeued(const std::string& session_id);
    // A Muse session's stuck line (muse_spawns.h, muse_stuck_line.cpp): when its host owes the line and a turn is open,
    // steers `text` into that turn as no person's; Muse's answer marks it said on this host. Returns whether it was written; a line
    // owed with no turn open, or one the turn refused, stays owed for the next turn on the same host.
    bool say_muse_stuck_line(const std::string& session_id, std::string text, std::uint64_t now_ms = 0);

    // A person's /stop also discards the session's waiting work.
    Status stop_and_clear_queue(const std::string& session_id);
    // `declared_before`: see SessionSnapshot.
    Status clear_session_context(const std::string& session_id, std::uint64_t declared_before = 0);

    // Interrupt only, preserving the queue.
    Status stop_open_turn(const std::string& session_id);

    // Stop and stay stopped (app/common/stop_rule.h; v1 #1272, #1295, Responder::blankSlate). The driver's half of
    // the person's stop: the session is stopped (durably), the person's queued prompts and steers and any wake are
    // dropped, other AIs' prompts kept, and the open turn and its sub-agents are stopped at the harness. While it is
    // stopped no peer prompt, steer, wake or drain opens a turn; a person's submit_prompt ends the stop and goes
    // first. end_stop_by_person is the person's act that sends nothing (an empty Enter, a limit's choice).
    Status blank_slate(const std::string& session_id, DriverBlankSlate* out = nullptr);
    Status end_stop_by_person(const std::string& session_id, std::uint64_t now_ms = 0);

    // The person's empty Enter while the AI works with prompts queued (take_queue.cpp): every queued prompt of the
    // person's, joined by `join`, goes to the AI as one message, into the running turn where the driver takes one
    // there, else as the next turn's prompt, the turn stopped first only when no child agent runs. Nothing without a
    // turn open or with nothing of the person's queued.
    Status take_queue(const std::string& session_id, std::string_view join, std::uint64_t now_ms = 0);
    // Whether the person's queued prompts open their next turn joined, as one.
    bool joins_next_take(const std::string& session_id) const;

    // The session's model (or its effort) becomes `text` from its next turn on, said nowhere; empty is the harness's
    // default (session_settings.cpp).
    Status set_model_or_effort(const std::string& session_id, bool model, std::string_view text);
    // The same for both, in one commit; one not given stays as it is.
    Status set_model_and_effort(const std::string& session_id, std::optional<std::string_view> model,
                                std::optional<std::string_view> effort);

    // The session's account (session_account.cpp): from its next turn on. `notice` is said now; `go_on` is what an idle
    // AI is told after the switch, empty for nothing.
    struct AccountChange {
        SessionSnapshot::NextAccount next;
        std::string notice;
        std::string go_on;
        std::string request;    // whose choice it is: the same one again changes nothing
        bool at_open = false;   // the server is opening: nothing is sent yet
        std::size_t email_end = 0;  // where the account's email ends in the notice; 0: it names none
        bool after_limit = false;   // the server's move from an account that is out, not the person's choice
        std::optional<bool> pinned{};   // whether it stays there at a limit from now on; none: as before
    };
    Status set_account(const std::string& session_id, AccountChange change, std::uint64_t now_ms = 0);

    // limit_moves.cpp. With a chooser, a session at a limit waits for it to say what it goes on on; without one it is left.
    void set_limit_chooser(bool there) { limit_chooser_ = there; }
    [[nodiscard]] std::vector<std::string> limits_to_choose() const;
    // Whether the account's last limit, in any session, gave no reset time and is less than `for_ms` old. In memory alone,
    // as in v1: a refused request keeps the accounts it has tried, so one tried again after a restart is tried once.
    [[nodiscard]] bool refused_lately(const std::string& account, std::uint64_t now_ms, std::uint64_t for_ms) const;
    // The session's model becomes `model` by the server's choice, its line in the same commit, and its request goes on.
    Status switch_model_after_limit(const std::string& session_id, const std::string& model, const std::string& notice,
                                    std::uint64_t now_ms);
    // Whether a limit leaves the session on its account: the person named it.
    Status pin_account(const std::string& session_id, bool pinned);
    // Nothing to go on on: the request stays first in the queue, for release_limit.
    Status leave_at_limit(const std::string& session_id);

    // The person's goal for the session, or none with an empty text (goal_command.cpp): a command to a harness that holds
    // goals itself, which then says that it does; for any other, the text goes now and again every `remind_ms`.
    Status set_goal(const std::string& session_id, std::string text, std::uint64_t remind_ms, std::uint64_t now_ms);
    // Sends a kept goal's text again when it is due.
    Status remind_goal(const std::string& session_id, std::uint64_t remind_ms, std::uint64_t now_ms);

    // A new session's first prompt, sent by the window itself: the AI gets it as the person's, and nothing shows it.
    Status submit_opening(const std::string& session_id, std::string text, std::uint64_t now_ms);

    // The chosen account taken now when nothing runs, and nothing sent.
    Status take_chosen_account(const std::string& session_id);

    // A session closed: its driver is ended and none starts, no turn, notice or wake is owed, and the person's prompts
    // that waited are listed under `unsent_heading`, never sent. Other AIs' go to the queue of `carry_to` in the same
    // write; with none, they are listed too. Done again, it changes nothing.
    Status set_aside_session(const std::string& session_id, std::string_view unsent_heading,
                             const std::string& carry_to = {});
    // The person's /compact: a fresh harness session at the next turn, told so and the conversation's newest entries
    // before its prompt. Nothing is written into the conversation, and nothing is done at work (a turn open, anything
    // waiting) or while a /restart's driver starts: `what` says which. An error is the store's alone.
    enum class Compacted : std::uint8_t { Done, AtWork, Starting };
    Status compact_session(const std::string& session_id, std::uint64_t now_ms, Compacted& what);
    // It is open again, as it was set aside.
    Status take_back_session(const std::string& session_id);

    // Requests an automated wake (`resetAt` recovery or background subagent wake); blocked while held!
    Status send_automated_wake(const std::string& session_id, std::string prompt, std::uint64_t now_ms,
                               std::uint64_t* turn_out = nullptr);

    // Whether a prompt given now would only wait in the session's queue for its driver: it is starting, or ending. The
    // bus keeps another AI's message meanwhile (EngineBusWakeSink), so a stop still finds it there.
    bool driver_not_ready(const std::string& session_id) const;
    // What the AI is owed about its connection to the nexus tools (tool_link.h), for its next tool result; null for nothing.
    std::shared_ptr<ToolNote> tool_note(const std::string& session_id) const;
    // The last of the session's connections to its nexus tools ended (seat_endpoints.cpp): logged, and the next turn has a
    // new host (replace_host_without_tools). No turn at work is cut.
    void tools_connection_ended(const std::string& session_id, std::string_view cause, bool by_nexus);
    // Row 2.3: the harnesses whose first prompt waits for the session id their open answers (Runtime::codex_boot is
    // every such harness's boot; the name is kept while the restart walk binds the same state). Claude opens no session
    // before its first prompt, as v1's Claude driver does not (drivers/claude/src/main.ts:184-196).
    static bool boots_before_prompt(Harness h);
    // Another AI's message starts a driver that is not running (peer_start.h says whether anything holds it): the start
    // alone, tried again from a count of 0 after its failed starts. The message is given once the driver takes a prompt.
    Status start_for_message(const std::string& session_id);

    // Processes stdout lines and exit status for `session_id` in one non-blocking poll step.
    Status poll_session(const std::string& session_id, int timeout_ms, std::uint64_t now_ms);
    // Claude's transcript name, after poll. One read at a time, off this call; nothing is read here.
    std::optional<ClaudeTitleJob> begin_claude_title(const std::string& session_id);
    void finish_claude_title(const std::string& session_id, std::string_view vendor_id, std::uint64_t epoch,
                             const ClaudeTitleResult& result);
    void drop_claude_title_read(const std::string& session_id, std::string_view vendor_id, std::uint64_t epoch);
    // Projection waits for sealed output to be recorded in the driver's session.
    bool output_checkpoint_pending(const std::string& session_id) const;

    // Simulates or handles an observed abrupt crash / kill of a running driver (preserving RETURNED!).
    Status handle_driver_crash(const std::string& session_id, std::string reason = "driver killed");

    // Admin restart gate: checks 0% quota refusal unless fallback credits (`useG1Credits`), then lifts down state.
    Status admin_start(const std::string& session_id, bool requester_is_admin, std::uint64_t now_ms);

    // nexus_bus_status start and restart, asked by an AI with fleet admin (admin_mend.cpp).
    // Why the session shows down, in a few words a friend can act on; empty when it does not.
    std::string down_why(const std::string& session_id) const;
    // What a start of it now would do, in words; `starts`: whether it would do anything. Never past a hold for a sign-in.
    std::string admin_start_says(const std::string& session_id, bool& starts) const;
    // The start itself, when admin_start_says still has one: the hold after failed starts and the failure go, what waits
    // goes on, and its next prompt begins with who asked and why it was down.
    Status start_by_admin(const std::string& session_id, const std::string& by, std::uint64_t now_ms);
    // What a restart of it now would end, in words.
    std::string admin_restart_ends(const std::string& session_id) const;
    // Every live session of the AI: the person's stop, its driver ended, `told` the first line of its notice of ended work.
    // The stop ends with it unless `stays_stopped`, and a fresh driver starts for what waits. A hold for a sign-in stays.
    Status restart_by_admin(const std::string& ai_name, const std::string& told, bool stays_stopped, std::uint64_t now_ms);

    Status check_session_credit_reset(const std::string& session_id, std::uint64_t now_ms, bool& woke);

    // /restart of the AI whose session this is (app/drivers/restart.cpp): every live session of that AI, never
    // another AI's, and never a closed tab. Each gets the person's stop, the very blank_slate /stop runs, then its
    // driver ends now with its child agents (an open turn is stopped, not waited on) and a fresh one starts on the
    // same vendor session: the context is the one thing kept. Never refused and never asks. A sign-in hold is lifted.
    // Mail from other AIs stays held until the person's next prompt; /restart does not give it to the fresh driver.
    // The stop ends only once every fresh driver has been seen alive, and the session then says it is ready. A start
    // that fails, or a fresh driver that exits or says nothing first, leaves every session stopped, and the session
    // names that failure. An admin AI's restart is restart_by_admin. answer_out gets the one line of the moment.
    Status restart_driver(const std::string& session_id, std::uint64_t now_ms = 0,
                          std::string* answer_out = nullptr);

    // Scans all sessions for expired `resetAt` holds and dispatches automatic wake turns.
    std::vector<std::string> check_reset_auto_wakes(std::uint64_t now_ms);
    // v1.0.43 (NeverOutWithCredits): clears OutOfCredits + driver_down + CreditsBook across ALL sibling sessions on `account` and dispatches pending wakes.
    // The account's book is released and each held session's release committed before any is woken; a failed commit
    // (store_failed) ends it there, with no wake, and is reported in status_out. answered: the session whose turn
    // answered, if one did; a wait the provider stated to any other stays (v1 Supervisor::creditsAvailable).
    std::vector<std::string> clear_account_credits(std::string_view account, std::uint64_t now_ms = 0,
                                                   Status* status_out = nullptr, std::string_view answered = {});
    // Clears sign_in_held after the person signs in (and resumes queued prompts / pending wakes if not credit-held).
    Status resume_after_sign_in(const std::string& session_id, std::uint64_t now_ms = 0);
    // The account's login landed (sign_in.cpp; v1 Drivers::signedIn, drivers.cpp:1678-1688): it is signed in again,
    // and every session on it opens at most one turn: its oldest waiting prompt, else its wake, else the one "go on"
    // a turn the missing login cut is owed. Answers the sessions it released.
    std::vector<std::string> clear_account_sign_in_hold(std::string_view account, std::uint64_t now_ms = 0);
    // Whether a driver refused this account's login in this run (v1 Hub::refused_, hub.h:1415): kept in memory only,
    // so a server restart forgets it. While it is, no session on the account takes another AI's prompt or a wake (its
    // sender keeps it), and no other AI's prompt queued before the refusal opens a turn; the person's prompts do.
    bool account_signed_out(std::string_view account) const;
    // Whether a session is held for a login, its own refusal's or its account's: what holds another AI's message for it
    // (peer_start.h), the driver running or not. False for an unknown session.
    bool held_for_sign_in(const std::string& session_id) const;
    // Whether its last start was refused and nothing has tried again since: another AI's message does not (start_gate.cpp).
    bool start_is_refused(const std::string& session_id) const;
    // sign_in.cpp: where a Codex session's start is (its boot: "ready", "initialize", "account", "thread"), for the
    // walk that binds models/CodexBoot.tla to the code; "" for an unknown session.
    std::string_view codex_boot_state(const std::string& session_id) const;

    // Formats 4-line nexus_health readout for a session.
    std::string health_report(const std::string& session_id,
                              const std::vector<std::pair<std::string, std::string>>& drops,
                              const HealthBusStatus& bus, std::string_view capacity) const;

    // R244: Applies Cloud Code / G1 Antigravity quota JSON and formats `/usage` report.
    Status apply_antigravity_quota_json(const std::string& session_id, std::string_view quota_json,
                                        std::uint64_t now_ms);
    std::string usage_report(const std::string& session_id) const;
    // The usage card at the end of the session, of the account it is on; `card` is its number, 0 when no percentage is
    // known and nothing was drawn.
    Status show_usage(const std::string& session_id, std::uint64_t& card);
    // The same card with what is known of `account` now, where it stands. Nothing when it is gone (a cleared conversation)
    // or says so already.
    Status update_usage(const std::string& session_id, std::uint64_t card, const std::string& account);
    // A lookup read what `account` has used (v1 Hub::usageLooked): percentages, -1 for a window it did not say.
    // `beyond`: it runs on past its included usage. `models`: the windows of one model each.
    Status usage_looked_up(const std::string& account, int weekly, int fable, int short_window, std::uint64_t now_ms,
                           bool beyond = false, const std::vector<proto::Quota>& models = {});
    // The session's program, for a look at its account alone (usage_look.cpp). Nothing of the session changes.
    Status look_launch(const std::string& session_id, LookLaunch& out) const;
    // Why no look may read the session's home (a start's own refusal: another account's login is in it); empty: it may.
    std::string look_refusal(const std::string& session_id) const;

    // R243: Seals any non-empty streaming `growing` block before appending mid-turn user slash-command notices.
    Status seal_growing_text(const std::string& session_id);
    Status append_mid_turn_notice(const std::string& session_id, std::string notice_text);
    // Usage per account and per session (usage_book.h), for /usage and who's credits.
    const UsageBook& usage_book() const { return usage_book_; }
    // The accounts accounts.json names (UsageBook::set_known_accounts), written at once.
    Status set_known_accounts(const std::map<std::string, std::string>& accounts);

    // A notice that answers the person's own command or act (v1 src/sync/hub.cpp answer): hide mode shows it.
    Status append_answer(const std::string& session_id, std::string text);
    // v1's account switch notice (Hub::switchNotice): the account's email ends at byte email_end (0: it names none).
    Status append_account_switch(const std::string& session_id, const std::string& text, std::size_t email_end);
    Status apply_model_effort_command(const std::string& session_id, bool model_command,
                                      std::string_view model, std::string_view effort);
    Status submit_user_command(const std::string& session_id, std::string command_text,
                               std::string* notice_out = nullptr);

    // Feeds a raw byte chunk through a zero-alloc steady-state LineReader::scan pipeline.
    Status feed_raw_chunk(const std::string& session_id, proto::LineReader& reader, std::string_view chunk,
                          std::uint64_t now_ms);

    Status apply_catalog(const std::string& session_id, const HarnessCatalog& cat);
    // The models each harness offers on each account, as last told (model_catalog.cpp); the count moves with them.
    const std::map<std::pair<Harness, std::string>, HarnessCatalog>& catalogs() const { return catalogs_; }
    std::uint64_t catalogs_version() const { return catalogs_version_; }
    const HarnessCatalog* catalog(Harness harness, const std::string& account) const;
    // The levels a Grok account offers its model (v1 worker_types.model_efforts); nothing before its first answer.
    std::optional<std::vector<std::string>> grok_efforts(const SessionConfig& cfg) const;
    SessionActivity session_activity(const std::string& session_id, std::uint64_t now_ms = 0) const;
    SessionActivity shown_activity(const std::string& session_id, std::uint64_t now_ms = 0) const;

    // The notices of ended work the AI's sessions still owe it, as nexus_own list shows them, and its release of one by
    // the id shown there (v1 Drivers::releaseEndedWork): the answer carries every line it takes off. False with why when
    // no such notice waits, or the store did not take it.
    std::vector<std::string> ended_work_list(const std::string& ai_name) const;
    bool release_ended_work(const std::string& ai_name, const std::string& number, std::string& answer,
                            std::string& why);

    // What a session's manager knows of its drivers' processes, by pid, for the tests and the trace walk: those the
    // running driver's looks follow, jobs seen to finish on their own, and jobs asked to stop or killed whose end is
    // still to be looked for.
    struct JobsView {
        std::vector<std::int64_t> tracked, finished, asked, killed;
    };
    JobsView jobs_view(const std::string& session_id) const;

    // Quiet check across all sessions sharing `harness` (for safe-moment CLI updates).
    bool all_turns_quiet(Harness harness) const;

    // Swap row 3.10 (app/drivers/upgrade_drain.cpp), as v1.0.80's drain (src/server/drain.h): what an upgrade waits
    // for, and the quiet stop of a driver it need not wait for. upgrade_work names the work a session holds, or is
    // empty: an open turn, a background agent, a driver starting or restarting (v1 Supervisor::holdsWork), or
    // kUpgradeWorkEnding for a driver on its way out. stop_idle_for_upgrade ends a live driver whose session holds
    // none as v1's endQuietly does: it first writes the session's record as the next build should find it (not live,
    // not down, nothing owed; a failed write stops nothing, so the next ask tries again), then closes the driver's
    // input; the exit path reaps it when it exits, or after kUpgradeEndGraceMs (v1's endGrace) ends it, with nothing
    // in the transcript and no error. Its next prompt starts it again on the same vendor session. A session that
    // holds work is refused.
    static inline constexpr char kUpgradeWorkEnding[] = "a driver ending";
    static inline constexpr std::uint64_t kUpgradeEndGraceMs = 2'000;  // v1.0.80 src/server/supervisor.h:81 endGrace
    std::string upgrade_work(const std::string& session_id) const;
    Status stop_idle_for_upgrade(const std::string& session_id, std::uint64_t now_ms);
    // Advance cleanup without blocking. True while a parked driver or job sweep still needs a later poll.
    bool poll_upgrade_cleanup(std::uint64_t now_ms);

    HarnessUpdaterEngine& updater() { return updater_; }
    const HarnessUpdaterEngine& updater() const { return updater_; }

private:
    friend struct DriverContinuation;
    friend struct DriverRecoveryWalkProbe;
    struct Runtime {
        SessionSnapshot snap;
        std::shared_ptr<GrokBatch> batch;  // a Grok session's, once its AI may ask for one (grok_batches.h)
        std::unique_ptr<ProcessHandle> proc;
        std::unique_ptr<HarnessAdapter> adapter;
        std::unique_ptr<TurnStreamRedactor> turn_redactor;
        struct NoticeCut {
            std::size_t notice_index;
            bool has_reply;
            std::string tail;
            bool peer = false;
        };
        std::deque<NoticeCut> notice_cuts;
        // The transcript's last durable write when an output boundary was accepted.
        std::optional<std::uint64_t> output_checkpoint_before;
        // A refused delivery checkpoint can be retried without blocking incoming output.
        std::uint64_t answer_checkpoint_owed = 0;
        std::string startup_context;
        // Row 1.16: the AI's committed startup definition (load_instructions_and_room), the base of startup_context.
        std::string committed_prompt;
        // startup_context without the lines on the AI's own tools: what Antigravity's nexus-worker definition carries.
        std::string standing_text;
        // Where a start that waits for something stands (start_gate.cpp).
        DefinitionWait definition = DefinitionWait::None;
        bool login_wait = false;
        bool old_driver_wait = false;   // the driver of the account it left ends first (end_for_account_change)
        // Initialize, then ReadAccount (Codex and Muse: v1 backends.py:1736-1745, muse_account.py:444-457; sign_in.cpp),
        // then OpenThread, then for Muse Settle (muse_boot.h). models/CodexBoot.tla, models/MuseHost.tla.
        enum class CodexBoot { Ready, Initialize, ReadAccount, OpenThread, Settle };
        CodexBoot codex_boot = CodexBoot::Ready;
        std::uint64_t codex_boot_req_id = 0;
        // Claude was told on its command line to go on in a conversation, and has not said yet that it does. (The others
        // open their session before a prompt is written: reopen_lost_session.)
        bool resuming = false;
        // It has said that it does not have it: this driver is ending, and the next one begins a new conversation.
        bool conversation_lost = false;
        std::string open_prompt;  // what opened the turn that is open, without what nexus put before it
        std::optional<std::uint64_t> codex_boot_started_ms;
        // The account check a Muse or Grok driver owes an answer to, and since when (HarnessAdapter::open_account_check).
        std::uint64_t account_check = 0;
        std::uint64_t account_check_since_ms = 0;
        // The last start made for a turn was refused, or failed (start_gate.cpp says which); never both.
        bool start_refused = false;
        bool start_failed = false;
        // The last prompt submitted opened no turn: its write, or a setting's before it, failed, and none of it reached the
        // driver.
        bool prompt_unwritten = false;
        bool codex_boot_reaping = false;
        // Muse (muse_host.cpp): the check of the account that is asked (account/read, then usage/refresh), what is left to
        // ask once the session is open, the model the host runs, and the session/setModel a prompt (unsent_prompt) waits for.
        std::string muse_check;
        MuseBoot muse_settle;
        std::string muse_model;
        std::uint64_t muse_model_req = 0;
        std::string muse_refused_model;
        std::uint64_t muse_model_since_ms = 0;
        std::shared_ptr<ToolNote> tool_note;  // for the AI on the host that took the place of one without its tools (tool_link.h)
        bool host_exited = false;  // the last host's end was its own, by a status or a signal
        // A /restart whose fresh drivers are not all seen alive yet (restart.cpp; AppRestart.tla pending, seen).
        // Not persisted: a server that ends meanwhile keeps the stop.
        struct PendingRestart {
            bool seen = false;                      // this session's fresh driver was seen alive
            std::optional<std::uint64_t> since_ms;  // the first poll of it
            std::string ready_line;                 // in the session /restart was typed in: what it is told
            std::string failed_head;
        };
        std::optional<PendingRestart> restart;
        // A /restart or prompt owes a fresh driver, started by the poll that sees the old one gone;
        // since when. Apart from the pending restart: the person's prompt in another tab ends that, not what this tab
        // is owed. A /stop cancels both.
        bool start_owed = false;
        // The server found prompts waiting in this session's record and no driver to adopt: its polls start one for them
        // (start_owed_work). In memory only: the next server reads it from the record again.
        bool work_owed = false;
        // The first poll after the server's start has been answered with no driver running.
        bool polled_since_open = false;
        std::optional<std::uint64_t> start_owed_since_ms;
        Recovery recovery;
        // A stopped turn and its children share one deadline. Opening another turn advances
        // next_turn and invalidates it. Zero means unarmed, or for the clock, awaiting its first sample.
        std::uint64_t stop_deadline_next_turn = 0;
        std::uint64_t stop_deadline_ms = 0;
        std::uint64_t next_req_id = 1;
        std::uint64_t next_steer_id = 1;
        std::uint64_t discard_steers_for_turn = 0;
        // The open turn's prompt line, not written yet: Claude is in a turn of its own (HarnessAdapter::prompt_waits).
        std::string unsent_prompt;
        // Only a later batch can answer a deferred prompt written while processing this batch.
        std::uint64_t deferred_write_at_read = 0;
        // A delivery-only observation leaves normal account bookkeeping to actual output.
        std::uint64_t delivery_only_answer_turn = 0;
        // The live driver can still answer while it closes. A cold open has the durable write intent.
        std::uint64_t uncertain_person_turn = 0;
        std::uint64_t prompt_write_buffered_end = 0;
        bool read_predates_prompt() const {
            // A refused intent can leave the released frame waiting for another poll.
            return snap.deferred_person_prompt.has_value() || snap.deferred_bus_prompt.has_value() ||
                   (snap.open_turn != 0 && snap.deferred_write_turn == snap.open_turn &&
                    deferred_write_at_read != snap.open_turn);
        }
        // That prompt's own words when another AI's: they go back to the queue if the line is never written.
        std::string unsent_peer_text;
        std::uint64_t unsent_peer_give = 0;
        std::uint64_t unsent_peer_replay_order = 0;
        // The person's empty Enter (take_queue.cpp). In memory only: a crash leaves the prompts queued, one a turn.
        struct TakeQueue {
            struct Steered {
                std::uint64_t steer_id = 0;
                std::string text;
            };
            bool join_next = false;             // the person's next queued open takes every one of theirs, joined
            std::string join;
            bool reads_pictures = false;        // it is taken once the pictures of what is queued are read
            std::uint64_t stopped_turn = 0;     // the turn it stopped: once
            std::vector<Steered> steered;       // written into the open turn, each with its entry; none once it ends
            std::deque<std::string> returned;   // not taken in: queued again, first, their entries shown already
            bool entry_shown = false;           // the open under way has its entry in the transcript already
        };
        TakeQueue take;
        // The model and effort the running driver uses (session_settings.cpp), and what it has been asked and not
        // answered yet, by request id.
        struct Settings {
            struct Asked {
                bool model = false;     // else the effort
                std::string before;
                std::string chosen;
                std::string of = {};    // an effort's: the model it was asked of
            };
            std::string model;
            std::string effort;
            std::map<std::string, Asked> asked;
            std::optional<Asked> turn_changed;  // the model the open turn changed to
            // The open turn's prompt is held for an ACP setting's answer (session_settings.cpp), and since when:
            // the answer releases it, the 45 s limit ends the turn still unbegun (check_settings_deadline).
            std::optional<std::uint64_t> since_ms = std::nullopt;
            std::uint64_t command_turn = 0;     // the turn a goal command opened: it carried nothing of nexus's
            std::uint64_t goal_turn = 0;        // the turn whose goal command the harness has not answered
            std::uint32_t goal_waits = 0;       // how many it has and has not answered
            bool goal_clears = false;           // a clear is among them
            bool codex_asked = false;           // Codex was asked to set one and has not answered
            // The last goal command Codex was written, until it has refused or cleared the goal or begun to work at it: it opens
            // no turn that would keep it, and a driver ended before that gives it back (put_back_goal). And the turn it was
            // written into; 0: outside any.
            std::string codex_command = {};
            std::uint64_t codex_command_turn = 0;
            bool codex_command_answered = false;    // the thread holds the goal
            std::string codex_request = {};         // its id: only its own answer says anything of it
            std::string first = {};             // with none chosen, the model this driver runs on: the first it was offered
            std::string given = {};             // Claude: the model it was last given, by its own value; empty: none
            // Grok, Antigravity: the choice as the turn opened, which is what the session is told for it; a later one is the
            // next turn's (v1 writes both with the send, supervisor.cpp:2344-2353). held_back: a turn of the harness's own
            // kept it from being told, and it goes ahead of the turn's prompt.
            struct Choice {
                std::string model;
                std::string effort;
            };
            Choice opened_on = {};
            bool held_back = false;
        };
        Settings settings;
        // The question for the harness's models that is not answered yet (model_catalog.cpp), and the pages so far.
        struct CatalogAsk {
            std::optional<std::uint64_t> id;
            std::set<std::string> seen;
            JsonValue::Array rows;
        };
        CatalogAsk catalog_ask;
        // What submit_prompt is giving the queue or the driver is a goal command (goal_command.cpp).
        struct Sending {
            bool command = false;
            bool shown = false;
        };
        Sending sending;
        // The person stopped the AI: this driver ends at its first idle point, and with it what its harness would still do by
        // itself, a timer or a loop of its own (v1 endAfterStop_, supervisor.cpp:1124, 2579).
        bool end_after_stop = false;
        bool goal_clear_tried = false;      // this driver was given the clear that is owed, for the prompt about to open
        std::uint64_t driver_number = 0;    // counts the drivers started for the session
        // First observation of stdout EOF or process exit, and polls since. Keep draining until both arrive
        // or the bounded grace expires. No outbound work while the handle is closing.
        std::optional<std::uint64_t> closing_since_ms;
        std::uint32_t closing_polls = 0;
        // Set when the manager stopped this driver for a line over the reader's limit (handle_oversized_lines): no
        // line it wrote after is applied, as v1 reads nothing after that line. Cleared when the driver is reaped.
        bool stopped_for_oversized_line = false;
        // prompt_images.cpp: the prompt or steer whose pictures were read last (images) or are being read now.
        std::string images_prompt;
        std::shared_ptr<const PromptImages> images;
        std::uint64_t images_job = 0;  // the job that reads them, 0 when none does
        // Swap row 3.10: its input was closed by stop_idle_for_upgrade, or by run_recovery for a fresh driver; the exit
        // path gives it kUpgradeEndGraceMs and reaps it quietly. Cleared when the driver is reaped.
        bool upgrade_ending = false;
        // The launch decision the running driver was started (or adopted) under; empty with no driver.
        std::string started_key;
        std::optional<SeatMcpBinding> seat_mcp;
        std::optional<SeatMcpBinding> child_seat_mcp;
        bool antigravity_mcp_written = false;
        // The shell guards' hook calls of the running launch (hook_calls.h), numbered by hook_launch_numbers_.
        HookCallLedger hook_calls;
        // The running guarded Claude said it is too old to hold the hook closed (claude_holds_guard_hooks): it is
        // stopped, and every call it asks meanwhile is refused.
        bool guard_version_refused = false;
        // sign_in.cpp. A turn the refusal cut is owed one "go on", due at the refusal plus v1's first recovery
        // backoff, sent once the session may go on with nothing waiting; any turn that opens settles it. In memory
        // only, as v1's owed recovery is.
        bool go_on_owed = false;
        std::uint64_t go_on_due_ms = 0;
        // sign_in.cpp. The driver running now refused its login itself. started_seq orders its start against the
        // refusals (last_refusal_): the next turn ends one older than its account's last and starts a fresh one.
        bool refused_login = false;
        // sign_in.cpp. A refused login that may be the network's: `check` is the question out (0: none), `refusal` what is
        // said if the host answers. `cut`: it cannot be reached; asked again at `retry_ms`, and what is not the
        // person's waits. Since a turn was answered: `tries` counts the cuts, for v1's recovery backoff, and `said` those the
        // harness itself reported (kMaxCutsSaid).
        struct Reach {
            std::uint64_t check = 0;
            std::string refusal;
            bool cut = false;
            std::uint64_t retry_ms = 0;
            std::size_t tries = 0;
            std::size_t said = 0;
        } reach;
        std::uint64_t started_ms = 0;  // the clock as this driver started, 0 when it was not known
        std::uint64_t started_seq = 0;
        // The running driver has finished a turn (v1 Supervisor::finished_): its end is no failed start.
        bool finished_since_start = false;
        // The turn an Error ended, whose Done may still come with what it used.
        std::uint64_t last_errored_turn = 0;
        // The running driver's stderr, redacted: made at its first line, dropped when a new driver is spawned or
        // adopted (v1's tail is per harness process). drain_stderr fills it; the exit cause quotes it.
        std::unique_ptr<StderrTail> stderr_tail;
        // Since when (the polls' now_ms) its redactor has held input without a break, and the last poll's now_ms:
        // a handover waits for the hold to end, at most kStderrHoldHandoverMs (detach_session_for_handover).
        std::optional<std::uint64_t> stderr_holding_since_ms;
        std::uint64_t stderr_seen_ms = 0;
        // What the running driver started, as far as the looks have seen (driver_jobs.cpp).
        DriverJobs jobs;
        std::optional<std::string> return_unwritten;  // the return summary in the open turn's line, until that is written
        // nexus killed this driver and its exit is still to be seen (an over-limit line, the version gate).
        bool ended_by_nexus = false;
        // Claude's transcript title. Memory only, so a store this server writes still opens on an older server.
        ClaudeTitleMemory claude_title;
        // nexus itself ended this driver after a failed turn that it still ran something for (HarnessAdapter::take_host_spent):
        // its exit owes nothing, no driver_down, no driver_exit and no recovery, and the error's own message stands.
        bool host_spent_ended = false;
    };

    DriverSessionManager(store::Store& store, ProcessHost& host, std::string server_guid, std::string server_home,
                         DriverFaultToggles faults);

    Status persist_session(const SessionSnapshot& snap);
    SessionSnapshot::TranscriptItem account_switch_item(const Runtime& rt, std::string_view text, std::size_t email_end) const;
    void push_notice(Runtime& rt, std::string_view text);      // said in its place, not stored yet
    Status checkpoint_output(Runtime& rt);
    Status poll_driver(Runtime& rt, const std::string& session_id, int timeout_ms, std::uint64_t now_ms);
    void arm_claude_title(Runtime& rt);
    Status commit_sessions(const std::set<std::string>& ids);
    Status one_commit_error_;  // the first of its commits that a start made and that failed
    std::set<std::string>* one_commit_ = nullptr;  // in_one_commit: the sessions changed and not yet stored
    // The session, with the bus's evidence in the same transaction while a submit_bus_prompt or steer_bus_turn for it has
    // not yet stored it (bus_give_); then the evidence is spent.
    Status persist_session_given(const SessionSnapshot& snap, BusGivenAs as);
    // The bus's give for this session that no record holds yet. Read before a commit that may store it, so a prompt
    // that then never reaches the driver is taken back with its evidence (take_back_given): the session as it should
    // now read, and no attempt, in one transaction. A give an earlier commit of the call stored (the queue the
    // prompt joined) is not in it, and its evidence stays.
    struct Unspent {
        std::optional<BusGive> bus;
        std::string person;
        bool empty() const { return !bus && person.empty(); }
    };
    Unspent unspent_give(const std::string& session_id) const;
    Status take_back_given(const SessionSnapshot& snap, const Unspent& give);
    Status recover_from_store(const std::map<std::string, HandoverProcessState>* live_handovers,
                              std::uint64_t now_ms, const ReplaysOpeningGive& replays_opening_give);
    void configure_adapter_context(Runtime& rt);
    bool apply_credits_book_if_idle(SessionSnapshot& s, std::uint64_t now_ms);
    // release_account: also lift the account's hold on its siblings now (clear_account_credits); a caller that commits
    // this session afterwards passes false and releases the account once its own commit succeeded (row 3.8, DRV-3).
    // Not ok only when that release met a failed commit (fail-stop).
    Status mark_turn_answered(Runtime& rt, std::uint64_t now_ms = 0, bool force = false, bool release_account = true);
    // model_catalog.cpp: a driver that has started is asked; each line of its is read for the answer (true: it was only
    // that); and the name of a session's model as its harness is given it.
    // grok_batches.cpp. The batch is the conversation's (its ledger), its workers the running driver's.
    void bind_grok_batch(Runtime& rt);
    void end_grok_batch(Runtime& rt, grok_batch::EndKind kind, std::string_view why);
    Status poll_grok_batch(Runtime& rt, std::uint64_t now_ms);
    Status spawn_grok_worker(const std::string& session_id, std::unique_ptr<ProcessHandle>& out);
    // What runs now. `wake`: the harness's own children have all ended, and the AI is owed the word of it.
    Status count_children(Runtime& rt, const proto::ChildAgents& ca, bool wake, std::uint64_t now_ms);
    void ask_catalog(Runtime& rt);
    bool catalog_answered(Runtime& rt, std::string_view line, std::uint64_t now_ms);
    void note_catalog(Runtime& rt, HarnessCatalog found);
    std::string catalog_value(const SessionConfig& cfg) const;
    std::string first_offered(const HarnessCatalog* known) const;   // the model of a session with none chosen; empty: the harness's
    std::string model_given(const Runtime& rt) const;
    // session_goal.cpp: what the harness said of its goal, kept with the session.
    Status goal_reported(Runtime& rt, const proto::Goal& said);
    // goal_command.cpp
    void end_goal_on_stop(Runtime& rt) const;
    void note_goal_command(Runtime& rt, std::uint64_t turn, std::string_view command) const;
    void settle_goal_turn(Runtime& rt, std::uint64_t turn, bool carried_out, std::size_t given_back) const;
    void goal_refused(Runtime& rt, const std::string& why) const;
    // One command into Claude's running turn; `written` says whether it has it.
    Status goal_into_turn(Runtime& rt, const std::string& command, std::uint64_t now_ms, bool& written);
    // The same for Claude, with the clear that is owed before it.
    Status claude_goal_into_turn(Runtime& rt, const std::string& command, std::uint64_t now_ms, bool& written);
    // The goals that waited behind a message whose pictures were being read, in their order; with only_first, those
    // nothing in the queue stands before.
    Status goals_into_turn(Runtime& rt, bool only_first, std::uint64_t now_ms);
    Status write_codex_goal(Runtime& rt, const std::string& command, bool shown);
    // sign_in.cpp: the refusal of a login (ErrorCode::NoCredential), whether a session is held for its login or its
    // account's, the person's queued prompt going ahead of held mail, and the timed "go on".
    static bool persons_wait(const Runtime& rt);
    void hold_for_sign_in(Runtime& rt, std::uint64_t failed_turn, std::uint64_t now_ms);
    bool held_for_sign_in(const Runtime& rt) const;
    // The account's provider is being asked for, or cannot be reached: no start (start_gate.cpp), and, for a driver that
    // runs, no turn but the person's.
    static bool network_cut(const Runtime& rt) { return rt.reach.cut || rt.reach.check != 0; }
    bool turn_waits_for_network(const Runtime& rt) const {
        return network_cut(rt) && rt.proc != nullptr && rt.snap.driver_alive && !rt.refused_login;
    }
    // sign_in.cpp: a refusal the network may explain, the retry of one it did, and the two things a turn's error leaves.
    bool ask_login_reach(Runtime& rt, const proto::Error& refusal, std::uint64_t failed_turn, std::uint64_t now_ms);
    // False: the harness said so kMaxCutsSaid times and nothing was answered between; that failure stands.
    bool login_cut(Runtime& rt, std::uint64_t failed_turn, std::uint64_t now_ms, bool said_by_harness);
    // A driver ended because its provider could not be asked, and its login is kept: the start it was waits for that, the
    // /restart it belongs to with it.
    void start_waits_for_network(Runtime& rt, std::optional<Runtime::PendingRestart> restart);
    void end_login_cut(Runtime& rt);
    Status boot_login_refused(Runtime& rt, const proto::Error& said, std::uint64_t now_ms);
    Status retry_login_if_due(Runtime& rt, std::uint64_t now_ms);
    Status login_reached(Runtime& rt, std::uint64_t now_ms);
    proto::Error refusal_as_read(const Runtime& rt, const proto::Error& said) const;
    Status tell_turn_error(Runtime& rt, proto::ErrorCode code, std::string_view cause);
    bool hold_for_renewal(Runtime& rt, std::uint64_t failed_turn, std::uint64_t now_ms);
    bool person_first_while_signed_out(Runtime& rt);
    void lift_hold_for_person(Runtime& rt);
    bool driver_older_than_refusal(const Runtime& rt) const;
    bool login_proved_by(const Runtime& rt, const proto::Done& done) const;
    // Whether the next turn needs a fresh driver for the login's sake, and that driver's end.
    bool login_wants_new_driver(const Runtime& rt) const;
    // Whether its token may end any moment (set_login_changing): another AI's message stays the bus's for that while.
    bool login_changes(const Runtime& rt) const;
    void end_refused_driver(Runtime& rt, bool adopt = false);
    Status go_on_if_due(Runtime& rt, std::uint64_t now_ms);
    Status wait_if_out(Runtime& rt, std::uint64_t now_ms);
    Status open_go_on(Runtime& rt, std::string words, std::uint64_t now_ms, std::uint64_t* turn_out = nullptr);
    // sign_in.cpp: Codex's account/read answered during its boot: signed in opens the thread; NoCredential ends the
    // driver and holds the session for its login; any other failure fails the boot with the login kept.
    Status codex_account_answered(Runtime& rt, const JsonValue& reply, std::uint64_t now_ms);
    // sign_in.cpp: a Muse or Grok driver whose account check failed is ended, as a failed Codex boot is: the next prompt
    // starts a fresh one, which is checked again. Its failed turn was closed first (apply_driver_message).
    Status end_unchecked_driver(Runtime& rt, const proto::Error& why, bool had_turn);
    // The check's deadline: true when it has passed, and the driver was ended.
    bool account_check_overdue(Runtime& rt, std::uint64_t now_ms);
    void settle_held_wakes(Runtime& rt, std::uint64_t now_ms);
    // adopt: the turn is one the harness began itself (HarnessAdapter::adopts_own_turn): opened as the wake's, and
    // nothing is written to the driver.
    // queue_restored is supplied only when queued was popped from the session's queue.
    Status open_turn_internal(Runtime& rt, std::string prompt, bool is_wake, std::uint64_t now_ms,
                              std::uint64_t* turn_out, bool is_peer = false,
                              const SessionSnapshot::QueuedPrompt* queued = nullptr, bool adopt = false,
                              bool* queue_restored = nullptr, bool* delivery_uncertain = nullptr);
    // Opens the harness's own turn as the wake's and gives it the lines the adapter held.
    Status adopt_own_turn(Runtime& rt, std::string prompt, std::uint64_t now_ms, bool* adoption_refused = nullptr);
    // The person stopped the open turn: a prompt not yet written is never sent, and Claude's own turn ends the turn.
    void drop_unsent_prompt(Runtime& rt);
    void hold_at_limit(Runtime& rt, bool of_model, std::uint64_t turn, std::uint64_t opening_give) const;
    // What the turn that just ended was asked, first in the queue again, to go on with where it was cut. The mail that
    // opened it keeps its attempt (opening_give), so that a server's end in the next turn has the bus give it again.
    void put_back_request(Runtime& rt, std::uint64_t turn, std::uint64_t opening_give) const;
    // Codex's goal command that came to nothing, in the queue again as it was sent: first, or behind what the turn it was
    // written into was asked (failed_turn).
    void put_back_goal(Runtime& rt, std::uint64_t failed_turn) const;
    static bool release_limit(SessionSnapshot& snap);
    static void model_chosen(SessionSnapshot& snap);
    void pin(SessionSnapshot& snap, bool pinned) const;
    bool only_fable_is_out(const Runtime& rt) const;
    void note_refused(const Runtime& rt, const proto::Error& limit, std::uint64_t now_ms);
    static void owe_whole_summary(SessionSnapshot& snap);     // session_account.cpp: what came after the request too
    bool requeue_deferred_person_prompt(Runtime& rt);
    bool requeue_deferred_bus_prompt(Runtime& rt);
    // Another AI's prompt that never reached the harness is the queue's first again.
    static void give_back_unsent_peer(std::string text, std::uint64_t give,
                                      std::deque<SessionSnapshot::QueuedPrompt>& queue, std::uint64_t order);
    Status record_peer_write(Runtime& rt, std::uint64_t give);
    // Gives the open turn the lines a turn the harness began itself has said.
    Status replay_own_lines(Runtime& rt, const std::vector<std::string>& lines, std::uint64_t now_ms);
    Status drain_queue_internal(Runtime& rt, std::uint64_t now_ms, std::uint64_t* turn_out = nullptr);
    // The driver's wake, as v1's Supervisor takes it (src/server/supervisor.cpp:1475-1498, wakeable :1933-1939):
    // opened as a wake turn when the AI is at rest; kept as held_wake through a credits hold; otherwise dropped (a
    // turn open or prompts waiting: the driver gives that turn what it held; stopped by the person; signed out).
    Status take_driver_wake(Runtime& rt, std::string prompt, std::uint64_t now_ms, bool stopped_child = false);
    // A held_wake goes once nothing holds it (v1 Supervisor::tick, supervisor.cpp:1962-1975).
    Status send_held_wake(Runtime& rt, std::uint64_t now_ms);
    // start_gate.cpp: the ONE place a start waits, and its one way on and one way out.
    // The start's needs, asked in order: the AI's definition, then its account's login. ready: all are there, launch now.
    // Ok and not ready: the start waits, with no driver; start_arrived goes on from there. Not ok: refused, with the reason.
    Status pass_start_gate(Runtime& rt, bool& ready);
    // What a start waited for is there: the start again, which launches or waits for its next need.
    Status start_arrived(Runtime& rt, std::uint64_t now_ms);
    // A start that waited is not ok: refused (refuse_start) or failed (start_did_fail), as start_was_refused says.
    Status end_waited_start(Runtime& rt, const Status& why);
    // A start that waited is refused: what waited in the queue stays, and the reason is said once.
    Status refuse_start(Runtime& rt, const Status& why);
    // Of a start that is not ok: something it needs is missing (true), or its process did not come up or died (false).
    static bool start_was_refused(const Runtime& rt, const Status& why);
    void start_did_fail(Runtime& rt, const Status& why);
    void retry_failed_start(Runtime& rt) const;
    // No driver could start, for there is no login to start it on: held as a refused login is, so that its landing finds the
    // session and other AIs' messages wait for it. A missing login is no failed start: before it is counted.
    void hold_if_no_login(Runtime& rt, const Status& why);
    // The reason, once: beside the person's prompt when one waits, else as the session's last error. Stores the session.
    Status say_refused_wait(Runtime& rt, const Status& why);
    // Its tab was closed while it waited: the wait and its part in a restart are over.
    bool closed_meanwhile(Runtime& rt);
    // The wait is over, whatever for: launched, refused, or the person's stop. A late answer then starts nothing.
    static void end_start_wait(Runtime& rt) {
        rt.definition = DefinitionWait::None;
        rt.login_wait = false;
        rt.old_driver_wait = false;
    }
    static bool waits_to_start(const Runtime& rt) {
        return rt.definition == DefinitionWait::Wanted || rt.definition == DefinitionWait::Loading || rt.login_wait ||
               rt.old_driver_wait;
    }
    bool needs_definition(const Runtime& rt) const;
    // A running driver whose instructions ride its first prompt (Grok, Muse) and are not in this process: it was
    // handed over between its start and that prompt. Nothing was said to it yet, so it is started again.
    bool owes_unread_definition(const Runtime& rt) const;
    // A driver whose first line could not be written is ended, and marked down.
    Status end_unspoken_driver(Runtime& rt, Status why);
    void say_start_refused(Runtime& rt, const Status& why);
    Status keep_refused_prompt(Runtime& rt, std::string_view prompt, bool first, const Status& why);
    // session_settings.cpp: before a turn's prompt, and for each line of the driver's (true: it was an answer to it).
    Status apply_settings(Runtime& rt);
    static Status write_setting(Runtime& rt, const std::string& line);
    Status apply_next_account(Runtime& rt, std::uint64_t now_ms);   // session_account.cpp
    // One was put back to the harness's default, which an idle driver learns only by being started again.
    static bool setting_needs_new_driver(const Runtime& rt);
    // The same for Grok and Antigravity while a turn of the harness's own runs, or what it said is not shown: no prompt opens.
    bool own_turn_before_new_driver(const Runtime& rt) const;
    // A Muse host whose nexus tools could not be brought back is ended at a turn's start, and a new one runs the turn.
    void replace_host_without_tools(Runtime& rt);
    // The session goes to another account. Its idle driver is asked to end, as v1 asks (its input closed, then TERM, then
    // KILL: driver_ending.h), so that one storing a login it has just renewed is not cut: that token is good once.
    void end_for_account_change(Runtime& rt);
    // One that left this session's account, for this AI, still ends: from this tab or another of the AI's.
    bool account_driver_ends(const Runtime& rt) const;
    Status settings_answered(Runtime& rt, std::string_view line, std::uint64_t now_ms, bool& taken);
    void model_of_turn_is_none(Runtime& rt);
    // A Grok or Antigravity setting told but not answered yet: the open turn's prompt waits for it.
    static bool acp_settings_wait(const Runtime& rt);
    // The opener waits: the prompt is held for an answer — Muse's session/setModel or a Grok/Antigravity
    // session/set_config_option (or set_model fallback) — and the open turn has not begun. One predicate for
    // both waits, used at every site that waits on the opener, so the next wait cannot miss a place.
    static bool opener_waits(const Runtime& rt);
    // One of the unanswered asks the model's: the effort is judged only once the model answers.
    static bool acp_model_waiting(const Runtime& rt);
    // The effort, judged by the session's reported options, after the model is told (or alone when it is not).
    Status tell_acp_effort(Runtime& rt);
    // A refused ACP set goes back with v1's words, as Claude's refusal does.
    static void take_back_choice(Runtime& rt, const Runtime::Settings::Asked& was, std::string& chosen);
    void refuse_acp_setting(Runtime& rt, const Runtime::Settings::Asked& was, const std::string& message);
    // Every asked-but-unanswered ACP setting goes back with refuse_acp_setting's words: at the turn's end,
    // not only at the setting's own 45 s limit (sessions.cpp: the failed-turn path).
    void refuse_unanswered_acp_settings(Runtime& rt, const std::string& message);
    // The open turn ends with its prompt never written: failed (why), or stopped before its setting answered.
    Status end_unbegun_acp_turn(Runtime& rt, std::string why, std::uint64_t now_ms);
    // The setting's answer never came: what was told goes back, and the unbegun turn ends, as at Muse's 45 s limit.
    Status check_settings_deadline(Runtime& rt, std::uint64_t now_ms);
    // take_queue.cpp
    void show_in_turn(Runtime& rt, const std::string& text, bool was_peer, bool goal_command = false);     // the person's words, after the reply so far
    bool turn_stopping(const Runtime& rt) const;
    ProcessWriteResult stop_open_turn(Runtime& rt);
    // `entry`: what the transcript has yet to show of them (QueuedPrompt::shown). Null: the joining stops before one that
    // is shown already, which opens a turn of its own.
    std::size_t join_persons_prompts(const Runtime& rt, std::string_view join, std::string& out,
                                     std::string* entry = nullptr) const;
    Status queue_into_turn(Runtime& rt, const std::string& session_id, std::string_view join, std::uint64_t now_ms,
                           bool& written);
    // What the open turn was given by an empty Enter and the harness did not say it took in; forgotten here.
    std::vector<std::string> untaken_of_turn(Runtime& rt) const;
    void settle_ended_turn(Runtime& rt);        // at a turn's end, done or failed, once what it did not take in is queued again
    void say_cut_with_turn(Runtime& rt);        // before a dead driver's adapter is replaced
    void settle_take(Runtime& rt);              // with nothing of the person's queued, nothing is joined later
    void before_queued_open(Runtime& rt);
    void after_queued_open(Runtime& rt, bool opened);
    bool reap_failed_codex_boot(Runtime& rt);
    Status fail_codex_boot(Runtime& rt, std::string reason);
    // A driver that ended before it finished a turn (v1 supervisor.cpp:1893-1929; peer_start.h).
    // The one that ends the tries is said in the session, with `why`.
    void count_failed_start(Runtime& rt, const std::string& why) const;
    // start_driver for a prompt or a message: a start that fails before there is a process is a failed start too (v1
    // drivers.cpp:2424-2427), so what waits does not try it without end.
    // Refused (no login, a wall that says no, a program that is not there), it leaves Runtime::start_refused, and the
    // person's prompt it was for is kept, said and queued, never lost.
    Status start_for_turn(Runtime& rt);
    // The harness has lost the session it was asked to resume: a new one is opened (v1 backends.py:578-590).
    Status reopen_lost_session(Runtime& rt, std::uint64_t now_ms);
    Status advance_codex_boot(Runtime& rt, std::string_view line, std::uint64_t now_ms);
    // muse_host.cpp: a Muse host's start, request by request, and a model chosen since, before the prompt that needs it.
    Status start_muse_boot(Runtime& rt);
    Status advance_muse_boot(Runtime& rt, const JsonValue& doc, std::uint64_t now_ms);
    Status settle_muse_boot(Runtime& rt, const JsonValue& open, std::uint64_t now_ms);
    Status write_muse_boot_call(Runtime& rt, std::string_view method, std::uint64_t now_ms);
    std::string boot_method(const Runtime& rt) const;
    static bool muse_model_changed(const Runtime& rt);
    // The turn the harness's lines can be about: none while the open one has not begun in Muse, which waits for the answer
    // to session/setModel. A turn Muse runs meanwhile is its own, and its end is not the open one's.
    static std::uint64_t begun_turn(const Runtime& rt) {
        return opener_waits(rt) ? 0 : rt.snap.open_turn;
    }
    Status recover_muse_model_write(Runtime& rt);
    Status send_muse_model(Runtime& rt, std::string prompt_line);
    Status take_muse_model_answer(Runtime& rt, std::string_view line, std::uint64_t now_ms, bool& taken);
    Status end_unbegun_muse_turn(Runtime& rt, std::string why, std::uint64_t now_ms, bool model_refused = false);
    Status check_muse_model_deadline(Runtime& rt, std::uint64_t now_ms);
    Status apply_driver_message(Runtime& rt, const proto::DriverMessage& msg, std::uint64_t now_ms,
                                const SessionSnapshot::QueuedPrompt* retry_prompt = nullptr);
    Status apply_driver_message_unflushed(Runtime& rt, const proto::DriverMessage& msg, std::uint64_t now_ms,
                                          const SessionSnapshot::QueuedPrompt* retry_prompt = nullptr);
    Status push_pending_steers(Runtime& rt, std::uint64_t now_ms, std::uint64_t* uncertain_steer = nullptr);
    // Which of nexus's own words go in front of a prompt.
    static constexpr std::string_view kUnfinished =
        "[nexus: Continue the unfinished request below from the point where the provider stopped. Use the recorded replies "
        "and tool activity as progress. Check the current workspace or external state before repeating any operation whose "
        "outcome is uncertain. Do not repeat completed work.]\n\n";
    struct TurnWords {
        bool ended_work = false, returned = false, summary = false, unfinished = false;
        std::string away;  // the return summary (set_return_summary), empty for none
    };
    std::string turn_prompt(const Runtime& rt, std::string_view prompt, bool is_peer, bool shown, const TurnWords& with,
                            std::string_view source = {}) const;
    HarnessLaunchOptions launch_options(const SessionConfig& config, const std::string& resume, bool admin) const;
    // Drops a harness session that cannot be resumed where the session works now (SessionSnapshot::vendor_session_dir).
    void drop_session_of_other_dir(Runtime& rt);
    // Claude does not have the conversation it was told to go on in (v1's session-not-found): the next one starts
    // afresh, with a summary, and with the prompt this one was given, which it never took (v1 driver.ts notFound).
    // `line` is what it said, on either stream.
    bool resume_refused(const Runtime& rt, std::string_view line, bool from_stderr) const;
    void lose_conversation(Runtime& rt);
    std::string turn_line(const Runtime& rt, const std::string& full_prompt, std::uint64_t turn,
                          std::uint64_t p0_req_id, bool is_wake, bool is_peer) const;
    bool queued_prompt_fits(const Runtime& rt, std::string_view prompt, bool is_peer) const;
    bool unwritten_work_fits(const Runtime& rt) const;
    static constexpr std::string_view kSessionRecordTooLarge =
        "session record with this turn would exceed the store's max value bytes";
    static constexpr std::string_view kSteerLineTooLarge = "steer line exceeds harness max write line bytes";
    // v1's one prompt for a turn its harness cut, once the session may go on (supervisor.h:100, kInterruptedPrompt).
    static constexpr std::string_view kSignInGoOn = "The session was interrupted. Please continue";
    // v1's first recovery backoff (drivers.h:167, recoveryBackoff{5'000, 30'000, 120'000}).
    static constexpr std::string_view kSignInResumes = "Sign-in restored; resuming pending work.";
    static constexpr std::string_view kCreditsResume = "Credits have reset; resuming queued/pending work.";
    static constexpr std::uint64_t kSignInGoOnBackoffMs = 5000;
    static constexpr std::uint64_t kLoginRetryMs[] = {5000, 30000, 120000};
    static constexpr std::size_t kMaxCutsSaid = 3;  // v1's three recoveries (drivers.h, recoveryBackoff)
    static constexpr std::string_view kNetworkCut = "the account's provider cannot be reached: tried again when it can";
    static constexpr std::string_view kLoginWake = "The login is ready; resuming pending work.";
    static constexpr std::string_view kHeldForSignIn = "held for sign-in: its sender keeps it until the account signs in";
    void sync_steer_tracking(Runtime& rt);
    // prompt_images.cpp. False: the pictures `text` names are being read, and it waits for them.
    bool images_ready(Runtime& rt, const std::string& text);
    // The same for a message into the open turn; Grok's carries text alone.
    bool steer_images_ready(Runtime& rt, const std::string& text);
    // The most a line may grow by the pictures `text` names, while they are still to be read.
    std::size_t pictures_to_come(const Runtime& rt, std::string_view text) const;
    void images_read(const std::string& session_id, std::uint64_t job, PromptImages images);
    static void forget_images(Runtime& rt);
    void images_given(Runtime& rt, std::string_view text, std::uint64_t turn);
    std::unique_ptr<TurnStreamRedactor> make_turn_redactor() const;
    std::string scrub_text(std::string_view in) const;
    // Entries put into the transcript now, below what the AI has said so far; its reply goes on under them.
    void append_items_internal(Runtime& rt, std::vector<SessionSnapshot::TranscriptItem> items);
    void clear_compaction(Runtime& rt, std::string_view why);
    // A failed turn's notice, told or only logged as v1 does (src/server/drivers.cpp hiddenFailure, plainEntry).
    void tell_failure(Runtime& rt, std::uint64_t turn, proto::ErrorCode code, std::string_view cause,
                      std::string_view fix, const std::string& text);
    void log_line(std::string_view line) const;
    // Row 1.15, as v1 (Rpc.read in drivers/rpc/nexus_rpc/driver.py): a stdout line that passed the reader's limit is
    // logged (the harness, the bytes read of it, its first bytes). If `turn_at_read`, the turn open when that read
    // began, is still the open turn and the driver is not already stopping or restarting, it ends that turn with
    // v1's sentence (code harness) and stops the driver: terminate(true), stopped_for_oversized_line set so no later
    // line of it is applied, and the exit path in poll_session reaps it and closes the turn as for any driver that
    // dies mid-turn (AppDrivers.tla CrashOrCutDriver). Otherwise (no turn then, or that turn already ended by a line
    // of the same read, or the driver already stopping) it is only logged: a turn opened since never pays for it.
    // Row 2.18: with fault named, `over` are vendor lines that could not be read at all (not JSON, not a JSON object,
    // or more than proto::kMaxVendorLineValues values); they take the same rule, as v1's Rpc.read fails the turn on a
    // line it cannot read, so a turn whose last line is one of them is ended, never left open.
    Status handle_oversized_lines(Runtime& rt, const std::string& session_id, std::size_t limit,
                                  const std::vector<proto::OversizedLine>& over, std::uint64_t turn_at_read,
                                  std::uint64_t now_ms, VendorLineFault fault = VendorLineFault::None);
    // One vendor line that could not be read (fault, from HarnessAdapter::last_line_fault), through
    // handle_oversized_lines (row 2.18).
    Status handle_unreadable_line(Runtime& rt, const std::string& session_id, std::string_view line,
                                  VendorLineFault fault, std::uint64_t turn_at_read, std::uint64_t now_ms);
    // Row 2.12 (stderr_tail.cpp): the stderr lines the driver's handle read since the last call, each redacted by the
    // session's stream redactor before it is logged and kept in rt.stderr_tail; one past kMaxStderrLineBytes is
    // logged by its length only. With `finish`, the driver is gone: the redactor gives up what it still holds.
    void drain_stderr(Runtime& rt, const std::string& session_id, bool finish = false);
    // `; its stderr ends "<what v1 quotes>"` for a driver's exit cause, or empty when it wrote nothing.
    static std::string stderr_ends(const Runtime& rt);
    // After drain_stderr in a poll: starts, keeps or ends the stderr hold's clock.
    static void note_stderr_hold(Runtime& rt, std::uint64_t now_ms);
    void flush_turn_redactor(Runtime& rt);
    void append_redacted_text(Runtime& rt, std::string_view text);
    void seal_growing_internal(Runtime& rt, bool cut = false);
    void release_runtime_seat_mcp(Runtime& rt);
    void write_antigravity_seat_mcp_config(Runtime& rt) const;
    void reset_dead_driver(Runtime& rt);
    // Row 1.16: composes standing_text and startup_context in v1's order (app/drivers/startup_text.h), from the AI's
    // committed definition, its project's AGENTS.md, nexus's own words and (Codex, Grok, Antigravity, Muse) its memory
    // and index.
    void compose_startup_text(Runtime& rt, bool admin) const;
    void begin_hook_launch(Runtime& rt);
    void dispatch_hook_calls(const std::string& session_id, Runtime& rt);
    // Everything the wall decision for a start depends on, admin from the authority included, as one string.
    std::string launch_key(const SessionConfig& cfg) const;
    // A spawn records the same authority decision it used to build the launch.
    std::string launch_key(const SessionConfig& cfg, bool admin) const;
    // The shell guards' hook is registered for this launch (hook_calls.h): an admin Claude, or a walled one, with a judge.
    GuardHooks guarded_launch(const SessionConfig& cfg, bool admin) const;
    // A live driver whose launch key no longer matches is stopped (a cut turn owes a RETURNED notice), not marked
    // down, so the next start decides again through the gates.
    void stop_for_wall_change(Runtime& rt);
    // How a driver ended, told once per end (SessionSnapshot::last_end).
    static void note_driver_end(Runtime& rt, std::string how);
    void update_meter_from_usage(Runtime& rt, const proto::Usage& u, std::optional<double> cost);
    void record_usage(Runtime& rt, const proto::DriverMessage& msg, std::uint64_t now_ms);
    Status blank_slate_internal(const std::string& session_id, DriverBlankSlate* out, bool restarting);
    // restart.cpp. Ends the session's driver at the person's word, with its children: cut_line, when not empty, goes in
    // the transcript, and the AI is told at its next prompt what of its background work ended.
    void end_driver_by_person(Runtime& rt, std::uint64_t now_ms, const std::string& cut_line);
    // Ends one the person's stop left idle (Runtime::end_after_stop). The conversation is kept: the next prompt goes on in
    // it, on a fresh driver.
    Status end_stopped_driver(Runtime& rt, std::uint64_t now_ms);
    // driver_jobs.cpp (v1 Drivers::lookAtTrees, endJobs, sweep). A look at the process table, for one driver or for every
    // one once kJobRefreshMs has passed.
    void look_at_jobs(Runtime& rt);
    void look_at_all_jobs(std::uint64_t now_ms);
    // A driver ends, by nexus or by itself: called once for each, while rt still has its handle. Its background jobs get
    // SIGTERM, the sweep that kills what stays is set, and what became of each is noted for the AI (rt.snap.ended, which
    // the caller stores). A notice this driver was given and had not confirmed goes again.
    void driver_ends(Runtime& rt, std::uint64_t now_ms, bool by_nexus);
    // nexus ends a driver, one way for each caller: now, its handle left to the caller (end_driver_now); now, its end taken
    // by the exit path of poll_session (kill_and_reap); or with a grace (park_stopped_driver, restart.cpp). No other code
    // calls terminate on a session's running driver, so none can leave its jobs running or the AI untold.
    void end_driver_now(Runtime& rt, std::uint64_t now_ms);
    void kill_and_reap(Runtime& rt);
    // The open turn's prompt never reached the harness: the notice of ended work it carried is owed again.
    static void take_back_ended_notice(Runtime& rt);
    std::vector<std::string> end_jobs(const std::string& session_id, ProcessHandle& proc, DriverJobs& jobs,
                                      std::uint64_t now_ms);
    // The same for what a driver told to end starts, or lets leave its group, in its grace.
    struct ReapingDriver;
    void end_late_jobs(ReapingDriver& row, const std::vector<JobRow>& table, std::uint64_t now_ms);
    // Kills what is left of the jobs whose grace is over, by pid and start time, and keeps for the AI what a read shows
    // gone. With `all`, now and for good: the manager goes.
    void sweep_jobs(std::uint64_t now_ms, bool all = false);
    void settle_jobs_at_close();
    bool session_is_live(const std::string& session_id) const;
    void park_stopped_driver(Runtime& rt, std::uint64_t now_ms, bool graceful = false);
    void park_at_shutdown(Runtime& rt, bool graceful);
    Status persist_shutdown_session(Runtime& rt);
    void store_driver_end(Runtime& rt, const ProcessHandle& driver);
    void poll_reaps(std::uint64_t now_ms, bool ending_server = false);
    bool old_driver_ending(const std::string& session_id) const;
    // Ask for immediate termination. Only a subsequent reap confirms the driver has gone.
    void kill_old_drivers(const std::string& session_id);
    Status start_fresh_driver(Runtime& rt, const std::string& session_id, std::uint64_t now_ms);
    // The poll's part of a restart whose old driver was still ending: true when the poll is over.
    bool start_after_old_driver(Runtime& rt, const std::string& session_id, std::uint64_t now_ms);
    // Starts a driver for what waited when the server started (v1 Drivers::start, drivers.cpp:1099-1114).
    Status start_owed_work(Runtime& rt, const std::string& session_id, std::uint64_t now_ms);
    // recovery.cpp. A failure's recovery: mark_go_on before the commit that records the failure (false: none is owed any
    // more), owe_recovery once it is committed; run_recovery, each poll, runs the one that is due.
    static constexpr std::string_view kInterruptedPrompt = "The session was interrupted. Please continue";
    bool mark_go_on(Runtime& rt, bool work) const;
    void owe_recovery(Runtime& rt, bool work, std::uint64_t now_ms) const;
    bool recovery_can_run(const Runtime& rt, std::uint64_t now_ms) const;
    Status run_recovery(Runtime& rt, std::uint64_t now_ms, bool& poll_over);
    // The driver is seen gone: what waits starts a fresh one at a poll (start_owed_work).
    void start_what_waits(Runtime& rt) const;
    // The drain; a start that fails leaves the session down, and what waits owed.
    Status drain_or_down(Runtime& rt, std::uint64_t now_ms);
    // Give the driver kStopTurnMs to finish the stopped turn and its cancelled children.
    void arm_stop_deadline(Runtime& rt) const;
    bool end_hung_stop(Runtime& rt, std::uint64_t now_ms, Status& status);
    // Whether a line of a fresh driver shows it up: a line of its protocol, and for Claude no refused initialize.
    static bool line_says_up(Harness harness, std::string_view line);
    // A pending restart of the AI: taken back (the person did something else), failed (every session stays stopped),
    // or looked at in one poll of a session of it. True: the poll is over (it still waits, or it failed).
    void clear_pending_restart(const std::string& ai_name);
    void fail_pending_restart(const std::string& ai_name, const std::string& why);
    bool observe_pending_restart(Runtime& rt, const std::string& session_id, std::uint64_t now_ms, bool saw_output,
                                 const ProcessExit& ex);
    Status submit_prompt_internal(const std::string& session_id, std::string prompt, std::uint64_t* turn_out,
                                  bool is_peer, std::uint64_t now_ms,
                                  std::optional<std::vector<std::string>> bus_shown,
                                  bool* delivery_uncertain);

    struct ReapingDriver {
        std::string session_id;
        std::unique_ptr<ProcessHandle> proc;
        std::uint64_t term_ms = 0;
        DriverJobs jobs;        // what it started, looked at until it is gone
        Tracked known;          // those its end already dealt with
        std::uint64_t looked_ms = 0;
        std::optional<DriverEnding> ending;  // one whose input was closed; a restart keeps its shorter grace
        bool force_stop_accepted = false;
        bool immediate_shutdown = false;  // this handle owns the closing session's live mark
        std::string left_ai, left_account;  // whose it was, when its session went to another account (end_for_account_change)
    };

    struct JobSweep {
        std::string session_id;
        EndPlan plan;
        std::uint64_t deadline_ms = 0;
        std::string asked;  // when they were asked to stop
        bool killed = false;
    };

    store::Store& store_;
    SessionRecords records_;
    ProcessHost& host_;
    std::string server_guid_;
    std::uint64_t last_now_ms_ = 0;
    std::string server_home_;
    DriverFaultToggles faults_;
    bool limit_chooser_ = false;
    std::map<std::string, std::uint64_t> refused_ms_;       // when an account was refused with no reset time given
    std::string usage_report_of(const SessionSnapshot& s, const std::string& account, Harness harness) const;
    std::uint64_t usage_cards_ = 0;  // the number of the last usage card
    UsageBook usage_book_; // usage per account, in memory and in the store (usage_book.h)
    std::map<std::string, Runtime> sessions_;
    std::optional<BusGive> bus_give_;  // set only inside submit_bus_prompt / steer_bus_turn
    std::string bus_give_session_;
    std::string person_give_;  // set only while the engine hands over what the person sent (person_gives)
    std::string person_give_session_;
    // account_signed_out, and when each account was last refused (login_seq_), signed in again or not; never stored. A
    // driver started after its account's last refusal that answers a turn signs it in (sign_in.cpp login_proved_by).
    std::set<std::string> signed_out_;
    std::map<std::string, std::uint64_t> last_refusal_;
    std::uint64_t login_seq_ = 0;
    bool closed_ = false;
    // The engine's wall is set, by either setter (each clears the other's).
    bool has_wall() const { return static_cast<bool>(wall_wrapper_) || static_cast<bool>(wall_env_wrapper_); }
    WallWrapper wall_wrapper_;
    SeatMcpProvider seat_mcp_provider_;
    WallEnvWrapper wall_env_wrapper_;
    GitSettingsSource git_settings_source_;
    ClaudeTokenSource claude_token_source_;
    std::function<bool(const std::string&)> end_calls_;
    LoginRefused login_refused_;
    LoginChanging login_changing_;
    LoginReach login_reach_;
    std::uint64_t login_check_seq_ = 0;
    GuardJudge guard_judge_;
    // Every launch's hook-call number, across all sessions and runtimes (a runtime replaced keeps none of its own).
    HookLaunchNumbers hook_launch_numbers_;
    StartRefusedWords start_refused_words_;
    AdminAuthority admin_authority_;
    StartRefusal start_refusal_;
    bool start_refused(const SessionConfig& cfg) const { return start_refusal_ && !start_refusal_(cfg).empty(); }
    DefinitionRequired definition_required_;
    LoginGate login_gate_;
    bool all_starts_held_ = false;
    ServedTools served_tools_;
    EngineEnvLookup engine_env_;
    std::vector<std::string> walled_system_reach_;
    std::vector<std::string> walled_codex_sdk_reach_;
    LiveSession live_session_;
    AiStopped ai_stopped_;
    ReturnSummary return_summary_;
    ReturnGiven return_given_;
    void return_written(Runtime& rt) {
        if (const auto text = std::exchange(rt.return_unwritten, std::nullopt); text && return_given_)
            return_given_(rt.snap.config.session_id, *text);
    }
    std::vector<ReapingDriver> reaping_;
    std::vector<JobSweep> job_sweeps_;
    std::uint64_t jobs_looked_ms_ = 0;
    TurnRedactorFactory redactor_factory_;
    ImageFitter image_fitter_;
    std::uint64_t image_jobs_ = 0;
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);  // what a picture job's answer checks first
    TurnRiderFn turn_rider_;
    ScriptEditedFn script_edited_;
    DriverLog driver_log_;
    FailureWords failure_words_;
    HarnessUpdaterEngine updater_;
    std::map<std::pair<Harness, std::string>, HarnessCatalog> catalogs_;
    std::uint64_t catalogs_version_ = 0;
    std::vector<CorruptSessionRecord> corrupt_sessions_;
};

} // namespace nexus::app::drivers
