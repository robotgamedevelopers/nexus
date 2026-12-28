// nexus application: reading and writing Internet mail for nexus_mail, as v1.0.80's Python client did
// (src/server/mail_call.cpp:160-320: sanitize, clean_header_value, extract_body, build_ai_message). Pure functions:
// no I/O, no clock (a date is an argument).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::outbound::mime {

// v1: MAX_READ_BYTES, the most of a message's text that read shows.
inline constexpr std::size_t kMaxReadBytes = 32768;

struct Header {
    std::string name;   // as written
    std::string value;  // unfolded, not decoded
};

struct Message {
    std::vector<Header> headers;  // those nexus reads, the first of each name
    std::string_view body;  // the bytes after the blank line, as received: a view into the raw message, never a copy
};

// Splits a message (or a part) into its headers and body. Tolerates LF or CRLF line endings. The body points into `raw`,
// which must outlive the message: nested parts are views into the one buffer.
Message parse(std::string_view raw);
// The first header named `name` (any case), unfolded and trimmed; empty when there is none.
std::string get(const Message& m, std::string_view name);
bool has(const Message& m, std::string_view name);

// A header parameter (Content-Type's boundary, charset; Content-Disposition's filename), unquoted; empty if absent.
std::string param(std::string_view header_value, std::string_view name);
// The media type of a Content-Type value, lowercased ("text/plain"); "text/plain" when empty.
std::string media_type(std::string_view content_type);

// v1 sanitize: every control character but newline and tab becomes a space; DEL, C1 controls, U+2028 and U+2029 go.
std::string sanitize(std::string_view text);
// RFC 2047 encoded words decoded to UTF-8 (B and Q; the charsets knows_charset names; others left as they are).
std::string decode_words(std::string_view raw);
// v1 clean_header_value: decoded, sanitized, on one line, trimmed.
std::string clean_header_value(std::string_view raw);
// v1 has_header_break: any control character or DEL.
bool has_header_break(std::string_view s);

// Content-Transfer-Encoding decoding (base64, quoted-printable; anything else as is) and charset to UTF-8.
std::string decode_transfer(std::string_view body, std::string_view encoding);
std::string to_utf8(std::string_view bytes, std::string_view charset);
// The charsets to_utf8 converts: UTF-8, US-ASCII, ISO-8859-1 and windows-1252. Any other is read as UTF-8, and
// extract_body says so before the text (v1's Python had a codec for most of them).
bool knows_charset(std::string_view charset);

// Python's recursion limit, which bounded how deep v1's email package followed nested multiparts. A message nested
// deeper is refused whole (too_deep), never read with parts left out.
inline constexpr int kMaxDepth = 1000;

// v1 extract_body: the text parts joined (else the HTML with its tags taken out), sanitized, at most kMaxReadBytes of
// UTF-8 then "\n...(truncated)"; and the names of the attachments. `cancel`, when set, stops the walk between parts.
struct Body {
    std::string text;
    std::vector<std::string> attachments;
    bool too_deep = false;
    bool cancelled = false;
};
Body extract_body(const Message& m, const std::atomic<bool>* cancel = nullptr);

// The addresses of an address-list header (email.utils.getaddresses), those with an @ only.
std::vector<std::string> addresses(std::string_view header_value);

// RFC 5322 date in UTC as email.utils.formatdate(localtime=False) writes it: "Tue, 22 Dec 2026 16:05:01 -0000".
std::string rfc5322_date(std::int64_t unix_seconds);

// "<name>: <value>" folded at spaces to lines of at most 78 bytes where the value has them (RFC 5322 2.2.3), CRLF-ended.
std::string fold_header(std::string_view name, std::string_view value);

// v1 build_ai_message, written out: the headers in v1's order, folded as Python's email folded them, the disclosure footer unless the body has it, a UTF-8
// text/plain body (7bit when it is ASCII with short lines, else base64). Returns the message with CRLF line endings.
struct Outgoing {
    std::string ai;
    std::string address;
    std::vector<std::string> to;
    std::string subject;
    std::string body;
    std::string date;
    std::string message_id;
    std::string in_reply_to;
    std::string references;
};
// The From header's value, as formataddr writes it: "<ai> (AI)" <address>.
std::string ai_from(std::string_view ai, std::string_view address);
std::string build_ai_message(const Outgoing& m);

// SMTP DATA transparency (RFC 5321 4.5.2): every line ending made CRLF first (a lone CR or a lone LF too, as v1's
// email generator wrote them, so that no bare CR or LF can end the data early on a lax server), then a leading dot
// doubled, then the closing ".\r\n".
std::string smtp_data(std::string_view message);

}  // namespace nexus::app::outbound::mime
