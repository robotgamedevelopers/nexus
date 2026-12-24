#include "app/engine/protected_paths.h"

#include <chrono>

#if !defined(_WIN32)
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <random>
#include <utility>
#include <vector>
#endif

namespace nexus::app::engine {

#if defined(_WIN32)

std::string protected_path_that_is_a_link(const std::string&) { return {}; }
ProtectedPaths::ProtectedPaths(std::string project, const Stop&) : project_(std::move(project)) {}
std::string ProtectedPaths::restore_changed(const Stop&) const { return {}; }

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
    int release() { return std::exchange(fd, -1); }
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

// Each name in the directory open as `dir`, one at a time: a directory may hold more than there is memory for. Ends
// when `on` says so.
template <typename On>
void each_name(int dir, On&& on) {
    const int copy = ::openat(dir, ".", kDir);
    if (copy < 0) return;
    DIR* d = ::fdopendir(copy);
    if (d == nullptr) {
        ::close(copy);
        return;
    }
    while (const dirent* e = ::readdir(d)) {
        const std::string n = e->d_name;
        if (n != "." && n != ".." && !on(n)) break;
    }
    ::closedir(d);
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

// What one entry costs beside its bytes: its key and the map's own.
constexpr std::size_t kEntryCost = 256;

// The folder `rel` beneath `name` in `parent`, each step a real folder.
Fd open_beneath(int parent, const std::string& name, const std::string& rel) {
    Fd at(::openat(parent, name.c_str(), kDir));
    for (std::size_t from = 0; at && from < rel.size();) {
        const std::size_t end = std::min(rel.find('/', from), rel.size());
        Fd next(::openat(at.fd, rel.substr(from, end - from).c_str(), kDir));
        std::swap(at.fd, next.fd);
        from = end + 1;
    }
    return at;
}

// The entry `name` in `parent`, which is no folder.
ProtectedPaths::Entry entry_of(int parent, const std::string& name, const struct stat& st, std::size_t& room) {
    ProtectedPaths::Entry e;
    e.mode = static_cast<std::uint32_t>(st.st_mode & 07777);
    if (S_ISLNK(st.st_mode)) {
        e.kind = 'l';
        e.data = link_target(parent, name);
        if (e.data.size() > room) return unkept('l', st);
        room -= e.data.size();
        return e;
    }
    if (!S_ISREG(st.st_mode)) return unkept('o', st);
    const std::uint64_t size = static_cast<std::uint64_t>(st.st_size);
    const Fd f = size <= kKeptBytes && size <= room ? open_file(parent, name) : Fd();
    if (f) {
        std::vector<char> buf(65536);  // not on a worker's stack, which may be small
        while (e.data.size() <= size) {
            const ssize_t n = ::read(f.fd, buf.data(), buf.size());
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            e.data.append(buf.data(), static_cast<std::size_t>(n));
        }
    }
    if (!f || e.data.size() != size) return unkept('f', st);
    room -= e.data.size();
    return e;
}

// Reads `parent`/`name` level by level: all of one before anything deeper, so that what does not fit in `room` (the
// files' bytes, the names and the entries together) is what lies deepest. A folder whose names do not fit, or too deep,
// is told by its own times alone: a file added to it or taken from it, not one rewritten in it.
void read_tree(int parent, const std::string& name, std::size_t& room, const ProtectedPaths::Stop& stop,
               ProtectedPaths::Tree& out) {
    struct stat st{};
    if (::fstatat(parent, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) return;
    // A folder is not held until its names have been read and fit.
    const auto entry = [&room](int dir, const std::string& n, const struct stat& s) {
        return S_ISDIR(s.st_mode) ? unkept('d', s) : entry_of(dir, n, s, room);
    };
    out[""] = entry(parent, name, st);
    std::vector<std::string> level;
    if (S_ISDIR(st.st_mode)) level.push_back("");
    for (int depth = 0; !level.empty(); ++depth) {
        std::vector<std::string> deeper;
        for (const std::string& folder : level) {
            const Fd dir(depth < kDepth && !stop() ? open_beneath(parent, name, folder).release() : -1);
            std::vector<std::string> names;
            std::size_t cost = 0;
            bool fits = static_cast<bool>(dir);
            if (dir) {
                each_name(dir.fd, [&](const std::string& n) {
                    cost += folder.size() + n.size() + kEntryCost;
                    names.push_back(n);
                    return fits = cost <= room && !stop();
                });
            }
            if (!fits) continue;
            room -= cost;
            out[folder].kept = true;
            out[folder].data.clear();
            for (const std::string& n : names) {
                struct stat child{};
                if (::fstatat(dir.fd, n.c_str(), &child, AT_SYMLINK_NOFOLLOW) != 0) continue;
                const std::string as = folder.empty() ? n : folder + "/" + n;
                out[as] = entry(dir.fd, n, child);
                if (S_ISDIR(child.st_mode)) deeper.push_back(as);
            }
        }
        level = std::move(deeper);
    }
}

// Whether the file `name`, of the size of `was`, still holds its bytes.
bool same_bytes(int parent, const std::string& name, const std::string& was) {
    const Fd f = open_file(parent, name);
    if (!f) return false;
    std::size_t done = 0;
    std::vector<char> buf(65536);  // not on a worker's stack, which may be small
    for (;;) {
        const ssize_t n = ::read(f.fd, buf.data(), buf.size());
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        if (n == 0) return done == was.size();
        const std::size_t got = static_cast<std::size_t>(n);
        if (got > was.size() - done || was.compare(done, got, buf.data(), got) != 0) return false;
        done += got;
    }
}

// Removes `name` in `parent`, whatever it is, following no link. A folder met in it is emptied by moving its own folders
// up beside it, so a tree of any depth takes no stack and one of any width no memory. It goes on until the folder is
// empty or `stop` says so: something left running may be filling it.
void remove_tree_at(int parent, const std::string& name, const ProtectedPaths::Stop& stop) {
    if (::unlinkat(parent, name.c_str(), 0) == 0 || errno == ENOENT) return;
    tried(::fchmodat(parent, name.c_str(), 0700, AT_SYMLINK_NOFOLLOW));
    const Fd top(::openat(parent, name.c_str(), kDir));
    // A name nothing there has: the command could have made any name it could guess.
    std::random_device random;
    const std::string gone = ".nexus-gone-" + std::to_string(random()) + std::to_string(random()) + "-";
    std::uint64_t moved = 0;
    auto drop = [](int dir, const std::string& n) {
        return ::unlinkat(dir, n.c_str(), 0) == 0 || ::unlinkat(dir, n.c_str(), AT_REMOVEDIR) == 0;
    };
    for (bool more = static_cast<bool>(top); more && !stop();) {
        more = false;
        each_name(top.fd, [&](const std::string& n) {
            if (drop(top.fd, n)) return !stop();
            tried(::fchmodat(top.fd, n.c_str(), 0700, AT_SYMLINK_NOFOLLOW));
            const Fd dir(::openat(top.fd, n.c_str(), kDir));
            if (!dir) return !stop();
            each_name(dir.fd, [&](const std::string& in) {
                if (drop(dir.fd, in)) return !stop();
                tried(::fchmodat(dir.fd, in.c_str(), 0700, AT_SYMLINK_NOFOLLOW));
                if (::renameat(dir.fd, in.c_str(), top.fd, (gone + std::to_string(++moved)).c_str()) == 0) more = true;
                return !stop();
            });
            if (::unlinkat(top.fd, n.c_str(), AT_REMOVEDIR) == 0) more = true;
            return !stop();
        });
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
bool put_back(int parent, const std::string& name, const std::string& as, const ProtectedPaths::Tree& before,
              const ProtectedPaths::Stop& stop) {
    struct stat st{};
    const bool there = ::fstatat(parent, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0;
    const auto at = before.find(as);
    if (at == before.end()) {
        if (there) remove_tree_at(parent, name, stop);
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
        // What was there first: the rest may be more than there is time for.
        for (auto it = before.upper_bound(beneath); it != before.end() && !stop(); ++it) {
            if (it->first.compare(0, beneath.size(), beneath) != 0) break;
            const std::string n = it->first.substr(beneath.size());
            if (n.find('/') != std::string::npos) continue;
            changed = put_back(dir.fd, n, it->first, before, stop) || changed;
        }
        // Again until a reading finds none: some file systems pass over names while others are removed.
        for (bool more = true; more && !stop();) {
            more = false;
            each_name(dir.fd, [&](const std::string& n) {
                if (before.find(beneath + n) == before.end()) {
                    remove_tree_at(dir.fd, n, stop);
                    struct stat left{};
                    more = more || ::fstatat(dir.fd, n.c_str(), &left, AT_SYMLINK_NOFOLLOW) != 0;
                    changed = true;
                }
                return !stop();
            });
        }
        if (!same_mode) tried(::fchmod(dir.fd, static_cast<mode_t>(was.mode)));
        return changed;
    }
    if (kind == was.kind && kind == 'l' && link_target(parent, name) == was.data) return false;
    if (kind == was.kind && kind == 'f' && same_mode && static_cast<std::uint64_t>(st.st_size) == was.data.size() &&
        same_bytes(parent, name, was.data)) {
        return false;
    }
    if (there) remove_tree_at(parent, name, stop);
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

ProtectedPaths::ProtectedPaths(std::string project, const Stop& stop) : project_(std::move(project)) {
    const Fd root = open_project(project_);
    if (!root) return;
    std::size_t room = kKeptOfAll;
    struct stat git{};
    was_folder_ = ::fstatat(root.fd, ".git", &git, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(git.st_mode);
    if (!was_folder_) read_tree(root.fd, ".git", room, stop, git_);
    for (std::size_t i = 0; i < kProtectedProjectPaths.size(); ++i) {
        const Place p = place_of(kProtectedProjectPaths[i]);
        const Fd in(::openat(root.fd, p.dir.empty() ? "." : p.dir.c_str(), kDir));
        if (in) read_tree(in.fd, p.name, room, stop, before_[i]);
    }
}

std::string ProtectedPaths::restore_changed(const Stop& stop) const {
    const Fd root = open_project(project_);
    if (!root) return {};
    std::string first;
    // .git itself: a file or a link in its place names another folder as the repository, hooks, configuration and all.
    struct stat st{};
    const bool there = ::fstatat(root.fd, ".git", &st, AT_SYMLINK_NOFOLLOW) == 0;
    const bool folder = there && S_ISDIR(st.st_mode);
    if (was_folder_ && !folder) {
        if (there) tried(::unlinkat(root.fd, ".git", 0));
        tried(::mkdirat(root.fd, ".git", 0755));
        first = ".git";
    } else if (!was_folder_ && !(folder && git_.empty()) && put_back(root.fd, ".git", "", git_, stop)) {
        first = ".git";
    }
    for (std::size_t i = 0; i < kProtectedProjectPaths.size(); ++i) {
        const std::string rel(kProtectedProjectPaths[i]);
        const Place p = place_of(rel);
        const Fd in(::openat(root.fd, p.dir.empty() ? "." : p.dir.c_str(), kDir));
        if (in && put_back(in.fd, p.name, "", before_[i], stop) && first.empty()) first = rel;
    }
    return first;
}

#endif

namespace {

// How long the reading, and the putting back, of one project's protected paths may take. Past it something the AI left
// running is outpacing the server, and the engine's close waits for this.
constexpr std::chrono::seconds kAtMost{10};
// The same for a command that was stopped: the person, a restart or the engine's close waits for it.
constexpr std::chrono::seconds kStopped{2};

ProtectedPaths::Stop after(std::chrono::seconds time, const std::atomic<bool>& cancel) {
    return [end = std::chrono::steady_clock::now() + time, &cancel]() {
        return cancel.load() || std::chrono::steady_clock::now() >= end;
    };
}

}  // namespace

std::unique_ptr<ProtectedProject::Hold> ProtectedProject::hold(std::shared_ptr<ProtectedProject> project,
                                                                const std::atomic<bool>& cancel) {
    if (!project->enter(cancel)) return nullptr;
    return std::unique_ptr<Hold>(new Hold(std::move(project)));
}

bool ProtectedProject::enter(const std::atomic<bool>& cancel) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!before_.has_value()) {
        const auto stop = after(kAtMost, cancel);
        before_.emplace(project_, stop);
        if (cancel.load()) {  // read in part: no command is held to it
            before_.reset();
            return false;
        }
    }
    ++inside_;
    return true;
}

std::string ProtectedProject::leave(const std::atomic<bool>* cancel) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto stopped = [cancel]() { return cancel == nullptr || cancel->load(); };
    if (stopped() && inside_ > 1) {  // nobody is told what this finds; the last of them puts it right for all
        --inside_;
        return {};
    }
    auto end = std::chrono::steady_clock::now() + kAtMost;
    bool seen = false;
    const ProtectedPaths::Stop stop = [&]() {
        const auto now = std::chrono::steady_clock::now();
        if (!seen && stopped()) {
            seen = true;
            end = std::min(end, now + kStopped);
        }
        return now >= end;
    };
    const std::string changed = before_->restore_changed(stop);
    // Cut short, what was found is kept: the next command's end goes on with it.
    if (--inside_ == 0 && !stop()) before_.reset();
    return changed;
}

}  // namespace nexus::app::engine
