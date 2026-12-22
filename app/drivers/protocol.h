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
// (drivers/rpc/nexus_rpc/driver.py:109, the StreamReader limit at :1969). A longer line is skipped and reported
// (LineReader::take_oversized); the turn and the driver go on.
inline constexpr std::size_t kMaxVendorLineBytes = 64u << 20;
// How many of a skipped line's first bytes are kept for its log line.
inline constexpr std::size_t kOversizedHeadBytes = 64;
// Outbound prompt-line cap (driver stdin): allows multi-MB pasted images in base64 while staying bounded.
inline constexpr std::size_t kMaxWriteLineBytes = 16u << 20;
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
};

struct Busy {
    bool busy = false;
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

using DriverMessage = std::variant<Hello, Credential, Session, Text, TextEnd, Tool, Usage, Quota, ChildAgents, Done,
                                   Error, AskSecret, Queue, Settled, BusQuery, Wake, Busy, BusSend, MeterUpdate, Ready,
                                   Unknown>;

std::string encode_server_message(const ServerMessage& msg);
std::string encode_driver_message(const DriverMessage& msg);
Status decode_server_message(std::string_view line, ServerMessage& out);
Status decode_driver_message(std::string_view line, DriverMessage& out);

// A line longer than a LineReader's limit, skipped: its length in bytes (up to its newline, a carriage return before
// the newline counted) and its first kOversizedHeadBytes bytes, raw.
struct OversizedLine {
    std::size_t bytes = 0;
    std::string head;
};

// Zero-alloc steady-state bounded JSON-RPC/NDJSON stream line scanner.
// Complete lines inside a single read chunk yield zero-copy string_view slices without touching `buf_`;
// split lines reuse `buf_`'s warm pre-reserved storage cleanly with zero heap allocations in steady state.
// Memory: nothing near the limit is allocated up front; `buf_` grows only as a split line does, never past the
// limit, and is given back after a line larger than kKeepBytes. A line past the limit is skipped: the reader stops
// holding it the moment it passes the limit and only counts its bytes until its newline, then records it
// (take_oversized) and goes on with the next line. A skipped line is not an error: scan fails only when on_line does.
class LineReader {
public:
    static constexpr std::size_t kInitialBytes = 16384u;
    static constexpr std::size_t kKeepBytes = 256u * 1024u;
    // At most this many skipped lines are kept for take_oversized between takes; dropped_oversized_lines counts all.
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
                const std::size_t end = nl == std::string_view::npos ? chunk.size() : nl;
                discard_bytes_ += end - pos;
                if (nl == std::string_view::npos) break;
                discarding_oversized_ = false;
                note_oversized(discard_bytes_, std::move(discard_head_));
                discard_bytes_ = 0;
                discard_head_.clear();
                pos = nl + 1;
                continue;
            }
            if (nl == std::string_view::npos) {
                const std::string_view rest = chunk.substr(pos);
                if (buf_.size() + rest.size() > max_line_bytes_) {
                    // Past the limit with no newline yet: keep the head, give the buffer back, count the rest.
                    discard_head_ = head_of(rest);
                    discard_bytes_ = buf_.size() + rest.size();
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
        discard_bytes_ = 0;
        discard_head_.clear();
    }
    std::size_t max_line_bytes() const { return max_line_bytes_; }
    std::size_t buffered_bytes() const { return buf_.size(); }
    std::size_t buffer_capacity() const { return buf_.capacity(); }
    bool discarding() const { return discarding_oversized_; }
    std::size_t dropped_oversized_lines() const { return dropped_oversized_lines_; }
    // Moves the skipped lines recorded since the last take into out (appended), oldest first.
    void take_oversized(std::vector<OversizedLine>& out) {
        for (auto& rec : oversized_) out.push_back(std::move(rec));
        oversized_.clear();
    }

private:
    // The line's first bytes: what buf_ holds of it, then the rest from the chunk.
    std::string head_of(std::string_view rest) const {
        std::string head = buf_.substr(0, kOversizedHeadBytes);
        if (head.size() < kOversizedHeadBytes) head.append(rest.substr(0, kOversizedHeadBytes - head.size()));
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
    std::size_t discard_bytes_ = 0;
    std::string discard_head_;
    std::size_t dropped_oversized_lines_ = 0;
    std::vector<OversizedLine> oversized_;
};

std::string sanitize_child_label(std::string_view raw);
std::string sanitize_child_model(std::string_view raw);

} // namespace nexus::app::drivers::proto
