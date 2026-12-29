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
            // A trailing CR may be the first half of CRLF. It is not a line break until the next byte is known.
            if (i + 1 >= s.size()) {
                break_len = 0;
                return std::string_view::npos;
            }
            break_len = (s[i + 1] == '\n') ? 2 : 1;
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
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '\\' && i + 1 < line.size() && line[i + 1] == '/') {
            ++i;
            continue;
        }
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '+' || c == '/' || c == '=';
        if (!ok) return false;
    }
    return true;
}


// Leading blanks, quote marks, a line number (tab, colon, dash, or arrow), and one diff mark are layout.
inline std::string_view lead_view(std::string_view line) noexcept {
    auto skip_layout = [](std::string_view s, std::size_t b) noexcept {
        while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '>')) ++b;
        return b;
    };
    std::size_t b = skip_layout(line, 0);
    std::size_t d = b;
    while (d < line.size() && line[d] >= '0' && line[d] <= '9') ++d;
    if (d > b && d < line.size()) {
        const auto mark = static_cast<unsigned char>(line[d]);
        if (line[d] == '\t' || line[d] == ':' || line[d] == '-') {
            b = skip_layout(line, d + 1);
        } else if (mark == 0xE2 && d + 2 < line.size() &&
                   static_cast<unsigned char>(line[d + 1]) == 0x86 &&
                   static_cast<unsigned char>(line[d + 2]) == 0x92) {
            b = skip_layout(line, d + 3);
        }
    }
    if (b < line.size() && line[b] == '|') {
        b = skip_layout(line, b + 1);
    } else if (b < line.size() && line[b] == '-' && (b + 1 >= line.size() || line[b + 1] != '-')) {
        b = skip_layout(line, b + 1);
    } else if (b + 1 < line.size() && line[b] == '+' && (line[b + 1] == ' ' || line[b + 1] == '\t')) {
        b = skip_layout(line, b + 1);
    }
    return line.substr(b);
}

inline std::string_view body_view(std::string_view line) noexcept {
    std::string_view v = lead_view(line);
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.remove_suffix(1);
    return v;
}

// An unfinished break at the end of a read: a CR, or a JSON break (backslash, backslash-r, backslash-r-backslash).
inline std::string_view strip_open_escape(std::string_view line) noexcept {
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.size() >= 3 && line[line.size() - 3] == '\\' && line[line.size() - 2] == 'r' && line.back() == '\\') {
        line.remove_suffix(3);
    } else if (line.size() >= 2 && line[line.size() - 2] == '\\' && line.back() == 'r') {
        line.remove_suffix(2);
    } else if (!line.empty() && line.back() == '\\') {
        line.remove_suffix(1);
    }
    return line;
}

// An unbroken line that is only layout, base64 so far, or the start of an armor header may still grow.
// allow_trailing_blanks is for holdback: a finished span does not take a line whose trailing blanks are still open.
inline bool could_continue_body(std::string_view partial, bool allow_trailing_blanks = false) noexcept {
    partial = strip_open_escape(partial);
    // A numbered arrow cut after its first or second byte is still this line.
    std::size_t b = 0;
    while (b < partial.size() && (partial[b] == ' ' || partial[b] == '\t' || partial[b] == '>')) ++b;
    std::size_t d = b;
    while (d < partial.size() && partial[d] >= '0' && partial[d] <= '9') ++d;
    if (d > b && d < partial.size() && static_cast<unsigned char>(partial[d]) == 0xE2) {
        const std::size_t left = partial.size() - d;
        if (left == 1 || (left == 2 && static_cast<unsigned char>(partial[d + 1]) == 0x86)) return true;
    }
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
// at_end is true when the text ends here: one shot, finish, or a feed slice with nothing after it.
// A feed slice with bytes still after it is not the end, so an unfinished line keeps a trailing blank.
inline std::size_t scan_pem_span(std::string_view s, std::size_t pos, bool& closed_out, bool at_end = true) noexcept {
    closed_out = false;
    if (pos + 11 > s.size() || s.substr(pos, 11) != "-----BEGIN ") return 0;
    std::size_t blen = 0;
    const std::size_t fb = next_line_break(s, pos, blen);
    const std::size_t hdr_end = find_marker_end((fb == std::string_view::npos) ? s.substr(pos) : s.substr(pos, fb - pos),
                                                "-----BEGIN ", true);
    if (hdr_end == std::string_view::npos) return 0;
    std::size_t p = pos + hdr_end;
    if (fb != std::string_view::npos && p == fb) p += blen;
    bool saw_body = false, used_blank = false;
    while (p < s.size()) {
        const std::size_t brk = next_line_break(s, p, blen);
        const std::string_view line = (brk == std::string_view::npos) ? s.substr(p) : s.substr(p, brk - p);
        const std::size_t eend = find_marker_end(line, "-----END ");
        if (eend != std::string_view::npos) {
            closed_out = true;
            return (p + eend) - pos;
        }
        const std::string_view raw = (brk == std::string_view::npos) ? strip_open_escape(line) : line;
        // At the end, a trailing blank is layout. When more bytes follow the slice, that blank stays.
        const std::string_view body = (brk == std::string_view::npos && !at_end) ? lead_view(raw) : body_view(raw);
        if (is_armor_header(body)) {
            // Armor stays inside the block.
        } else if (body.empty()) {
            // Blank lines before the first body line, and one blank after it has started.
            if (saw_body && used_blank) return p - pos;
            if (saw_body) used_blank = true;
        } else if (is_base64_line(body)) {
            saw_body = true;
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
    bool saw_body = false;
    bool used_blank = false;
    bool line_saw_end = false;
    bool line_oversized = false;

    void enter() noexcept {
        active = true;
        saw_armor = false;
        saw_body = false;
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
                drop_bytes = brk + blen;
            } else if (body.empty()) {
                if (saw_body && used_blank) {
                    active = false;
                    return false;
                }
                if (saw_body) used_blank = true;
                drop_bytes = brk + blen;
            } else if (is_base64_line(body)) {
                saw_armor = false;
                saw_body = true;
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
        const std::string_view body = body_view(strip_open_escape(buf));
        if (was_oversized || body.empty() || is_armor_header(body) || is_base64_line(body)) {
            drop_bytes = buf.size();
            return true;
        }
        return false;
    }
};

} // namespace nexus::app::pem_scan
