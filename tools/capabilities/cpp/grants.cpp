#include "capabilities.h"
#include "utf8_unicode.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace nexus::capabilities {

namespace {

class UniqueFd {
public:
    explicit UniqueFd(int fd = -1) : fd_(fd) {}
    ~UniqueFd() {
        if (fd_ >= 0) {
            ::close(fd_);
        }
    }
    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    int get() const { return fd_; }

private:
    int fd_;
};

bool is_ascii_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

void append_hex(std::uint32_t v, int digits, std::string& out) {
    static const char kHex[] = "0123456789abcdef";
    for (int shift = (digits - 1) * 4; shift >= 0; shift -= 4) {
        out.push_back(kHex[(v >> static_cast<unsigned>(shift)) & 0x0Fu]);
    }
}

// Exact match with Go fmt.Sprintf("%q", s) (strconv.Quote).
std::string go_quote_string(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    std::size_t pos = 0;
    while (pos < s.size()) {
        const std::size_t start = pos;
        std::uint32_t cp = 0;
        bool valid = false;
        detail::decode_utf8_rune(s, pos, cp, valid);
        if (!valid) {
            out += "\\x";
            append_hex(static_cast<unsigned char>(s[start]), 2, out);
            continue;
        }
        if (cp < 0x80u) {
            const unsigned char c = static_cast<unsigned char>(cp);
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\a': out += "\\a"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                case '\v': out += "\\v"; break;
                default:
                    if (c < 0x20u || c == 0x7Fu) {
                        out += "\\x";
                        append_hex(c, 2, out);
                    } else {
                        out.push_back(static_cast<char>(c));
                    }
                    break;
            }
        } else if (detail::is_go_print_non_ascii(cp)) {
            out.append(s.substr(start, pos - start));
        } else if (cp <= 0xFFFFu) {
            out += "\\u";
            append_hex(cp, 4, out);
        } else {
            out += "\\U";
            append_hex(cp, 8, out);
        }
    }
    out.push_back('"');
    return out;
}

bool read_fd_bounded(int fd, std::size_t limit, std::string& out, bool& too_large, std::string& err) {
    out.clear();
    too_large = false;
    char buf[8192];
    while (true) {
        std::size_t remaining = (limit - out.size()) + 1;
        std::size_t to_read = remaining < sizeof(buf) ? remaining : sizeof(buf);
        ssize_t n = ::read(fd, buf, to_read);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            err = std::strerror(errno);
            return false;
        }
        if (n == 0) {
            return true;
        }
        out.append(buf, static_cast<std::size_t>(n));
        if (out.size() > limit) {
            too_large = true;
            return true;
        }
    }
}

}  // namespace

bool is_grant_identifier(std::string_view s) {
    if (s.empty() || s.size() > 128) {
        return false;
    }
    if (!is_ascii_alnum(s[0])) {
        return false;
    }
    for (std::size_t i = 1; i < s.size(); ++i) {
        char c = s[i];
        if (!is_ascii_alnum(c) && c != '.' && c != '_' && c != '-') {
            return false;
        }
    }
    return true;
}

bool granted(std::string_view dir, std::string_view principal, std::string_view capability) {
    if (!is_grant_identifier(principal)) {
        return false;
    }
    if (dir.find('\0') != std::string_view::npos) {
        return false;
    }
    std::string path = detail::filepath_join(dir, "tool-grants");
    UniqueFd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK));
    if (fd.get() < 0) {
        return false;
    }
    struct stat st {};
    if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 0077) != 0) {
        return false;
    }
    if (st.st_uid != ::geteuid() || st.st_nlink != 1) {
        return false;
    }
    std::string raw;
    bool too_large = false;
    std::string err;
    if (!read_fd_bounded(fd.get(), 65536u, raw, too_large, err) || too_large) {
        return false;
    }

    bool allow = false;
    std::size_t pos = 0;
    while (pos <= raw.size()) {
        std::size_t nl = raw.find('\n', pos);
        std::string_view line = (nl == std::string::npos)
                                    ? std::string_view(raw).substr(pos)
                                    : std::string_view(raw).substr(pos, nl - pos);
        std::string_view row = detail::trim_unicode_space(line);
        if (!row.empty() && row[0] != '#') {
            std::vector<std::string_view> fields = detail::split_unicode_fields(row);
            if (fields.size() != 2 || !is_grant_identifier(fields[0]) || !is_grant_identifier(fields[1])) {
                return false;
            }
            if (fields[0] == principal && fields[1] == capability) {
                allow = true;
            }
        }
        if (nl == std::string::npos) {
            break;
        }
        pos = nl + 1;
    }
    return allow;
}

ReadOwnedResult read_owned(std::string_view path, std::size_t limit) {
    ReadOwnedResult res;
    if (path.find('\0') != std::string_view::npos) {
        res.error = "invalid path containing NUL byte";
        return res;
    }
    std::string path_str(path);
    UniqueFd fd(::open(path_str.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK));
    if (fd.get() < 0) {
        res.not_found = (errno == ENOENT);
        res.error = "open " + path_str + ": " + std::strerror(errno);
        return res;
    }
    struct stat st {};
    if (::fstat(fd.get(), &st) != 0) {
        res.error = "stat " + path_str + ": " + std::strerror(errno);
        return res;
    }
    if (!S_ISREG(st.st_mode) || (st.st_mode & 0022) != 0 || st.st_uid != ::geteuid()) {
        res.error = path_str + " is not a file of this login's that only it can write";
        return res;
    }
    bool too_large = false;
    std::string read_err;
    if (!read_fd_bounded(fd.get(), limit, res.data, too_large, read_err)) {
        res.data.clear();
        res.error = "read " + path_str + ": " + read_err;
        return res;
    }
    if (too_large) {
        res.data.clear();
        res.error = path_str + " is too large";
        return res;
    }
    res.ok = true;
    return res;
}

std::string way_out(std::string_view how, std::string_view what) {
    return "the person, or the AI marked admin in ais.json, grants it by " + std::string(how) +
           "; ask for it with nexus_bus_send to the admin AI, or ask the person in your tab, naming " +
           std::string(what) + " and what you need it for";
}

std::string refusal(std::string_view dir, std::string_view principal, std::string_view capability) {
    std::string who = principal.empty() ? "this AI" : std::string(principal);
    std::string line = principal.empty()
                           ? ("<your AI name> " + std::string(capability))
                           : (std::string(principal) + " " + std::string(capability));
    std::string grants_path = detail::filepath_join(dir, "tool-grants");
    std::string how = "adding the line " + go_quote_string(line) + " to " + grants_path;
    return "requires the " + std::string(capability) + " capability, which " + who + " does not hold; " +
           way_out(how, capability);
}

}  // namespace nexus::capabilities
