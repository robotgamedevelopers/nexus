#include "server/reply_image.h"

#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace nexus::server {
namespace {

// The path with every symlink resolved, or empty.
std::string resolved(const std::string& path) {
    char* real = ::realpath(path.c_str(), nullptr);
    if (real == nullptr) return {};
    std::string out(real);
    std::free(real);
    return out;
}

bool under(const std::string& path, const std::string& root) {
    if (root.empty()) return false;
    if (root == "/") return true;
    return path == root || (path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
                            path[root.size()] == '/');
}

// The path of an open file, as the system knows it now.
std::string openedPath(int fd) {
#ifdef __APPLE__
    char buf[PATH_MAX];
    if (fcntl(fd, F_GETPATH, buf) == -1) return {};
    return buf;
#else
    char buf[PATH_MAX];
    const std::string link = "/proc/self/fd/" + std::to_string(fd);
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof buf - 1);
    if (n <= 0) return {};
    return std::string(buf, static_cast<std::size_t>(n));
#endif
}

// Where `real` stands against the scope: empty when allowed, else why not.
std::string placeOf(const std::string& real, const std::vector<std::string>& roots,
                    const std::vector<std::string>& denied, const std::string& shown) {
    bool inRoot = false;
    for (const auto& root : roots) inRoot = inRoot || under(real, root);
    if (!inRoot) {
        std::string list;
        for (const auto& root : roots) list += (list.empty() ? "" : " or ") + root;
        return shown + " is outside the AI's working directory (" + (list.empty() ? std::string("none") : list) +
            "), where reply images come from";
    }
    for (const auto& d : denied)
        if (under(real, d)) return shown + " is in " + d + ", which reply images never come from";
    return {};
}

} // namespace

std::vector<std::string> homeDenied(const std::string& home) {
    std::vector<std::string> out;
    if (home.empty() || home == "/") return out;
    for (const char* name : {".nexus", ".ssh", ".config", "Library", ".gnupg", ".aws", ".azure", ".kube", ".docker",
                             ".claude", ".claude.json", ".codex", ".gemini", ".grok", ".netrc", ".git-credentials",
                             ".npmrc", ".pypirc", ".local/share/keyrings"})
        out.push_back(home + "/" + name);
    return out;
}

bool replyImagePathShape(const std::string& path, std::string* why) {
    if (path.empty() || path[0] != '/') {
        *why = "the image's path is not absolute; a reply names an image by its full path, as /dir/file.png";
        return false;
    }
    if (path.size() > 4096) {
        *why = "the image's path is longer than 4096 bytes";
        return false;
    }
    for (const char ch : path) { const auto c = static_cast<unsigned char>(ch);
        if (c < 32 || c == 127) {
            *why = "the image's path holds a control character";
            return false;
        }
    }
    std::size_t at = 1;
    while (at <= path.size()) {
        const std::size_t end = std::min(path.find('/', at), path.size());
        const std::string_view part(path.data() + at, end - at);
        if (part == "." || part == ".." || (part.empty() && end != path.size())) {
            *why = "the image's path has a `.`, `..` or empty part; give it plainly";
            return false;
        }
        at = end + 1;
    }
    return true;
}

bool readReplyImage(const ImageScope& scope, const std::string& path, std::string* bytes, ImageFacts* facts,
                    std::string* why) {
    bytes->clear();
    *facts = {};
    if (!replyImagePathShape(path, why)) return false;
    std::vector<std::string> roots, denied;
    for (const auto& root : scope.roots) {
        const std::string r = resolved(root);
        if (!r.empty() && r != "/") roots.push_back(r);
    }
    for (const auto& d : scope.denied) {
        denied.push_back(d);                    // as given, and resolved: a denied folder reached either way
        const std::string r = resolved(d);
        if (!r.empty() && r != d) denied.push_back(r);
    }
    if (roots.empty()) {
        *why = "the session has no working directory on this server to show images from";
        return false;
    }
    const std::string real = resolved(path);
    if (real.empty()) {
        *why = path + (errno == ENOENT || errno == ENOTDIR ? " does not exist" : " cannot be read: " +
            std::string(std::strerror(errno)));
        return false;
    }
    if (auto place = placeOf(real, roots, denied, real == path ? path : path + " (" + real + ")"); !place.empty()) {
        *why = std::move(place);
        return false;
    }
    const int fd = ::open(real.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        *why = path + " cannot be opened: " + std::strerror(errno);
        return false;
    }
    struct Close { int fd; ~Close() { ::close(fd); } } closer{fd};
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        *why = path + " is not a regular file";
        return false;
    }
    // A hard link names one file from two folders; one made inside the root to a file outside it would pass the
    // checks above, so a file with more than one name is refused.
    if (st.st_nlink != 1) {
        *why = path + " has other hard links, and a reply image must have one name";
        return false;
    }
    // What was opened, checked again: a component swapped for a symlink since the resolve shows here.
    const std::string opened = openedPath(fd);
    if (opened.empty() || resolved(opened) != real) {
        *why = path + " changed while it was opened; nothing was shown";
        return false;
    }
    if (st.st_size <= 0) {
        *why = path + ": the file is empty";
        return false;
    }
    if (static_cast<std::uint64_t>(st.st_size) > kMaxImageBytes) {
        *why = path + " is " + std::to_string(st.st_size) + " bytes, past the " +
            std::to_string(kMaxImageBytes / (1024 * 1024)) + " MiB an image in a reply may be";
        return false;
    }
    bytes->resize(static_cast<std::size_t>(st.st_size));
    std::size_t got = 0;
    while (got < bytes->size()) {
        const ssize_t n = ::read(fd, bytes->data() + got, bytes->size() - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += static_cast<std::size_t>(n);
    }
    if (got != bytes->size()) {
        bytes->clear();
        *why = path + " could not be read whole";
        return false;
    }
    std::string bad;
    if (!checkImage(*bytes, facts, &bad)) {
        bytes->clear();
        *why = path + ": " + bad;
        return false;
    }
    return true;
}

} // namespace nexus::server
