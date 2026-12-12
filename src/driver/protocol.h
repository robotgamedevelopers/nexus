// The driver protocol (docs/driver-protocol.md): the lines nexus-server and an AI's driver process exchange over
// the driver's standard input and output. One JSON object per line, UTF-8, both directions. This file is the messages,
// their encoding and decoding, and a reader that cuts a byte stream into messages. Pure: no OS, no time, no processes.

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace nexus::driver {

// The version a driver states in its hello. A server refuses a driver that states another. Steering (steer,
// follow-up, queue, settled) came into version 1 as kinds an older reader skips, offered only to a driver whose hello
// names them, so the version stays 1 (docs/driver-protocol.md, "Steering a turn").
constexpr int kProtocolVersion = 1;

// The features a driver's hello may name for steering (docs/driver-protocol.md, "Steering a turn"): it takes steer
// lines, it takes follow-up lines, and it writes settled before each done (and queue on every change of its queue). A
// driver that names steer or follow-up names settled too.
constexpr std::string_view kFeatureSteer = "steer";
constexpr std::string_view kFeatureFollowUp = "follow-up";
constexpr std::string_view kFeatureSettled = "settled";

// The longest line either side writes or reads, in bytes, not counting its newline. A longer line is refused, never
// buffered: 1 MiB holds any prompt a person types or pastes (a quarter of a million tokens, past most context windows),
// while a driver streams its replies in deltas far smaller. A reader holds at most this much of one line.
constexpr std::size_t kMaxLineBytes = 1u << 20;

// The largest integer a JSON number (a double) holds exactly: the highest turn number and token count.
constexpr std::uint64_t kMaxInteger = (std::uint64_t(1) << 53) - 1;
constexpr std::uint64_t kMaxTurn = kMaxInteger;

// A kind of message this version does not know, kept by name and otherwise skipped (forward compatibility).
struct Unknown {
    std::string kind;
    bool operator==(const Unknown&) const = default;
};

// ---- Server to driver ----

// A prompt: opens turn `turn`, which the server numbers from 1, strictly increasing within a session and never
// reused.
struct Send {
    std::uint64_t turn = 0;
    std::string prompt;
    // The turn opens for the driver's own `wake` (docs/driver-protocol.md, "Waking the AI"): its prompt is the wake's.
    bool wake = false;
    bool goalCommand = false;  // the hub explicitly requested a native Codex goal
    // The turn opens for another AI's message (peer talk, models/PeerTalk.tla Open): a driver may let such a turn end
    // with no text (docs/driver-protocol.md, "Driver to server": a clean `done` with no `text`); a driver that does
    // not know it skips it.
    bool peer = false;
    bool operator==(const Send&) const = default;
};

// Stop turn `turn`, if it is the open turn; any other stop is ignored.
struct Stop {
    std::uint64_t turn = 0;
    bool operator==(const Stop&) const = default;
};

// Model and effort for the turns after this message (a turn never changes them halfway); an empty field stays as it
// is, and at least one is given. Values are the harness's own names. A driver that does not know this kind skips it.
struct Settings {
    std::string model;
    std::string effort;
    bool operator==(const Settings&) const = default;
};

// What this server takes beyond version 1, written right after the driver's hello: "secrets" means it takes
// ask-secret (docs/secrets.md). A driver that does not know this kind skips it, and never asks.
struct ServerInfo {
    std::vector<std::string> features;
    std::string roadmap{};
    std::string cairn{};
    std::string cairnStore{};
    std::string reserve{};
    std::string reserveContext{};
    std::string toolPrincipal{};
    std::string toolkit{};
    std::string sandbox{};
    std::string vault{};
    std::string vaultContext{};
    std::string fleetConfig{};
    std::string fleetStore{};
    std::string fleetScope{};
    std::string sprint{};
    std::string sprintServices{};
    std::string nova{};         // nexus-nova (tools/nova): nexus_fleet, nexus_go_cache_clean, and with sandbox nexus_sandbox
    std::string source{};       // the running build's source folder (docs/house.md): nexus_source reads it
    std::string build{};        // the running build's hash, with source
    std::string version{};      // Nexus's version, with source
    // With cairn: the session name the notes take in cairnStore when it is the AI's own Cairn store (ais.json "cairns",
    // "nexus-<id>"), and nexus's per-session store before it, read beside it and copied in on the AI's "import".
    // Absent: cairnStore is that per-session store, the session "notes", as before. Older drivers skip both.
    std::string cairnSession{};
    std::string cairnPrevious{};
    bool operator==(const ServerInfo&) const = default;
};

// The one answer to an ask-secret: stored, or refused with its reason. Never the value.
struct SecretAnswer {
    std::uint64_t ask = 0;
    bool stored = false;
    std::string reason;         // with refused: busy, no-client, cancelled, timeout or malformed (an older server:
                                // unwritable); with stored, empty (an older server: unconfirmed)
    bool operator==(const SecretAnswer&) const = default;
};

// A message from the person into the open turn `turn`, taken in by the harness after the tool calls running finish and
// before its next model call (or at the end of a model run, before the run would end). `id` is the server's own number
// for it, from 1, strictly increasing within the driver's process. Written only to a driver whose hello named "steer".
struct Steer {
    std::uint64_t turn = 0;
    std::uint64_t id = 0;
    std::string text;
    bool goalCommand = false;
    bool person = false;
    bool operator==(const Steer&) const = default;
};

// A message from the person into the open turn `turn`, taken in only when the turn would otherwise settle: at the end
// of a model run with no tool calls and no steer pending, one per model run. Written only to a driver whose hello named
// "follow-up".
struct FollowUp {
    std::uint64_t turn = 0;
    std::uint64_t id = 0;
    std::string text;
    bool operator==(const FollowUp&) const = default;
};

struct BusResult {
    std::string nonce, receipt, error;
    bool operator==(const BusResult&) const = default;
};

using ServerMessage = std::variant<Send, Stop, Settings, ServerInfo, SecretAnswer, Steer, FollowUp, BusResult, Unknown>;

// ---- Driver to server ----

// The first line a driver writes.
struct Hello {
    int protocol = kProtocolVersion;
    std::string harness;        // the harness's name, as "claude"
    // What the driver supports past the protocol's base: "limit" for `--limit cwd` (docs/driver-protocol.md). The
    // server never runs a limited session on a driver that does not list "limit". Absent: none.
    std::vector<std::string> features = {};
    bool operator==(const Hello&) const = default;
};

// What the driver's account bills: a subscription's login, an API key, or nothing it can use.
enum class Billing { Subscription, ApiKey, None };

// Which credential the harness is using, and its plan as the harness names it (empty when it names none).
struct Credential {
    Billing billing = Billing::None;
    std::string plan;
    bool operator==(const Credential&) const = default;
};

// The harness's session id: what the server passes as --resume when it starts the driver again.
struct Session {
    std::string id;
    bool operator==(const Session&) const = default;
};

// A piece of the turn's current text block, to append to it.
struct Text {
    std::uint64_t turn = 0;
    std::string delta;
    bool operator==(const Text&) const = default;
};

// The turn's current text block is complete.
struct TextEnd {
    std::uint64_t turn = 0;
    bool operator==(const TextEnd&) const = default;
};

// The AI used a tool: its name and one line saying what it did.
// Account-wide usage of an included quota window, measured by the harness.
struct Quota {
    unsigned minutes = 0;
    unsigned usedPercent = 0;
    std::string model{};
    bool operator==(const Quota&) const = default;
};

// Live session context window and cumulative token/cost telemetry reported by the driver.
struct SessionUsage {
    std::optional<std::uint64_t> contextUsed{};
    std::optional<std::uint64_t> contextWindow{};
    std::optional<std::uint64_t> inputTokens{};
    std::optional<std::uint64_t> outputTokens{};
    std::optional<std::uint64_t> cacheReadTokens{};
    std::optional<std::uint64_t> cacheWriteTokens{};
    std::optional<double> sessionCostUsd{};
    bool operator==(const SessionUsage&) const = default;
};

// The harness's running child agents and background programs. `labels`, optional (older drivers send none), is each
// child's own short description as its harness reported it when the child started (a Claude task's description, a
// Grok sub-agent's description, ...), one line of at most kMaxChildLabel bytes each, at most `count` of them; a
// child with no label is "" (nexus_bus_status who says unlabelled). The count stays authoritative. `models` and
// `efforts`, optional the same way and in the same order, are each child's model and effort as its harness reported
// them at its start ("" where it reported none: /agents shows "—"), at most kMaxChildModel bytes each.
inline constexpr std::size_t kMaxChildLabel = 480;
inline constexpr std::size_t kMaxChildLabels = 1024;
inline constexpr std::size_t kMaxChildModel = 128;
struct ChildAgents {
    std::uint32_t count;
    std::vector<std::string> labels{};
    std::vector<std::string> models{};
    std::vector<std::string> efforts{};
    bool operator==(const ChildAgents&) const = default;
};

struct Tool {
    std::uint64_t turn = 0;
    std::string name;
    std::string summary;
    bool operator==(const Tool&) const = default;
};

enum class Outcome { Ok, Stopped, Error };

// Token counts the harness reported with the turn's result; a count it did not report is absent.
struct Usage {
    std::optional<std::uint64_t> input;
    std::optional<std::uint64_t> output;
    std::optional<std::uint64_t> cacheRead;
    std::optional<std::uint64_t> cacheWrite;
    bool operator==(const Usage&) const = default;
};

// The turn has ended; the last event of its turn. `sessionCostUsd` is the harness's running estimate for the whole
// session so far, not for this turn.
struct Done {
    std::uint64_t turn = 0;
    Outcome outcome = Outcome::Ok;
    std::optional<double> sessionCostUsd;
    std::optional<Usage> usage;
    bool operator==(const Done&) const = default;
};

// What kind of error: a broken protocol rule, no usable credential, a --resume id the harness does not know, the
// harness's own failure, a provider the harness could not reach (Unreachable: its login could not be checked, and is
// kept; a transient failure, never a missing credential), an account its provider wants verified in a browser before
// it serves it (AccountVerification: the account's state, like a sign-in, never retried by the server), or anything
// else (also what a code this version does not know reads as).
// Slow: the harness, or a step of the driver's, was slower than its deadline, and no failure was seen (Glenn,
// 2026-12-12: "We shouldn't be red because we are overloaded. We should just be slower."): never red; the server owes
// the turn a recovery, so the AI is shown at work and tried again (Supervisor::message, turnSlow_).
enum class ErrorCode { Protocol, NoCredential, SessionNotFound, Harness, UsageLimit, ModelLimit, RateLimit, Unreachable,
                       AccountVerification, Slow, Other };

// Something went wrong: what, and what a person does about it. `turn` when it belongs to one. A driver started with
// `--check` (docs/driver-protocol.md, "Checking that a driver can start") also says what failed: `check` (arguments,
// definition, home, cwd, account, limit or harness), and where a path is involved the `path` and its `errno` by its
// symbolic name ("EPERM", "EACCES", "ENOENT", "ETIMEDOUT" for a harness past its deadline); for a harness that ended
// badly, the `signal` that ended it or its exit `status`. Absent: empty, and none.
struct Error {
    std::string cause;
    std::string fix;
    std::optional<std::uint64_t> turn;
    ErrorCode code = ErrorCode::Other;
    // A usage limit's reset: when the harness said the account's credits come back, Unix seconds. Absent: it did not
    // say (docs/driver-protocol.md `resets_at`; the window's "Out of credits" bubble, server/credits.h).
    std::optional<std::uint64_t> resetsAt = std::nullopt;
    std::string check{};
    std::string path{};
    std::string errnoName{};
    std::optional<std::uint64_t> signal{};
    std::optional<std::uint64_t> status{};
    bool operator==(const Error&) const = default;
};

// The line a driver started with `--check` writes once every check passed, after its hello: `{"kind":"ready"}`. It
// reads as Unknown{kReadyKind} (no other line has that kind), and only the health check looks for it.
inline constexpr const char* kReadyKind = "ready";
// The hello feature of a driver that takes `--check`.
inline constexpr const char* kFeatureCheck = "check";

// An ask for a secret for an account (docs/secrets.md), from the AI's tool call: `ask` is the driver's own number for
// it, unique within its process; `what` a file the account's provider documents; `why` one line the dialog shows.
struct AskSecret {
    std::uint64_t ask = 0;
    std::string account;
    std::string what;
    std::string why;
    bool vault = false;
    bool operator==(const AskSecret&) const = default;
};

// The driver's whole queue for turn `turn`: the ids of the steers and of the follow-ups it took and has not yet given
// the harness, oldest first. Written after every change of either list, never a diff: an id leaves only when the
// harness takes it in.
struct Queue {
    std::uint64_t turn = 0;
    std::vector<std::uint64_t> steer;
    std::vector<std::uint64_t> followUp;
    bool operator==(const Queue&) const = default;
};

// Turn `turn` has no automatic work left (no retry, no compaction, nothing queued taken in): written once, just before
// its done, by a driver whose hello named "settled". `aborted` when a stop ended it: then what its last queue held was
// never given the harness.
struct Settled {
    std::uint64_t turn = 0;
    bool aborted = false;
    bool operator==(const Settled&) const = default;
};

struct BusQuery {
    std::uint64_t turn = 0;
    std::string nonce, action;
    // The board verbs' arguments (sync/notes.h; docs/notes.md): `board post` takes to (empty: the shared board),
    // text and attach; `board read`, `board save`, `board take` and `cancel` take id; `board save` may take name.
    std::string to{}, text{}, id{}, name{};
    std::vector<std::string> attach{};
    bool operator==(const BusQuery&) const = default;
};

// The harness has work for the AI with no turn open (its sub-agents finished, docs/driver-protocol.md "Waking the
// AI"): open a turn for it. `prompt` is what the session shows and, for a harness that does not start the turn
// itself, what the turn's prompt is.
struct Wake {
    std::string prompt;
    bool operator==(const Wake&) const = default;
};

// The harness does work of its own with no turn open, or will wake the AI (docs/driver-protocol.md, "Busy"): its
// own turn, a host kept for results it will give, programs or agents it runs. False once it runs nothing and has
// nothing to give: then, with no turn open and no child agents, the AI is stopped and waits for input.
struct Busy {
    bool busy = false;
    bool operator==(const Busy&) const = default;
};

struct BusSend {
    std::uint64_t turn = 0;
    std::string nonce, to, subject, body, replyTo;
    // A timed message (sync/notes.h): `at`, a UTC time, or `in`, a duration; both empty: now.
    std::string at{}, in{};
    // With at, in or every: its key (a slug); a pending wake of this AI with the same key is replaced.
    std::string key{};
    // A timer (sync/notes.h): a duration it repeats at, with a key; sent only to a server naming "repeat-wakes".
    std::string every{};
    bool operator==(const BusSend&) const = default;
};

// What the harness said of its own goal (docs/goals.md, "Per harness"; docs/driver-protocol.md `goal`): "set" with the
// goal's text, "cleared" (cleared, or met), or "refused" with the harness's own cause. Any time, in a turn or not.
struct GoalReport {
    std::string state, text, cause;
    bool operator==(const GoalReport&) const = default;
};

// An AI's nexus_rough_edge or nexus_asked (docs/house.md; docs/driver-protocol.md "The house"): `action` is edge,
// edges, asked or answer, with the strings the AI gave; answered by a bus-result with the same nonce. The turn is as a
// bus-send's: the session's last turn. An AI's nexus_ui (docs/ui-configuration.md) is the same line with `action` ui
// and `verb` (show, set, unset, undo or history), `key`, `value` (JSON, or a bare word taken as a string) and `who`
// (the person who asked) as the call gave them. nexus_discord uses `action` "discord" with `verb` and its target/text
// fields (`guild_id`, `channel_id`, `message_id`, `text`, `emoji`, `limit`).
struct House {
    std::uint64_t turn = 0;
    std::string nonce, action, did, happened, expected, often, round, good, comfortable, love, verb, key, value, who;
    std::string guildId{}, channelId{}, messageId{}, text{}, emoji{};
    std::optional<std::uint64_t> limit{};
    bool operator==(const House&) const = default;
};

// The AI's nexus_own or nexus_duty (docs/driver-protocol.md, "The ledger"; docs/coming-back.md): written only after a
// `server` line naming "ledger", answered by one bus-result with the same nonce. `action` is "declare", "release",
// "list" or "duty"; the other fields as each action takes them, empty when not given.
struct LedgerQuery {
    std::uint64_t turn = 0;
    std::string nonce, action, id, what, until, howToStop, state, note;
    bool operator==(const LedgerQuery&) const = default;
};

// The AI's nexus_mail call (docs/roadmap.sexp t-v1-mail-min): written only after a `server` line naming "mail",
// answered by one bus-result with the same nonce. The server resolves the AI's own Mox mailbox from
// credentials.json and executes IMAP/SMTP off-loop; no credential or AI selector is passed here.
struct MailCall {
    std::uint64_t turn = 0;
    std::string nonce;
    std::string action;
    std::string folder{};
    std::string uid{};
    std::vector<std::string> to{};
    std::string subject{};
    std::string body{};
    std::optional<std::uint64_t> limit{};
    bool operator==(const MailCall&) const = default;
};

// The AI's nexus_bsky call (docs/roadmap.sexp t-v1-bsky-min): written only after a `server` line naming "bsky",
// answered by one bus-result with the same nonce. The server resolves the AI's own Bluesky credential from
// credentials.json and executes AT Protocol calls off-loop; no credential or AI selector is passed here.
struct BskyCall {
    std::uint64_t turn = 0;
    std::string nonce;
    std::string action;
    std::string text{};
    std::string uri{};
    std::string cid{};
    std::string actor{};
    std::optional<std::uint64_t> limit{};
    bool operator==(const BskyCall&) const = default;
};

// The harness compacts the AI's context (docs/driver-protocol.md, "Compaction"; docs/compaction.md): `start` when it
// begins, `end` when it is over, `ok` false when it failed or was cut off (then it is logged, never shown). Written
// with or without a turn open (Claude Code compacts an idle conversation too); it names no turn. A phase this version
// does not know reads as Unknown, so a later driver's phase is skipped, never refused.
struct Compaction {
    bool start = true;      // false: the end
    bool ok = true;         // the end: the context was compacted
    bool operator==(const Compaction&) const = default;
};

// The harness's own name for its session, when it changes (docs/driver-protocol.md `name`; AGENTS.md "Sessions";
// models/HarnessName.tla): Claude Code's session title, Codex's thread name, Muse's session name, an ACP harness's
// session title. Empty: the harness holds no name for it now. Any time, in a turn or not; it names no turn. The server
// keeps it as the session's harness name (Hub::harnessNamed), which the window's label shows after the person's own.
struct SessionName {
    std::string text;
    bool operator==(const SessionName&) const = default;
};

using DriverMessage = std::variant<Hello, Credential, Session, Text, TextEnd, Tool, ChildAgents, Quota, SessionUsage, Done, Error, AskSecret,
    Queue, Settled, BusSend, BusQuery, House, LedgerQuery, BskyCall, MailCall, Wake, Busy, GoalReport, Compaction, SessionName, Unknown>;

// ---- Encoding and decoding ----

// A message as one line ending in a newline, or why it cannot be written: whatever the decoder would refuse (a line
// longer than kMaxLineBytes, a field out of range, a string that is not UTF-8), anything that would not read back
// equal, and an Unknown, which is only ever read.
struct Encoded {
    std::string line;
    std::string error;          // empty when `line` holds the message
};

Encoded encode(const ServerMessage& message);
Encoded encode(const DriverMessage& message);

// One line, without its newline, as a message, or the cause of its refusal: not UTF-8 (an escaped lone surrogate
// included), a byte-order mark, not JSON, nested too deeply, not an object, no "kind", or a known kind with a required
// field missing or of the wrong type or value. Unknown fields are ignored, of duplicate keys the last wins, and an
// unknown kind decodes as Unknown.
template <class Message>
struct Decoded {
    std::optional<Message> message;
    std::string error;          // empty when `message` holds one
};

Decoded<ServerMessage> decodeServerMessage(std::string_view line);
Decoded<DriverMessage> decodeDriverMessage(std::string_view line);

// ---- Reading a stream ----

// Cuts the bytes of a stream, in chunks of any size, into lines. A line longer than kMaxLineBytes is refused when its
// limit is passed: the reader reports it once, drops the rest of it up to its newline, and goes on with the next line.
// Each line is one item: its text, or the cause it was refused for. A line may end in CR LF; the CR is dropped (it
// counts toward the limit). Decoding is the caller's (decodeServerMessage or decodeDriverMessage), so one reader serves
// both ends.
class LineReader {
public:
    struct Line {
        std::string text;       // the line without its newline (or CR LF), when `error` is empty
        std::string error;
        std::uint64_t number = 0;   // its place in the stream, from 1
    };

    // Appends what `bytes` completes to `out`.
    void feed(std::string_view bytes, std::vector<Line>& out);

    // The stream ended. A line left without its newline is refused: a writer ends every line.
    void finish(std::vector<Line>& out);

    // Where the reader is in its stream: the line read so far and its place. A server that swaps its build in place
    // (docs/builds.md, "The swap") carries it in the swap record, and its new image reads on from the same byte.
    struct State {
        std::string partial;
        bool dropping = false;
        std::uint64_t lineNumber = 1;
        bool operator==(const State&) const = default;
    };
    State state() const { return State{partial_, dropping_, lineNumber_}; }
    // False, leaving the reader as it was, for a state no reader could be in: a partial line past the limit, a
    // partial line while dropping, a newline inside it, or line 0.
    bool restore(const State& state);

private:
    std::string partial_;       // the current line so far, at most kMaxLineBytes
    bool dropping_ = false;     // the current line passed the limit; drop up to its newline
    std::uint64_t lineNumber_ = 1;
};

// A LineReader that decodes as it reads: the messages, or the cause each bad line was refused for (which names the
// line's number), in stream order.
template <class Message>
class MessageReader {
public:
    using Item = Decoded<Message>;

    void feed(std::string_view bytes, std::vector<Item>& out) {
        lines_.clear();
        reader_.feed(bytes, lines_);
        decode(out);
    }

    void finish(std::vector<Item>& out) {
        lines_.clear();
        reader_.finish(lines_);
        decode(out);
    }

    LineReader::State state() const { return reader_.state(); }
    bool restore(const LineReader::State& state) { return reader_.restore(state); }

private:
    void decode(std::vector<Item>& out);

    LineReader reader_;
    std::vector<LineReader::Line> lines_;
};

using ServerReader = MessageReader<ServerMessage>;   // what a driver reads
using DriverReader = MessageReader<DriverMessage>;   // what the server reads

// The most ids one list of a queue line holds: a driver queues no more than this per turn, so a queue line stays far
// within the line limit. The server writes no more than this many steers and follow-ups into one turn.
constexpr std::size_t kMaxQueued = 64;

// The names the protocol gives these values, as written on the line.
std::string_view billingName(Billing billing);
std::string_view outcomeName(Outcome outcome);
std::string_view errorCodeName(ErrorCode code);

} // namespace nexus::driver
