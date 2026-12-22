// A per-channel line buffer with v1.0.80's bound: one line of a peer's stream is held up to kMaxRpcLineBytes, and a
// longer one is passed over to its end, keeping only its first bytes, and answered with an error. A peer that never
// sends a newline costs at most kMaxRpcLineBytes of memory, however much it sends.
//
// v1.0.80 reads each request of its MCP socket with asyncio's line limit of 2**20 bytes (drivers/rpc/nexus_rpc/
// project_tools.py, the `start_unix_server(..., limit=2**20)` that serves the project tools), the same 1 MiB as every
// other line v1 reads (src/driver/protocol.h, kMaxLineBytes). A line longer than that is read to its end and passed
// over, its first HEAD = 256 bytes kept (project_tools.py, HEAD and next_line), and answered with JSON-RPC -32600 and
// the id read from those bytes (request_id; the refuse call in answer_each); the connection stays up for the next
// request (answer_each's comment: before 2026-12-03 such a line ended the connection, and with it every tool of the
// AI). Its test is drivers/rpc/test_project_tools.py, test_a_line_too_long_or_not_json_is_answered_and_the_next_call_
// still_is.
//
// asyncio's limit counts the bytes before the newline: a line of exactly the limit is taken, one byte more is not.
//
// The model of this buffer is app/engine/models/EngineLineBuffer.tla; app/tests/engine_line_buffer_walk.cpp walks
// this class and TLC checks its states against the model.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace nexus::app::engine {

inline constexpr std::size_t kMaxRpcLineBytes = std::size_t{1} << 20;  // v1.0.80: asyncio limit=2**20
inline constexpr std::size_t kOverlongHeadBytes = 256;                 // v1.0.80: project_tools.py HEAD

class LineBuffer {
public:
    explicit LineBuffer(std::size_t max_line = kMaxRpcLineBytes, std::size_t head_bytes = kOverlongHeadBytes)
        : max_line_(max_line), head_(std::min(head_bytes, max_line)) {}

    // Cuts `data` into lines. For each newline: on_line(line) with the bytes before it (no newline; may be empty) when
    // the line is at most max_line() bytes, else on_overlong(head) with its first head bytes. The views are valid only
    // during the call. Bytes after the last newline are kept for the next feed (at most max_line() of them).
    template <class OnLine, class OnOverlong>
    void feed(std::string_view data, OnLine&& on_line, OnOverlong&& on_overlong) {
        while (!data.empty()) {
            const std::size_t nl = data.find('\n');
            const std::string_view seg = data.substr(0, nl == std::string_view::npos ? data.size() : nl);
            if (nl != std::string_view::npos && !dropping_ && partial_.empty() && seg.size() <= max_line_) {
                on_line(seg);  // a whole line inside this chunk: no copy
            } else {
                take(seg);
                if (nl == std::string_view::npos) return;
                end_line(on_line, on_overlong);
            }
            data.remove_prefix(nl + 1);
        }
    }

    // Forgets the line in progress (the channel closed or the peer restarted).
    void reset() {
        partial_.clear();
        dropping_ = false;
    }

    std::size_t buffered() const { return partial_.size(); }
    bool dropping() const { return dropping_; }
    std::size_t max_line() const { return max_line_; }
    std::size_t head_bytes() const { return head_; }

private:
    void take(std::string_view seg) {
        if (dropping_) return;
        if (seg.size() <= max_line_ - partial_.size()) {
            partial_.append(seg);
            return;
        }
        // Past the limit: keep the line's first head bytes only, and pass over the rest up to its newline.
        dropping_ = true;
        if (partial_.size() >= head_) {
            partial_.resize(head_);
        } else {
            partial_.append(seg.substr(0, head_ - partial_.size()));
        }
        partial_.shrink_to_fit();
    }

    template <class OnLine, class OnOverlong>
    void end_line(OnLine& on_line, OnOverlong& on_overlong) {
        const bool overlong = dropping_;
        dropping_ = false;
        std::string line;
        line.swap(partial_);
        if (overlong) {
            on_overlong(std::string_view(line));
        } else {
            on_line(std::string_view(line));
        }
    }

    std::size_t max_line_;
    std::size_t head_;
    std::string partial_;  // the current line so far (at most max_line_), or its head while dropping_
    bool dropping_ = false;
};

namespace line_buffer_detail {

inline bool is_hex(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// v1's pattern for a string id, "(?:[^"\\]|\\.){0,128}" (Python: `.` is any byte but a newline): the length of
// the token it matches at the start of s, or 0 when it matches none.
inline std::size_t pattern_string_token(std::string_view s) {
    if (s.empty() || s[0] != '"') return 0;
    std::size_t i = 1;
    for (int count = 0; i < s.size(); ++count) {
        if (s[i] == '"') return i + 1;
        if (count == 128) return 0;
        if (s[i] == '\\') {
            if (i + 1 >= s.size() || s[i + 1] == '\n') return 0;
            i += 2;
        } else {
            ++i;
        }
    }
    return 0;
}

// Whether a token the pattern matched loads as a JSON string (v1 json.loads; on failure v1 takes no id).
inline bool valid_json_string(std::string_view t) {
    for (std::size_t i = 1; i + 1 < t.size();) {
        const char c = t[i];
        if (static_cast<unsigned char>(c) < 0x20) return false;
        if (c != '\\') {
            ++i;
            continue;
        }
        const char e = t[i + 1];
        if (e == 'u') {
            if (i + 6 > t.size() - 1) return false;
            for (std::size_t k = i + 2; k < i + 6; ++k) {
                if (!is_hex(t[k])) return false;
            }
            i += 6;
        } else if (e == '"' || e == '\\' || e == '/' || e == 'b' || e == 'f' || e == 'n' || e == 'r' || e == 't') {
            i += 2;
        } else {
            return false;
        }
    }
    return true;
}

inline void append_u_escape(std::string& out, std::uint32_t unit) {
    static constexpr char kHex[] = "0123456789abcdef";
    out += "\\u";
    for (int shift = 12; shift >= 0; shift -= 4) out.push_back(kHex[(unit >> shift) & 0xFu]);
}

// A JSON string token (quotes included) re-written in ASCII: its bytes decoded as UTF-8 the way Python decodes them
// with surrogatepass (encoded surrogates ED A0..BF xx pass; overlong forms, bytes past F4 and cut sequences do not),
// each character past 0x7F written as a \u escape (a pair past 0xFFFF). False when the bytes are not that UTF-8.
inline bool ascii_json_string(std::string_view token, std::string& out) {
    out.clear();
    out.reserve(token.size());
    const auto byte = [&](std::size_t k) { return static_cast<unsigned char>(token[k]); };
    const auto cont = [&](std::size_t k) { return k < token.size() - 1 && (byte(k) & 0xC0u) == 0x80u; };
    for (std::size_t i = 0; i < token.size();) {
        const unsigned char b = byte(i);
        if (b < 0x80) {
            out.push_back(static_cast<char>(b));
            ++i;
            continue;
        }
        std::uint32_t cp = 0;
        std::size_t n = 0;
        if (b >= 0xC2 && b <= 0xDF) {
            n = 2;
            cp = b & 0x1Fu;
        } else if (b >= 0xE0 && b <= 0xEF) {
            n = 3;
            cp = b & 0x0Fu;
        } else if (b >= 0xF0 && b <= 0xF4) {
            n = 4;
            cp = b & 0x07u;
        } else {
            return false;
        }
        for (std::size_t k = 1; k < n; ++k) {
            if (!cont(i + k)) return false;
            cp = (cp << 6) | (byte(i + k) & 0x3Fu);
        }
        if ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10FFFF))) return false;  // overlong, too big
        if (cp >= 0x10000) {
            const std::uint32_t v = cp - 0x10000;
            append_u_escape(out, 0xD800u + (v >> 10));
            append_u_escape(out, 0xDC00u + (v & 0x3FFu));
        } else {
            append_u_escape(out, cp);  // a surrogate (ED A0..BF xx) passes, as surrogatepass
        }
        i += n;
    }
    return true;
}

}  // namespace line_buffer_detail

// The JSON-RPC id at the head of a request too long to read, as v1.0.80 finds it (project_tools.py, request_id: the
// first `"id"\s*:\s*(-?\d{1,18}|"...")`, loaded as JSON), as a JSON token; "null" when there is none. A string id is
// given back as json.dumps gives it: ASCII, every other character as \u escapes; one that is not UTF-8 (surrogates
// allowed, as json.loads decodes bytes with surrogatepass) gives "null", as v1's failed load does.
inline std::string overlong_request_id(std::string_view head) {
    auto space = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'; };
    for (std::size_t at = head.find("\"id\""); at != std::string_view::npos; at = head.find("\"id\"", at + 1)) {
        std::size_t i = at + 4;
        while (i < head.size() && space(head[i])) ++i;
        if (i >= head.size() || head[i] != ':') continue;
        ++i;
        while (i < head.size() && space(head[i])) ++i;
        if (i >= head.size()) continue;
        if (head[i] == '"') {
            const std::size_t n = line_buffer_detail::pattern_string_token(head.substr(i));
            if (n == 0) continue;  // the pattern does not match here; v1's search goes on to the next "id"
            const std::string_view token = head.substr(i, n);
            std::string ascii;
            if (!line_buffer_detail::valid_json_string(token) || !line_buffer_detail::ascii_json_string(token, ascii)) {
                return "null";
            }
            return ascii;
        }
        const std::size_t start = i;
        if (head[i] == '-') ++i;
        std::size_t digits = 0;
        while (i < head.size() && digits < 18 && head[i] >= '0' && head[i] <= '9') {
            ++i;
            ++digits;
        }
        if (digits == 0) continue;
        const std::string_view token = head.substr(start, i - start);
        const std::size_t first = token[0] == '-' ? 1 : 0;
        if (digits > 1 && token[first] == '0') return "null";  // a leading zero is not JSON: v1 loads no id
        return std::string(token);
    }
    return "null";
}

// The answer to a request longer than the line limit, v1.0.80's (project_tools.py, answer_each's refuse), as one JSON
// line without its newline.
inline std::string overlong_rpc_reply(std::string_view head, std::size_t max_line) {
    return "{\"jsonrpc\":\"2.0\",\"id\":" + overlong_request_id(head) +
           ",\"error\":{\"code\":-32600,\"message\":\"The request is longer than the " + std::to_string(max_line) +
           " bytes nexus reads in one line, so it was not run; send a smaller one (write a large file in parts, or "
           "from a file in your work directory).\"}}";
}

}  // namespace nexus::app::engine
