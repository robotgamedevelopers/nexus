#include "app/engine/protected_paths.h"

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <random>
#include <vector>
#endif

namespace nexus::app::engine {

#if defined(_WIN32)

std::string protected_path_that_is_a_link(const std::string&) { return {}; }
ProtectedPaths::ProtectedPaths(std::string project) : project_(std::move(project)) {}
std::string ProtectedPaths::restore_changed() const { return {}; }

#else

namespace {

// A file past this is told by its size and times, not its bytes. v1 kept no more of one either (and put back only
// that much of it).
constexpr std::size_t kKeptBytes = 4u * 1024u * 1024u;
// And what is held of all of them together while a command runs; .claude is read last, so it is what goes without.
constexpr std::size_t kKeptOfAll = 64u * 1024u * 1024u;

struct Fd {
    int fd = -1;
    explicit Fd(int f = -1) : fd(f) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& o) noexcept : fd(o.fd) { o.fd = -1; }
    ~Fd() {
        if (fd >= 0) ::close(fd);
    }
    explicit operator bool() const { return fd >= 0; }
};

// A step whose failure the next one meets: what could not be put back is what the caller names.
void tried(int) {}

constexpr int kDir = O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;

// A path's first directory and the name in it: every protected path is `name` or `.git/name`.
struct Place {
    std::string dir;  // empty: the project itself
    std::string name;
};

Place place_of(std::string_view rel) {
    const std::size_t slash = rel.find('/');
    if (slash == std::string_view::npos) return {"", std::string(rel)};
    return {std::string(rel.substr(0, slash)), std::string(rel.substr(slash + 1))};
}

Fd open_project(const std::string& project) { return Fd(::open(project.c_str(), kDir)); }

std::vector<std::string> names_in(int dir) {
    std::vector<std::string> out;
    const int copy = ::openat(dir, ".", kDir);
    if (copy < 0) return out;
    DIR* d = ::fdopendir(copy);
    if (d == nullptr) {
        ::close(copy);
        return out;
    }
    while (const dirent* e = ::readdir(d)) {
        const std::string n = e->d_name;
        if (n != "." && n != "..") out.push_back(n);
    }
    ::closedir(d);
    return out;
}

std::string times_of(const struct stat& st) {
#if defined(__APPLE__)
    const struct timespec& c = st.st_ctimespec;
#else
    const struct timespec& c = st.st_ctim;
#endif
    return std::to_string(st.st_ino) + " " + std::to_string(st.st_size) + " " + std::to_string(c.tv_sec) + "." +
           std::to_string(c.tv_nsec);
}

// How deep a tree is read, each level holding one descriptor. What lies deeper is told by its directory's times.
constexpr int kDepth = 64;

ProtectedPaths::Entry unkept(char kind, const struct stat& st) {
    ProtectedPaths::Entry e;
    e.kind = kind;
    e.mode = static_cast<std::uint32_t>(st.st_mode & 07777);
    e.kept = false;
    e.data = times_of(st);
    return e;
}

std::string link_target(int parent, const std::string& name) {
    char buf[8192];
    const ssize_t n = ::readlinkat(parent, name.c_str(), buf, sizeof(buf));
    return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string();
}

// The regular file `name`, opened; never a pipe or a device put in its place meanwhile.
Fd open_file(int parent, const std::string& name) {
    Fd f(::openat(parent, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat st{};
    if (f && (::fstat(f.fd, &st) != 0 || !S_ISREG(st.st_mode))) return Fd();
    return f;
}

// `room` is what may still be held of all the files together.
void read_tree(int parent, const std::string& name, const std::string& as, int depth, std::size_t& room,
               ProtectedPaths::Tree& out) {
    struct stat st{};
    if (::fstatat(parent, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) return;
    ProtectedPaths::Entry e;
    e.mode = static_cast<std::uint32_t>(st.st_mode & 07777);
    if (S_ISLNK(st.st_mode)) {
        e.kind = 'l';
        e.data = link_target(parent, name);
    } else if (S_ISDIR(st.st_mode)) {
        e.kind = 'd';
        const Fd dir(depth < kDepth ? ::openat(parent, name.c_str(), kDir) : -1);
        if (!dir) {
            out[as] = unkept('d', st);
            return;
        }
        out[as] = e;
        for (const std::string& n : names_in(dir.fd)) {
            read_tree(dir.fd, n, as.empty() ? n : as + "/" + n, depth + 1, room, out);
        }
        return;
    } else if (S_ISREG(st.st_mode)) {
        const std::uint64_t size = static_cast<std::uint64_t>(st.st_size);
        const Fd f = size <= kKeptBytes && size <= room ? open_file(parent, name) : Fd();
        if (f) {
            char buf[65536];
            while (e.data.size() <= size) {
                const ssize_t n = ::read(f.fd, buf, sizeof(buf));
                if (n < 0 && errno == EINTR) continue;
                if (n <= 0) break;
                e.data.append(buf, static_cast<std::size_t>(n));
            }
        }
        if (!f || e.data.size() != size) e = unkept('f', st);
        else room -= e.data.size();
    } else {
        e = unkept('o', st);
    }
    out[as] = std::move(e);
}

// Whether the file `name`, of the size of `was`, still holds its bytes.
bool same_bytes(int parent, const std::string& name, const std::string& was) {
    const Fd f = open_file(parent, name);
    if (!f) return false;
    std::size_t done = 0;
    char buf[65536];
    for (;;) {
        const ssize_t n = ::read(f.fd, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        if (n == 0) return done == was.size();
        const std::size_t got = static_cast<std::size_t>(n);
        if (got > was.size() - done || was.compare(done, got, buf, got) != 0) return false;
        done += got;
    }
}

// Removes `name` in `parent`, whatever it is, following no link. Each directory met is first moved up beside the
// others, so a tree of any depth takes two descriptors and no stack.
void remove_tree_at(int parent, const std::string& name) {
    if (::unlinkat(parent, name.c_str(), 0) == 0 || errno == ENOENT) return;
    tried(::fchmodat(parent, name.c_str(), 0700, AT_SYMLINK_NOFOLLOW));
    const Fd top(::openat(parent, name.c_str(), kDir));
    if (top) {
        std::vector<std::string> dirs;
        // A name nothing there has: the command could have made any name it could guess.
        std::random_device random;
        const std::string gone = ".nexus-gone-" + std::to_string(random()) + std::to_string(random()) + "-";
        std::uint64_t moved = 0;
        auto drop = [&](int dir, const std::string& n) {
            if (::unlinkat(dir, n.c_str(), 0) == 0 || ::unlinkat(dir, n.c_str(), AT_REMOVEDIR) == 0) return;
            struct stat st{};
            if (::fstatat(dir, n.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode)) return;
            const Fd sub(::openat(dir, n.c_str(), kDir));
            if (sub) tried(::fchmod(sub.fd, 0700));
            else tried(::fchmodat(dir, n.c_str(), 0700, AT_SYMLINK_NOFOLLOW));
            if (dir == top.fd) {
                dirs.push_back(n);
                return;
            }
            const std::string up = gone + std::to_string(++moved);
            if (::renameat(dir, n.c_str(), top.fd, up.c_str()) == 0) dirs.push_back(up);
        };
        for (const std::string& n : names_in(top.fd)) drop(top.fd, n);
        while (!dirs.empty()) {
            const std::string at = std::move(dirs.back());
            dirs.pop_back();
            {
                const Fd dir(::openat(top.fd, at.c_str(), kDir));
                if (dir) {
                    for (const std::string& n : names_in(dir.fd)) drop(dir.fd, n);
                }
            }
            tried(::unlinkat(top.fd, at.c_str(), AT_REMOVEDIR));
        }
    }
    tried(::unlinkat(parent, name.c_str(), AT_REMOVEDIR));
}

void write_entry(int parent, const std::string& name, const ProtectedPaths::Entry& e) {
    if (e.kind == 'l') {
        tried(::symlinkat(e.data.c_str(), parent, name.c_str()));
        return;
    }
    if (e.kind == 'd') {
        tried(::mkdirat(parent, name.c_str(), 0700));
        return;
    }
    if (e.kind != 'f' || !e.kept) return;
    const Fd f(::openat(parent, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (!f) return;
    std::size_t done = 0;
    while (done < e.data.size()) {
        const ssize_t n = ::write(f.fd, e.data.data() + done, e.data.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        done += static_cast<std::size_t>(n);
    }
    tried(::fchmod(f.fd, static_cast<mode_t>(e.mode)));
}

// Writes what is beneath `as` in `tree` into `parent`/`name`, and the directory's own mode last.
void write_tree(int parent, const std::string& name, const std::string& as, const ProtectedPaths::Tree& tree) {
    const auto at = tree.find(as);
    if (at == tree.end()) return;
    write_entry(parent, name, at->second);
    if (at->second.kind != 'd') return;
    const Fd dir(::openat(parent, name.c_str(), kDir));
    if (!dir) return;
    const std::string beneath = as.empty() ? std::string() : as + "/";
    for (auto it = tree.lower_bound(beneath); it != tree.end(); ++it) {
        if (it->first.compare(0, beneath.size(), beneath) != 0) break;
        const std::string rest = it->first.substr(beneath.size());
        if (rest.empty() || rest.find('/') != std::string::npos) continue;
        write_tree(dir.fd, rest, it->first, tree);
    }
    tried(::fchmod(dir.fd, static_cast<mode_t>(at->second.mode)));
}

// Makes `parent`/`name` what `before` has as `as`, touching only what differs, and says whether anything did. What
// could not be held is compared by its times and left as it is, never removed for another file's sake. Nothing of what
// is there now is held, so a command that filled a protected directory costs no memory.
bool put_back(int parent, const std::string& name, const std::string& as, const ProtectedPaths::Tree& before) {
    struct stat st{};
    const bool there = ::fstatat(parent, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0;
    const auto at = before.find(as);
    if (at == before.end()) {
        if (there) remove_tree_at(parent, name);
        return there;
    }
    const ProtectedPaths::Entry& was = at->second;
    if (!was.kept) return !there || times_of(st) != was.data;
    const char kind = !there ? '-' : S_ISLNK(st.st_mode) ? 'l' : S_ISDIR(st.st_mode) ? 'd' : S_ISREG(st.st_mode) ? 'f' : 'o';
    const bool same_mode = there && static_cast<std::uint32_t>(st.st_mode & 07777) == was.mode;
    if (kind == 'd' && was.kind == 'd') {
        bool changed = !same_mode;
        if (changed) tried(::fchmodat(parent, name.c_str(), 0700, AT_SYMLINK_NOFOLLOW));
        const Fd dir(::openat(parent, name.c_str(), kDir));
        if (!dir) return true;
        const std::string beneath = as.empty() ? std::string() : as + "/";
        for (const std::string& n : names_in(dir.fd)) changed = put_back(dir.fd, n, beneath + n, before) || changed;
        for (auto it = before.upper_bound(beneath); it != before.end(); ++it) {
            if (it->first.compare(0, beneath.size(), beneath) != 0) break;
            const std::string n = it->first.substr(beneath.size());
            struct stat child{};
            if (n.find('/') != std::string::npos || ::fstatat(dir.fd, n.c_str(), &child, AT_SYMLINK_NOFOLLOW) == 0) continue;
            write_tree(dir.fd, n, it->first, before);
            changed = true;
        }
        if (!same_mode) tried(::fchmod(dir.fd, static_cast<mode_t>(was.mode)));
        return changed;
    }
    if (kind == was.kind && kind == 'l' && link_target(parent, name) == was.data) return false;
    if (kind == was.kind && kind == 'f' && same_mode && static_cast<std::uint64_t>(st.st_size) == was.data.size() &&
        same_bytes(parent, name, was.data)) {
        return false;
    }
    if (there) remove_tree_at(parent, name);
    write_tree(parent, name, as, before);
    return true;
}

}  // namespace

std::string protected_path_that_is_a_link(const std::string& project) {
    const Fd root = open_project(project);
    if (!root) return {};
    auto is_link = [](int dir, const std::string& name) {
        struct stat st{};
        return ::fstatat(dir, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(st.st_mode);
    };
    if (is_link(root.fd, ".git")) return ".git";
    for (const std::string_view rel : kProtectedProjectPaths) {
        const Place p = place_of(rel);
        const Fd in(::openat(root.fd, p.dir.empty() ? "." : p.dir.c_str(), kDir));
        if (in && is_link(in.fd, p.name)) return std::string(rel);
    }
    return {};
}

ProtectedPaths::ProtectedPaths(std::string project) : project_(std::move(project)) {
    const Fd root = open_project(project_);
    if (!root) return;
    std::size_t room = kKeptOfAll;
    for (std::size_t i = 0; i < kProtectedProjectPaths.size(); ++i) {
        const Place p = place_of(kProtectedProjectPaths[i]);
        const Fd in(::openat(root.fd, p.dir.empty() ? "." : p.dir.c_str(), kDir));
        if (in) read_tree(in.fd, p.name, "", 0, room, before_[i]);
    }
}

std::string ProtectedPaths::restore_changed() const {
    const Fd root = open_project(project_);
    if (!root) return {};
    std::string first;
    for (std::size_t i = 0; i < kProtectedProjectPaths.size(); ++i) {
        const std::string rel(kProtectedProjectPaths[i]);
        const Place p = place_of(rel);
        const Tree& before = before_[i];
        if (!p.dir.empty() && !before.empty()) {
            // .git itself: a link or a file put in its place goes before anything is written beneath that name.
            struct stat st{};
            if (::fstatat(root.fd, p.dir.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISDIR(st.st_mode)) {
                tried(::unlinkat(root.fd, p.dir.c_str(), 0));
            }
            tried(::mkdirat(root.fd, p.dir.c_str(), 0755));
        }
        const Fd in(::openat(root.fd, p.dir.empty() ? "." : p.dir.c_str(), kDir));
        if (in && put_back(in.fd, p.name, "", before) && first.empty()) first = rel;
    }
    return first;
}

#endif

void ProtectedProject::enter() {
    std::lock_guard<std::mutex> lock(mu_);
    if (inside_++ == 0) before_.emplace(project_);
}

std::string ProtectedProject::leave() {
    std::lock_guard<std::mutex> lock(mu_);
    const std::string changed = before_->restore_changed();
    if (--inside_ == 0) before_.reset();
    return changed;
}

}  // namespace nexus::app::engine
