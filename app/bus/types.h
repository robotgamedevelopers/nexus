// Engine Layer A9: Native Durable Bus (docs/design/nexus-2-layers.md §A9, PR #1016, v1.0.35 parity).
// Standalone C++17 value types, status codes, addressing/message/duty/schedule/board state, and codecs.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace nexus::app::bus {

// A message's subject and body. The body is at most 1 MiB of UTF-8 and may be empty, as v1.0.80's
// (drivers/rpc/nexus_rpc/bus_tool.py:253). The subject is at most 4096 characters: v1's native bus counts
// 4096 bytes (src/sync/hub.cpp:1662, bus_tool.py:57) and its nova-bus path 4096 characters (bus_tool.py:253);
// characters is deliberately the looser of the two.
inline constexpr std::size_t kMaxSubjectChars = 4096;
inline constexpr std::size_t kMaxBodyBytes = 1024u * 1024u;
inline constexpr std::size_t kMaxReplyToBytes = 256;
inline constexpr std::size_t kMaxNoteChars = 4000;
inline constexpr std::size_t kMaxSlugBytes = 128;
inline constexpr std::size_t kMaxWakeKeyBytes = 64;
inline constexpr std::size_t kMaxDutyNoteBytes = 200;
inline constexpr std::size_t kBoardShown = 20;
inline constexpr std::size_t kMaxFilesPerNote = 20;
inline constexpr std::uint64_t kMaxFileBytes = 10ull * 1024 * 1024;
inline constexpr std::uint64_t kMaxNoteBytes = 50ull * 1024 * 1024;
inline constexpr std::uint64_t kMaxWakeAheadMs = 30ull * 24 * 60 * 60 * 1000;
inline constexpr std::uint64_t kMinEveryMs = 5ull * 60 * 1000;
inline constexpr std::uint64_t kMaxEveryMs = 30ull * 24 * 60 * 60 * 1000;
inline constexpr std::uint64_t kTakenKeptMs = 30ull * 24 * 60 * 60 * 1000;
inline constexpr std::uint64_t kBridgeDrainMs = 7ull * 24 * 60 * 60 * 1000;
inline constexpr std::uint64_t kCoalesceMs = 30'000;
inline constexpr std::uint64_t kStuckMs = 10ull * 60 * 1000;
inline constexpr unsigned kLowCreditsPercent = 10;
inline constexpr std::size_t kMaxHeldNotes = 50;
// Friends are read again only when something of them changed, at most this often, and at least this often for what time
// changes (a message going stuck): v1.0.80 friend_notes.h kFriendsEveryMs, kFriendsHeartbeatMs.
inline constexpr std::uint64_t kFriendsEveryMs = 1000;
inline constexpr std::uint64_t kFriendsHeartbeatMs = 60'000;
inline constexpr std::uint64_t kReturnGapMs = 2ull * 60 * 60 * 1000;

struct [[nodiscard]] Status {
    bool ok = true;
    std::string code;
    std::string message;
    std::string fix;

    static Status Ok() { return {}; }
    static Status Refused(std::string code_val, std::string msg, std::string fix_val = {}) {
        return Status{false, std::move(code_val), std::move(msg), std::move(fix_val)};
    }
    bool operator==(const Status& o) const {
        return ok == o.ok && code == o.code && message == o.message && fix == o.fix;
    }
};

struct PredecessorServer {
    std::string guid;
    std::uint64_t next_session = 1;
};

struct AiEndpoint {
    std::uint64_t ai_uid = 0;
    std::string name;
    std::string default_instance = "local";
    bool removed = false;
    std::vector<std::string> outside_endpoints; // e.g., "<ai>-code"
};

// What a session's driver holds and its harness has not taken in (v1 Supervisor::held): a steer written into the open
// turn or waiting to be, or a prompt in the driver's own queue. `attempt` is the bus's delivery it carries; 0: none, the
// person's words.
struct HeldByDriver {
    std::uint64_t attempt = 0;
    bool queued = false;    // for the next turn, not the open one
};

struct SessionEndpoint {
    std::uint64_t id = 0;
    std::uint64_t ai_uid = 0;
    std::string ai_name;
    std::string instance = "local";
    std::string slug; // raw user label; short address is <ai>-<normalize_slug(slug)>
    bool archived = false;
    bool authoritative_acceptance = false;
    bool has_replied = false;
};

struct RetiredBridgeStream {
    std::string stream_name; // lowercase e.g. "nexus/rowan-old"
    std::uint64_t session_id = 0;
    std::string ai_name;
    std::uint64_t retired_at_ms = 0;
};

struct ResolvedTarget {
    enum class Kind { Session, ContinuingNoLiveSession, OutsideBridge, Invalid };
    Kind kind = Kind::Invalid;
    std::uint64_t session_id = 0;
    std::string canonical_address;
    std::string ai_name;
    std::string bridge_endpoint;
    bool via_moved_identity = false;
    Status error;
};

enum class Duty : std::uint8_t { On = 0, Available = 1, Off = 2 };

struct Presence {
    Duty duty = Duty::On;
    std::uint64_t since_ms = 0;
    std::uint64_t until_ms = 0;
    std::string note;
    std::uint64_t generation = 0;
    bool operator==(const Presence& o) const {
        return duty == o.duty && since_ms == o.since_ms && until_ms == o.until_ms &&
               note == o.note && generation == o.generation;
    }
};

struct RuntimeAvailability {
    bool signed_out = false;
    bool out_of_credits = false;
    std::uint64_t reset_at_s = 0;
    std::optional<unsigned> least_left;
    bool blocked = false;
    std::string driver_down_why;
    bool machine_disconnected = false;
    std::size_t person_queued = 0;
    std::uint32_t kinds_off = 0; // bitmask of NoteKind
    bool health_unknown = false; // last field on purpose (positional inits): health check timed out (#1919)
    std::string account = {};    // the account signed_out names (v1 Hub::holdReason: "<ai>'s account <account>")
};

// What the session manager says of an AI's driver that holds another AI's message (row 2.6; v1 Hub::holdReason,
// src/sync/hub.cpp:2091-2103): fed by the engine from driver state, set only when it changes.
struct DriverHolds {
    bool signed_out = false;
    std::string account = {};
    bool out_of_credits = false;  // until a reset time, or a provider's stated wait, still ahead
    std::uint64_t until_s = 0;    // when that ends, in seconds (0: not known)
    // Sessions nexus has stopped starting after their failed starts (peer_start.h), and tabs that are signed out or out of
    // credits while another tab of the AI is not (driver_holds_feed.h). It holds no message; a change of it
    // is a change of what the bus waits for, so what waits is tried again (BusEngine::set_driver_holds).
    std::uint32_t starts_held = 0;
    bool operator==(const DriverHolds& o) const {
        return signed_out == o.signed_out && account == o.account && out_of_credits == o.out_of_credits &&
               until_s == o.until_s && starts_held == o.starts_held;
    }
    bool operator!=(const DriverHolds& o) const { return !(*this == o); }
};

// What one AI is doing, as its friends read it (v1.0.80 src/sync/friend_notes.h FriendStatus): the engine fills what the
// drivers say (app/engine/friend_facts.h); the bus adds what is its own: the stop, presence, waiting mail, what the AI
// says of itself (BusEngine::update_friends).
struct FriendStatus {
    std::string name;
    // working, idle, down (broken), configured (no session yet), stopped (by the person, until they prompt it), or
    // stalled: working, its turn quiet with messages delivered into it unanswered.
    std::string state = "configured";
    std::vector<std::string> children;     // one per child agent or background program: its harness's label, or ""
    std::string goal, model, effort, harness;
    std::string account;                   // as the window shows it: its email, else its label, else its name
    bool out_of_credits = false;
    std::uint64_t reset_at = 0;            // with out_of_credits: when they come back (Unix seconds; 0: not said)
    std::optional<unsigned> least_left;    // the least percent left of any usage window that applies, where one was read
    std::size_t waiting = 0;               // messages from other AIs waiting for its next turn
    unsigned restarts_today = 0;           // its drivers started again after one ended with work open, since 00:00 UTC
    std::string note, taking;              // what it says it works on, and "open" or "busy" (status); "" for not said
    // "" online; else why it is offline: "never started", "driver down since <UTC>: <why>", "signed out of <account>",
    // "out of credits, back <time>".
    std::string offline;
    bool blocked = false;                  // a prompt to the person holds it now
    bool off_duty = false;
    unsigned context_resets = 0;           // its clears (and compactions, where a harness says so) since the server started
    std::optional<std::uint64_t> last_online_ms;
    std::optional<std::uint64_t> stalled_since_ms;  // stalled: its turn's last output
    std::uint32_t unconsumed = 0;          // stalled: the messages delivered into it since
    bool stalled_held = false;             // stalled: its harness takes in nothing written into its turn
    std::uint32_t pips = 0;                // cells of the working strip: the AI's turn and each child
    std::vector<std::uint64_t> child_sessions;      // in children's order: the session that started each one
    std::optional<std::uint64_t> since_ms; // when it came into that state, where the server saw it
    std::vector<std::string> credits;      // what is left of each usage window read, "5h 63% left"
    std::string tool;                      // while working, the tool its turn shows last (its name, never its arguments)
    std::optional<std::uint64_t> tool_since_ms;
    std::vector<std::string> seat;         // what its seat grants, by name: admin, or limited
    unsigned max_subagents = 1024;         // the sub-agents it may run at once (ais.json max_subagents)
    std::string last_end;                  // how its last driver ended in this server's run, "" for none
    bool operator==(const FriendStatus& o) const {
        return std::tie(name, state, children, goal, model, effort, harness, account, out_of_credits, reset_at,
                        least_left, waiting, restarts_today, note, taking, offline, blocked, off_duty, context_resets,
                        last_online_ms, stalled_since_ms, unconsumed, stalled_held, pips, child_sessions) ==
                   std::tie(o.name, o.state, o.children, o.goal, o.model, o.effort, o.harness, o.account,
                            o.out_of_credits, o.reset_at, o.least_left, o.waiting, o.restarts_today, o.note, o.taking,
                            o.offline, o.blocked, o.off_duty, o.context_resets, o.last_online_ms, o.stalled_since_ms,
                            o.unconsumed, o.stalled_held, o.pips, o.child_sessions) &&
               std::tie(since_ms, credits, tool, tool_since_ms, seat, max_subagents, last_end) ==
                   std::tie(o.since_ms, o.credits, o.tool, o.tool_since_ms, o.seat, o.max_subagents, o.last_end);
    }
};

// The kinds of friend note an AI chooses among (nexus_bus_status notify), v1.0.80's, in its order (friend_notes.h
// NoteKind). wake-from-others is a setting; no change is told by it. The store keeps the names, never the order.
enum class NoteKind : std::uint8_t {
    Working, TurnEnded, SessionBroke, OffDuty, Stopped, Credits, CreditsLow, Online, Account, Model, Goal, Compaction,
    AiAdded, AiRemoved, Restart, Delivery, WakeFromOthers, Blocked, Stalled, Count
};
using KindsOff = std::uint32_t;
constexpr KindsOff bit(NoteKind k) { return KindsOff(1) << static_cast<unsigned>(k); }

struct FriendEvent {
    NoteKind kind = NoteKind::Working;
    std::string about, line, only;
    bool flip = false;                     // starting or ending a turn: held once per friend, its latest
    bool immediate = false;                // a hard change of availability goes without the coalescing wait
    std::uint64_t since = 0;               // held: when its latest flip came
    std::size_t flips = 0;                 // held: the flips it stands for
    std::size_t returned = 0;              // a removal: the recipient's messages to it returned
    std::optional<std::size_t> children_at_event;  // a line that says a count of children: that count when it came
    std::uint64_t at = 0;                  // held: when it came
    std::string cause;                     // going offline: why, as who says it
};

struct Undelivered {
    std::string id, sender, recipient;
    bool operator==(const Undelivered& o) const {
        return id == o.id && sender == o.sender && recipient == o.recipient;
    }
};

enum class MessageStage : std::uint8_t {
    Queued = 0,
    Held = 1,
    TakenPending = 2,
    Delivered = 3,
    WakeFailed = 4,
    Unknown = 5,
    Returned = 6,
    Refused = 7
};

struct BusMessage {
    std::uint64_t seq = 0;
    std::string id;
    std::string upstream_id;
    std::uint64_t sent_at_ms = 0;
    std::uint64_t given_at_ms = 0;
    std::uint64_t delivered_at_ms = 0;
    std::uint64_t moved_at_ms = 0;
    std::string from_server, from_ai, from_address;
    std::uint64_t from_session = 0;
    std::string to_address, to_ai;
    std::uint64_t to_session = 0, origin_session = 0, moved_to = 0;
    std::string reply_to, subject, body, prompt;
    std::uint64_t attempt = 0, turn = 0;
    std::string vendor_turn;
    MessageStage stage = MessageStage::Queued;
    std::string hold_reason, wake_error;
    bool from_timer = false;
    bool own_moved = false;
    bool stuck_told = false;
    bool unknown_told_to_ai = false;
    // An earlier cut turn may have reached the recipient. Keep this even after acceptance because the new
    // turn can hold the replay unwritten until another restart.
    bool given_again = false;
    std::uint64_t replay_order = 0;
    std::uint64_t replay_position = 0;
    bool operator==(const BusMessage& o) const {
        return seq == o.seq && id == o.id && stage == o.stage && to_session == o.to_session &&
               attempt == o.attempt && turn == o.turn && vendor_turn == o.vendor_turn &&
               hold_reason == o.hold_reason && wake_error == o.wake_error && given_again == o.given_again &&
               replay_order == o.replay_order && replay_position == o.replay_position;
    }
};

struct SendRequest {
    std::uint64_t from_session = 0;
    std::string from_ai; // used when from_session == 0 (e.g. external bridge/system)
    std::string to;
    std::string subject;
    std::string body;
    std::string reply_to;
    std::string upstream_id;
};

struct [[nodiscard]] SendReceipt {
    Status status;
    std::string message_id;
    std::uint64_t seq = 0;
    std::uint64_t sent_at_ms = 0;
    MessageStage stage = MessageStage::Queued;
    std::uint64_t target_session = 0;
    std::string resolved_address;
    std::string status_line;
    bool outside_bridge = false;
};

struct BridgeReceiveRequest {
    std::string stream_name;   // lowercase bare "<ai>" or "nexus/<short>"
    std::string upstream_id;   // unique upstream idempotency token
    std::string sender_name;   // e.g., "rowan-code"
    std::string subject;
    std::string body;
    std::string reply_to;      // the outside bus's id of the message it answers: shown to the AI, never resolved
    std::string outside_id = {};    // raw outside bus stream entry id; derived from upstream_id when empty
    std::string outside_note = {};  // optional nexus note apart from sender's text (e.g. sprint deal note)
};

// Observed unacknowledged head mail on an AI's outside bus stream while the AI is stopped, off duty, or unwakeable.
struct OutsideWaitingMail {
    std::string outside_id;
    std::string sender;
    std::string subject;
    std::uint64_t seen_at_ms = 0;
};

// One refused inbound outside-bus delivery: logged with zero subject or body text.
struct BridgeRefusalLog {
    std::string stream_name;
    std::string upstream_id;
    std::string sender_name;
    std::string code;
    std::string reason;
};

struct ScheduleRequest {
    std::uint64_t from_session = 0;
    std::string author_ai;
    std::string to;
    std::string subject;
    std::string body;
    std::string at;
    std::string in;
    std::string every;
    std::string key;
};

struct ScheduledWake {
    std::string id;
    std::string author_ai;
    std::string to_raw;
    std::string target_identity; // "<server_guid>.<session_id>" when fixed at set; empty if bare AI
    std::string target_ai;
    bool target_is_bare_ai = false;
    std::uint64_t author_session = 0;
    std::uint64_t posted_at_ms = 0;
    std::uint64_t due_at_ms = 0;
    std::uint64_t start_at_ms = 0;
    std::uint64_t every_ms = 0;
    std::string subject, body, key;
};

struct [[nodiscard]] ScheduleReceipt {
    Status status;
    std::string id;
    std::string replaced_id;
    std::uint64_t due_at_ms = 0;
    std::uint64_t every_ms = 0;
    std::string summary;
};

struct NoteAttachment {
    std::string name;
    std::string content_id;
    std::uint64_t size_bytes = 0;
    std::string sha256_hex;
    bool operator==(const NoteAttachment& o) const {
        return name == o.name && content_id == o.content_id &&
               size_bytes == o.size_bytes && sha256_hex == o.sha256_hex;
    }
};

enum class BoardVisibility : std::uint8_t { Shared = 0, ForYou = 1, Private = 2, PostedByYou = 3 };

struct BoardNote {
    std::string id;
    std::string author_ai;
    std::string to_ai; // empty => Shared; to == author => Private; else Directed
    std::uint64_t posted_at_ms = 0;
    std::string text;
    std::vector<NoteAttachment> files;
    std::string taken_by;
    std::uint64_t taken_at_ms = 0;
};

struct BoardPostRequest {
    std::string author_ai;
    std::string to_ai;
    std::string text;
    std::vector<NoteAttachment> files;
};

struct [[nodiscard]] BoardPostReceipt {
    Status status;
    std::string id;
};

struct [[nodiscard]] BoardTakeReceipt {
    Status status;
    BoardNote note;
    std::string already_taken_by;
    std::uint64_t already_taken_at_ms = 0;
};

// A store record the load set aside instead of delivering: corrupt, or written by a
// newer build. The bytes live untouched under the bus.quarantine store kind until a
// build that can decode them restores them to their own kind at load.
struct QuarantinedRecord {
    std::string kind;  // "msg" | "wake" | "board" (the record's own kind)
    std::string key;
    std::string bytes;
    std::string error;
    bool newer = false;  // header version above this build's: a newer build wrote it
};

// One record a commit moved into bus.quarantine: what the person is told of it (never its bytes).
struct SetAsideMove {
    std::string kind;  // "msg" | "wake" | "board"
    std::string key;
    bool newer = false;
};

struct BusState {
    std::string server_guid;
    std::string epoch = "0000000000000001";
    bool read_only = false;
    bool retired = false;
    std::uint64_t next_ai_uid = 1;
    std::uint64_t next_session_id = 1;
    std::uint64_t next_seq = 1;
    std::uint64_t next_attempt = 1;
    std::uint64_t next_note_id = 1;
    std::vector<PredecessorServer> predecessors;
    std::vector<AiEndpoint> ais;
    std::vector<SessionEndpoint> sessions;
    std::map<std::uint64_t, std::uint64_t> continuing_sessions; // ai_uid -> live session_id
    std::map<std::string, std::string> last_holders;            // lower(short_addr) -> identity
    std::vector<RetiredBridgeStream> retired_bridges;
    std::set<std::string> seen_upstream_ids;
    std::map<std::string, Presence> presences;                  // lower(ai) -> Presence
    std::map<std::uint64_t, std::uint64_t> session_turns;       // session_id -> turn counter
    std::map<std::uint64_t, std::uint64_t> interrupted_turns;   // session_id -> pending restart/interruption notice flag
    std::vector<BusMessage> messages;
    std::vector<ScheduledWake> wakes;
    std::set<std::string> fired_occurrences;                    // "<wake_id>@<due_ms>"
    std::vector<BoardNote> board;
    // Runtime-only: records set aside at load. Never encoded into the meta record;
    // the bytes themselves persist under the bus.quarantine store kind.
    std::vector<QuarantinedRecord> quarantined;
    std::vector<std::string> session_notices;                   // human/system audit notices attached to sessions
    // Stopped by the person (app/common/stop_rule.h; v1 Hub::stopped, "nexus:stopped:<ai>"): lower(ai) -> since_ms
    // (0: not known, as for one imported from v1, whose store does not say).
    // Durable, so a server that starts again finds the AI stopped; only the person's prompt takes it out.
    std::map<std::string, std::uint64_t> stopped;
    /* After a ready restart the stop flag is clear and mail stays held until the person prompts.
       Not a stop flag. Lowercased AI names. Omitted from the durable log when empty. */
    std::set<std::string> await_person;
};

// What the bus half of the person's blank slate did (BusEngine::stop_by_person; v1 Hub::blankSlate).
struct BusBlankSlate {
    bool was_stopped = false;               // the AI was already stopped (the stop is idempotent)
    std::size_t self_wakes_cancelled = 0;   // wakes and timers the AI set for itself, one-shot or repeating
    std::size_t own_messages_dropped = 0;   // waiting mail the AI sent itself (its own fired wakes): RETURNED
    std::size_t peer_messages_held = 0;     // other AIs' (and nexus's) waiting mail: held until the person prompts
};

struct DriverSessionState {
    bool driver_running = false;
    bool turn_open = false;
    std::uint64_t active_children = 0;
    std::uint64_t last_turn_at_ms = 0;
    bool restarted_since_last_turn = false;
    bool server_started = false;  // the server started again since its last turn, which its next return summary says
    bool is_human_turn = false;
    bool not_ready = false;  // the driver is starting or ending: what waits is not taken until it takes a prompt
    std::size_t person_queued = 0;  // the person's prompts waiting in the session: they go before other AIs' mail
    // Whether the AI has answered in the conversation as it is now: one new, or cleared by the person, is no return (v1
    // hub.cpp returnSummary). Not given: as the session's record has it (SessionEndpoint::has_replied).
    std::optional<bool> replied{};
};

enum class BusFault : std::uint8_t {
    None = 0,
    SilentlyLost = 1,
    DoubleTake = 2,
    MidTurnAvailable = 3,
    DeliverWhileOff = 4,
    SecretMessage = 5,
    StackScheduled = 6,
    MigrateDrop = 7,
    // The person's stop is not recorded: its negative control (bus_test stop_and_stay_stopped, AppStopHold.tla).
    StopNotRecorded = 8,
    TimerBurst = 9, // a timer fires again while its last occurrence still waits (RepeatWakes.tla Bug "burst")
    // A commit moves set-aside records into bus.quarantine and reports none of them, so no one is told
    // (AppBus.tla Mode "skipnotice"; the trace walk's --faulty-skipnotice).
    SkipAsideNotice = 10,
    // A session's next batch is taken while its last batch is still unconfirmed (AppBus.tla Mode "dispatchbehind";
    // the trace walk's --faulty-dispatchbehind).
    DispatchBehind = 11,
    // A prune takes waiting mail of an archived session: the reversed witness of AppBusPrune.tla NeverPruneUndelivered.
    PruneLive = 12,
    // A prune drops the fired mark a wake still waits on: the reversed witness of AppBusPrune.tla FiresOnce.
    PruneCurrent = 13,
    // A prune drops the fired marks of a wake set aside: the reversed witness of AppBusPrune.tla FiresOnce (pruneaside).
    PruneAsideMark = 14,
    // A delivery's refused finish is forgotten, as before row 3.8 (AppBus.tla Mode "finishforget"): the tab is
    // held behind a take the driver already answered.
    FinishForget = 15
};

// Codec & pure string/time helpers (codec.cpp).
std::string ascii_lower(std::string_view s);
bool utf8_valid(std::string_view s);
std::size_t utf8_chars(std::string_view s);
bool one_line(std::string_view text, std::size_t max_bytes);
std::string normalize_slug(std::string_view raw);
bool is_guid_shape(std::string_view s);
bool ends_with_dot_digits(std::string_view s);
std::string utc_time(std::uint64_t unix_ms);
std::string utc_minute(std::uint64_t unix_ms);
std::optional<std::uint64_t> parse_utc(std::string_view text);
std::optional<std::uint64_t> parse_duration(std::string_view text);
std::string duration_text(std::uint64_t ms);
std::optional<std::uint64_t> until_of(std::string_view text, std::uint64_t now_ms);
std::uint64_t next_due(std::uint64_t start_ms, std::uint64_t every_ms, std::uint64_t now_ms);
bool wake_key_valid(std::string_view key);
std::string bus_subject_line(std::string_view subject);
bool bus_subject_one_line(std::string_view subject);
// The mark that fences the message comes from `draw`, or from the system's random source when there is none.
std::string format_bus_prompt(std::string_view head, std::string_view sender, std::string_view reply_to,
                              std::string_view subject, std::string_view text, std::string_view note = {},
                              const std::function<std::uint64_t()>& draw = {});
// Generated header, outside the author envelope. Survives queue persistence in
// existing NXBUS 2 rows even after the one-shot schedule itself is consumed.
inline constexpr std::string_view kOneShotHeader = "One-shot: ";
std::string format_wake_prompt(const ScheduledWake& w, std::string_view from_label);
std::string message_stage_name(MessageStage stage);
std::string encode_state(const BusState& state);
Status decode_state(std::string_view bytes, BusState& out);
std::string encode_meta(const BusState& state);
Status decode_meta(std::string_view bytes, BusState& out);
std::string encode_message(const BusMessage& msg);
Status decode_message(std::string_view bytes, BusMessage& out);
std::string encode_wake(const ScheduledWake& wake);
Status decode_wake(std::string_view bytes, ScheduledWake& out);
std::string encode_board_note(const BoardNote& note);
Status decode_board_note(std::string_view bytes, BoardNote& out);
// Whether two records encode to the same bytes, without encoding either (codec.cpp, beside the writers).
bool same_message(const BusMessage& a, const BusMessage& b);
bool same_wake(const ScheduledWake& a, const ScheduledWake& b);
bool same_board_note(const BoardNote& a, const BoardNote& b);

} // namespace nexus::app::bus
