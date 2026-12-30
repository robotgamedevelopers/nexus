#pragma once

#include "json.h"
#include "status.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace nexus::app::drivers::proto {

inline constexpr int kProtocolVersion = 1;
inline constexpr std::string_view kFeatureSteer = "steer";
inline constexpr std::string_view kFeatureFollowUp = "follow-up";
inline constexpr std::string_view kFeatureSettled = "settled";
inline constexpr std::string_view kFeatureLimit = "limit";
inline constexpr std::string_view kFeatureCheck = "check";
inline constexpr std::string_view kReadyKind = "ready";

inline constexpr std::size_t kMaxLineBytes = 1u << 20;
// The longest line read from a vendor CLI's stdout (the process readers, posix and win32): a tool result or a
// notification carrying a whole turn's items can be many megabytes. v1 read the same, RPC_LINE_LIMIT
// (drivers/rpc/nexus_rpc/driver.py:109, the StreamReader limit at :1835). A line that passes it is reported the
// moment it does (LineReader::take_oversized) and is never held whole; as in v1 (Rpc.read in driver.py) it ends the
// open turn and stops the driver (DriverSessionManager::handle_oversized_lines).
inline constexpr std::size_t kMaxVendorLineBytes = 64u << 20;
// How many of an over-limit line's first bytes are kept for its log line.
inline constexpr std::size_t kOversizedHeadBytes = 64;
// How much of an over-limit line's start is kept for the redactor to read before the log quotes its first
// kOversizedHeadBytes (row 2.18): a secret that starts in the quoted bytes and runs past them is matched whole, up to
// this length, so no part of it is quoted.
inline constexpr std::size_t kOversizedRedactBytes = 64u * 1024u;
// The most JSON values one vendor line may hold (row 2.18): a 64 MiB line of small values would otherwise be one to two
// GiB while parsed. A real line holds a few thousand; one past this is refused by the parser as any unparseable line.
inline constexpr std::size_t kMaxVendorLineValues = 1u << 20;
// Outbound prompt-line cap (driver stdin): a prompt's pictures together (image_fit.h kPromptImageBytes) are a third more
// in base64, with its text beside them.
inline constexpr std::size_t kMaxWriteLineBytes = 24u << 20;
inline constexpr std::uint64_t kMaxInteger = (std::uint64_t{1} << 53) - 1;
inline constexpr std::uint64_t kMaxTurn = kMaxInteger;
inline constexpr std::size_t kMaxChildLabel = 480;
inline constexpr std::size_t kMaxChildLabels = 1024;
inline constexpr std::size_t kMaxChildModel = 128;

struct Unknown {
    std::string kind;
};

struct Send {
    std::uint64_t turn = 0;
    std::string prompt;
    bool wake = false;
    bool goal_command = false;
    bool peer = false;
};

struct Stop {
    std::uint64_t turn = 0;
};

struct Settings {
    std::string model;
    std::string effort;
};

struct ServerInfo {
    std::vector<std::string> features;
    std::string source;
    std::string build;
    std::string version;
    std::string cairn_store;
    std::string cairn_session;
    std::string cairn_previous;
};

struct SecretAnswer {
    std::uint64_t ask = 0;
    bool stored = false;
    std::string reason;
};

struct Steer {
    std::uint64_t turn = 0;
    std::uint64_t id = 0;
    std::string text;
    bool goal_command = false;
    bool person = true;
};

struct FollowUp {
    std::uint64_t turn = 0;
    std::uint64_t id = 0;
    std::string text;
};

struct BusResult {
    std::string nonce;
    std::string receipt;
    std::string error;
};

using ServerMessage =
    std::variant<Send, Stop, Settings, ServerInfo, SecretAnswer, Steer, FollowUp, BusResult, Unknown>;

struct Hello {
    int protocol = kProtocolVersion;
    std::string harness;
    std::vector<std::string> features;
};

enum class Billing { Subscription, ApiKey, None };

struct Credential {
    Billing billing = Billing::None;
    std::string plan;
};

struct Session {
    std::string id;
};

struct Text {
    std::uint64_t turn = 0;
    std::string delta;
};

struct TextEnd {
    std::uint64_t turn = 0;
};

struct Tool {
    std::uint64_t turn = 0;
    std::string name;
    std::string summary;
    bool delivery_evidence_only = false;  // adapter-only, never read from the wire
};

struct Usage {
    std::optional<std::uint64_t> input;
    std::optional<std::uint64_t> output;
    std::optional<std::uint64_t> cache_read;
    std::optional<std::uint64_t> cache_write;
    std::optional<std::uint64_t> context_used;
    std::optional<std::uint64_t> context_window;
};

struct Quota {
    unsigned minutes = 0;
    unsigned used_percent = 0;
    std::string model;
    std::optional<std::uint64_t> resets_at;
    bool has_fallback_credits = false;
};

struct ChildAgents {
    std::uint32_t count = 0;
    std::vector<std::string> labels;
    bool wake_required = false;
    std::vector<std::string> models;
    std::vector<std::string> efforts;
    // Beside `labels`: 1 for a background program of the harness's own (Claude's shells and monitors), 0 for an agent. Empty
    // when every one is an agent. As replaced_group, the adapter's alone: no line carries it.
    std::vector<std::uint8_t> programs{};
    // Local adapter evidence only. Every previous task ID left in one roster update.
    bool replaced_group = false;
};

enum class Outcome { Ok, Stopped, Error };

struct Done {
    std::uint64_t turn = 0;
    Outcome outcome = Outcome::Ok;
    std::optional<double> session_cost_usd;
    std::optional<Usage> usage;
};

enum class ErrorCode {
    Protocol,
    NoCredential,
    SessionNotFound,
    Harness,
    UsageLimit,
    ModelLimit,
    RateLimit,
    Unreachable,
    // The provider wants the account verified before it answers: the account's state, never retried by itself.
    AccountVerification,
    Other,
};

struct Error {
    std::string cause;
    std::string fix;
    std::optional<std::uint64_t> turn;
    ErrorCode code = ErrorCode::Other;
    std::optional<std::uint64_t> resets_at;
    std::string check;
    std::string path;
    std::string errno_name;
    std::optional<std::uint64_t> signal;
    std::optional<std::uint64_t> status;
    // NoCredential in words a harness also uses when its provider could not be reached (v1 Failure.ambiguous): believed
    // only once the provider's sign-in host answers (sign_in.cpp).
    // Of a UsageLimit: Claude's words alone name it, no window it rejected (only_fable_is_out).
    bool ambiguous = false;
};

struct AskSecret {
    std::uint64_t ask = 0;
    std::string account;
    std::string what;
    std::string why;
};

struct Queue {
    std::uint64_t turn = 0;
    std::vector<std::uint64_t> steer;
    std::vector<std::uint64_t> follow_up;
};

struct Settled {
    std::uint64_t turn = 0;
    bool aborted = false;
};

struct BusQuery {
    std::uint64_t turn = 0;
    std::string nonce;
    std::string action;
    std::string to;
    std::string text;
    std::string id;
    std::string name;
    std::vector<std::string> attach;
};

struct Wake {
    std::string prompt;
    // Local adapter evidence only. A driver cannot set this on the wire.
    bool stopped_child = false;
};

struct Busy {
    bool busy = false;
};

// The harness compacts the AI's context (docs/compaction.md; v1 drivers/claude/src/protocol.ts:139): its start, then
// its end, ok or failed.
struct Compaction {
    bool start = false;
    bool ok = false;    // of an end
};

struct BusSend {
    std::uint64_t turn = 0;
    std::string nonce;
    std::string to;
    std::string subject;
    std::string body;
    std::string reply_to;
};

struct MeterUpdate {
    std::optional<std::uint64_t> context_used;
    std::optional<std::uint64_t> context_window;
    std::optional<Usage> usage;
    std::optional<double> cost_usd;
    std::vector<Quota> quota;
};

struct Ready {};

// What the harness said of its own goal for the session (v1.0.80 drivers/claude/src/protocol.ts, kind "goal"): "set"
// with its text, or "cleared" (met, stopped, or none held).
struct Goal {
    std::string state;
    std::string text;
    // The request of nexus's that this answers (HarnessAdapter alone, never on the wire); empty: none. "answered" says no more.
    std::string request{};
};

// The harness's own name for this session (kind "name"). Empty clears that half. The person's name is elsewhere.
struct HarnessName {
    std::string text;
};

using DriverMessage = std::variant<Hello, Credential, Session, Text, TextEnd, Tool, Usage, Quota, ChildAgents, Done,
                                   Error, AskSecret, Queue, Settled, BusQuery, Wake, Busy, BusSend, MeterUpdate, Ready,
                                   Goal, Compaction, HarnessName, Unknown>;

std::string encode_server_message(const ServerMessage& msg);
std::string encode_driver_message(const DriverMessage& msg);
Status decode_server_message(std::string_view line, ServerMessage& out);
Status decode_driver_message(std::string_view line, DriverMessage& out);

// A line that passed a LineReader's limit: how many of its bytes had been read when it passed (its whole length, a
// carriage return before the newline counted, when its newline came in the same read) and its first
// kOversizedRedactBytes bytes, raw: the log quotes kOversizedHeadBytes of them only after the redactor has read them
// all. It is recorded the moment the limit is passed, newline or not.
struct OversizedLine {
    std::size_t bytes = 0;
    std::string head;
};

// Zero-alloc steady-state bounded JSON-RPC/NDJSON stream line scanner.
// Complete lines inside a single read chunk yield zero-copy string_view slices without touching `buf_`;
// split lines reuse `buf_`'s warm pre-reserved storage cleanly with zero heap allocations in steady state.
// Memory: nothing near the limit is allocated up front; `buf_` grows only as a split line does, never past the
// limit, and is given back after a line larger than kKeepBytes. A line that passes the limit is recorded at that
// moment (take_oversized), whether or not its newline has come; the reader gives back what it held of it and drops
// the rest of it up to its newline unread, then goes on with the next line. What a recorded line means is the
// caller's to decide (the driver manager ends the open turn); scan itself fails only when on_line does.
class LineReader {
public:
    static constexpr std::size_t kInitialBytes = 16384u;
    static constexpr std::size_t kKeepBytes = 256u * 1024u;
    // At most this many over-limit lines are kept for take_oversized between takes; dropped_oversized_lines counts all.
    static constexpr std::size_t kMaxOversizedRecords = 64;

    explicit LineReader(std::size_t max_line_bytes = kMaxLineBytes) : max_line_bytes_(max_line_bytes) {
        if (max_line_bytes_ > 0) {
            buf_.reserve(max_line_bytes_ < kInitialBytes ? max_line_bytes_ : kInitialBytes);
        }
    }

    template <typename Callback>
    Status scan(std::string_view chunk, Callback&& on_line) {
        std::size_t pos = 0;
        while (pos < chunk.size()) {
            const std::size_t nl = chunk.find('\n', pos);
            if (discarding_oversized_) {
                // The rest of a line already recorded: dropped unread up to its newline.
                if (nl == std::string_view::npos) break;
                discarding_oversized_ = false;
                pos = nl + 1;
                continue;
            }
            if (nl == std::string_view::npos) {
                const std::string_view rest = chunk.substr(pos);
                if (buf_.size() + rest.size() > max_line_bytes_) {
                    // Past the limit with no newline yet: recorded now, the buffer given back, the rest dropped.
                    note_oversized(buf_.size() + rest.size(), head_of(rest));
                    discarding_oversized_ = true;
                    release_buffer();
                    break;
                }
                append_bounded(rest);
                break;
            }
            const std::string_view seg = chunk.substr(pos, nl - pos);
            if (buf_.size() + seg.size() > max_line_bytes_) {
                note_oversized(buf_.size() + seg.size(), head_of(seg));
                release_buffer();
                pos = nl + 1;
                continue;
            }
            if (buf_.empty()) {
                std::string_view line = seg;
                if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
                Status cb = on_line(line);
                if (!cb.is_ok()) return cb;
            } else {
                append_bounded(seg);
                if (!buf_.empty() && buf_.back() == '\r') buf_.pop_back();
                Status cb = on_line(std::string_view(buf_));
                release_buffer();
                if (!cb.is_ok()) return cb;
            }
            pos = nl + 1;
        }
        return Status::ok();
    }

    Status feed(std::string_view chunk, std::vector<std::string>& lines_out);
    void clear() {
        release_buffer();
        discarding_oversized_ = false;
    }
    std::size_t max_line_bytes() const { return max_line_bytes_; }
    std::size_t buffered_bytes() const { return buf_.size(); }
    std::size_t buffer_capacity() const { return buf_.capacity(); }
    bool discarding() const { return discarding_oversized_; }
    std::size_t dropped_oversized_lines() const { return dropped_oversized_lines_; }
    // At the end of the stream (the pipe closed): a last line with no newline is delivered as v1's readline gives it
    // (row 2.18), a carriage return before the end dropped as at a newline; the rest of an over-limit line is dropped.
    template <typename Callback>
    Status finish(Callback&& on_line) {
        if (discarding_oversized_) {
            discarding_oversized_ = false;
            return Status::ok();
        }
        if (buf_.empty()) return Status::ok();
        if (buf_.back() == '\r') buf_.pop_back();
        Status cb = buf_.empty() ? Status::ok() : on_line(std::string_view(buf_));
        release_buffer();
        return cb;
    }

    // Moves the over-limit lines recorded since the last take into out (appended), oldest first.
    void take_oversized(std::vector<OversizedLine>& out) {
        for (auto& rec : oversized_) out.push_back(std::move(rec));
        oversized_.clear();
    }

private:
    // The line's first bytes: what buf_ holds of it, then the rest from the chunk.
    std::string head_of(std::string_view rest) const {
        std::string head = buf_.substr(0, kOversizedRedactBytes);
        if (head.size() < kOversizedRedactBytes) head.append(rest.substr(0, kOversizedRedactBytes - head.size()));
        return head;
    }
    void note_oversized(std::size_t bytes, std::string head) {
        ++dropped_oversized_lines_;
        if (oversized_.size() < kMaxOversizedRecords) oversized_.push_back(OversizedLine{bytes, std::move(head)});
    }
    // Grows buf_ geometrically but never past the limit. append's own growth, and libstdc++'s reserve on a string
    // that already holds data, may each double the old capacity (a 40 MiB buffer to 80), so the bigger buffer is
    // reserved fresh, which allocates what is asked, and the held bytes copied in.
    void append_bounded(std::string_view piece) {
        const std::size_t need = buf_.size() + piece.size();
        if (need > buf_.capacity()) {
            std::size_t want = buf_.capacity() * 2;
            if (want < need) want = need;
            if (want > max_line_bytes_) want = max_line_bytes_;
            std::string grown;
            grown.reserve(want);
            grown.assign(buf_);
            buf_.swap(grown);
        }
        buf_.append(piece.data(), piece.size());
    }
    // Empties buf_, and gives a large one back so an idle driver does not keep a long line's buffer.
    void release_buffer() {
        buf_.clear();
        if (buf_.capacity() > kKeepBytes) {
            std::string fresh;
            fresh.reserve(max_line_bytes_ < kInitialBytes ? max_line_bytes_ : kInitialBytes);
            buf_.swap(fresh);
        }
    }

    std::size_t max_line_bytes_;
    std::string buf_;
    bool discarding_oversized_ = false;
    std::size_t dropped_oversized_lines_ = 0;
    std::vector<OversizedLine> oversized_;
};

std::string sanitize_child_label(std::string_view raw);
std::string sanitize_child_model(std::string_view raw);

} // namespace nexus::app::drivers::proto
