#include "server/note_store.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <set>
#include <sstream>
#include <string_view>
#include <system_error>

namespace nexus::server {

namespace fs = std::filesystem;

namespace {

bool writeSynced(const std::string& path, const std::string& data, std::string* why) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (why) *why = "cannot write " + path;
        return false;
    }
    std::size_t done = 0;
    while (done < data.size()) {
        const ssize_t n = ::write(fd, data.data() + done, data.size() - done);
        if (n <= 0) {
            ::close(fd);
            if (why) *why = "cannot write " + path;
            return false;
        }
        done += static_cast<std::size_t>(n);
    }
    const bool synced = ::fsync(fd) == 0;
    ::close(fd);
    if (!synced && why) *why = "cannot sync " + path;
    return synced;
}

void syncDir(const std::string& dir) {
    const int fd = ::open(dir.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)::fsync(fd);
        ::close(fd);
    }
}

// A new store's epoch (sync::Notes::epoch): 64 random bits, as 16 hex digits.
std::string drawEpoch() {
    std::random_device device;
    const std::uint64_t bits = (std::uint64_t(device()) << 32) ^ device();
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(bits));
    return text;
}

bool plainName(const std::string& name) {
    return !name.empty() && name != "." && name != ".." && name.find('/') == name.npos && name.size() <= 255 &&
           name.find('\0') == name.npos;
}

} // namespace

bool underDir(const std::string& path, const std::string& dir) {
    if (dir.empty()) return false;
    const std::string d = dir.size() > 1 && dir.back() == '/' ? dir.substr(0, dir.size() - 1) : dir;
    return path == d || (path.size() > d.size() && path.compare(0, d.size(), d) == 0 && (d == "/" || path[d.size()] == '/'));
}

bool NoteStore::open(std::string* why) {
    // Its own directory only, never a parent: the server's <dir>/notes, in a server directory that is there. A missing
    // parent is a server directory moved or removed, and making it would leave a directory at the old name, as a moved
    // server's house did (server_lock_functional, 2026-12-03).
    if (::mkdir(dir_.c_str(), 0700) != 0 && errno != EEXIST) {
        if (why) *why = "cannot make " + dir_ + ": " + std::strerror(errno);
        return false;
    }
    ::chmod(dir_.c_str(), 0700);
    std::ifstream in(dir_ + "/notes", std::ios::binary);
    if (!in) {
        notes_ = {};
        notes_.epoch = drawEpoch();
        return true;
    }
    std::stringstream text;
    text << in.rdbuf();
    if (auto decoded = sync::decodeNotes(text.str())) {
        notes_ = std::move(*decoded);
        if (notes_.epoch.empty()) notes_.epoch = drawEpoch();
        // The sessions the wakes come back to: missing or unreadable, they go to the continuing session, as before.
        if (std::ifstream sessions(dir_ + "/notes.sessions", std::ios::binary); sessions) {
            std::stringstream pairs;
            pairs << sessions.rdbuf();
            if (!sync::applyWakeSessions(notes_, pairs.str()) && why)
                *why = dir_ + "/notes.sessions is not one this build reads; its wakes come back to the continuing session";
        }
        return true;
    }
    std::error_code ec;
    fs::rename(dir_ + "/notes", dir_ + "/notes.unreadable", ec);
    if (why) *why = dir_ + "/notes is not one this build reads; moved aside to notes.unreadable, and the notes start empty";
    notes_ = {};
    notes_.epoch = drawEpoch();
    return !ec;
}

bool NoteStore::save(std::string* why) {
    // The sessions first: a crash between the two writes leaves a pair for a wake not yet written (it names nothing),
    // never a new wake without its session.
    const std::string sessionsTmp = dir_ + "/notes.sessions.tmp";
    if (!writeSynced(sessionsTmp, sync::encodeWakeSessions(notes_), why)) return false;
    if (::rename(sessionsTmp.c_str(), (dir_ + "/notes.sessions").c_str()) != 0) {
        if (why) *why = "cannot replace " + dir_ + "/notes.sessions";
        return false;
    }
    const std::string tmp = dir_ + "/notes.tmp";
    if (!writeSynced(tmp, sync::encodeNotes(notes_), why)) return false;
    if (::rename(tmp.c_str(), (dir_ + "/notes").c_str()) != 0) {
        if (why) *why = "cannot replace " + dir_ + "/notes";
        return false;
    }
    syncDir(dir_);
    return true;
}

NoteStore::Staged::~Staged() {
    for (const int fd : fds) ::close(fd);
}

namespace {

// The path of the file `fd` is open on, as the system holds it (every symbolic link resolved); empty if unknown.
std::string openPath(int fd) {
#if defined(__APPLE__)
    char buf[PATH_MAX];
    if (::fcntl(fd, F_GETPATH, buf) == 0) return buf;
    return {};
#else
    char buf[PATH_MAX];
    const std::string link = "/proc/self/fd/" + std::to_string(fd);
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof buf - 1);
    if (n <= 0) return {};
    return std::string(buf, static_cast<std::size_t>(n));
#endif
}

// Write all of `size` bytes of `data` to `fd`.
bool writeAll(int fd, const char* data, std::size_t size) {
    while (size > 0) {
        const ssize_t n = ::write(fd, data, size);
        if (n <= 0) return false;
        data += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

// Copy at most `most` bytes from `from` (from its start) to a new file `name` in the directory open as `dir`, never
// over a file there nor through a link; false with why. `exact`: fewer bytes than `most` is a refusal (the file changed since it was checked).
bool copyFd(int from, int dir, const std::string& name, std::uint64_t most, bool exact, std::string* why) {
    const int out = ::openat(dir, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out < 0) {
        if (why) *why = name + (errno == EEXIST ? " is already there" : " cannot be written");
        return false;
    }
    char buf[64 * 1024];
    std::uint64_t done = 0;
    bool ok = true;
    while (ok && done < most) {
        const std::size_t want = static_cast<std::size_t>(std::min<std::uint64_t>(sizeof buf, most - done));
        const ssize_t n = ::pread(from, buf, want, static_cast<off_t>(done));
        if (n < 0) ok = false;
        if (n <= 0) break;
        ok = writeAll(out, buf, static_cast<std::size_t>(n));
        done += static_cast<std::uint64_t>(n);
    }
    ok = ok && ::fsync(out) == 0;
    ::close(out);
    if (ok && exact && done != most) {
        ok = false;
        if (why) *why = name + " changed since it was checked";
    } else if (!ok && why) {
        *why = name + " could not be copied";
    }
    if (!ok) ::unlinkat(dir, name.c_str(), 0);
    return ok;
}

} // namespace

namespace {

// A path as written, made absolute (relative ones under `base`): plain, with no `.`, `..` or empty part and no control
// character; empty if not.
std::string plainPath(const std::string& given, const std::string& base) {
    if (given.empty() || given.size() > 4096) return {};
    const std::string p = given[0] == '/' ? given : base.empty() ? std::string() : base + "/" + given;
    if (p.empty() || p[0] != '/') return {};
    for (const unsigned char c : p)
        if (c < 32 || c == 127) return {};
    for (std::size_t at = 1; at <= p.size();) {
        const std::size_t end = std::min(p.find('/', at), p.size());
        const std::string_view part(p.data() + at, end - at);
        if (part == "." || part == ".." || part.empty()) return {};
        at = end + 1;
    }
    return p;
}

std::string trimmed(const std::string& dir) {
    return dir.size() > 1 && dir.back() == '/' ? dir.substr(0, dir.size() - 1) : dir;
}

// The scope's roots, each as given and as the system resolves it (a root itself may be a link, as /tmp is on macOS:
// roots are the server's own), and its denied folders, each as given and, when under a root, under that root's
// resolved form too. Resolving touches only the roots.
struct Resolved {
    std::vector<std::pair<std::string, std::string>> roots;   // (as given, resolved)
    std::vector<std::string> denied;
};
Resolved resolveScope(const ImageScope& scope) {
    Resolved r;
    for (const std::string& given : scope.roots) {
        if (given.empty() || given[0] != '/') continue;
        char buf[PATH_MAX];
        const std::string real = ::realpath(given.c_str(), buf) != nullptr ? buf : std::string();
        if (!real.empty() && real != "/") r.roots.emplace_back(trimmed(given), real);
    }
    for (const std::string& d : scope.denied) {
        if (d.empty() || d[0] != '/') continue;
        r.denied.push_back(trimmed(d));
        for (const auto& [given, real] : r.roots)
            if (underDir(d, given) && given != real) r.denied.push_back(real + trimmed(d).substr(given.size()));
    }
    return r;
}

bool deniedPath(const Resolved& r, const std::string& path) {
    return std::any_of(r.denied.begin(), r.denied.end(), [&](const std::string& d) { return underDir(path, d); });
}

// Whether a real path (every link resolved) is under a resolved root and no denied folder.
bool realInside(const Resolved& r, const std::string& real) {
    if (real.empty() || deniedPath(r, real)) return false;
    return std::any_of(r.roots.begin(), r.roots.end(), [&](const auto& root) { return underDir(real, root.second); });
}

// Open `rest` (plain parts) below the directory `root`, a part at a time, never through a symbolic link; the last part
// with `lastFlags`. -1 with errno set on failure.
int openBeneath(const std::string& root, const std::string& rest, int lastFlags) {
    int dir = ::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir < 0) return -1;
    std::size_t at = 0;
    while (true) {
        const std::size_t end = rest.find('/', at);
        const std::string part = rest.substr(at, end == std::string::npos ? std::string::npos : end - at);
        const bool last = end == std::string::npos;
        const int next = ::openat(dir, part.c_str(),
                                  last ? lastFlags | O_NOFOLLOW | O_CLOEXEC
                                       : O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        const int saved = errno;
        ::close(dir);
        errno = saved;
        if (next < 0 || last) return next;
        dir = next;
        at = end + 1;
    }
}

} // namespace

bool NoteStore::check(const std::vector<std::string>& paths, const ImageScope& scope, Staged* staged,
                      std::string* why) const {
    if (paths.size() > sync::kMaxFilesPerNote) {
        if (why) *why = "A note carries at most " + std::to_string(sync::kMaxFilesPerNote) + " files.";
        return false;
    }
    const Resolved r = resolveScope(scope);
    const std::string base = scope.roots.empty() ? std::string() : trimmed(scope.roots[0]);
    const auto outside = [&](const std::string& given) {
        if (why) *why = given + " is outside your work directory and the temporary directory; attach only files "
                        "from those (nexus's file rule).";
        return false;
    };
    std::set<std::string> names;
    for (const std::string& given : paths) {
        // First by the text alone: nothing outside is ever opened, and the answer is the same whether it exists.
        const std::string p = plainPath(given, base);
        if (p.empty() || deniedPath(r, p)) return outside(given);
        const auto root = std::find_if(r.roots.begin(), r.roots.end(), [&](const auto& rt) {
            return p != rt.first && underDir(p, rt.first);
        });
        const auto realRoot = std::find_if(r.roots.begin(), r.roots.end(), [&](const auto& rt) {
            return p != rt.second && underDir(p, rt.second);
        });
        if (root == r.roots.end() && realRoot == r.roots.end()) return outside(given);
        const std::string& from = root != r.roots.end() ? root->first : realRoot->second;
        const int fd = openBeneath(from, p.substr(from == "/" ? 1 : from.size() + 1), O_RDONLY | O_NONBLOCK);
        if (fd < 0) {
            if (why) *why = errno == ENOENT ? given + ": no such file." :
                            errno == ELOOP || errno == ENOTDIR || errno == EMLINK ?
                                given + " goes through a symbolic link; attach the file by its own path." :
                                given + " cannot be read.";
            return false;
        }
        staged->fds.push_back(fd);   // closed with `staged`, refused or not
        // Then the open file itself: where it is, what it is.
        if (!realInside(r, openPath(fd))) return outside(given);
        struct stat st{};
        if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
            if (why) *why = given + " is not a regular file.";
            return false;
        }
        if (st.st_nlink != 1) {
            if (why) *why = given + " has other hard links, which may be outside your work directory; attach a copy.";
            return false;
        }
        const std::uint64_t size = static_cast<std::uint64_t>(st.st_size);
        const std::string name = fs::path(p).filename().string();
        if (!plainName(name)) {
            if (why) *why = given + " cannot be read.";
            return false;
        }
        if (!names.insert(name).second) {
            if (why) *why = "Two files are named " + name + "; a note's files have one name each.";
            return false;
        }
        if (size > sync::kMaxFileBytes) {
            if (why) *why = given + " is over 10 MB, the most one attached file may be.";
            return false;
        }
        staged->files.push_back(sync::NoteFile{name, size});
    }
    return true;
}

bool NoteStore::copyIn(const std::string& dirName, const Staged& staged, std::string* why) const {
    if (staged.files.empty()) return true;
    const fs::path dest = fs::path(dir_) / "files" / dirName;
    std::error_code ec;
    fs::create_directories(dest, ec);
    std::string failed = ec ? ec.message() : std::string();
    const int dir = failed.empty() ? ::open(dest.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1;
    if (failed.empty() && dir < 0) failed = "cannot open " + dest.string();
    for (std::size_t i = 0; failed.empty() && i < staged.files.size(); ++i)
        if (!copyFd(staged.fds[i], dir, staged.files[i].name, staged.files[i].size, true, &failed) && failed.empty())
            failed = "a copy failed";
    if (dir >= 0) ::close(dir);
    if (!failed.empty()) {
        if (why) *why = "the files could not be copied to the board: " + failed;
        fs::remove_all(dest, ec);
        return false;
    }
    return true;
}

bool NoteStore::adopt(const std::string& from, const std::string& id, std::string* why) {
    const fs::path files = fs::path(dir_) / "files";
    if (::rename((files / from).c_str(), (files / id).c_str()) != 0) {
        if (why) *why = "the files could not be put on the board";
        return false;
    }
    syncDir(files.string());
    return true;
}

bool NoteStore::copyOut(const sync::BoardNote& n, const std::string& name, const ImageScope& scope,
                        std::vector<std::string>* copied, std::string* why) const {
    std::vector<std::string> names;
    for (const sync::NoteFile& f : n.files)
        if (name.empty() || f.name == name) names.push_back(f.name);
    if (names.empty()) {
        if (why) *why = name.empty() ? n.id + " carries no files." : n.id + " carries no file named " + name + ".";
        return false;
    }
    if (scope.roots.empty()) {
        if (why) *why = "Your work directory is not known, so no file can be copied into it.";
        return false;
    }
    // The work directory, pinned: opened without following a last link, and its own path checked, so that every file
    // below is made in it and nowhere a link points.
    const Resolved r = resolveScope(scope);
    const int dir = ::open(scope.roots[0].c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0 || !realInside(r, openPath(dir))) {
        if (dir >= 0) ::close(dir);
        if (why) *why = "Your work directory could not be opened as itself (it may be a symbolic link); nothing was "
                        "copied.";
        return false;
    }
    for (const std::string& f : names) {
        struct stat st{};
        if (::fstatat(dir, f.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT) {
            ::close(dir);
            if (why) *why = f + " is already in your work directory; nothing was copied. Move it aside, or save the "
                            "others one by one with board save " + n.id + " <name>.";
            return false;
        }
    }
    std::string failed;
    for (const std::string& f : names) {
        const int in = ::open((fs::path(dir_) / "files" / n.id / f).c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        struct stat st{};
        const bool ok = in >= 0 && ::fstat(in, &st) == 0 && S_ISREG(st.st_mode) &&
                        copyFd(in, dir, f, static_cast<std::uint64_t>(st.st_size), true, &failed);
        if (in >= 0) ::close(in);
        if (!ok) {
            if (why) *why = f + " could not be copied" + (failed.empty() ? std::string() : ": " + failed) + ".";
            for (const std::string& done : *copied) ::unlinkat(dir, done.c_str(), 0);
            copied->clear();
            ::close(dir);
            return false;
        }
        copied->push_back(f);
    }
    ::close(dir);
    return true;
}

void NoteStore::removeFiles(const std::string& id) const {
    std::error_code ec;
    fs::remove_all(fs::path(dir_) / "files" / id, ec);
}

} // namespace nexus::server
