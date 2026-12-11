#include "capabilities.h"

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

bool is_ascii_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

std::string_view trim_ascii_ws(std::string_view s) {
    std::size_t start = 0;
    while (start < s.size() && is_ascii_ws(s[start])) {
        ++start;
    }
    std::size_t end = s.size();
    while (end > start && is_ascii_ws(s[end - 1])) {
        --end;
    }
    return s.substr(start, end - start);
}

std::string join_path(std::string_view dir, std::string_view name) {
    if (dir.empty()) {
        return std::string(name);
    }
    while (dir.size() > 1 && dir.back() == '/') {
        dir.remove_suffix(1);
    }
    if (dir == "/") {
        return "/" + std::string(name);
    }
    std::string out(dir);
    out.push_back('/');
    out.append(name);
    return out;
}

std::string go_quote_string(std::string_view s) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() + 2);
    out.push_back('"');
    for (unsigned char c : s) {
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
                    out.push_back(kHex[(c >> 4) & 0x0Fu]);
                    out.push_back(kHex[c & 0x0Fu]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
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
    std::string path = join_path(dir, "tool-grants");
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
        std::string_view row = trim_ascii_ws(line);
        if (!row.empty() && row[0] != '#') {
            std::vector<std::string_view> fields;
            std::size_t i = 0;
            while (i < row.size()) {
                while (i < row.size() && is_ascii_ws(row[i])) {
                    ++i;
                }
                std::size_t start = i;
                while (i < row.size() && !is_ascii_ws(row[i])) {
                    ++i;
                }
                if (i > start) {
                    fields.push_back(row.substr(start, i - start));
                }
            }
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
    std::string grants_path = join_path(dir, "tool-grants");
    std::string how = "adding the line " + go_quote_string(line) + " to " + grants_path;
    return "requires the " + std::string(capability) + " capability, which " + who + " does not hold; " +
           way_out(how, capability);
}

}  // namespace nexus::capabilities
