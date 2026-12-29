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
inline constexpr std::uint64_t kReturnGapMs = 2ull * 60 * 60 * 1000;
inline constexpr std::size_t kMaxReturnMail = 20;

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

struct FriendStatus {
    std::string name;
    std::string state = "configured"; // working, idle, down, configured
    std::vector<std::string> children;
    std::string goal, model, effort, harness, account;
    bool out_of_credits = false;
    std::uint64_t reset_at = 0;
    std::optional<unsigned> least_left;
    std::size_t waiting = 0;
    unsigned restarts_today = 0;
    std::string note, taking, offline;
    bool blocked = false;
    bool off_duty = false;
    unsigned context_resets = 0;
    std::optional<std::uint64_t> last_online_ms;
    bool operator==(const FriendStatus& o) const {
        return name == o.name && state == o.state && children == o.children && goal == o.goal &&
               model == o.model && effort == o.effort && harness == o.harness && account == o.account &&
               out_of_credits == o.out_of_credits && reset_at == o.reset_at && least_left == o.least_left &&
               waiting == o.waiting && restarts_today == o.restarts_today && note == o.note &&
               taking == o.taking && offline == o.offline && blocked == o.blocked &&
               off_duty == o.off_duty && context_resets == o.context_resets &&
               last_online_ms == o.last_online_ms;
    }
};

enum class NoteKind : std::uint8_t {
    Working, Stopped, Credits, CreditsLow, Online, Account, Model, Human, Goal, Compaction, AiAdded, AiRemoved,
    Restart, Delivery, WakeFromOthers, Blocked, Count
};
using KindsOff = std::uint32_t;
constexpr KindsOff bit(NoteKind k) { return KindsOff(1) << static_cast<unsigned>(k); }

struct FriendEvent {
    NoteKind kind = NoteKind::Working;
    std::string about, line, only;
    bool flip = false;
    bool immediate = false;
    std::uint64_t since = 0;
    std::size_t flips = 0;
    std::size_t returned = 0;
    std::optional<std::size_t> children_at_event;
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
    std::string stream_name;   // must be lowercase "nexus/<ai>.<id>" or "nexus/<ai>-<slug>"
    std::string upstream_id;   // unique upstream idempotency token
    std::string sender_name;   // e.g., "rowan-code"
    std::string subject;
    std::string body;
    std::string reply_to;      // the outside bus's id of the message it answers: shown to the AI, never resolved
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
    bool is_human_turn = false;
    bool not_ready = false;  // the driver is starting or ending: what waits is not taken until it takes a prompt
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
