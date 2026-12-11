#include "capabilities.hpp"
#include "json.hpp"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace nexus::config {
namespace {

bool is_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

std::string trim_ws(std::string_view sv) {
    size_t a = 0;
    while (a < sv.size() && (sv[a] == ' ' || sv[a] == '\t' || sv[a] == '\r' || sv[a] == '\n' ||
                             sv[a] == '\v' || sv[a] == '\f')) {
        ++a;
    }
    size_t b = sv.size();
    while (b > a && (sv[b - 1] == ' ' || sv[b - 1] == '\t' || sv[b - 1] == '\r' || sv[b - 1] == '\n' ||
                     sv[b - 1] == '\v' || sv[b - 1] == '\f')) {
        --b;
    }
    return std::string(sv.substr(a, b - a));
}

std::vector<std::string> split_ws(std::string_view sv) {
    std::vector<std::string> out;
    size_t i = 0;
    while (i < sv.size()) {
        while (i < sv.size() && (sv[i] == ' ' || sv[i] == '\t' || sv[i] == '\r' || sv[i] == '\n' ||
                                 sv[i] == '\v' || sv[i] == '\f')) {
            ++i;
        }
        if (i >= sv.size()) break;
        const size_t start = i;
        while (i < sv.size() && sv[i] != ' ' && sv[i] != '\t' && sv[i] != '\r' && sv[i] != '\n' &&
               sv[i] != '\v' && sv[i] != '\f') {
            ++i;
        }
        out.emplace_back(sv.substr(start, i - start));
    }
    return out;
}

bool read_fd_bounded(int fd, size_t limit, std::string& out, bool& too_large) {
    too_large = false;
    out.clear();
    char buf[8192];
    while (true) {
        const ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return true;
        out.append(buf, static_cast<size_t>(n));
        if (out.size() > limit) {
            too_large = true;
            return false;
        }
    }
}

}  // namespace

bool is_grant_identifier(std::string_view s) {
    if (s.empty() || s.size() > 128 || !is_alnum(s[0])) return false;
    for (size_t i = 1; i < s.size(); ++i) {
        const char c = s[i];
        if (!is_alnum(c) && c != '.' && c != '_' && c != '-') return false;
    }
    return true;
}

bool capabilities_granted(const std::string& dir, const std::string& principal, const std::string& capability) {
    if (!is_grant_identifier(principal)) return false;
    const std::string path = dir + "/tool-grants";
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;

    struct stat st {};
    const int rc = ::fstat(fd, &st);
    if (rc != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 0077) != 0 ||
        st.st_uid != ::geteuid() || st.st_nlink != 1) {
        ::close(fd);
        return false;
    }
    std::string raw;
    bool too_large = false;
    const bool ok = read_fd_bounded(fd, 65536, raw, too_large);
    ::close(fd);
    if (!ok || too_large) return false;

    bool allow = false;
    size_t pos = 0;
    while (pos <= raw.size()) {
        size_t nl = raw.find('\n', pos);
        if (nl == std::string::npos) nl = raw.size();
        const std::string row = trim_ws(std::string_view(raw).substr(pos, nl - pos));
        if (!row.empty() && row[0] != '#') {
            const auto fields = split_ws(row);
            if (fields.size() != 2 || !is_grant_identifier(fields[0]) || !is_grant_identifier(fields[1])) {
                return false;
            }
            if (fields[0] == principal && fields[1] == capability) {
                allow = true;
            }
        }
        if (nl == raw.size()) break;
        pos = nl + 1;
    }
    return allow;
}

bool capabilities_read_owned(const std::string& path, size_t limit, std::string& out, std::string& error,
                             bool& not_exist) {
    not_exist = false;
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) not_exist = true;
        error = std::strerror(errno);
        return false;
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
        error = std::strerror(errno);
        ::close(fd);
        return false;
    }
    if (!S_ISREG(st.st_mode) || (st.st_mode & 0022) != 0 || st.st_uid != ::geteuid()) {
        ::close(fd);
        error = path + " is not a file of this login's that only it can write";
        return false;
    }
    bool too_large = false;
    if (!read_fd_bounded(fd, limit, out, too_large)) {
        const int saved = errno;
        ::close(fd);
        if (too_large) {
            error = path + " is too large";
        } else {
            error = std::strerror(saved);
        }
        return false;
    }
    ::close(fd);
    return true;
}

std::string capabilities_way_out(std::string_view how, std::string_view what) {
    std::string out = "the person, or the AI marked admin in ais.json, grants it by ";
    out.append(how);
    out += "; ask for it with nexus_bus_send to the admin AI, or ask the person in your tab, naming ";
    out.append(what);
    out += " and what you need it for";
    return out;
}

std::string capabilities_refusal(const std::string& dir, const std::string& principal, const std::string& capability) {
    std::string who = principal;
    std::string line = principal + " " + capability;
    if (principal.empty()) {
        who = "this AI";
        line = "<your AI name> " + capability;
    }
    const std::string path = dir + "/tool-grants";
    const std::string how = "adding the line " + json_quote(line, false) + " to " + path;
    return "requires the " + capability + " capability, which " + who + " does not hold; " +
           capabilities_way_out(how, capability);
}

}  // namespace nexus::config
