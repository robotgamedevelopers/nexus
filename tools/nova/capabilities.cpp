#include "capabilities.h"
#include "json.h"
#include "path_util.h"

#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace nexus::nova {
namespace {

bool isAsciiSpace(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

std::string_view trimSpace(std::string_view s) {
    while (!s.empty() && isAsciiSpace(s.front())) {
        s.remove_prefix(1);
    }
    while (!s.empty() && isAsciiSpace(s.back())) {
        s.remove_suffix(1);
    }
    return s;
}

std::vector<std::string_view> splitFields(std::string_view s) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && isAsciiSpace(s[i])) {
            ++i;
        }
        if (i >= s.size()) {
            break;
        }
        std::size_t j = i;
        while (j < s.size() && !isAsciiSpace(s[j])) {
            ++j;
        }
        out.push_back(s.substr(i, j - i));
        i = j;
    }
    return out;
}

bool isSecretName(std::string_view s) {
    if (s.empty()) {
        return false;
    }
    const unsigned char c0 = static_cast<unsigned char>(s[0]);
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') || c0 == '_')) {
        return false;
    }
    for (std::size_t i = 1; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

bool readFdBounded(int fd, std::size_t limit, std::string& out, int& errNo) {
    out.clear();
    char buf[4096];
    while (out.size() <= limit) {
        const std::size_t want = (limit + 1 - out.size() < sizeof(buf)) ? (limit + 1 - out.size()) : sizeof(buf);
        const ssize_t n = ::read(fd, buf, want);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            errNo = errno;
            return false;
        }
        if (n == 0) {
            return true;
        }
        out.append(buf, static_cast<std::size_t>(n));
    }
    return true;
}

struct ScopedFd {
    int fd = -1;
    ~ScopedFd() {
        if (fd >= 0) {
            ::close(fd);
        }
    }
};

}  // namespace

std::string Registry::passwordScript() const {
    return std::string("NOVA_PG_PASSWORD=\"$") + passwordSecret + "\"; unset " + passwordSecret +
           "; export NOVA_PG_PASSWORD; exec \"$@\"";
}

bool isGrantIdentifier(std::string_view s) {
    if (s.empty() || s.size() > 128) {
        return false;
    }
    const unsigned char c0 = static_cast<unsigned char>(s[0]);
    if (!((c0 >= 'a' && c0 <= 'z') || (c0 >= 'A' && c0 <= 'Z') || (c0 >= '0' && c0 <= '9'))) {
        return false;
    }
    for (std::size_t i = 1; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
              c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool granted(const std::string& dir, const std::string& principal, const std::string& capability) {
    if (!isGrantIdentifier(principal)) {
        return false;
    }
    const std::string p = joinPath(dir, "tool-grants");
    ScopedFd f{::open(p.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK)};
    if (f.fd < 0) {
        return false;
    }
    struct stat st {};
    if (::fstat(f.fd, &st) != 0 || !S_ISREG(st.st_mode) || (st.st_mode & 0077) != 0) {
        return false;
    }
    if (st.st_uid != ::geteuid() || st.st_nlink != 1) {
        return false;
    }
    std::string raw;
    int errNo = 0;
    if (!readFdBounded(f.fd, 65536, raw, errNo) || raw.size() > 65536) {
        return false;
    }
    bool allow = false;
    std::size_t pos = 0;
    while (pos <= raw.size()) {
        const std::size_t nl = raw.find('\n', pos);
        const std::size_t end = (nl == std::string::npos) ? raw.size() : nl;
        const std::string_view row = trimSpace(std::string_view(raw).substr(pos, end - pos));
        if (!row.empty() && row.front() != '#') {
            const auto fields = splitFields(row);
            if (fields.size() != 2 || !isGrantIdentifier(fields[0]) || !isGrantIdentifier(fields[1])) {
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

bool readOwned(const std::string& path, std::size_t limit, std::string& out, std::string& errOut, bool& notExist) {
    notExist = false;
    out.clear();
    errOut.clear();
    ScopedFd f{::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK)};
    if (f.fd < 0) {
        if (errno == ENOENT) {
            notExist = true;
        } else {
            errOut = std::strerror(errno);
        }
        return false;
    }
    struct stat st {};
    if (::fstat(f.fd, &st) != 0) {
        errOut = std::strerror(errno);
        return false;
    }
    if (!S_ISREG(st.st_mode) || (st.st_mode & 0022) != 0 || st.st_uid != ::geteuid()) {
        errOut = path + " is not a file of this login's that only it can write";
        return false;
    }
    int errNo = 0;
    if (!readFdBounded(f.fd, limit, out, errNo)) {
        errOut = std::strerror(errNo);
        return false;
    }
    if (out.size() > limit) {
        out.clear();
        errOut = path + " is too large";
        return false;
    }
    return true;
}

bool readRegistry(const std::string& serverDir, Registry& out, std::string& errOut) {
    out = Registry{};
    errOut.clear();
    std::string raw;
    std::string readErr;
    bool notExist = false;
    if (!readOwned(joinPath(serverDir, "nova-registry.json"), 64u << 10, raw, readErr, notExist)) {
        if (notExist) {
            return true;
        }
        errOut = "CONFIG REFUSED: nova-registry.json in the server directory must be this login's, writable by no one else: " +
                 readErr;
        return false;
    }
    JsonValue j;
    std::string jsonErr;
    if (!parseJson(raw, j, jsonErr) || j.kind != JsonValue::Kind::Object) {
        errOut = "CONFIG REFUSED: nova-registry.json in the server directory is not {\"dsn\": ..., \"passwordSecret\": NAME}";
        return false;
    }
    if (const JsonValue* v = j.find("dsn")) {
        if (v->kind == JsonValue::Kind::String) {
            out.dsn = v->text;
        } else if (v->kind != JsonValue::Kind::Null) {
            errOut = "CONFIG REFUSED: nova-registry.json in the server directory is not {\"dsn\": ..., \"passwordSecret\": NAME}";
            return false;
        }
    }
    if (const JsonValue* v = j.find("passwordSecret")) {
        if (v->kind == JsonValue::Kind::String) {
            out.passwordSecret = v->text;
        } else if (v->kind != JsonValue::Kind::Null) {
            errOut = "CONFIG REFUSED: nova-registry.json in the server directory is not {\"dsn\": ..., \"passwordSecret\": NAME}";
            return false;
        }
    }
    if (out.dsn.empty() || !isSecretName(out.passwordSecret)) {
        errOut = "CONFIG REFUSED: nova-registry.json in the server directory is not {\"dsn\": ..., \"passwordSecret\": NAME}";
        return false;
    }
    return true;
}

std::string wayOut(std::string_view how, std::string_view what) {
    std::string out = "the person, or the AI marked admin in ais.json, grants it by ";
    out.append(how);
    out.append("; ask for it with nexus_bus_send to the admin AI, or ask the person in your tab, naming ");
    out.append(what);
    out.append(" and what you need it for");
    return out;
}

std::string refusal(const std::string& dir, const std::string& principal, const std::string& capability) {
    std::string who = principal;
    std::string line = principal + " " + capability;
    if (principal.empty()) {
        who = "this AI";
        line = "<your AI name> " + capability;
    }
    const std::string how = "adding the line " + encodeJsonString(line) + " to " + joinPath(dir, "tool-grants");
    return "requires the " + capability + " capability, which " + who + " does not hold; " + wayOut(how, capability);
}

bool hintCall(std::string_view family, std::string_view rest, std::string& out) {
    out.clear();
    if (rest.find_first_of("|;&$`'\"\\") != std::string_view::npos) {
        return false;
    }
    const auto words = splitFields(rest);
    std::vector<std::string> kept;
    for (std::size_t i = 0; i < words.size(); ++i) {
        const std::string_view w = words[i];
        if (w == "--as" || w == "--actor" || w == "--pg") {
            ++i;
            continue;
        }
        if (startsWith(w, "--as=") || startsWith(w, "--actor=") || startsWith(w, "--pg=")) {
            continue;
        }
        kept.emplace_back(w);
    }
    if (kept.empty()) {
        return false;
    }
    auto withArgs = [&](std::string_view tool) {
        std::string s = std::string(tool) + " {\"action\":" + encodeJsonString(kept[0]);
        if (kept.size() > 1) {
            std::vector<std::string> tail(kept.begin() + 1, kept.end());
            s += ",\"args\":" + encodeJsonStringArray(tail);
        }
        s += "}";
        return s;
    };
    if (family == "sprint") {
        out = withArgs("nexus_sprint");
        return true;
    }
    if (family == "fleet") {
        out = withArgs("nexus_fleet");
        return true;
    }
    if (family == "sandbox") {
        if (kept.size() != 1) {
            return false;
        }
        out = "nexus_sandbox {\"action\":" + encodeJsonString(kept[0]) + "}";
        return true;
    }
    if (family == "config") {
        out = "nexus_registry {\"args\":" + encodeJsonStringArray(kept) + "}";
        return true;
    }
    return false;
}

std::string nexusHints(std::string_view text) {
    if (text.find("nova-") == std::string_view::npos) {
        return std::string(text);
    }
    std::string out;
    out.reserve(text.size());
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::size_t end = (nl == std::string_view::npos) ? text.size() : nl;
        const std::string_view line = text.substr(pos, end - pos);

        bool replaced = false;
        if (line.find("nova-") != std::string_view::npos) {
            for (std::size_t i = 0; i < line.size(); ++i) {
                std::size_t prefixStart = i;
                if (i > 0) {
                    const char prev = line[i - 1];
                    if (prev != ' ' && prev != '(' && prev != ';' && prev != ',') {
                        continue;
                    }
                    prefixStart = i;
                }
                const std::string_view tail = line.substr(prefixStart);
                std::size_t kindLen = 0;
                if (startsWith(tail, "next: nova-")) {
                    kindLen = 6;  // "next: "
                } else if (startsWith(tail, "run: nova-")) {
                    kindLen = 5;  // "run: "
                } else {
                    continue;
                }
                const std::string_view afterNova = tail.substr(kindLen + 5);  // after "nova-"
                const std::size_t sp = afterNova.find(' ');
                if (sp == std::string_view::npos) {
                    continue;
                }
                const std::string_view family = afterNova.substr(0, sp);
                if (family != "sprint" && family != "sandbox" && family != "fleet" && family != "config") {
                    continue;
                }
                const std::string_view rest = afterNova.substr(sp + 1);
                std::string call;
                if (hintCall(family, rest, call)) {
                    out.append(line.substr(0, prefixStart + kindLen));
                    out.append(call);
                    replaced = true;
                }
                // Match Go's regex ([^\n]*)$: greedy to EOL, so stop scanning this line on first hint match.
                break;
            }
        }
        if (!replaced) {
            out.append(line);
        }
        if (nl != std::string_view::npos) {
            out.push_back('\n');
            pos = nl + 1;
        } else {
            break;
        }
    }
    return out;
}

}  // namespace nexus::nova
