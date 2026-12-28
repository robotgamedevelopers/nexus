// nexus application: nexus_mail's IMAP and SMTP sessions (mail.h).
#include <algorithm>
#include <cctype>
#include <cstring>
#include <deque>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include "app/outbound/connection.h"
#include "app/outbound/cram_md5.h"
#include "app/outbound/mail.h"
#include "app/outbound/mime.h"

namespace nexus::app::outbound {
namespace {

// v1 containsMoxSecretRef: a word MOX_ followed by a name character.
bool contains_mox_ref(std::string_view s) {
    std::size_t pos = 0;
    while ((pos = s.find("MOX_", pos)) != std::string_view::npos) {
        if (pos == 0 || (!std::isalnum(static_cast<unsigned char>(s[pos - 1])) && s[pos - 1] != '_')) {
            const std::size_t after = pos + 4;
            if (after < s.size() && (std::isalnum(static_cast<unsigned char>(s[after])) || s[after] == '_')) return true;
        }
        pos += 4;
    }
    return false;
}

bool valid_uid(std::string_view uid) {
    if (uid.empty() || uid.size() > 20) return false;
    for (const char c : uid) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

// v1 isValidEmailRecipient.
bool valid_recipient(std::string_view s) {
    if (s.size() < 3 || s.size() > 254 || mime::has_header_break(s)) return false;
    for (const char c : s) {
        if (c == ' ' || c == ',' || c == ';' || c == '<' || c == '>' || c == '"' || c == '\\') return false;
    }
    const auto at = s.find('@');
    if (at == std::string_view::npos || at == 0 || at + 1 >= s.size() || s.find('@', at + 1) != std::string_view::npos) {
        return false;
    }
    const std::string_view dom = s.substr(at + 1);
    return dom.find('.') != std::string_view::npos && dom.front() != '.' && dom.back() != '.' &&
           dom.find("..") == std::string_view::npos;
}

bool valid_host(std::string_view s) {
    if (s == "::1") return true;
    if (s.empty() || s.size() > 253) return false;
    for (const unsigned char c : s) {
        if (!std::isalnum(c) && c != '-' && c != '.') return false;
    }
    return true;
}

// v1 cleanOneLine.
std::string clean_one_line(std::string_view s) {
    std::string out;
    for (const unsigned char c : s) {
        if (c < 0x20u || c == 0x7Fu) {
            if (!out.empty() && out.back() != ' ') out.push_back(' ');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

// v1 cleanMultiline: what the tool answers.
std::string clean_multiline(std::string_view s) {
    std::string out;
    for (const unsigned char c : s) {
        if (out.size() >= kMaxMailReplyBytes) break;
        if ((c < 0x20u && c != '\n' && c != '\t') || c == 0x7Fu) continue;
        out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// Lines and counted bytes from the server, through the connection, keeping at most its bound.
// v1's own line limits: imaplib's _MAXLINE (1,000,000 bytes) and smtplib's _MAXLINE (8192).
constexpr std::size_t kImapMaxLine = 1000000;
constexpr std::size_t kSmtpMaxLine = 8192;

// Lines and counted bytes from the server, through the connection. What the server sends may echo the password: the
// buffer grows only by moving to a new one after wiping the old, is wiped whole when done, and every line and literal
// is scrubbed before the caller sees it. Reading is linear: consumed bytes are skipped by an offset, and the buffer is
// compacted only when the consumed part is the larger.
// Before a long line or a literal is read, the call takes room for it (answer_room.h); an answer's room is given back
// when the next command begins, when what was read of it is gone.
class Wire {
public:
    // `room`: the call's (null for a session whose answers are small); `cost`: what each byte read is charged there.
    Wire(Connection& conn, std::size_t max_line, const char* line_too_long, RoomWait* room, std::size_t cost)
        : conn_(conn), buf_(16384), max_line_(max_line), line_too_long_(line_too_long), room_(room), cost_(cost) {}
    Wire(const Wire&) = delete;
    Wire& operator=(const Wire&) = delete;
    ~Wire() { wipe_all(in_); }

    std::optional<Stop> line(std::string& out) {
        bool charged = false;
        for (;;) {
            const std::size_t nl = in_.find('\n', pos_ + scan_);
            if (nl != std::string::npos) {
                std::size_t end = nl;
                if (end > pos_ && in_[end - 1] == '\r') --end;
                // As imaplib and smtplib count it: the line with its line ending, over the cap, is refused.
                if (nl + 1 - pos_ > max_line_) return Stop{Outcome::failed, line_too_long_};
                out.assign(in_, pos_, end - pos_);
                consume(nl + 1 - pos_);
                conn_.scrub(out);
                return std::nullopt;
            }
            scan_ = in_.size() - pos_;
            if (scan_ > max_line_) return Stop{Outcome::failed, line_too_long_};
            // One over 32 KiB may be as long as a line may: the buffer, the line and its copies.
            if (scan_ > 32768 && !std::exchange(charged, true)) {
                if (auto stop = charge(max_line_)) return stop;
            }
            if (auto stop = fill()) return stop;
        }
    }

    std::optional<Stop> bytes(std::size_t n, std::string& out) {
        if (auto stop = charge(n)) return stop;
        out.clear();
        const auto wiped = [&out](std::optional<Stop> stop) {  // what came may hold the password
            wipe_all(out);
            return stop;
        };
        // Reserved once, so that it does not move as it grows; a size no mail has is not believed before it comes.
        out.reserve(std::min(n, std::size_t(64) << 20));
        const std::size_t have = std::min(n, in_.size() - pos_);
        out.assign(in_, pos_, have);
        consume(have);
        while (out.size() < n) {
            std::size_t got = 0;
            if (auto stop = receive(n - out.size(), got)) return wiped(std::move(stop));
            grow_append(out, 0, got);
            vault::wipe_memory(buf_.data(), got);
        }
        conn_.scrub(out);
        return std::nullopt;
    }

    // The answers read so far are gone: their room is free, but for what the next one is known to need.
    void forget() {
        used_ = 0;
        if (std::exchange(ahead_, false)) return;
        hold_.give_back();
        charged_ = 0;
    }
    // Room for the next command's answer, which will hold some `n` bytes, before the server is asked for it: it is not
    // left in the middle of sending while the call waits.
    std::optional<Stop> ahead(std::size_t n) {
        forget();
        auto stop = charge(n);
        used_ = 0;
        ahead_ = true;
        return stop;
    }
    // The room of what was read, for a caller that keeps it.
    AnswerRoom::Hold take_hold() {
        charged_ = 0;
        return std::move(hold_);
    }

private:
    // Counts `n` more bytes to this answer; what goes past the room it has is asked for, all of it anew: a call never
    // waits while it holds room, or two could wait for each other.
    std::optional<Stop> charge(std::size_t n) {
        if (room_ == nullptr || !room_->present()) return std::nullopt;
        used_ = n > SIZE_MAX - used_ ? SIZE_MAX : used_ + n;
        if (used_ <= charged_) return std::nullopt;
        charged_ = used_;
        const std::uint64_t before = room_->waited_ms();
        const bool taken = room_->take(hold_, charged_, cost_);
        conn_.extend(room_->waited_ms() - before);
        return taken ? std::nullopt : std::optional<Stop>(Stop{Outcome::cancelled, "cancelled"});
    }

    void consume(std::size_t n) {
        vault::wipe_memory(&in_[pos_], n);
        pos_ += n;
        scan_ = 0;
        if (pos_ == in_.size()) {
            in_.clear();
            pos_ = 0;
        }
    }

    // Appends the `n` bytes in buf_ to `to`. When it must move to a larger buffer it drops the first `consumed` bytes and
    // wipes the old one before it is freed; true when it did.
    bool grow_append(std::string& to, std::size_t consumed, std::size_t n) {
        const bool moves = to.size() + n > to.capacity();
        if (moves) {
            std::string bigger;
            bigger.reserve(std::max<std::size_t>(2 * (to.size() - consumed + n), 4096));
            bigger.append(to, consumed, std::string::npos);
            wipe_all(to);
            to.swap(bigger);
        }
        to.append(reinterpret_cast<const char*>(buf_.data()), n);
        return moves;
    }

    std::optional<Stop> fill() {
        std::size_t got = 0;
        if (auto stop = receive(buf_.size(), got)) return stop;
        if (grow_append(in_, pos_, got)) pos_ = 0;
        vault::wipe_memory(buf_.data(), got);
        return std::nullopt;
    }

    // Reads at most `most` bytes into buf_.
    std::optional<Stop> receive(std::size_t most, std::size_t& got) {
        const std::size_t max = conn_.max_bytes();  // 0: no bound, as v1
        std::size_t want = std::min(most, buf_.size());
        if (max != 0) want = std::min(want, max + 1 > total_ ? max + 1 - total_ : std::size_t(1));
        IoResult r;
        if (auto stop = conn_.read(buf_.data(), want, r)) return stop;
        if (r.io == Io::closed) return Stop{Outcome::failed, "the server closed the connection"};
        got = r.bytes;
        total_ += r.bytes;
        conn_.kept(total_);
        if (max != 0 && total_ > max) {
            vault::wipe_memory(buf_.data(), got);
            return Stop{Outcome::too_large, "the server's answers are larger than " + std::to_string(max) + " bytes"};
        }
        return std::nullopt;
    }

    Connection& conn_;
    vault::SecretBytes buf_;
    std::string in_;
    std::size_t pos_ = 0;
    std::size_t scan_ = 0;
    std::size_t total_ = 0;
    std::size_t max_line_;
    const char* line_too_long_;
    RoomWait* room_;
    std::size_t cost_;
    AnswerRoom::Hold hold_;
    std::size_t charged_ = 0;  // the bytes hold_ is for
    std::size_t used_ = 0;     // the bytes of it this answer has
    bool ahead_ = false;       // hold_ is the next command's
};

std::optional<Stop> send_text(Connection& conn, const std::string& text) {
    return conn.send(reinterpret_cast<const std::uint8_t*>(text.data()), text.size(), true);
}

// ---- IMAP (RFC 9051 / 3501): tagged commands, untagged answers with their literals ----

struct Untagged {
    std::string text;                   // the answer, each literal left as {n}
    std::vector<std::string> literals;  // the literals' bytes, in order
};

struct Tagged {
    std::string status;  // OK, NO, BAD
    std::string text;
};

// The size of a literal that ends `line` ({n} or {n+}), or -1.
long long literal_size(std::string_view line) {
    if (line.empty() || line.back() != '}') return -1;
    const std::size_t open = line.rfind('{');
    if (open == std::string_view::npos) return -1;
    std::string_view digits = line.substr(open + 1, line.size() - open - 2);
    if (!digits.empty() && digits.back() == '+') digits.remove_suffix(1);
    if (digits.empty() || digits.size() > 12) return -1;
    long long n = 0;
    for (const char c : digits) {
        if (c < '0' || c > '9') return -1;
        n = n * 10 + (c - '0');
    }
    return n;
}

class Imap {
public:
    Imap(Connection& conn, Wire& wire) : conn_(conn), wire_(wire) {}

    std::string next_tag() { return "A" + std::to_string(++tag_); }

    // Sends one command (already ending in CRLF) and reads to its tagged answer.
    std::optional<Stop> command(const std::string& tag, const std::uint8_t* data, std::size_t size,
                                std::vector<Untagged>& untagged, Tagged& done) {
        untagged.clear();
        wire_.forget();
        if (auto stop = conn_.send(data, size, true)) return stop;
        for (;;) {
            std::string line;
            if (auto stop = wire_.line(line)) return stop;
            if (line.rfind(tag + " ", 0) == 0) {
                const std::string rest = line.substr(tag.size() + 1);
                const std::size_t sp = rest.find(' ');
                done.status = rest.substr(0, sp);
                done.text = sp == std::string::npos ? std::string() : rest.substr(sp + 1);
                return std::nullopt;
            }
            if (line.rfind("* ", 0) != 0) continue;  // a continuation request or noise
            Untagged u;
            u.text = line;
            for (long long n = literal_size(line); n >= 0; n = literal_size(line)) {
                std::string lit;
                if (auto stop = wire_.bytes(static_cast<std::size_t>(n), lit)) return stop;
                u.literals.push_back(std::move(lit));
                if (auto stop = wire_.line(line)) return stop;
                u.text += line;
            }
            untagged.push_back(std::move(u));
        }
    }

    std::optional<Stop> command(const std::string& text, std::vector<Untagged>& untagged, Tagged& done) {
        const std::string tag = next_tag();
        const std::string line = tag + " " + text + "\r\n";
        return command(tag, reinterpret_cast<const std::uint8_t*>(line.data()), line.size(), untagged, done);
    }

private:
    Connection& conn_;
    Wire& wire_;
    int tag_ = 0;
};

// v1 quote_folder (and imaplib's quoting of LOGIN's arguments).
std::string imap_quote(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

// v1 parse_flags.
bool has_flag(std::string_view meta, std::string_view flag) {
    const std::size_t at = meta.find("FLAGS");
    if (at == std::string_view::npos) return false;
    const std::size_t open = meta.find('(', at);
    const std::size_t close = open == std::string_view::npos ? open : meta.find(')', open);
    if (close == std::string_view::npos) return false;
    std::string_view list = meta.substr(open + 1, close - open - 1);
    while (!list.empty()) {
        const std::size_t sp = list.find(' ');
        const std::string_view tok = list.substr(0, sp);
        if (tok == flag) return true;
        if (sp == std::string_view::npos) break;
        list.remove_prefix(sp + 1);
    }
    return false;
}

// The first untagged FETCH answer that carries a literal: its text (with FLAGS) and the literal.
bool fetch_bytes(std::vector<Untagged>& untagged, std::string& meta, std::string& bytes) {
    for (Untagged& u : untagged) {
        if (u.text.find("FETCH") != std::string::npos && !u.literals.empty()) {
            meta = u.text;
            bytes = std::move(u.literals.front());
            return true;
        }
    }
    return false;
}

// The RFC822.SIZE of a FETCH answer, or 0.
std::size_t fetched_size(const std::vector<Untagged>& untagged) {
    constexpr std::string_view kName = "RFC822.SIZE ";
    for (const Untagged& u : untagged) {
        std::size_t at = u.text.find(kName);
        if (at == std::string::npos) continue;
        std::size_t size = 0;
        for (at += kName.size(); at < u.text.size() && u.text[at] >= '0' && u.text[at] <= '9' && size < SIZE_MAX / 100; ++at) {
            size = size * 10 + static_cast<std::size_t>(u.text[at] - '0');
        }
        return size;
    }
    return 0;
}

// One IMAP session: what list, read and reply's first half do inside it.
class ImapSession {
public:
    ImapSession(TlsBackend& backend, SecretSource* secrets, const ClockMsFn& clock,
                const HttpsClient::Observer& observer, const std::atomic<bool>& cancel, const MailAccount& account,
                std::size_t bound, std::uint64_t timeout_ms, RoomWait& room, std::size_t cost)
        : account_(account),
          credential_(Credential{account.seat, account.secret_name, Credential::Into::header, "", "", ""}),
          conn_(backend, secrets, clock, observer, cancel, timeout_ms, bound, credential_),
          wire_(conn_, kImapMaxLine, "got more than 1000000 bytes", &room, cost),
          imap_(conn_, wire_) {}

    // Opens, reads the greeting, logs in and examines `folder` (read-only, as v1's select(readonly=True)).
    std::optional<Stop> begin(const std::string& folder) {
        if (auto stop = conn_.open(account_.host, account_.imap_port, account_.host, {}, !account_.tls)) {
            return login_failed(*stop);
        }
        std::string greeting;
        if (auto stop = wire_.line(greeting)) return login_failed(*stop);
        if (greeting.rfind("* OK", 0) != 0 && greeting.rfind("* PREAUTH", 0) != 0) {
            return Stop{Outcome::failed, "IMAP connection/login failed: " + clean_one_line(greeting)};
        }
        if (auto stop = login()) return stop;
        std::vector<Untagged> untagged;
        Tagged done;
        if (auto stop = imap_.command("EXAMINE " + imap_quote(folder), untagged, done)) return stop;
        if (done.status != "OK") return Stop{Outcome::failed, "Could not select folder " + mime::sanitize(folder)};
        return std::nullopt;
    }

    Imap& imap() { return imap_; }
    Wire& wire() { return wire_; }
    Connection& conn() { return conn_; }

    // LOGOUT, as v1's finally: a failure to say it is no failure of the call.
    std::optional<Stop> logout() {
        const std::string line = imap_.next_tag() + " LOGOUT\r\n";
        if (auto stop = send_text(conn_, line); stop && stop->outcome != Outcome::failed) return stop;
        return std::nullopt;
    }

private:
    std::optional<Stop> login_failed(const Stop& stop) const {
        if (stop.outcome != Outcome::failed) return stop;
        return Stop{Outcome::failed, "IMAP connection/login failed: " + stop.why};
    }

    std::optional<Stop> login() {
        const vault::SecretBytes& password = conn_.secret();
        std::size_t extra = 0;
        for (std::size_t i = 0; i < password.size(); ++i) {
            const std::uint8_t c = password.data()[i];
            if (c == '\r' || c == '\n' || c == 0) {
                return Stop{Outcome::failed, "IMAP connection/login failed: the credential holds a character an "
                                             "IMAP LOGIN cannot carry"};
            }
            if (c == '\\' || c == '"') ++extra;
        }
        const std::string tag = imap_.next_tag();
        const std::string head = tag + " LOGIN " + imap_quote(account_.address) + " \"";
        vault::SecretBytes line(head.size() + password.size() + extra + 3);
        std::uint8_t* at = line.data();
        std::memcpy(at, head.data(), head.size());
        at += head.size();
        for (std::size_t i = 0; i < password.size(); ++i) {
            const std::uint8_t c = password.data()[i];
            if (c == '\\' || c == '"') *at++ = '\\';
            *at++ = c;
        }
        std::memcpy(at, "\"\r\n", 3);
        std::vector<Untagged> untagged;
        Tagged done;
        if (auto stop = imap_.command(tag, line.data(), line.size(), untagged, done)) return login_failed(*stop);
        if (done.status != "OK") {
            std::string why = "IMAP connection/login failed: " + clean_one_line(done.status + " " + done.text);
            conn_.scrub(why);
            return Stop{Outcome::failed, why};
        }
        return std::nullopt;
    }

    const MailAccount& account_;
    std::optional<Credential> credential_;
    Connection conn_;
    Wire wire_;
    Imap imap_;
};

// ---- SMTP (RFC 5321) submission ----

struct Reply {
    int code = 0;
    std::vector<std::string> lines;  // the text of each line, after the code (the last alone, when not keeping them)
    bool starttls = false;           // a line offered STARTTLS
};

// Before the handshake the peer is anyone on the path, so the lines are not kept (`keep` false): a reply without end
// then costs no memory, and the call's deadline ends it.
template <typename ReadLine>
std::optional<Stop> read_reply(ReadLine&& read_line, Reply& reply, bool keep = true) {
    reply = Reply{};
    for (;;) {
        std::string line;
        if (auto stop = read_line(line)) return stop;
        if (line.size() < 3 || !std::isdigit(static_cast<unsigned char>(line[0])) ||
            !std::isdigit(static_cast<unsigned char>(line[1])) || !std::isdigit(static_cast<unsigned char>(line[2]))) {
            return Stop{Outcome::failed, "SMTP send failed: malformed reply " + clean_one_line(line)};
        }
        reply.code = (line[0] - '0') * 100 + (line[1] - '0') * 10 + (line[2] - '0');
        if (!keep) reply.lines.clear();
        reply.lines.push_back(line.size() > 4 ? line.substr(4) : std::string());
        const std::string word = lower(std::string_view(reply.lines.back()).substr(0, 9));
        reply.starttls = reply.starttls || word == "starttls" || word == "starttls ";
        if (line.size() < 4 || line[3] != '-') return std::nullopt;
    }
}

std::string reply_words(const Reply& r) {
    return std::to_string(r.code) + " " + clean_one_line(r.lines.empty() ? std::string() : r.lines.back());
}

bool offers(const Reply& ehlo, std::string_view keyword, std::string_view mechanism = {}) {
    for (const std::string& line : ehlo.lines) {
        const std::string l = lower(line);
        const std::string k = lower(keyword);
        if (l.rfind(k, 0) != 0) continue;
        if (mechanism.empty()) return l.size() == k.size() || l[k.size()] == ' ' || l[k.size()] == '=';
        std::string rest = " " + l.substr(k.size()) + " ";
        for (char& c : rest) {
            if (c == '=') c = ' ';
        }
        if (rest.find(" " + lower(mechanism) + " ") != std::string::npos) return true;
    }
    return false;
}

// STARTTLS on the plain connection (v1: smtplib's ehlo, starttls): the greeting, EHLO, STARTTLS and its 220.
BeforeTls starttls(const std::string& helo) {
    return [helo](PlainStream& plain, std::uint64_t deadline, const std::atomic<bool>& cancel, std::string& why) {
        std::string in;
        std::vector<std::uint8_t> buf(4096);
        auto read_line = [&](std::string& out) -> std::optional<Stop> {
            for (;;) {
                const std::size_t nl = in.find('\n');
                if (nl != std::string::npos) {
                    if (nl + 1 > kSmtpMaxLine) return Stop{Outcome::failed, "SMTP send failed: Line too long."};
                    out.assign(in, 0, nl > 0 && in[nl - 1] == '\r' ? nl - 1 : nl);
                    in.erase(0, nl + 1);
                    return std::nullopt;
                }
                if (in.size() > kSmtpMaxLine) return Stop{Outcome::failed, "SMTP send failed: Line too long."};
                const IoResult r = plain.read(buf.data(), buf.size(), deadline, cancel);
                if (r.io != Io::ok || r.bytes == 0) {
                    return Stop{Outcome::failed, "SMTP send failed: " + (r.error.empty() ? std::string("closed") : r.error)};
                }
                in.append(reinterpret_cast<const char*>(buf.data()), std::min(r.bytes, buf.size()));
            }
        };
        auto say = [&](const std::string& text) -> bool {
            std::size_t off = 0;
            while (off < text.size()) {
                const IoResult r = plain.write(reinterpret_cast<const std::uint8_t*>(text.data()) + off,
                                               text.size() - off, deadline, cancel);
                if (r.io != Io::ok || r.bytes == 0) return false;
                off += r.bytes;
            }
            return true;
        };
        Reply reply;
        if (auto stop = read_reply(read_line, reply, false)) { why = stop->why; return false; }
        if (reply.code != 220) { why = "SMTP send failed: " + reply_words(reply); return false; }
        if (!say("EHLO " + helo + "\r\n")) { why = "SMTP send failed: could not send EHLO"; return false; }
        if (auto stop = read_reply(read_line, reply, false)) { why = stop->why; return false; }
        if (reply.code != 250) { why = "SMTP send failed: EHLO: " + reply_words(reply); return false; }
        if (!reply.starttls) { why = "SMTP send failed: the server does not offer STARTTLS"; return false; }
        if (!say("STARTTLS\r\n")) { why = "SMTP send failed: could not send STARTTLS"; return false; }
        if (auto stop = read_reply(read_line, reply, false)) { why = stop->why; return false; }
        if (reply.code != 220) { why = "SMTP send failed: STARTTLS: " + reply_words(reply); return false; }
        if (!in.empty()) { why = "SMTP send failed: bytes after STARTTLS's answer"; return false; }
        return true;
    };
}

class SmtpSession {
public:
    SmtpSession(TlsBackend& backend, SecretSource* secrets, const ClockMsFn& clock,
                const HttpsClient::Observer& observer, const std::atomic<bool>& cancel, const MailAccount& account,
                std::size_t bound, std::uint64_t timeout_ms)
        : account_(account),
          credential_(Credential{account.seat, account.secret_name, Credential::Into::header, "", "", ""}),
          conn_(backend, secrets, clock, observer, cancel, timeout_ms, bound, credential_),
          wire_(conn_, kSmtpMaxLine, "SMTP send failed: Line too long.", nullptr, 0) {}

    Connection& conn() { return conn_; }

    // The whole submission: greeting (implicit TLS) or STARTTLS, EHLO, AUTH PLAIN, MAIL, RCPT, DATA, QUIT.
    std::optional<Stop> submit(const std::vector<std::string>& to, const std::string& message) {
        const std::string helo = account_.address.substr(account_.address.find('@') + 1);
        // v1 send_smtp: SMTP_SSL on 465, else STARTTLS; without TLS (loopback only) plain SMTP, greeting first.
        const bool implicit = account_.smtp_port == 465 || !account_.tls;
        if (auto stop = conn_.open(account_.host, account_.smtp_port, account_.host,
                                   implicit ? BeforeTls{} : starttls(helo), !account_.tls)) {
            return failed(*stop);
        }
        auto read_line = [this](std::string& out) { return wire_.line(out); };
        Reply reply;
        if (implicit) {
            if (auto stop = read_reply(read_line, reply)) return failed(*stop);
            if (reply.code != 220) return Stop{Outcome::failed, "SMTP send failed: " + reply_words(reply)};
        }
        if (auto stop = exchange("EHLO " + helo, 250, reply)) return stop;
        // As smtplib: an address outside ASCII needs SMTPUTF8, which this client does not speak.
        for (const std::string& r : to) {
            for (const char c : r) {
                if (static_cast<unsigned char>(c) >= 0x80u) {
                    return Stop{Outcome::failed, "SMTP send failed: One or more delivery addresses require "
                                                 "internationalized delivery support (SMTPUTF8), which is not supported"};
                }
            }
        }
        if (auto stop = login(reply)) return stop;
        if (auto stop = exchange("MAIL FROM:<" + account_.address + ">", 250, reply)) return stop;
        // As smtplib's sendmail: the message goes to every recipient the server takes, and fails when it takes none.
        std::size_t taken = 0;
        std::optional<Stop> last;
        for (const std::string& r : to) {
            auto stop = exchange("RCPT TO:<" + r + ">", 250, reply, 251);
            if (!stop) {
                ++taken;
                continue;
            }
            const bool refused = stop->outcome == Outcome::failed && stop->why.rfind("SMTP send failed: RCPT: ", 0) == 0;
            if (!refused || reply.code == 421) return stop;
            not_taken_.push_back(r + " (" + reply_words(reply) + ")");
            last = std::move(stop);
        }
        if (taken == 0) return last;
        if (auto stop = exchange("DATA", 354, reply)) return stop;
        const std::string data = mime::smtp_data(message);
        if (auto stop = conn_.send(reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), true)) {
            return failed(*stop);
        }
        if (auto stop = read_reply(read_line, reply)) return failed(*stop);
        if (reply.code != 250) return Stop{Outcome::failed, "SMTP send failed: DATA: " + reply_words(reply)};
        // QUIT, as smtplib's close: a failure to say it is no failure of the call.
        if (auto stop = send_text(conn_, "QUIT\r\n"); stop && stop->outcome != Outcome::failed) return stop;
        return std::nullopt;
    }

    // " Not delivered to: ..." for recipients the server refused while it took others, or empty.
    std::string not_delivered() const {
        std::string out;
        for (const std::string& r : not_taken_) out += (out.empty() ? " Not delivered to: " : ", ") + r;
        return out;
    }

private:
    static std::optional<Stop> failed(const Stop& stop) {
        if (stop.outcome != Outcome::failed) return stop;
        return Stop{Outcome::failed, "SMTP send failed: " + stop.why};
    }

    std::optional<Stop> exchange(const std::string& command, int want, Reply& reply, int also = 0) {
        if (auto stop = send_text(conn_, command + "\r\n")) return failed(*stop);
        auto read_line = [this](std::string& out) { return wire_.line(out); };
        if (auto stop = read_reply(read_line, reply)) return failed(*stop);
        if (reply.code != want && (also == 0 || reply.code != also)) {
            const std::string verb = command.substr(0, command.find_first_of(" :"));
            return Stop{Outcome::failed, "SMTP send failed: " + verb + ": " + reply_words(reply)};
        }
        return std::nullopt;
    }

    // smtplib's login: of CRAM-MD5, PLAIN and LOGIN, in that order, each the server offers, until one is accepted
    // (235, or 503: already authenticated); else the last refusal.
    std::optional<Stop> login(const Reply& ehlo) {
        if (!offers(ehlo, "AUTH")) return Stop{Outcome::failed, "SMTP send failed: SMTP AUTH extension not supported by server."};
        std::optional<Stop> last;
        bool tried = false;
        for (const char* mechanism : {"CRAM-MD5", "PLAIN", "LOGIN"}) {
            if (!offers(ehlo, "AUTH", mechanism)) continue;
            tried = true;
            Reply reply;
            std::optional<Stop> stop = std::string(mechanism) == "CRAM-MD5" ? cram_md5(reply)
                                       : std::string(mechanism) == "PLAIN" ? plain(reply)
                                                                           : login_mechanism(reply);
            if (stop) {
                if (stop->outcome != Outcome::failed || stop->why.rfind("SMTP send failed: AUTH ", 0) != 0) return stop;
                last = std::move(stop);
                continue;
            }
            return std::nullopt;
        }
        if (!tried) return Stop{Outcome::failed, "SMTP send failed: No suitable authentication method found."};
        return last;
    }

    // Sends a line built in a wiped buffer, then reads the reply.
    std::optional<Stop> say_secret(const vault::SecretBytes& line, Reply& reply) {
        if (auto stop = conn_.send(line.data(), line.size(), true)) return failed(*stop);
        auto read_line = [this](std::string& out) { return wire_.line(out); };
        if (auto stop = read_reply(read_line, reply)) return failed(*stop);
        return std::nullopt;
    }

    // "<head><base64 of secret>\r\n" in one wiped buffer.
    static vault::SecretBytes line_of(std::string_view head, const vault::SecretBytes& b64) {
        vault::SecretBytes line(head.size() + b64.size() + 2);
        std::memcpy(line.data(), head.data(), head.size());
        std::memcpy(line.data() + head.size(), b64.data(), b64.size());
        std::memcpy(line.data() + head.size() + b64.size(), "\r\n", 2);
        return line;
    }

    // An AUTH exchange's end: 235 or 503 accepted, any other code a refusal of this mechanism.
    std::optional<Stop> accepted(const char* mechanism, const Reply& reply) {
        if (reply.code == 235 || reply.code == 503) return std::nullopt;
        std::string why = std::string("SMTP send failed: AUTH ") + mechanism + ": " + reply_words(reply);
        conn_.scrub(why);
        return Stop{Outcome::failed, why};
    }

    // PLAIN: base64("\0address\0password") as the initial response.
    std::optional<Stop> plain(Reply& reply) {
        const vault::SecretBytes& password = conn_.secret();
        vault::SecretBytes raw(account_.address.size() + password.size() + 2);
        raw.data()[0] = 0;
        std::memcpy(raw.data() + 1, account_.address.data(), account_.address.size());
        raw.data()[1 + account_.address.size()] = 0;
        std::memcpy(raw.data() + 2 + account_.address.size(), password.data(), password.size());
        vault::SecretBytes b64 = base64_secret(raw.data(), raw.size());
        raw.clear();
        vault::SecretBytes line = line_of("AUTH PLAIN ", b64);
        conn_.also_scrub(std::move(b64));
        if (auto stop = say_secret(line, reply)) return stop;
        return accepted("PLAIN", reply);
    }

    // LOGIN: base64(address) as the initial response, base64(password) to each 334 (smtplib's auth_login).
    std::optional<Stop> login_mechanism(Reply& reply) {
        const std::string user = mime_b64(account_.address);
        if (auto stop = exchange_raw("AUTH LOGIN " + user, reply)) return stop;
        const vault::SecretBytes& password = conn_.secret();
        for (int round = 0; reply.code == 334 && round < 5; ++round) {
            vault::SecretBytes b64 = base64_secret(password.data(), password.size());
            const vault::SecretBytes line = line_of("", b64);
            if (auto stop = say_secret(line, reply)) return stop;
        }
        return accepted("LOGIN", reply);
    }

    // CRAM-MD5: no initial response; to each 334 challenge, base64(address + " " + hex(HMAC-MD5(password, challenge))).
    std::optional<Stop> cram_md5(Reply& reply) {
        const vault::SecretBytes& password = conn_.secret();
        for (std::size_t i = 0; i < password.size(); ++i) {
            // smtplib encodes the password as ASCII, or fails this mechanism; said before the exchange starts, so the
            // next mechanism's line is not taken for an answer to this one's challenge.
            if (password.data()[i] >= 0x80u) {
                return Stop{Outcome::failed, "SMTP send failed: AUTH CRAM-MD5: the credential is not ASCII"};
            }
        }
        if (auto stop = exchange_raw("AUTH CRAM-MD5", reply)) return stop;
        for (int round = 0; reply.code == 334 && round < 5; ++round) {
            const std::string challenge = mime_unb64(reply.lines.empty() ? std::string() : reply.lines.back());
            const std::string answer = mime_b64(account_.address + " " + hmac_md5_hex(password, challenge));
            if (auto stop = exchange_raw(answer, reply)) return stop;
        }
        return accepted("CRAM-MD5", reply);
    }

    // A line with nothing secret in it, and its reply, whatever its code.
    std::optional<Stop> exchange_raw(const std::string& line, Reply& reply) {
        if (auto stop = send_text(conn_, line + "\r\n")) return failed(*stop);
        auto read_line = [this](std::string& out) { return wire_.line(out); };
        if (auto stop = read_reply(read_line, reply)) return failed(*stop);
        return std::nullopt;
    }

    static std::string mime_b64(std::string_view s) {
        const vault::SecretBytes b = base64_secret(reinterpret_cast<const std::uint8_t*>(s.data()), s.size());
        return std::string(b.view_utf8());
    }

    static std::string mime_unb64(std::string_view s) {
        std::string out;
        std::uint32_t acc = 0;
        int bits = 0;
        for (const char c : s) {
            int v = -1;
            if (c >= 'A' && c <= 'Z') v = c - 'A';
            else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
            else if (c >= '0' && c <= '9') v = c - '0' + 52;
            else if (c == '+') v = 62;
            else if (c == '/') v = 63;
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

    const MailAccount& account_;
    std::optional<Credential> credential_;
    Connection conn_;
    Wire wire_;
    std::vector<std::string> not_taken_;
};

MailAnswer answer_ok(std::string text) {
    MailAnswer a;
    a.outcome = Outcome::ok;
    a.text = clean_multiline(mime::sanitize(text));
    if (a.text.empty()) a.text = "ok";  // v1 runMailCommand
    return a;
}

// Ends a session's connection and makes the answer.
template <typename Session>
MailAnswer end(Session& s, const std::optional<Stop>& stop, std::string text) {
    std::string error = stop ? stop->why : std::string();
    const Outcome outcome = stop ? stop->outcome : Outcome::ok;
    s.conn().finish(outcome, error, {&text});
    if (stop) {
        MailAnswer a;
        a.outcome = outcome;
        a.error = clean_one_line(error).substr(0, 400);  // v1 extractFailureLine
        return a;
    }
    return answer_ok(std::move(text));
}

bool valid_account(const MailAccount& a) {
    return !a.seat.empty() && valid_recipient(a.address) && valid_host(a.host) && a.imap_port != 0 &&
           a.smtp_port != 0 && a.secret_name.rfind("MOX_", 0) == 0 && a.secret_name.size() > 4 &&
           (a.tls || is_loopback(a.host));
}

std::string join(const std::vector<std::string>& v, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i) {
        if (i > 0) out += sep;
        out += v[i];
    }
    return out;
}

}  // namespace

bool validate_mail_request(const MailRequest& req, std::string& why) {
    why.clear();
    if (contains_mox_ref(req.folder) || contains_mox_ref(req.uid) || contains_mox_ref(req.subject)) {
        why = kMailCrossAiRefusal;
        return false;
    }
    for (const auto& addr : req.to) {
        if (contains_mox_ref(addr)) {
            why = kMailCrossAiRefusal;
            return false;
        }
    }
    const std::string folder = req.folder.empty() ? std::string("INBOX") : req.folder;
    if (folder.size() > kMaxMailFolderBytes || mime::has_header_break(folder)) {
        why = "folder must be 1 to 128 printable characters without line breaks.";
        return false;
    }
    auto check_to = [&]() {
        for (const auto& addr : req.to) {
            if (!valid_recipient(addr)) {
                why = "each recipient in to must be a valid email address without header breaks.";
                return false;
            }
        }
        return true;
    };
    if (req.action == "list") {
        if (!req.uid.empty() || !req.to.empty() || !req.subject.empty() || !req.body.empty()) {
            why = "list takes only action, optional folder, and optional limit (1..50).";
            return false;
        }
        if (req.limit < 1 || req.limit > 50) {
            why = "limit must be an integer from 1 to 50.";
            return false;
        }
        return true;
    }
    if (req.action == "read") {
        if (!req.to.empty() || !req.subject.empty() || !req.body.empty()) {
            why = "read takes only action, uid, and optional folder.";
            return false;
        }
        if (!valid_uid(req.uid)) {
            why = "read requires uid (1 to 20 digits).";
            return false;
        }
        return true;
    }
    if (req.action == "send") {
        if (!req.uid.empty()) {
            why = "send takes only action, to, subject, and body.";
            return false;
        }
        if (req.to.empty() || req.to.size() > kMaxMailRecipients) {
            why = "send requires 1 to 20 recipient email addresses in to.";
            return false;
        }
        if (!check_to()) return false;
        if (req.subject.empty() || req.subject.size() > kMaxMailSubjectBytes || mime::has_header_break(req.subject)) {
            why = "send requires subject (1 to 250 characters, no line breaks or control characters).";
            return false;
        }
        if (req.body.empty() || req.body.size() > kMaxMailBodyBytes || req.body.find('\0') != std::string::npos) {
            why = "send requires non-empty body (at most 64000 bytes, no NUL bytes).";
            return false;
        }
        return true;
    }
    if (req.action == "reply") {
        if (!valid_uid(req.uid)) {
            why = "reply requires uid (1 to 20 digits).";
            return false;
        }
        if (req.to.size() > kMaxMailRecipients) {
            why = "to may hold at most 20 recipient email addresses.";
            return false;
        }
        if (!check_to()) return false;
        if (!req.subject.empty() &&
            (req.subject.size() > kMaxMailSubjectBytes || mime::has_header_break(req.subject))) {
            why = "subject must be at most 250 characters without line breaks or control characters.";
            return false;
        }
        if (req.body.empty() || req.body.size() > kMaxMailBodyBytes || req.body.find('\0') != std::string::npos) {
            why = "reply requires non-empty body (at most 64000 bytes, no NUL bytes).";
            return false;
        }
        return true;
    }
    why = "Unknown action \"" + clean_one_line(req.action) + "\": use list, read, send, or reply.";
    return false;
}

MailClient::MailClient(TlsBackend& backend, SecretSource* secrets, ClockMsFn clock, MailEnv env)
    : backend_(backend), secrets_(secrets), clock_(std::move(clock)), env_(std::move(env)) {}

MailAnswer MailClient::run(const std::string& ai, const MailAccount& account, const MailRequest& req,
                           const std::atomic<bool>& cancel, engine::JobPause* pause) const {
    // One deadline for the whole call, as v1's one child had (both sessions of a reply share it).
    const std::uint64_t call_end = (clock_ ? clock_() : 0) + env_.timeout_ms;
    MailAnswer answer = run_sessions(ai, account, req, cancel, call_end, pause);
    if (answer.outcome == Outcome::timed_out) {
        answer.error = "Mox email call timed out after " + std::to_string(env_.timeout_ms / 1000) + " s.";
    }
    return answer;
}

MailAnswer MailClient::run_sessions(const std::string& ai, const MailAccount& account, const MailRequest& req_in,
                                    const std::atomic<bool>& cancel, std::uint64_t call_end,
                                    engine::JobPause* pause) const {
    RoomWait room(env_.room, account.seat, clock_, cancel, pause);
    AnswerRoom::Hold kept;  // for what a reply keeps of the message it answers
    auto left = [&]() -> std::uint64_t {
        const std::uint64_t now = clock_ ? clock_() : 0, end = call_end + room.waited_ms();
        return end > now ? end - now : 0;
    };
    MailRequest req = req_in;
    if (req.folder.empty()) req.folder = "INBOX";
    MailAnswer refused;
    refused.outcome = Outcome::refused;
    if (!validate_mail_request(req, refused.error)) return refused;
    if (ai.empty() || mime::has_header_break(ai) || !valid_account(account) || secrets_ == nullptr) {
        refused.error = "Invalid Mox mailbox credential resolution.";
        return refused;
    }

    if (req.action == "list") {
        ImapSession s(backend_, secrets_, clock_, observer_, cancel, account, env_.session_bytes, left(), room,
                      kMailCostPerByte);
        if (auto stop = s.begin(req.folder)) return end(s, stop, {});
        std::vector<Untagged> untagged;
        Tagged done;
        if (auto stop = s.imap().command("UID SEARCH ALL", untagged, done)) return end(s, stop, {});
        if (done.status != "OK") return end(s, Stop{Outcome::failed, "IMAP SEARCH failed"}, {});
        std::deque<std::string> uids;  // the last ones, as many as the list shows
        for (const Untagged& u : untagged) {
            if (u.text.rfind("* SEARCH", 0) != 0) continue;
            std::string_view rest = std::string_view(u.text).substr(8);
            while (!rest.empty()) {
                while (!rest.empty() && rest.front() == ' ') rest.remove_prefix(1);
                const std::size_t sp = rest.find(' ');
                const std::string_view tok = rest.substr(0, sp);
                if (valid_uid(tok)) uids.emplace_back(tok);
                if (uids.size() > static_cast<std::size_t>(req.limit)) uids.pop_front();
                if (sp == std::string_view::npos) break;
                rest.remove_prefix(sp);
            }
        }
        const std::size_t take = std::min(uids.size(), static_cast<std::size_t>(req.limit));
        std::vector<std::string> lines = {kMailBanner};
        std::size_t shown = 0;
        if (take == 0) lines.push_back("(no messages in " + mime::sanitize(req.folder) + ")");
        for (std::size_t i = 0; i < take; ++i) {
            const std::string& u = uids[uids.size() - 1 - i];
            if (auto stop = s.imap().command("UID FETCH " + u + " (FLAGS RFC822.HEADER)", untagged, done)) {
                return end(s, stop, {});
            }
            std::string meta, raw;
            if (done.status != "OK" || !fetch_bytes(untagged, meta, raw) || raw.empty()) continue;
            const mime::Message hdr = mime::parse(raw);
            const std::string subject = mime::has(hdr, "Subject") && !mime::get(hdr, "Subject").empty()
                                            ? mime::get(hdr, "Subject") : std::string("(no subject)");
            const std::string from = mime::get(hdr, "From").empty() ? std::string("unknown") : mime::get(hdr, "From");
            std::string line = "- uid=" + mime::sanitize(u) + (has_flag(meta, "\\Seen") ? "" : " *unread*") + " [" +
                            mime::clean_header_value(mime::get(hdr, "Date")) + "] from=" +
                            mime::clean_header_value(from) + " subject=" + mime::clean_header_value(subject);
            // The answer is cut at kMaxMailReplyBytes: no more is kept than it can show, in a copy of that size.
            if (shown < kMaxMailReplyBytes) lines.push_back(line.substr(0, kMaxMailReplyBytes - shown));
            shown += line.size();
        }
        if (auto stop = s.logout()) return end(s, stop, {});
        return end(s, std::nullopt, join(lines, "\n"));
    }

    if (req.action == "read") {
        ImapSession s(backend_, secrets_, clock_, observer_, cancel, account, env_.session_bytes, left(), room,
                      kMailCostPerByte);
        if (auto stop = s.begin(req.folder)) return end(s, stop, {});
        std::vector<Untagged> untagged;
        Tagged done;
        if (room.present()) {
            // v1 did not ask the size first. A server that does not say is read all the same.
            if (auto stop = s.imap().command("UID FETCH " + req.uid + " (RFC822.SIZE)", untagged, done)) {
                return end(s, stop, {});
            }
            if (const std::size_t size = fetched_size(untagged); size > 0) {
                if (auto stop = s.wire().ahead(size)) return end(s, stop, {});
            }
        }
        if (auto stop = s.imap().command("UID FETCH " + req.uid + " (FLAGS RFC822)", untagged, done)) {
            return end(s, stop, {});
        }
        if (done.status != "OK") return end(s, Stop{Outcome::failed, "Message uid=" + req.uid + " fetch failed"}, {});
        std::string meta, raw;
        if (!fetch_bytes(untagged, meta, raw) || raw.empty()) {
            return end(s, Stop{Outcome::failed, "Message uid=" + req.uid + " not found"}, {});
        }
        const mime::Message msg = mime::parse(raw);
        const mime::Body body = mime::extract_body(msg, &cancel);
        if (body.cancelled) return end(s, Stop{Outcome::cancelled, "cancelled"}, {});
        if (body.too_deep) {
            return end(s, Stop{Outcome::failed, "Message uid=" + req.uid + " nests its parts more than " +
                                                     std::to_string(mime::kMaxDepth) + " deep"},
                       {});
        }
        std::vector<std::string> lines = {kMailBanner, "UID: " + mime::sanitize(req.uid),
                                          "From: " + mime::clean_header_value(mime::get(msg, "From")),
                                          "To: " + mime::clean_header_value(mime::get(msg, "To"))};
        if (!mime::get(msg, "Reply-To").empty()) {
            lines.push_back("Reply-To: " + mime::clean_header_value(mime::get(msg, "Reply-To")));
        }
        if (!mime::get(msg, "Cc").empty()) lines.push_back("Cc: " + mime::clean_header_value(mime::get(msg, "Cc")));
        lines.push_back("Date: " + mime::clean_header_value(mime::get(msg, "Date")));
        const std::string subject = mime::get(msg, "Subject").empty() ? "(no subject)" : mime::get(msg, "Subject");
        lines.push_back("Subject: " + mime::clean_header_value(subject));
        if (!mime::get(msg, "Message-ID").empty()) {
            lines.push_back("Message-ID: " + mime::clean_header_value(mime::get(msg, "Message-ID")));
        }
        if (!body.attachments.empty()) lines.push_back("Attachments: " + join(body.attachments, ", "));
        lines.emplace_back();
        lines.push_back(body.text.empty() ? std::string("(empty body)") : body.text);
        if (auto stop = s.logout()) return end(s, stop, {});
        return end(s, std::nullopt, join(lines, "\n"));
    }

    // send and reply: the message, then SMTP.
    const std::string domain = account.address.substr(account.address.find('@') + 1);
    mime::Outgoing out;
    out.ai = ai;
    out.address = account.address;
    out.body = req.body;
    out.date = mime::rfc5322_date(env_.unix_seconds ? env_.unix_seconds() : 0);
    out.message_id = "<" + (env_.unique_token ? env_.unique_token() : std::string("nexus")) + "@" + domain + ">";
    std::string orig_id;

    if (req.action == "send") {
        out.to = req.to;
        out.subject = req.subject;
    } else {
        ImapSession s(backend_, secrets_, clock_, observer_, cancel, account, env_.session_bytes, left(), room,
                      kReplyCostPerByte);
        if (auto stop = s.begin(req.folder)) return end(s, stop, {});
        std::vector<Untagged> untagged;
        Tagged done;
        if (auto stop = s.imap().command("UID FETCH " + req.uid + " (RFC822.HEADER)", untagged, done)) {
            return end(s, stop, {});
        }
        if (done.status != "OK") return end(s, Stop{Outcome::failed, "Message uid=" + req.uid + " fetch failed"}, {});
        std::string meta, raw;
        if (!fetch_bytes(untagged, meta, raw) || raw.empty()) {
            return end(s, Stop{Outcome::failed, "Message uid=" + req.uid + " not found"}, {});
        }
        kept = s.wire().take_hold();
        if (auto stop = s.logout()) return end(s, stop, {});
        const MailAnswer imap_done = end(s, std::nullopt, {});
        if (imap_done.outcome != Outcome::ok) return imap_done;

        const mime::Message orig = mime::parse(raw);  // its headers are copies: the text itself is done with
        std::string().swap(raw);
        out.to = req.to;
        if (out.to.empty()) {
            const std::string reply_to = mime::get(orig, "Reply-To");
            // Split as it was written, never decoded first: an encoded display name may hold a comma and an address.
            for (const std::string& addr : mime::addresses(reply_to.empty() ? mime::get(orig, "From") : reply_to)) {
                if (valid_recipient(addr)) out.to.push_back(addr);  // what a reply goes to is checked as `to` is
            }
            if (out.to.empty()) {
                MailAnswer a;
                a.error = "Original message uid=" + req.uid + " has no valid Reply-To/From address.";
                return a;
            }
        }
        out.subject = req.subject;
        if (out.subject.empty()) {
            const std::string orig_subject = mime::clean_header_value(mime::get(orig, "Subject"));
            if (orig_subject.empty()) out.subject = "Re: (no subject)";
            else if (lower(orig_subject).rfind("re:", 0) == 0) out.subject = orig_subject;
            else out.subject = "Re: " + orig_subject;
        }
        orig_id = mime::clean_header_value(mime::get(orig, "Message-ID"));
        const std::string orig_refs = mime::clean_header_value(mime::get(orig, "References"));
        out.in_reply_to = orig_id;
        out.references = orig_refs.empty() ? orig_id : (orig_id.empty() ? orig_refs : orig_refs + " " + orig_id);
    }

    if (mime::has_header_break(out.subject)) {
        MailAnswer a;
        a.error = "Header fields cannot contain control characters.";
        return a;
    }
    for (const std::string& r : out.to) {
        if (mime::has_header_break(r)) {
            MailAnswer a;
            a.error = "Recipient addresses cannot contain control characters.";
            return a;
        }
    }
    const std::string message = mime::build_ai_message(out);
    SmtpSession s(backend_, secrets_, clock_, observer_, cancel, account, env_.session_bytes, left());
    if (auto stop = s.submit(out.to, message)) return end(s, stop, {});
    const std::string from = mime::ai_from(ai, account.address);
    if (req.action == "send") {
        return end(s, std::nullopt,
                   "Sent email from " + from + " to " + join(out.to, ", ") + " (Message-ID: " + out.message_id + ")" +
                       s.not_delivered());
    }
    return end(s, std::nullopt,
               "Replied from " + from + " to " + join(out.to, ", ") + " (In-Reply-To: " +
                   (orig_id.empty() ? std::string("none") : orig_id) + ", Message-ID: " + out.message_id + ")" +
                   s.not_delivered());
}

engine::AsyncJobSpec make_mail_job(std::shared_ptr<const MailClient> client, std::string ai, MailAccount account,
                                   MailRequest req,
                                   JobOwner owner, std::uint64_t started_at_ms,
                                   std::function<void(MailAnswer)> on_answer) {
    struct Job {
        std::string ai;
        MailAccount account;
        MailRequest req;
        MailAnswer answer;
    };
    auto job = std::make_shared<Job>(Job{std::move(ai), std::move(account), std::move(req), {}});
    auto answer = std::make_shared<std::function<void(MailAnswer)>>(std::move(on_answer));
    const std::string tool = owner.tool_name;
    const std::uint64_t timeout_ms = client->timeout_ms();

    engine::AsyncJobSpec spec;
    spec.ai_name = std::move(owner.ai_name);
    spec.session_id = std::move(owner.session_id);
    spec.conn = owner.conn;
    spec.tool_name = std::move(owner.tool_name);
    spec.started_at_ms = started_at_ms;
    spec.deadline_ms = started_at_ms + timeout_ms;
    const auto pause = std::make_shared<engine::JobPause>();
    spec.pause = pause;
    spec.work = [client, job, pause](const std::atomic<bool>& cancel) {
        job->answer = client->run(job->ai, job->account, job->req, cancel, pause.get());
        return std::string("ok");
    };
    spec.holds_descriptor = true;  // its socket, for as long as it runs
    spec.on_reply = [job, answer](std::string kind) {
        if (kind == "ok") {
            (*answer)(std::move(job->answer));
            return;
        }
        MailAnswer ended;
        ended.outcome = kind.rfind("TIMEOUT", 0) == 0 ? Outcome::timed_out
                        : (kind.rfind("CANCELLED", 0) == 0 || kind.rfind("STOPPED", 0) == 0) ? Outcome::cancelled
                                                                                             : Outcome::failed;
        ended.error = std::move(kind);
        (*answer)(std::move(ended));
    };
    const std::string timeout_words = " timed out after " + std::to_string(timeout_ms) + " ms";
    spec.make_timeout_reply = [tool, timeout_words]() { return "TIMEOUT: " + tool + timeout_words; };
    spec.make_cancel_reply = [tool]() { return "CANCELLED: " + tool + " was cancelled"; };
    spec.make_stop_reply = [tool]() { return "STOPPED: the AI stopped while " + tool + " ran"; };
    spec.make_error_reply = [tool](const std::string& err) { return "ERROR: " + tool + " failed: " + err; };
    return spec;
}

}  // namespace nexus::app::outbound
