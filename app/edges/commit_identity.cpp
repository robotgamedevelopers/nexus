#include "edges/commit_identity.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <set>
#include <sstream>
#include <system_error>
#if !defined(_WIN32)
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::edges {

namespace {

// ---- SHA-1 (FIPS 180-4), for checking that an object's bytes hash back to the name it was read under ----

std::uint32_t rol(std::uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

void sha1_block(std::array<std::uint32_t, 5>& h, const unsigned char* p) {
    std::uint32_t w[80];
    for (int i = 0; i < 16; ++i) {
        w[i] = (static_cast<std::uint32_t>(p[4 * i]) << 24) | (static_cast<std::uint32_t>(p[4 * i + 1]) << 16) |
               (static_cast<std::uint32_t>(p[4 * i + 2]) << 8) | static_cast<std::uint32_t>(p[4 * i + 3]);
    }
    for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; ++i) {
        std::uint32_t f = 0;
        std::uint32_t k = 0;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        const std::uint32_t t = rol(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rol(b, 30);
        b = a;
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

bool is_lower_hex40(const std::string& s) {
    if (s.size() != 40) return false;
    for (char ch : s) {
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
    }
    return true;
}

Status refuse(const std::string& why) { return Status{Code::invalid, 0, "commit identity: " + why}; }

bool all_digits(std::string_view s) {
    if (s.empty()) return false;
    for (char ch : s) {
        if (ch < '0' || ch > '9') return false;
    }
    return true;
}

bool has_control(std::string_view s) {
    for (char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

std::string lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

// git's isspace (SP, HT, LF, VT, FF, CR).
// git's isspace: GIT_SPACE in git's sane_ctype table (ctype.c, git 2.53.0) is HT, LF, CR and SP only; VT and FF are
// not spaces to git. trailer.c uses it to join continuations (line 1010), to unfold (968) and to trim (strbuf_trim).
bool is_git_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }

// A message line continues the trailer before it when its first byte is a git space (trailer.c:1010,
// `isspace((*ptr)->buf[0])`); a line cannot start with LF, so that is SP, HT or CR.
bool is_continuation(std::string_view line) { return !line.empty() && is_git_space(line[0]); }

// GitHub's noreply addresses: "login@users.noreply.github.com" and "<id>+login@users.noreply.github.com" are one
// account. Given an address in match form, the login when it is one of these, else empty.
constexpr std::string_view kNoreply = "@users.noreply.github.com";
std::string noreply_login(std::string_view a) {
    if (a.size() <= kNoreply.size() || a.substr(a.size() - kNoreply.size()) != kNoreply) return {};
    std::string_view local = a.substr(0, a.size() - kNoreply.size());
    const std::size_t plus = local.find('+');
    if (plus != std::string_view::npos) {
        bool digits = plus > 0;
        for (std::size_t i = 0; i < plus; ++i) digits = digits && local[i] >= '0' && local[i] <= '9';
        if (digits) local.remove_prefix(plus + 1);
    }
    if (local.empty() || local.find('+') != std::string_view::npos) return {};
    return std::string(local);
}

// The numeric id of "<id>+login@users.noreply.github.com" (in match form), else empty. GitHub ties this form to the
// account by its id: it stays credited to that account whatever login it names, before or after a rename.
std::string noreply_id(std::string_view a) {
    if (a.size() <= kNoreply.size() || a.substr(a.size() - kNoreply.size()) != kNoreply) return {};
    const std::string_view local = a.substr(0, a.size() - kNoreply.size());
    const std::size_t plus = local.find('+');
    if (plus == std::string_view::npos || plus == 0 || plus + 1 == local.size()) return {};
    for (std::size_t i = 0; i < plus; ++i) {
        if (local[i] < '0' || local[i] > '9') return {};
    }
    // One number, however it is written: leading zeros go (an id of all zeros is "0"), so "012345678+x" is id
    // 12345678 as author, as committer and in a Co-authored-by alike.
    std::string_view digits = local.substr(0, plus);
    while (digits.size() > 1 && digits.front() == '0') digits.remove_prefix(1);
    return std::string(digits);
}

// True when v (match form) holds "<id>+<anything>@users.noreply.github.com" for this id (id without leading zeros, as
// noreply_id gives it), the digits before the '+' read the way noreply_id reads them: leading zeros dropped. Any digits
// before the id also match ("912345678+" holds "12345678+"): over-matching only refuses more.
bool contains_noreply_id(const std::string& v, const std::string& id) {
    for (std::size_t plus = v.find('+'); plus != std::string::npos; plus = v.find('+', plus + 1)) {
        std::size_t start = plus;
        while (start > 0 && v[start - 1] >= '0' && v[start - 1] <= '9') --start;
        if (start == plus) continue;
        std::string_view digits(v.data() + start, plus - start);
        while (digits.size() > 1 && digits.front() == '0') digits.remove_prefix(1);
        const bool same = digits == id ||
                          (digits.size() > id.size() && digits.substr(digits.size() - id.size()) == id);
        if (same && v.find(kNoreply, plus + 2) != std::string::npos) return true;
    }
    return false;
}

std::string_view trim_git_space(std::string_view s) {
    while (!s.empty() && is_git_space(s.front())) s.remove_prefix(1);
    while (!s.empty() && is_git_space(s.back())) s.remove_suffix(1);
    return s;
}

// A message line is a Co-authored-by line when, after leading blanks, it is "Co-authored-by" (any case), optional
// blanks, then ':'. value is what follows the ':'. (The caller first decides whether the line continues a previous one.)
bool co_author_value(std::string_view line, std::string_view& value) {
    std::string_view t = line;  // trailing blanks stay: git keeps them when it joins a continuation
    while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.remove_prefix(1);
    static constexpr std::string_view key = "co-authored-by";
    if (t.size() < key.size() || lower(t.substr(0, key.size())) != key) return false;
    t.remove_prefix(key.size());
    while (!t.empty() && (t.front() == ' ' || t.front() == '\t')) t.remove_prefix(1);
    if (t.empty() || t.front() != ':') return false;
    t.remove_prefix(1);
    value = t;
    return true;
}

// `Name <email>` and nothing else: exactly one '<' and one '>', the '>' last, the email non-empty with no whitespace
// or control byte, the name (trimmed, may be empty, as fsck --strict allows) with no control byte.
void parse_co_author(CoAuthorTrailer& t) {
    const std::string& v = t.raw;
    const std::size_t lt = v.find('<');
    const std::size_t gt = v.find('>');
    const bool one_pair = lt != std::string::npos && gt != std::string::npos && lt < gt &&
                          v.find('<', lt + 1) == std::string::npos && v.find('>', gt + 1) == std::string::npos &&
                          gt + 1 == v.size();
    if (!one_pair) return;
    const std::string_view name = trim_git_space(std::string_view(v).substr(0, lt));
    const std::string_view email = std::string_view(v).substr(lt + 1, gt - lt - 1);
    if (email.empty() || has_control(name) || has_control(email)) return;
    for (char c : email) {
        if (is_git_space(c)) return;
    }
    t.name.assign(name);
    t.email.assign(email);
    t.well_formed = true;
}

}  // namespace

std::string sha1_hex(std::string_view bytes) {
    std::array<std::uint32_t, 5> h = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    const auto* p = reinterpret_cast<const unsigned char*>(bytes.data());
    const std::size_t n = bytes.size();
    std::size_t i = 0;
    for (; i + 64 <= n; i += 64) sha1_block(h, p + i);
    unsigned char tail[128] = {};
    const std::size_t rem = n - i;
    if (rem > 0) std::memcpy(tail, p + i, rem);
    tail[rem] = 0x80;
    const std::size_t tail_len = (rem + 1 + 8 <= 64) ? 64 : 128;
    const std::uint64_t bits = static_cast<std::uint64_t>(n) * 8u;
    for (int k = 0; k < 8; ++k) tail[tail_len - 1 - static_cast<std::size_t>(k)] = static_cast<unsigned char>(bits >> (8 * k));
    sha1_block(h, tail);
    if (tail_len == 128) sha1_block(h, tail + 64);
    static const char* const hex = "0123456789abcdef";
    std::string out;
    out.reserve(40);
    for (std::uint32_t v : h) {
        for (int s = 28; s >= 0; s -= 4) out.push_back(hex[(v >> s) & 0xF]);
    }
    return out;
}

Status parse_git_ident(std::string_view v, GitIdent& out) {
    out = GitIdent{};
    const std::size_t lt = v.find('<');
    if (lt == std::string_view::npos) return refuse("ident has no '<'");
    const std::size_t gt = v.find('>', lt);
    if (gt == std::string_view::npos) return refuse("ident has no '>'");
    if (v.find('<', lt + 1) != std::string_view::npos || v.find('>', gt + 1) != std::string_view::npos ||
        v.substr(0, lt).find('>') != std::string_view::npos) {
        return refuse("ident has more than one '<' or '>'");
    }
    if (lt == 0 || v[lt - 1] != ' ') return refuse("ident has no space before '<'");
    const std::string_view name = v.substr(0, lt - 1);
    const std::string_view email = v.substr(lt + 1, gt - lt - 1);
    if (has_control(name) || has_control(email)) return refuse("ident has a control byte");
    std::string_view rest = v.substr(gt + 1);
    if (rest.size() < 2 || rest[0] != ' ') return refuse("ident has no date");
    rest.remove_prefix(1);
    const std::size_t sp = rest.find(' ');
    if (sp == std::string_view::npos) return refuse("ident has no timezone");
    const std::string_view secs = rest.substr(0, sp);
    const std::string_view tz = rest.substr(sp + 1);
    if (!all_digits(secs) || secs.size() > 18 || (secs.size() > 1 && secs[0] == '0')) {
        return refuse("ident date is not a plain decimal");
    }
    if (tz.size() != 5 || (tz[0] != '+' && tz[0] != '-') || !all_digits(tz.substr(1))) {
        return refuse("ident timezone is not +hhmm or -hhmm");
    }
    out.name.assign(name);
    out.email.assign(email);
    out.when = 0;
    for (char ch : secs) out.when = out.when * 10 + (ch - '0');
    out.tz.assign(tz);
    return Status{};
}

Status parse_commit_object(const std::string& sha, std::string_view body, CommitIdentity& out) {
    out = CommitIdentity{};
    if (!is_lower_hex40(sha)) return refuse("requested name is not 40 lower-case hex");
    std::string framed = "commit " + std::to_string(body.size());
    framed.push_back('\0');
    framed.append(body.data(), body.size());
    if (sha1_hex(framed) != sha) return refuse("object bytes do not hash to " + sha);
    if (body.find('\0') != std::string_view::npos) return refuse(sha + " contains a NUL byte");

    const std::size_t blank = body.find("\n\n");
    const std::string_view header = blank == std::string_view::npos ? body : body.substr(0, blank + 1);
    const std::string_view message = blank == std::string_view::npos ? std::string_view{} : body.substr(blank + 2);
    if (header.empty() || header.back() != '\n') return refuse(sha + " header is not newline-terminated");

    enum class Stage { tree, parents, author, committer, rest };
    Stage stage = Stage::tree;
    int authors = 0;
    int committers = 0;
    int encodings = 0;
    std::size_t at = 0;
    while (at < header.size()) {
        const std::size_t nl = header.find('\n', at);
        const std::string_view line = header.substr(at, nl - at);
        at = nl + 1;
        if (line.empty()) return refuse(sha + " has an empty header line");
        if (line[0] == ' ') {
            if (stage == Stage::tree) return refuse(sha + " starts with a continuation line");
            continue;  // continuation of a multi-line header (gpgsig, mergetag)
        }
        const std::size_t sp = line.find(' ');
        if (sp == std::string_view::npos || sp == 0) return refuse(sha + " has a header line without a key");
        const std::string_view key = line.substr(0, sp);
        const std::string_view value = line.substr(sp + 1);
        if (key == "author") ++authors;
        if (key == "committer") ++committers;
        switch (stage) {
            case Stage::tree:
                if (key != "tree" || !is_lower_hex40(std::string(value))) return refuse(sha + " does not start with tree");
                stage = Stage::parents;
                continue;
            case Stage::parents:
                if (key == "parent") {
                    if (!is_lower_hex40(std::string(value))) return refuse(sha + " has a malformed parent");
                    continue;
                }
                stage = Stage::author;
                [[fallthrough]];
            case Stage::author:
                if (key != "author") return refuse(sha + " has no author line after its parents");
                if (Status s = parse_git_ident(value, out.author); !s.ok()) return refuse(sha + " author: " + s.what);
                stage = Stage::committer;
                continue;
            case Stage::committer:
                if (key != "committer") return refuse(sha + " has no committer line after its author");
                if (Status s = parse_git_ident(value, out.committer); !s.ok()) {
                    return refuse(sha + " committer: " + s.what);
                }
                stage = Stage::rest;
                continue;
            case Stage::rest:
                if (key == "tree" || key == "parent") return refuse(sha + " has a late " + std::string(key));
                if (key == "encoding") {
                    ++encodings;
                    const std::string enc = lower(value);
                    if (enc != "utf-8" && enc != "utf8") return refuse(sha + " has encoding " + std::string(value));
                }
                continue;
        }
    }
    if (authors != 1) return refuse(sha + " has " + std::to_string(authors) + " author lines");
    if (committers != 1) return refuse(sha + " has " + std::to_string(committers) + " committer lines");
    if (encodings > 1) return refuse(sha + " has more than one encoding header");
    if (stage != Stage::rest) return refuse(sha + " header is incomplete");

    // Co-authored-by lines: every line of the message, not only git's last trailer paragraph (over-matching is safe
    // for a guard). A line that starts with SP, HT or CR continues the Co-authored-by line before it (trailer.c:1010)
    // and is joined the way git's unfold_value joins it (trailer.c:957-980): each newline and all git whitespace after
    // it become one space, and the whole value is trimmed. So "Co-authored-by: Glenn\n <glenn@x>" and
    // "Co-authored-by:\n\rGlenn <glenn@x>" are "Glenn <glenn@x>", as git reports them.
    std::vector<std::string_view> lines;
    for (std::size_t m = 0; m < message.size();) {
        std::size_t nl = message.find('\n', m);
        if (nl == std::string_view::npos) nl = message.size();
        lines.push_back(message.substr(m, nl - m));
        m = nl + 1;
    }
    for (std::size_t i = 0; i < lines.size(); ++i) {
        std::string_view first;
        if (!co_author_value(lines[i], first)) continue;
        std::string folded(first);
        while (i + 1 < lines.size() && is_continuation(lines[i + 1])) {
            ++i;
            folded.push_back('\n');
            folded.append(lines[i]);
        }
        // git's unfold_value: a newline and every whitespace byte after it (further newlines included) become one
        // space; then the value is trimmed.
        std::string joined;
        for (std::size_t k = 0; k < folded.size();) {
            const char c = folded[k++];
            if (c == '\n') {
                while (k < folded.size() && is_git_space(folded[k])) ++k;
                joined.push_back(' ');
            } else {
                joined.push_back(c);
            }
        }
        CoAuthorTrailer t;
        t.raw.assign(trim_git_space(joined));
        parse_co_author(t);
        out.co_authors.push_back(std::move(t));
    }
    out.sha = sha;
    return Status{};
}

Status parse_cat_file_batch(const std::vector<std::string>& shas, std::string_view stream,
                            std::vector<CommitIdentity>& out) {
    out.clear();
    std::size_t at = 0;
    for (const std::string& want : shas) {
        const std::size_t nl = stream.find('\n', at);
        if (nl == std::string_view::npos) return refuse("cat-file answer ends before " + want);
        const std::string_view line = stream.substr(at, nl - at);
        const std::size_t s1 = line.find(' ');
        const std::size_t s2 = s1 == std::string_view::npos ? s1 : line.find(' ', s1 + 1);
        if (s1 == std::string_view::npos || s2 == std::string_view::npos ||
            line.find(' ', s2 + 1) != std::string_view::npos) {
            return refuse("cat-file did not return " + want + ": " + std::string(line.substr(0, 120)));
        }
        if (line.substr(0, s1) != want) return refuse("cat-file answered " + std::string(line.substr(0, s1)) + " for " + want);
        const std::string_view type = line.substr(s1 + 1, s2 - s1 - 1);
        if (type != "commit") return refuse(want + " is a " + std::string(type) + ", not a commit");
        const std::string_view size_s = line.substr(s2 + 1);
        if (!all_digits(size_s) || size_s.size() > 15) return refuse(want + " has a malformed size");
        std::size_t size = 0;
        for (char ch : size_s) size = size * 10 + static_cast<std::size_t>(ch - '0');
        const std::size_t body_at = nl + 1;
        if (stream.size() < body_at || stream.size() - body_at < size + 1 || stream[body_at + size] != '\n') {
            return refuse(want + " is cut short in the cat-file answer");
        }
        CommitIdentity ci;
        Status ps = parse_commit_object(want, stream.substr(body_at, size), ci);
        if (!ps.ok()) return ps;
        out.push_back(std::move(ci));
        at = body_at + size + 1;
    }
    if (at != stream.size()) return refuse("cat-file answered more than was asked");
    return Status{};
}

namespace {

constexpr std::size_t kMaxGitAnswerBytes = 64u * 1024u * 1024u;

bool has_dotdot_segment(std::string_view path) {
    std::size_t i = 0;
    while (i < path.size()) {
        std::size_t j = path.find_first_of("/\\", i);
        if (j == std::string_view::npos) j = path.size();
        if (j - i == 2 && path[i] == '.' && path[i + 1] == '.') return true;
        i = j + 1;
    }
    return false;
}

Status write_scratch_file(const std::string& path, std::string_view bytes) {
#if !defined(_WIN32)
    int fd = -1;
    while ((fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0600)) < 0 &&
           errno == EINTR) {}
    if (fd < 0) return Status{Code::os, errno, "commit identity: cannot create scratch request file"};
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        const int err = errno;
        ::close(fd);
        (void)::unlink(path.c_str());
        return Status{Code::os, err, "commit identity: scratch request path is not a regular file"};
    }
    std::size_t off = 0;
    while (off < bytes.size()) {
        const ssize_t n = ::write(fd, bytes.data() + off, bytes.size() - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            ::close(fd);
            (void)::unlink(path.c_str());
            return Status{Code::os, err, "commit identity: cannot write the request file"};
        }
        if (n == 0) {
            ::close(fd);
            (void)::unlink(path.c_str());
            return Status{Code::os, EIO, "commit identity: zero-byte write on request file"};
        }
        off += static_cast<std::size_t>(n);
    }
    if (::close(fd) != 0 && errno != EINTR) {
        const int err = errno;
        (void)::unlink(path.c_str());
        return Status{Code::os, err, "commit identity: close failed on request file"};
    }
    return Status{};
#else
    std::ofstream in(path, std::ios::binary | std::ios::trunc);
    in.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!in) return Status{Code::os, 0, "commit identity: cannot write the request file"};
    return Status{};
#endif
}

Status read_answer_file_bounded(const std::string& out_path, const std::string& op, std::string& out_bytes) {
    out_bytes.clear();
#if !defined(_WIN32)
    int fd = -1;
    while ((fd = ::open(out_path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)) < 0 && errno == EINTR) {}
    if (fd < 0) return Status{Code::os, errno, "commit identity: no answer file from git " + op};
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        const int err = errno;
        ::close(fd);
        return Status{Code::os, err, "commit identity: answer path from git " + op + " is not a regular file"};
    }
    if (st.st_size < 0 || static_cast<std::uint64_t>(st.st_size) > kMaxGitAnswerBytes) {
        ::close(fd);
        return Status{Code::os, 0, "commit identity: answer from git " + op + " exceeds maximum size"};
    }
    out_bytes.reserve(static_cast<std::size_t>(st.st_size));
    char buf[65536];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) continue;
            const int err = errno;
            ::close(fd);
            out_bytes.clear();
            return Status{Code::os, err, "commit identity: cannot read the answer of git " + op};
        }
        if (n == 0) break;
        if (static_cast<std::size_t>(n) > kMaxGitAnswerBytes - out_bytes.size()) {
            ::close(fd);
            out_bytes.clear();
            return Status{Code::os, 0, "commit identity: answer from git " + op + " exceeds maximum size"};
        }
        out_bytes.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return Status{};
#else
    std::ifstream f(out_path, std::ios::binary);
    if (!f) return Status{Code::os, 0, "commit identity: no answer file from git " + op};
    char buf[65536];
    while (f) {
        f.read(buf, sizeof buf);
        const std::streamsize got = f.gcount();
        if (got > 0) {
            if (static_cast<std::size_t>(got) > kMaxGitAnswerBytes - out_bytes.size()) {
                out_bytes.clear();
                return Status{Code::os, 0, "commit identity: answer from git " + op + " exceeds maximum size"};
            }
            out_bytes.append(buf, static_cast<std::size_t>(got));
        }
    }
    if (f.bad()) return Status{Code::os, 0, "commit identity: cannot read the answer of git " + op};
    return Status{};
#endif
}

// Runs `git --git-dir=<store> <args>` with stdin from in_path (or /dev/null) and stdout into out_path, through the
// job manager and its wall; stdout never enters the job's log ring. Returns the file's bytes.
Status run_git_to_file(const CommitIdentityRunner& r, const std::string& store_dir, const std::string& op,
                       const std::vector<std::string>& args, const std::string& in_path, const std::string& out_path,
                       std::string& out_bytes) {
    out_bytes.clear();
    if (r.jobs == nullptr || r.clock == nullptr) return refuse("runner has no job manager");
    if (!is_absolute_executable_path(r.git_path) || !is_absolute_executable_path(r.shell_path)) {
        return refuse("git and shell must be exact absolute paths");
    }
    // Positional parameters only: no path or argument is ever parsed by the shell.
    static const std::string script =
        "g=$1; d=$2; i=$3; o=$4; shift 4; "
        "exec \"$g\" --git-dir=\"$d\" --no-replace-objects -c core.commitGraph=false \"$@\" <\"$i\" >\"$o\"";
    std::vector<std::string> argv = {r.shell_path, "-c", script, "nexus-commit-identity", r.git_path, store_dir,
                                     in_path.empty() ? std::string("/dev/null") : in_path, out_path};
    for (const std::string& a : args) argv.push_back(a);
    WallSpec wall = r.wall;
    wall.rw_paths.push_back(store_dir);
    CommandResult cr;
    Status rs = run_walled_command(*r.jobs, *r.clock, r.principal, "git-identity-" + op, r.session_id, argv, store_dir,
                                   wall, r.env, r.deadline_seconds, nullptr, cr);
    if (!rs.ok()) return rs;
    if (cr.timed_out || cr.signaled || cr.exit_code != 0) {
        return Status{Code::os, cr.exit_code, "commit identity: git " + op + " failed: " + cr.output};
    }
    return read_answer_file_bounded(out_path, op, out_bytes);
}

class ScratchFiles {
public:
    explicit ScratchFiles(const std::string& dir) {
        std::random_device rd;
        std::ostringstream n;
        n << dir << "/nexus-identity-" << std::hex << rd() << rd();
        base_ = n.str();
    }
    ~ScratchFiles() {
        std::error_code ec;
        for (const char* s : {".in", ".out", ".list", ".count", ".capture"}) std::filesystem::remove(base_ + s, ec);
    }
    std::string path(const char* suffix) const { return base_ + suffix; }

private:
    std::string base_;
};

Status check_store(const std::string& store_dir) {
    std::error_code ec;
    if (!is_absolute_executable_path(store_dir) || has_dotdot_segment(store_dir) ||
        std::filesystem::is_symlink(store_dir, ec) || ec || !std::filesystem::is_directory(store_dir, ec) || ec) {
        return refuse("store must be an existing non-symlink absolute directory without '..'");
    }
    return Status{};
}

}  // namespace

std::string identity_match_form(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u == 0x7f) continue;  // every ASCII blank and control byte, git's spaces and the rest
        out.push_back(static_cast<char>(std::tolower(u)));
    }
    return out;
}

bool names_guarded_address(const CommitIdentity& id, const std::vector<std::string>& guarded, std::string& out_guarded,
                           std::string& out_role) {
    out_guarded.clear();
    out_role.clear();
    const std::string ae = identity_match_form(id.author.email);
    const std::string ce = identity_match_form(id.committer.email);
    std::vector<std::string> values;
    for (const CoAuthorTrailer& t : id.co_authors) values.push_back(identity_match_form(t.raw));
    for (const std::string& raw_g : guarded) {
        const std::string g = identity_match_form(raw_g);
        if (g.empty()) continue;
        // A noreply entry, with or without its "<id>+", stands for the login: it matches both forms, any id.
        const std::string login = noreply_login(g);
        const std::string id = noreply_id(g);
        const std::string bare = login.empty() ? g : login + std::string(kNoreply);
        auto equal = [&](const std::string& e) {
            return e == g || (!login.empty() && noreply_login(e) == login) || (!id.empty() && noreply_id(e) == id);
        };
        const char* role = nullptr;
        if (equal(ae)) {
            role = "author";
        } else if (equal(ce)) {
            role = "committer";
        } else {
            for (const std::string& v : values) {
                // "login@users.noreply.github.com" is inside "<id>+login@users.noreply.github.com" too.
                if (v.find(g) != std::string::npos || v.find(bare) != std::string::npos ||
                    (!id.empty() && contains_noreply_id(v, id))) {
                    role = "co-author";
                    break;
                }
            }
        }
        if (role != nullptr) {
            out_guarded = g;
            out_role = role;
            return true;
        }
    }
    return false;
}

Status run_git_capture(const CommitIdentityRunner& runner, const std::string& store_dir, const std::string& op,
                       const std::vector<std::string>& args, std::string& out_bytes, const std::string& stdin_bytes) {
    out_bytes.clear();
    if (Status cs = check_store(store_dir); !cs.ok()) return cs;
    ScratchFiles files(store_dir);
    std::string in_path;
    if (!stdin_bytes.empty()) {
        in_path = files.path(".in");
        if (Status ws = write_scratch_file(in_path, stdin_bytes); !ws.ok()) return ws;
    }
    return run_git_to_file(runner, store_dir, op, args, in_path, files.path(".capture"), out_bytes);
}

Status read_commit_identities(const CommitIdentityRunner& runner, const std::string& store_dir,
                              const std::vector<std::string>& shas, std::vector<CommitIdentity>& out) {
    out.clear();
    if (Status cs = check_store(store_dir); !cs.ok()) return cs;
    std::set<std::string> unique;
    for (const std::string& s : shas) {
        if (!is_lower_hex40(s)) return refuse("requested name is not 40 lower-case hex: " + s.substr(0, 64));
        if (!unique.insert(s).second) return refuse("requested " + s + " twice");
    }
    if (shas.empty()) return Status{};
    ScratchFiles files(store_dir);
    {
        std::string req_bytes;
        req_bytes.reserve(shas.size() * 41u);
        for (const std::string& s : shas) {
            req_bytes.append(s);
            req_bytes.push_back('\n');
        }
        if (Status ws = write_scratch_file(files.path(".in"), req_bytes); !ws.ok()) return ws;
    }
    std::string stream;
    Status rs = run_git_to_file(runner, store_dir, "cat-file", {"cat-file", "--batch"}, files.path(".in"),
                                files.path(".out"), stream);
    if (!rs.ok()) return rs;
    Status ps = parse_cat_file_batch(shas, stream, out);
    if (!ps.ok()) {
        out.clear();
        return ps;
    }
    if (out.size() != shas.size()) {
        out.clear();
        return refuse("read " + std::to_string(out.size()) + " identities for " + std::to_string(shas.size()));
    }
    return Status{};
}

Status list_commit_identities(const CommitIdentityRunner& runner, const std::string& store_dir,
                              const std::vector<std::string>& revs, std::vector<CommitIdentity>& out) {
    out.clear();
    if (Status cs = check_store(store_dir); !cs.ok()) return cs;
    if (revs.empty()) return refuse("no revisions");
    for (const std::string& r : revs) {
        if (r != "--not" && !is_lower_hex40(r)) return refuse("revision is neither 40-hex nor --not");
    }
    if (revs.front() == "--not") return refuse("no positive revision");
    ScratchFiles files(store_dir);

    std::vector<std::string> count_args = {"rev-list", "--count"};
    count_args.insert(count_args.end(), revs.begin(), revs.end());
    std::string count_out;
    Status cs = run_git_to_file(runner, store_dir, "rev-list-count", count_args, {}, files.path(".count"), count_out);
    if (!cs.ok()) return cs;
    while (!count_out.empty() && count_out.back() == '\n') count_out.pop_back();
    if (!all_digits(count_out) || count_out.size() > 12) return refuse("rev-list --count gave no count");
    std::size_t want = 0;
    for (char ch : count_out) want = want * 10 + static_cast<std::size_t>(ch - '0');

    std::vector<std::string> list_args = {"rev-list"};
    list_args.insert(list_args.end(), revs.begin(), revs.end());
    std::string listing;
    Status ls = run_git_to_file(runner, store_dir, "rev-list", list_args, {}, files.path(".list"), listing);
    if (!ls.ok()) return ls;
    std::vector<std::string> shas;
    std::size_t at = 0;
    while (at < listing.size()) {
        const std::size_t nl = listing.find('\n', at);
        if (nl == std::string::npos) return refuse("rev-list output is not newline-terminated");
        std::string line = listing.substr(at, nl - at);
        if (!is_lower_hex40(line)) return refuse("rev-list printed a line that is not a SHA");
        shas.push_back(std::move(line));
        at = nl + 1;
    }
    if (shas.size() != want) {
        return refuse("rev-list listed " + std::to_string(shas.size()) + " commits, --count says " +
                      std::to_string(want));
    }
    Status rs = read_commit_identities(runner, store_dir, shas, out);
    if (!rs.ok()) return rs;
    if (out.size() != want) {
        out.clear();
        return refuse("read " + std::to_string(out.size()) + " identities, --count says " + std::to_string(want));
    }
    return Status{};
}

}  // namespace nexus::app::edges
