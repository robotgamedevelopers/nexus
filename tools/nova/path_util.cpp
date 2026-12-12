#include "path_util.h"

#include <climits>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

namespace nexus::nova {

bool startsWith(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && s.compare(0, prefix.size(), prefix) == 0;
}

bool endsWith(std::string_view s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool isAbs(std::string_view p) {
    return !p.empty() && p[0] == '/';
}

std::string cleanPath(std::string_view p) {
    if (p.empty()) {
        return ".";
    }
    const bool rooted = (p[0] == '/');
    std::vector<std::string_view> parts;
    std::size_t i = 0;
    while (i < p.size()) {
        while (i < p.size() && p[i] == '/') {
            ++i;
        }
        if (i >= p.size()) {
            break;
        }
        std::size_t j = i;
        while (j < p.size() && p[j] != '/') {
            ++j;
        }
        std::string_view seg = p.substr(i, j - i);
        i = j;
        if (seg == ".") {
            continue;
        }
        if (seg == "..") {
            if (!parts.empty() && parts.back() != "..") {
                parts.pop_back();
            } else if (!rooted) {
                parts.push_back("..");
            }
            continue;
        }
        parts.push_back(seg);
    }
    if (parts.empty()) {
        return rooted ? "/" : ".";
    }
    std::string out;
    if (rooted) {
        out.push_back('/');
    }
    for (std::size_t k = 0; k < parts.size(); ++k) {
        if (k > 0) {
            out.push_back('/');
        }
        out.append(parts[k]);
    }
    return out;
}

std::string baseName(std::string_view p) {
    if (p.empty()) {
        return ".";
    }
    while (!p.empty() && p.back() == '/') {
        p.remove_suffix(1);
    }
    if (p.empty()) {
        return "/";
    }
    const std::size_t slash = p.rfind('/');
    if (slash == std::string_view::npos) {
        return std::string(p);
    }
    return std::string(p.substr(slash + 1));
}

std::string dirName(std::string_view p) {
    if (p.empty()) {
        return ".";
    }
    const std::size_t slash = p.rfind('/');
    if (slash == std::string_view::npos) {
        return ".";
    }
    return cleanPath(p.substr(0, slash + 1));
}

std::string joinPath(std::string_view a, std::string_view b) {
    if (a.empty() && b.empty()) {
        return "";
    }
    if (a.empty()) {
        return cleanPath(b);
    }
    if (b.empty()) {
        return cleanPath(a);
    }
    std::string combined;
    combined.reserve(a.size() + 1 + b.size());
    combined.append(a);
    combined.push_back('/');
    combined.append(b);
    return cleanPath(combined);
}

std::vector<std::string> splitColon(std::string_view s) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        const std::size_t pos = s.find(':', start);
        if (pos == std::string_view::npos) {
            out.emplace_back(s.substr(start));
            break;
        }
        out.emplace_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return out;
}

std::vector<std::string> splitPathList(std::string_view s) {
    if (s.empty()) {
        return {};
    }
    return splitColon(s);
}

std::optional<std::string> diskRealpath(const std::string& p) {
    if (p.empty()) {
        return std::nullopt;
    }
    char buf[PATH_MAX];
    if (::realpath(p.c_str(), buf) == nullptr) {
        return std::nullopt;
    }
    return std::string(buf);
}

bool executableFile(const std::string& p) {
    if (p.empty()) {
        return false;
    }
    struct stat st {};
    if (::stat(p.c_str(), &st) != 0) {
        return false;
    }
    return S_ISREG(st.st_mode) && (st.st_mode & 0111) != 0;
}

std::string selfExecutablePath() {
#if defined(__linux__)
    char buf[PATH_MAX];
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) {
        return {};
    }
    buf[n] = '\0';
    return std::string(buf);
#elif defined(__APPLE__)
    char small[4096];
    uint32_t size = sizeof(small);
    std::string raw;
    if (_NSGetExecutablePath(small, &size) == 0) {
        raw = small;
    } else {
        std::string buf(size, '\0');
        if (_NSGetExecutablePath(&buf[0], &size) != 0) {
            return {};
        }
        raw = buf.c_str();
    }
    char resolved[PATH_MAX];
    if (::realpath(raw.c_str(), resolved) != nullptr) {
        return std::string(resolved);
    }
    return raw;
#else
    return {};
#endif
}

}  // namespace nexus::nova
