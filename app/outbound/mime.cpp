// nexus application: reading and writing Internet mail for nexus_mail (mime.h).
#include "app/outbound/mime.h"
#include "app/outbound/text.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>

namespace nexus::app::outbound::mime {
namespace {

char lower_char(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = lower_char(c);
    return out;
}

bool ieq(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (lower_char(a[i]) != lower_char(b[i])) return false;
    }
    return true;
}

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f'; }

std::string_view trim(std::string_view s) {
    while (!s.empty() && is_space(s.front())) s.remove_prefix(1);
    while (!s.empty() && is_space(s.back())) s.remove_suffix(1);
    return s;
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void put_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80u) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800u) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp < 0x10000u) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

// Decodes one code point at s[i]; an invalid sequence is U+FFFD and one byte.
std::uint32_t next_cp(std::string_view s, std::size_t& i) {
    const unsigned char b = static_cast<unsigned char>(s[i]);
    const std::size_t len = b < 0x80u ? 1 : (b & 0xE0u) == 0xC0u ? 2 : (b & 0xF0u) == 0xE0u ? 3 : (b & 0xF8u) == 0xF0u ? 4 : 0;
    if (len == 0 || i + len > s.size()) {
        ++i;
        return 0xFFFDu;
    }
    std::uint32_t cp = len == 1 ? b : (b & (0x7Fu >> len));
    for (std::size_t j = 1; j < len; ++j) {
        const unsigned char c = static_cast<unsigned char>(s[i + j]);
        if ((c & 0xC0u) != 0x80u) {
            ++i;
            return 0xFFFDu;
        }
        cp = (cp << 6) | (c & 0x3Fu);
    }
    if ((len == 2 && cp < 0x80u) || (len == 3 && cp < 0x800u) || (len == 4 && cp < 0x10000u) ||
        (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) {
        ++i;
        return 0xFFFDu;
    }
    i += len;
    return cp;
}

std::string base64_decode(std::string_view in) {
    std::string out;
    out.reserve(in.size() / 4 * 3 + 3);
    std::uint32_t acc = 0;
    int bits = 0;
    for (const char c : in) {
        int v = -1;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+' || c == '-') v = 62;
        else if (c == '/' || c == '_') v = 63;
        else if (c == '=') break;
        if (v < 0) continue;
        acc = (acc << 6) | static_cast<std::uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFFu));
        }
    }
    return out;
}

std::string qp_decode(std::string_view in, bool header) {
    std::string out;
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (header && c == '_') {
            out.push_back(' ');
        } else if (c == '=') {
            if (i + 1 < in.size() && in[i + 1] == '\n') {
                ++i;
            } else if (i + 2 < in.size() && in[i + 1] == '\r' && in[i + 2] == '\n') {
                i += 2;
            } else if (i + 2 < in.size() && hex_value(in[i + 1]) >= 0 && hex_value(in[i + 2]) >= 0) {
                out.push_back(static_cast<char>(hex_value(in[i + 1]) * 16 + hex_value(in[i + 2])));
                i += 2;
            } else {
                out.push_back(c);
            }
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string crlf_to_lf(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') continue;
        out.push_back(s[i]);
    }
    return out;
}

std::string base64_encode(std::string_view in) {
    static constexpr char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < in.size(); i += 3) {
        const std::uint32_t v = (std::uint32_t(static_cast<unsigned char>(in[i])) << 16) |
                                (i + 1 < in.size() ? std::uint32_t(static_cast<unsigned char>(in[i + 1])) << 8 : 0u) |
                                (i + 2 < in.size() ? std::uint32_t(static_cast<unsigned char>(in[i + 2])) : 0u);
        out.push_back(kB64[(v >> 18) & 63u]);
        out.push_back(kB64[(v >> 12) & 63u]);
        out.push_back(i + 1 < in.size() ? kB64[(v >> 6) & 63u] : '=');
        out.push_back(i + 2 < in.size() ? kB64[v & 63u] : '=');
    }
    return out;
}

bool is_ascii(std::string_view s) {
    for (const char c : s) {
        if (static_cast<unsigned char>(c) >= 0x80u) return false;
    }
    return true;
}

// Charset names, lowercased.
bool is_latin_1(std::string_view c) {
    return c == "iso-8859-1" || c == "iso8859-1" || c == "latin1" || c == "latin-1" || c == "us-ascii" || c == "ascii";
}
bool is_windows_1252(std::string_view c) { return c == "windows-1252" || c == "cp1252"; }

// A header's text as it is when it is ASCII with a space at least every 900 bytes, else as encoded words of at most 75
// bytes (RFC 2047 2), each of whole characters, a space between them that a reader drops.
std::string encode_words(std::string_view text) {
    std::size_t run = 0;
    bool plain = is_ascii(text);
    for (const char c : text) {
        run = c == ' ' ? 0 : run + 1;
        if (run > 900) plain = false;
    }
    if (plain) return std::string(text);
    std::string out;
    for (std::size_t at = 0; at < text.size();) {
        std::size_t end = std::min(at + 45, text.size());
        while (end < text.size() && end > at + 1 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u) --end;
        if (!out.empty()) out.push_back(' ');
        out += "=?utf-8?b?" + base64_encode(text.substr(at, end - at)) + "?=";
        at = end;
    }
    return out;
}

// Gives `take` each part of a multipart body, by its boundary (RFC 2046 5.1.1), until it answers false; how many it
// gave. One at a time: a list of them could be many times the message.
template <typename Take>
std::size_t split_parts(std::string_view body, std::string_view boundary, Take&& take) {
    std::size_t parts = 0;
    if (boundary.empty()) return parts;
    const std::string delim = "--" + std::string(boundary);
    std::size_t pos = 0;
    std::size_t part_start = std::string_view::npos;
    while (pos <= body.size()) {
        std::size_t eol = body.find('\n', pos);
        const std::size_t line_end = eol == std::string_view::npos ? body.size() : eol;
        std::string_view line = body.substr(pos, line_end - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.substr(0, delim.size()) == delim) {
            const std::string_view rest = trim(line.substr(delim.size()));
            const bool close = rest.substr(0, 2) == "--";
            if (rest.empty() || close) {
                if (part_start != std::string_view::npos) {
                    std::size_t end = pos;
                    // The line break before a delimiter belongs to the delimiter.
                    if (end > part_start && body[end - 1] == '\n') --end;
                    if (end > part_start && body[end - 1] == '\r') --end;
                    ++parts;
                    if (!take(body.substr(part_start, end - part_start))) return parts;
                }
                if (close) return parts;
                part_start = eol == std::string_view::npos ? body.size() : eol + 1;
            }
        }
        if (eol == std::string_view::npos) break;
        pos = eol + 1;
    }
    // No closing delimiter (a message cut short): the last part runs to the end, as Python's parser reads it.
    if (part_start != std::string_view::npos) {
        ++parts;
        take(body.substr(part_start));
    }
    return parts;
}

// `told`: whether this message has said once that nexus cannot read a charset; it says so once.
std::string part_text(const Message& part, bool& told) {
    // Line endings stay as they came (CRLF from IMAP), as Python's get_content() left them in v1; sanitize then makes
    // each CR a space, as v1's did.
    const std::string charset = param(get(part, "Content-Type"), "charset");
    const std::string encoding = lower(trim(get(part, "Content-Transfer-Encoding")));
    std::string text = encoding == "base64" || encoding == "quoted-printable"
                           ? to_utf8(decode_transfer(part.body, encoding), charset)
                           : to_utf8(part.body, charset);
    // Said before the text, which may be cut; and not of a part with no text, which would hide the HTML beside it.
    if (!told && !knows_charset(charset) && !trim(text).empty()) {
        told = true;
        text = "[nexus: this text is in the charset " + clean_header_value(charset).substr(0, 40) +
               ", which nexus cannot decode; characters it could not read are shown as U+FFFD or left out]\n" + text;
    }
    return text;
}

// Texts joined with a line break between them, as "\n".join did, without keeping each.
struct Joined {
    std::string text;
    bool any = false;
    bool told = false;  // part_text's
    void add(std::string next) {
        if (!any) {
            text = std::move(next);
        } else {
            text += '\n';
            text += next;
        }
        any = true;
    }
};

// str.strip() where the text lies.
void trim_in_place(std::string& s) {
    const std::string_view kept = trim(s);
    const std::size_t from = kept.empty() ? s.size() : static_cast<std::size_t>(kept.data() - s.data());
    s.erase(from + kept.size());
    s.erase(0, from);
}

// False when the message nests deeper than kMaxDepth or the walk was cancelled (out says which).
bool walk(const Message& m, int depth, Joined& plain, Joined& html, Body& out, const std::atomic<bool>* cancel) {
    if (cancel != nullptr && cancel->load(std::memory_order_acquire)) {
        out.cancelled = true;
        return false;
    }
    const std::string type = media_type(get(m, "Content-Type"));
    if (type.rfind("multipart/", 0) == 0 || type == "message/rfc822") {
        if (depth >= kMaxDepth) {
            out.too_deep = true;
            return false;
        }
        // A message inside this one (forwarded, or the original in a bounce): walked into, as msg.walk() did.
        if (type == "message/rfc822") return walk(parse(m.body), depth + 1, plain, html, out, cancel);
        bool going = true;
        split_parts(m.body, param(get(m, "Content-Type"), "boundary"), [&](std::string_view raw) {
            return going = walk(parse(raw), depth + 1, plain, html, out, cancel);
        });
        return going;
    }
    const std::string disposition_value = get(m, "Content-Disposition");
    const std::string disposition = lower(trim(std::string_view(disposition_value).substr(0, disposition_value.find(';'))));
    std::string filename = param(disposition_value, "filename");
    if (filename.empty()) filename = param(get(m, "Content-Type"), "name");
    if (disposition == "attachment" || !filename.empty()) {
        out.attachments.push_back(clean_header_value(filename.empty() ? std::string("attachment") : filename));
        return true;
    }
    if (type == "text/plain") plain.add(part_text(m, plain.told));
    else if (type == "text/html") html.add(part_text(m, html.told));
    return true;
}

// Linear: once a '<' finds no '>', no later '<' can, and the rest is copied as it is.
std::string strip_tags(std::string_view html) {
    std::string out;
    out.reserve(html.size());
    bool no_close = false;
    for (std::size_t i = 0; i < html.size(); ++i) {
        if (html[i] == '<' && !no_close) {
            const std::size_t close = html.find('>', i + 1);
            if (close == std::string_view::npos) {
                no_close = true;
            } else if (close > i + 1) {
                out.push_back(' ');
                i = close;
                continue;
            }
        }
        out.push_back(html[i]);
    }
    std::size_t kept = 0;  // runs of spaces and tabs become one space, where the text lies
    for (std::size_t i = 0; i < out.size(); ++i) {
        const char c = out[i] == '\t' ? ' ' : out[i];
        if (c == ' ' && kept > 0 && out[kept - 1] == ' ') continue;
        out[kept++] = c;
    }
    out.resize(kept);
    trim_in_place(out);
    return out;
}

// The next position of `needle` at or after `from`, remembered: when the queries never go backwards, each part of the
// text is searched once (so a scan for encoded words stays linear however many "=?" a header holds).
class NextFind {
public:
    NextFind(std::string_view text, std::string_view needle) : text_(text), needle_(needle) {}
    std::size_t at_or_after(std::size_t from) {
        if (searched_ && (found_ == std::string_view::npos || found_ >= from) && from >= from_) return found_;
        from_ = from;
        found_ = text_.find(needle_, from);
        searched_ = true;
        return found_;
    }

private:
    std::string_view text_, needle_;
    bool searched_ = false;
    std::size_t from_ = 0, found_ = std::string_view::npos;
};

}  // namespace

// The headers nexus reads. The others are not kept: a message may hold millions, each many times its own size.
static bool is_read(std::string_view name) {
    static constexpr std::array<std::string_view, 11> kNames = {
        "From", "To", "Reply-To", "Cc", "Date", "Subject", "Message-ID", "References", "Content-Type",
        "Content-Transfer-Encoding", "Content-Disposition"};
    return std::any_of(kNames.begin(), kNames.end(), [&](std::string_view n) { return ieq(n, name); });
}

Message parse(std::string_view raw) {
    Message m;
    bool any = false, kept = false;  // a header came; the last one was kept
    std::size_t pos = 0;
    while (pos < raw.size()) {
        std::size_t eol = raw.find('\n', pos);
        const std::size_t line_end = eol == std::string_view::npos ? raw.size() : eol;
        std::string_view line = raw.substr(pos, line_end - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        pos = eol == std::string_view::npos ? raw.size() : eol + 1;
        if (line.empty()) {
            m.body = raw.substr(pos);
            return m;
        }
        if ((line.front() == ' ' || line.front() == '\t') && any) {
            if (!kept) continue;
            m.headers.back().value += " ";
            m.headers.back().value += std::string(trim(line));
            continue;
        }
        const std::size_t colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0) continue;  // not a header: skipped, as the parser defects
        const std::string_view name = trim(line.substr(0, colon));
        any = true;
        kept = is_read(name) && !has(m, name);  // get() answers the first of a name
        if (kept) m.headers.push_back(Header{std::string(name), std::string(trim(line.substr(colon + 1)))});
    }
    return m;
}

std::string get(const Message& m, std::string_view name) {
    for (const Header& h : m.headers) {
        if (ieq(h.name, name)) return h.value;
    }
    return {};
}

bool has(const Message& m, std::string_view name) {
    for (const Header& h : m.headers) {
        if (ieq(h.name, name)) return true;
    }
    return false;
}

std::string param(std::string_view value, std::string_view name) {
    std::size_t pos = value.find(';');
    while (pos != std::string_view::npos) {
        std::size_t next = pos + 1;
        // A parameter ends at the next ; outside quotes.
        bool quoted = false;
        std::size_t end = next;
        for (; end < value.size(); ++end) {
            if (value[end] == '"' && (end == 0 || value[end - 1] != '\\')) quoted = !quoted;
            if (value[end] == ';' && !quoted) break;
        }
        const std::string_view item = trim(value.substr(next, end - next));
        const std::size_t eq = item.find('=');
        if (eq != std::string_view::npos && ieq(trim(item.substr(0, eq)), name)) {
            std::string_view v = trim(item.substr(eq + 1));
            if (v.size() >= 2 && v.front() == '"' && v.back() == '"') {
                std::string out;
                for (std::size_t i = 1; i + 1 < v.size(); ++i) {
                    if (v[i] == '\\' && i + 2 < v.size()) ++i;
                    out.push_back(v[i]);
                }
                return decode_words(out);
            }
            return decode_words(v);
        }
        pos = end < value.size() ? end : std::string_view::npos;
    }
    return {};
}

std::string media_type(std::string_view content_type) {
    const std::string_view t = trim(content_type.substr(0, content_type.find(';')));
    return t.empty() ? std::string("text/plain") : lower(t);
}

std::string sanitize(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        const std::uint32_t cp = next_cp(text, i);
        if (cp < 0x20u && cp != '\n' && cp != '\t') out.push_back(' ');
        else if (cp == 0x7Fu || (cp >= 0x80u && cp <= 0x9Fu) || cp == 0x2028u || cp == 0x2029u) continue;
        else put_utf8(out, cp);
    }
    return out;
}

std::string decode_transfer(std::string_view body, std::string_view encoding) {
    const std::string e = lower(trim(encoding));
    if (e == "base64") return base64_decode(body);
    if (e == "quoted-printable") return qp_decode(body, false);
    return std::string(body);
}

std::string to_utf8(std::string_view bytes, std::string_view charset) {
    const std::string c = lower(trim(charset));
    std::string out;
    out.reserve(bytes.size());
    if (is_windows_1252(c)) {
        // Bytes 0x80 to 0x9F (the Unicode Consortium's CP1252.TXT); 0 where it defines none.
        static constexpr std::array<std::uint16_t, 32> kHigh = {
            0x20AC, 0,      0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
            0x2039, 0x0152, 0,      0x017D, 0,      0,      0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
            0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0,      0x017E, 0x0178};
        for (const char ch : bytes) {
            const unsigned char b = static_cast<unsigned char>(ch);
            const std::uint32_t cp = b >= 0x80u && b <= 0x9Fu ? kHigh[b - 0x80u] : b;
            put_utf8(out, cp == 0 && b != 0 ? 0xFFFDu : cp);
        }
        return out;
    }
    if (is_latin_1(c)) {
        for (const char ch : bytes) put_utf8(out, static_cast<unsigned char>(ch));
        return out;
    }
    for (std::size_t i = 0; i < bytes.size();) put_utf8(out, next_cp(bytes, i));
    return out;
}

bool knows_charset(std::string_view charset) {
    const std::string c = lower(trim(charset));
    return c.empty() || c == "utf-8" || c == "utf8" || is_latin_1(c) || is_windows_1252(c);
}

std::string decode_words(std::string_view raw) {
    std::string out;
    std::string pending_space;
    bool last_was_word = false;
    NextFind q1s(raw, "?"), q2s(raw, "?"), ends(raw, "?=");
    bool words_possible = true;
    std::size_t i = 0;
    while (i < raw.size()) {
        if (words_possible && raw.substr(i, 2) == "=?") {
            const std::size_t q1 = q1s.at_or_after(i + 2);
            const std::size_t q2 = q1 == std::string_view::npos ? q1 : q2s.at_or_after(q1 + 1);
            const std::size_t end = q2 == std::string_view::npos ? q2 : ends.at_or_after(q2 + 1);
            if (end == std::string_view::npos) {
                words_possible = false;  // no later word can close either
            } else if (q2 == q1 + 2) {
                std::string_view charset = raw.substr(i + 2, q1 - i - 2);
                charset = charset.substr(0, charset.find('*'));  // RFC 2231 language
                const char enc = lower_char(raw[q1 + 1]);
                const std::string_view text = raw.substr(q2 + 1, end - q2 - 1);
                if ((enc == 'b' || enc == 'q') && knows_charset(charset)) {
                    if (!last_was_word) out += pending_space;
                    pending_space.clear();
                    out += to_utf8(enc == 'b' ? base64_decode(text) : qp_decode(text, true), charset);
                    last_was_word = true;
                    i = end + 2;
                    continue;
                }
            }
        }
        if (raw[i] == ' ' || raw[i] == '\t') {
            pending_space.push_back(raw[i]);
            ++i;
            continue;
        }
        out += pending_space;
        pending_space.clear();
        out.push_back(raw[i]);
        last_was_word = false;
        ++i;
    }
    out += pending_space;
    return out;
}

std::string clean_header_value(std::string_view raw) {
    if (raw.empty()) return {};
    std::string s = sanitize(decode_words(raw));
    for (char& c : s) {
        if (c == '\n' || c == '\r') c = ' ';
    }
    return std::string(trim(s));
}

bool has_header_break(std::string_view s) {
    for (const unsigned char c : s) {
        if (c < 0x20u || c == 0x7Fu) return true;
    }
    return false;
}

Body extract_body(const Message& m, const std::atomic<bool>* cancel) {
    Joined plain, html;
    Body out;
    const std::string type = media_type(get(m, "Content-Type"));
    const bool no_parts = type.rfind("multipart/", 0) == 0 &&
                          split_parts(m.body, param(get(m, "Content-Type"), "boundary"),
                                      [](std::string_view) { return false; }) == 0;
    if (!no_parts && (type.rfind("multipart/", 0) == 0 || type == "message/rfc822")) {
        if (!walk(m, 0, plain, html, out, cancel)) return out;
    } else if (type == "text/html") {
        html.add(part_text(m, html.told));
    } else {
        plain.add(part_text(m, plain.told));
    }
    std::string body = std::move(plain.text);
    trim_in_place(body);
    if (body.empty() && html.any) body = strip_tags(html.text);
    std::string().swap(html.text);  // its memory goes before the next copy
    body = sanitize(body);
    if (body.size() > kMaxReadBytes) {
        std::size_t cut = kMaxReadBytes;
        while (cut > 0 && (static_cast<unsigned char>(body[cut]) & 0xC0u) == 0x80u) --cut;
        body.resize(cut);
        body += "\n...(truncated)";
    }
    out.text = std::move(body);
    return out;
}

namespace {
// The end of the encoded word "=?charset?e?text?=" at value[at], or 0. RFC 2047 allows no space in one, but Python's
// reader, which v1 used, takes one with spaces as a word too, so a sender's bad encoder adds no address here either.
// `possible` turns false once no later word can close, so a list of unclosed ones is read once.
std::size_t encoded_word_end(std::string_view value, std::size_t at, bool& possible) {
    const std::size_t q1 = value.find('?', at + 2);
    if (q1 == std::string_view::npos) {
        possible = false;
        return 0;
    }
    if (q1 + 2 >= value.size() || value[q1 + 2] != '?') return 0;
    const char encoding = lower_char(value[q1 + 1]);
    if (encoding != 'q' && encoding != 'b') return 0;
    const std::size_t end = value.find("?=", q1 + 3);
    if (end == std::string_view::npos) possible = false;
    return possible ? end + 2 : 0;
}
}  // namespace

std::vector<std::string> addresses(std::string_view value) {
    std::vector<std::string> out;
    std::string bare, route;  // an item outside its comments, and what stands in its < >
    bool quoted = false, angle = false, routed = false, twice = false, words_possible = true;
    int comment = 0;
    auto flush = [&]() {
        const std::string addr(trim(routed ? std::string_view(route) : std::string_view(bare)));
        // One address per item: with two < > (or one left open) which is meant is not known, and none is taken.
        if (!twice && !angle && addr.find('@') != std::string::npos && !has_header_break(addr) &&
            addr.find(' ') == std::string::npos) {
            out.push_back(addr);
        }
        bare.clear();
        route.clear();
        angle = routed = twice = false;
    };
    // What a comment or a quoted string holds is text: no <, comma or address in it counts.
    for (std::size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        std::string& into = angle ? route : bare;
        if ((quoted || comment > 0) && c == '\\' && i + 1 < value.size()) {
            if (comment == 0) into.append(value.data() + i, 2);
            ++i;
        } else if (comment > 0) {
            if (c == '(') ++comment;
            else if (c == ')') --comment;
        } else if (quoted) {
            into.push_back(c);
            quoted = c != '"';
        } else if (const std::size_t end = !angle && words_possible && value.substr(i, 2) == "=?"
                                               ? encoded_word_end(value, i, words_possible) : 0;
                   end != 0) {
            // A whole encoded word is a name, whatever characters it holds unescaped.
            i = end - 1;
        } else if (c == '(') {
            comment = 1;
        } else if (c == '<') {
            twice = twice || routed || angle;
            angle = true;
        } else if (c == '>' && angle) {
            angle = false;
            routed = true;
        } else if (c == ',' && !angle) {
            flush();
        } else {
            into.push_back(c);
            quoted = c == '"';
        }
    }
    if (!quoted && comment == 0) flush();
    return out;
}

std::string rfc5322_date(std::int64_t unix_seconds) {
    static constexpr std::array<const char*, 7> kDays = {"Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed"};
    static constexpr std::array<const char*, 12> kMonths = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                                            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    std::int64_t days = unix_seconds / 86400;
    std::int64_t secs = unix_seconds % 86400;
    if (secs < 0) {
        secs += 86400;
        --days;
    }
    const std::int64_t weekday = ((days % 7) + 7) % 7;
    const auto [y, mo, d] = civil_date(days);
    char buf[64];
    std::snprintf(buf, sizeof buf, "%s, %02d %s %04d %02d:%02d:%02d -0000", kDays[static_cast<std::size_t>(weekday)],
                  static_cast<int>(d), kMonths[static_cast<std::size_t>(mo - 1)], static_cast<int>(y),
                  static_cast<int>(secs / 3600), static_cast<int>((secs / 60) % 60), static_cast<int>(secs % 60));
    return buf;
}

std::string ai_from(std::string_view ai, std::string_view address) {
    return "\"" + std::string(ai) + " (AI)\" <" + std::string(address) + ">";
}

std::string fold_header(std::string_view name, std::string_view value) {
    std::string out = std::string(name) + ": ";
    std::size_t line = out.size();
    for (std::size_t at = 0; at < value.size();) {
        // A word and the spaces before it: a line may break only before a single space, so that unfolding gives the value.
        std::size_t word = at;
        while (word < value.size() && value[word] == ' ') ++word;
        std::size_t end = value.find(' ', word);
        if (end == std::string_view::npos) end = value.size();
        if (at > 0 && word == at + 1 && word < value.size() && line + (end - at) > 78) {
            out += "\r\n";
            line = 0;
        }
        out.append(value.data() + at, end - at);
        line += end - at;
        at = end;
    }
    return out + "\r\n";
}

std::string build_ai_message(const Outgoing& m) {
    const std::string disclosure = "\n\n--\nSent by " + m.ai + ", an AI assistant in Nexus.";
    const std::string marker = "Sent by " + m.ai + ", an AI assistant";
    std::string body;
    if (m.body.find(marker) != std::string::npos) {
        body = m.body;
    } else {
        std::string_view b = m.body;
        while (!b.empty() && b.back() == '\n') b.remove_suffix(1);
        body = std::string(b) + disclosure + "\n";
    }
    if (body.empty() || body.back() != '\n') body += "\n";
    body = crlf_to_lf(body);

    std::string to;
    for (std::size_t i = 0; i < m.to.size(); ++i) {
        if (i > 0) to += ", ";
        to += m.to[i];
    }
    std::string out = "From: " + ai_from(m.ai, m.address) + "\r\n" + fold_header("To", to) +
                      fold_header("Subject", encode_words(m.subject)) + "Date: " + m.date + "\r\nMessage-ID: " +
                      m.message_id + "\r\nAuto-Submitted: auto-generated\r\nX-AI-Agent: " + m.ai + " (Nexus AI)\r\n";
    if (!m.in_reply_to.empty() && !has_header_break(m.in_reply_to)) out += fold_header("In-Reply-To", m.in_reply_to);
    if (!m.references.empty() && !has_header_break(m.references)) out += fold_header("References", m.references);

    bool seven_bit = is_ascii(body);
    std::size_t line = 0;
    for (const char c : body) {
        line = c == '\n' ? 0 : line + 1;
        if (line > 998) seven_bit = false;
    }
    out += "Content-Type: text/plain; charset=\"utf-8\"\r\n";
    if (seven_bit) {
        out += "Content-Transfer-Encoding: 7bit\r\nMIME-Version: 1.0\r\n\r\n";
        for (const char c : body) {
            if (c == '\n') out += "\r\n";
            else out.push_back(c);
        }
    } else {
        out += "Content-Transfer-Encoding: base64\r\nMIME-Version: 1.0\r\n\r\n";
        const std::string encoded = base64_encode(body);
        for (std::size_t i = 0; i < encoded.size(); i += 76) out += encoded.substr(i, 76) + "\r\n";
    }
    return out;
}

std::string smtp_data(std::string_view message) {
    // First every line ending CRLF (CRLF, a lone CR, a lone LF), then the dot-stuffing on the lines that makes.
    std::vector<std::string_view> lines;
    std::size_t start = 0;
    for (std::size_t i = 0; i < message.size(); ++i) {
        if (message[i] == '\r' || message[i] == '\n') {
            lines.push_back(message.substr(start, i - start));
            if (message[i] == '\r' && i + 1 < message.size() && message[i + 1] == '\n') ++i;
            start = i + 1;
        }
    }
    if (start < message.size()) lines.push_back(message.substr(start));
    std::string out;
    out.reserve(message.size() + lines.size() * 3 + 8);
    for (const std::string_view line : lines) {
        if (!line.empty() && line.front() == '.') out.push_back('.');
        out.append(line.data(), line.size());
        out += "\r\n";
    }
    out += ".\r\n";
    return out;
}

}  // namespace nexus::app::outbound::mime
