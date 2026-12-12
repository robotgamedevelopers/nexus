#pragma once

#include <cstddef>
#include <string_view>

namespace nexus::app::pem_scan {

inline bool ci_starts_with(std::string_view s, std::string_view lower_pfx) noexcept {
    if (s.size() < lower_pfx.size()) return false;
    for (std::size_t i = 0; i < lower_pfx.size(); ++i) {
        char c = s[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c != lower_pfx[i]) return false;
    }
    return true;
}

// Finds next line break: \r\n, \n, lone \r, or JSON-escaped \r\n / \n.
inline std::size_t next_line_break(std::string_view s, std::size_t from, std::size_t& break_len) noexcept {
    for (std::size_t i = from; i < s.size(); ++i) {
        if (s[i] == '\r') {
            break_len = (i + 1 < s.size() && s[i + 1] == '\n') ? 2 : 1;
            return i;
        }
        if (s[i] == '\n') {
            break_len = 1;
            return i;
        }
        if (s[i] == '\\' && i + 1 < s.size()) {
            if (s[i + 1] == 'r' && i + 3 < s.size() && s[i + 2] == '\\' && s[i + 3] == 'n') {
                break_len = 4;
                return i;
            }
            if (s[i + 1] == 'n') {
                break_len = 2;
                return i;
            }
        }
    }
    break_len = 0;
    return std::string_view::npos;
}

// Matches "PRIVATE KEY[ BLOCK]-----" on a single line starting from `from`.
inline std::size_t find_marker_tail(std::string_view line, std::size_t from = 0) noexcept {
    std::size_t pos = from;
    while (pos < line.size()) {
        const std::size_t pk = line.find("PRIVATE KEY", pos);
        if (pk == std::string_view::npos) return std::string_view::npos;
        std::size_t tail = pk + 11;
        if (line.substr(tail, 6) == " BLOCK") tail += 6;
        if (line.substr(tail, 5) == "-----") return tail + 5;
        pos = pk + 11;
    }
    return std::string_view::npos;
}

// Matches "-----BEGIN ... PRIVATE KEY[ BLOCK]-----" or "-----END ... PRIVATE KEY[ BLOCK]-----" on one line.
inline std::size_t find_marker_end(std::string_view line, std::string_view prefix, bool at_zero = false) noexcept {
    const std::size_t p = at_zero ? (line.substr(0, prefix.size()) == prefix ? 0 : std::string_view::npos) : line.find(prefix);
    if (p == std::string_view::npos) return std::string_view::npos;
    return find_marker_tail(line, p + prefix.size());
}

inline bool contains_private_key_marker(std::string_view s) noexcept {
    std::size_t p = 0;
    while (p < s.size()) {
        std::size_t blen = 0;
        const std::size_t brk = next_line_break(s, p, blen);
        const std::string_view line = (brk == std::string_view::npos) ? s.substr(p) : s.substr(p, brk - p);
        if (find_marker_end(line, "-----BEGIN ") != std::string_view::npos ||
            find_marker_end(line, "-----END ") != std::string_view::npos ||
            find_marker_tail(line) != std::string_view::npos) {
            return true;
        }
        p = (brk == std::string_view::npos) ? s.size() : (brk + blen);
    }
    return false;
}

inline bool is_armor_header(std::string_view line) noexcept {
    for (std::string_view pfx : {"proc-type:", "dek-info:", "version:", "comment:", "charset:", "messageid:", "hash:"}) {
        if (ci_starts_with(line, pfx)) return true;
    }
    return false;
}

inline bool is_base64_line(std::string_view line) noexcept {
    if (line.empty()) return false;
    for (char c : line) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '+' || c == '/' || c == '=';
        if (!ok) return false;
    }
    return true;
}

// A key body line as written inside YAML block scalars, kubeconfig, Markdown or e-mail quotes, or tab-indented code:
// leading blanks and '>' quote marks and trailing blanks are layout, never base64, so they are stripped before the
// body checks. Without this an indented key ended the span after its header and the whole body was emitted raw.
inline std::string_view lead_view(std::string_view line) noexcept {
    std::size_t b = 0;
    while (b < line.size() && (line[b] == ' ' || line[b] == '\t' || line[b] == '>')) ++b;
    return line.substr(b);
}

inline std::string_view body_view(std::string_view line) noexcept {
    std::string_view v = lead_view(line);
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.remove_suffix(1);
    return v;
}

// A trailing line with no break yet that may still grow into a body line (layout only, base64 so far, or the start of
// an armor header). Streams hold such a line back instead of ending the span before it. `allow_trailing_blanks` is for
// holdback decisions only: "MIIE... " may be a key line with a trailing blank or prose ("Normal "), so a stream waits
// for the break, while the span itself never swallows the ambiguous line.
inline bool could_continue_body(std::string_view partial, bool allow_trailing_blanks = false) noexcept {
    const std::string_view rest = lead_view(partial);
    if (rest.empty() || is_base64_line(allow_trailing_blanks ? body_view(partial) : rest) || is_armor_header(rest)) {
        return true;
    }
    for (std::string_view pfx : {"proc-type:", "dek-info:", "version:", "comment:", "charset:", "messageid:", "hash:"}) {
        if (rest.size() < pfx.size() && ci_starts_with(rest, pfx.substr(0, rest.size()))) return true;
    }
    return false;
}

// Scans a PEM/PGP private key span starting at `pos` in `s`. Sets `closed_out = true` iff an END marker closed it.
inline std::size_t scan_pem_span(std::string_view s, std::size_t pos, bool& closed_out) noexcept {
    closed_out = false;
    std::size_t blen = 0;
    const std::size_t fb = next_line_break(s, pos, blen);
    const std::size_t hdr_end = find_marker_end((fb == std::string_view::npos) ? s.substr(pos) : s.substr(pos, fb - pos),
                                                "-----BEGIN ", true);
    if (hdr_end == std::string_view::npos) return 0;
    std::size_t p = pos + hdr_end;
    if (fb != std::string_view::npos && p == fb) p += blen;
    bool saw_armor = false, used_blank = false;
    while (p < s.size()) {
        const std::size_t brk = next_line_break(s, p, blen);
        const std::string_view line = (brk == std::string_view::npos) ? s.substr(p) : s.substr(p, brk - p);
        const std::size_t eend = find_marker_end(line, "-----END ");
        if (eend != std::string_view::npos) {
            closed_out = true;
            return (p + eend) - pos;
        }
        // A line still missing its break keeps its trailing blanks: "Normal " is prose being written, not base64.
        const std::string_view body = (brk == std::string_view::npos) ? lead_view(line) : body_view(line);
        if (is_armor_header(body)) {
            saw_armor = true;
            used_blank = false;
        } else if (body.empty() && saw_armor && !used_blank) {
            used_blank = true;
        } else if (is_base64_line(body)) {
            saw_armor = false;
        } else if (brk == std::string_view::npos && could_continue_body(line)) {
            return s.size() - pos;
        } else {
            return p - pos;
        }
        p = (brk == std::string_view::npos) ? s.size() : (brk + blen);
    }
    return s.size() - pos;
}

// Streaming PEM/PGP body consumer shared by StreamRedactor (holds up to 16 KiB per line and tracks oversized END lines).
struct PemStreamState {
    bool active = false;
    bool saw_armor = false;
    bool used_blank = false;
    bool line_saw_end = false;
    bool line_oversized = false;

    void enter() noexcept {
        active = true;
        saw_armor = false;
        used_blank = false;
        line_saw_end = false;
        line_oversized = false;
    }

    // Returns true if still inside PEM (caller should wipe `drop_bytes` and wait for more chunks).
    // Returns false once PEM has exited (caller should wipe `drop_bytes` and continue normal scrubbing).
    bool consume(std::string_view buf, std::size_t& drop_bytes) noexcept {
        drop_bytes = 0;
        while (active) {
            std::size_t blen = 0;
            const std::size_t brk = next_line_break(buf, drop_bytes, blen);
            const std::string_view line = (brk == std::string_view::npos)
                                              ? buf.substr(drop_bytes)
                                              : buf.substr(drop_bytes, brk - drop_bytes);
            const std::size_t eend = line_saw_end ? find_marker_tail(line) : find_marker_end(line, "-----END ");
            if (eend != std::string_view::npos) {
                drop_bytes += eend;
                active = false;
                line_saw_end = false;
                line_oversized = false;
                return false;
            }
            if (brk == std::string_view::npos) {
                if (line.size() > 16384) {
                    if (line.find("-----END ") != std::string_view::npos) line_saw_end = true;
                    line_oversized = true;
                    drop_bytes += (line.size() - 32);
                }
                return true;
            }
            if (line_oversized) {
                drop_bytes = brk + blen;
                line_saw_end = false;
                line_oversized = false;
                continue;
            }
            const std::string_view body = body_view(line);
            if (is_armor_header(body)) {
                saw_armor = true;
                used_blank = false;
                drop_bytes = brk + blen;
            } else if (body.empty() && saw_armor && !used_blank) {
                used_blank = true;
                drop_bytes = brk + blen;
            } else if (is_base64_line(body)) {
                saw_armor = false;
                drop_bytes = brk + blen;
            } else {
                active = false;
                return false;
            }
        }
        return false;
    }

    // Called at EOF (finish()): sets `drop_bytes` to wipe; returns true if entire buffer was PEM body.
    bool finish(std::string_view buf, std::size_t& drop_bytes) noexcept {
        drop_bytes = 0;
        active = false;
        const std::size_t eend = line_saw_end ? find_marker_tail(buf) : find_marker_end(buf, "-----END ");
        const bool was_oversized = line_oversized;
        line_saw_end = false;
        line_oversized = false;
        if (eend != std::string_view::npos) {
            drop_bytes = eend;
            return false;
        }
        const std::string_view body = body_view(buf);
        if (was_oversized || is_armor_header(body) || is_base64_line(body)) {
            drop_bytes = buf.size();
            return true;
        }
        return false;
    }
};

} // namespace nexus::app::pem_scan
