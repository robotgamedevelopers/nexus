#include "jobs/jobs.h"
#include "app/wall/nexus_dirs.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#endif
#endif

namespace nexus::app::jobs {

namespace {

const char* const kAsidePrefix = ".nexus-housekeeping-aside-";
const char* const kSpillPrefix = ".nexus-spill-";
const char* const kKeepMark = ".nexus-keep";

bool starts_with(const std::string& s, const char* prefix) {
    const std::size_t n = std::strlen(prefix);
    return s.size() >= n && s.compare(0, n, prefix) == 0;
}

std::string normalize_abs(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

bool within(const std::string& path, const std::string& root) {
    if (root.empty() || path.empty()) return false;
    if (root == "/") return path.front() == '/';
    return path == root || (path.size() > root.size() && path.compare(0, root.size(), root) == 0 && path[root.size()] == '/');
}

std::string base_name(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::string parent_of(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return (slash == std::string::npos || slash == 0) ? std::string("/") : path.substr(0, slash);
}

bool is_tlc_run(const std::string& name) {
    if (name.size() < 17) return false;
    for (std::size_t i = 0; i < 17; ++i) {
        const char c = name[i];
        if ((i + 1) % 3 == 0) { if (c != '-') return false; }
        else if (c < '0' || c > '9') return false;
    }
    if (name.size() == 17) return true;
    if (name[17] != '.' || name.size() == 18) return false;
    for (std::size_t i = 18; i < name.size(); ++i) if (name[i] < '0' || name[i] > '9') return false;
    return true;
}

bool plain_abs(const std::string& p) {
    if (p.empty() || p.front() != '/' || p == "/" || p.back() == '/') return false;
    std::size_t pos = 1;
    while (pos <= p.size()) {
        const std::size_t end = std::min(p.find('/', pos), p.size());
        const std::string part = p.substr(pos, end - pos);
        if (part.empty() || part == "." || part == "..") return false;
        pos = end + 1;
    }
    for (char ch : p) { const auto c = static_cast<unsigned char>(ch); if (c < 0x20 || c == 0x7f) return false; }
    return true;
}

}  // namespace

const char* hk_kind_name(HkKind kind) {
    switch (kind) {
        case HkKind::Build: return "build output";
        case HkKind::NodeModules: return "node_modules";
        case HkKind::Cache: return "cache";
        case HkKind::Temp: return "nexus temporary directory";
        case HkKind::Tlc: return "TLC states";
        case HkKind::Spill: return "tool output spill";
        case HkKind::Job: return "ssh job";
        case HkKind::Clone: return "clone";
        case HkKind::Leftover: return "set aside by an earlier run";
    }
    return "unknown";
}

bool is_mdworker_program_path(const std::string& program_path) {
    return program_path.find("/Metadata.framework/Versions/A/Support/mdworker") != std::string::npos;
}

bool is_protected_root(const std::string& raw_path, const std::string& raw_home) {
    const std::string path = normalize_abs(raw_path);
    if (!plain_abs(path)) return true;  // rejects "/", relative paths, control chars, dot-segments
    if (raw_home.empty()) return false;
    const std::string home = normalize_abs(raw_home);
    if (path == home) return true;
    // Ancestor of home (e.g. /Users or /home).
    if (within(home, path)) return true;
    static const char* const kProtectedSubdirs[] = {
        ".ssh", ".config", "Library", "Documents", "Desktop", "Downloads", "Pictures",
        "Movies", "Music", "Public", "Applications", ".Trash", ".gnupg", ".aws", ".kube", ".docker",
    };
    for (const std::string& own : wall::nexus_dirs(home, {})) {
        if (within(path, own)) return true;
    }
    for (const char* sub : kProtectedSubdirs) {
        if (within(path, home + "/" + sub)) return true;
    }
    return false;
}

bool process_start_unix_seconds(std::int64_t pid, std::int64_t& out_start_unix) {
    out_start_unix = 0;
    if (pid <= 0) return false;
#if defined(__APPLE__)
    proc_bsdinfo info{};
    if (proc_pidinfo(static_cast<int>(pid), PROC_PIDTBSDINFO, 0, &info, static_cast<int>(sizeof info)) !=
        static_cast<int>(sizeof info)) {
        return false;
    }
    out_start_unix = static_cast<std::int64_t>(info.pbi_start_tvsec);
    return true;
#elif defined(_WIN32)
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (proc == nullptr) return false;
    FILETIME create_ft{}, exit_ft{}, kern_ft{}, user_ft{};
    BOOL ok = GetProcessTimes(proc, &create_ft, &exit_ft, &kern_ft, &user_ft);
    CloseHandle(proc);
    if (!ok) return false;
    ULARGE_INTEGER ui{};
    ui.LowPart = create_ft.dwLowDateTime;
    ui.HighPart = create_ft.dwHighDateTime;
    if (ui.QuadPart < 116444736000000000ULL) return false;
    out_start_unix = static_cast<std::int64_t>((ui.QuadPart - 116444736000000000ULL) / 10000000ULL);
    return true;
#else
    const long ticks = ::sysconf(_SC_CLK_TCK);
    if (ticks <= 0) return false;
    std::int64_t boot_time = -1;
    {
        std::ifstream stat_in("/proc/stat");
        std::string line;
        while (std::getline(stat_in, line)) {
            if (line.rfind("btime ", 0) == 0) {
                std::int64_t v = 0;
                const char* p = line.c_str() + 6;
                const auto r = std::from_chars(p, line.data() + line.size(), v);
                if (r.ec == std::errc{} && r.ptr == line.data() + line.size()) boot_time = v;
                break;
            }
        }
    }
    if (boot_time < 0) return false;
    const int fd = ::open(("/proc/" + std::to_string(pid) + "/stat").c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char bytes[1024];
    const ssize_t n = ::read(fd, bytes, sizeof bytes);
    ::close(fd);
    if (n <= 0) return false;
    std::string stat_str(bytes, static_cast<std::size_t>(n));
    const std::size_t paren = stat_str.rfind(')');
    if (paren == std::string::npos) return false;
    std::size_t pos = paren + 1;
    for (int field = 3; field <= 22; ++field) {
        while (pos < stat_str.size() && stat_str[pos] == ' ') ++pos;
        const std::size_t end = std::min(stat_str.find(' ', pos), stat_str.size());
        if (field == 22) {
            std::uint64_t start_ticks = 0;
            const auto r = std::from_chars(stat_str.data() + pos, stat_str.data() + end, start_ticks);
            if (r.ec != std::errc{} || r.ptr != stat_str.data() + end) return false;
            out_start_unix = boot_time + static_cast<std::int64_t>(start_ticks / static_cast<std::uint64_t>(ticks));
            return true;
        }
        pos = end;
    }
    return false;
#endif
}

bool verify_housekeep_adopt(const HkAdoptRecord& recorded, bool is_live_child, bool has_actual_start,
                            std::int64_t actual_start_unix, std::string& reason_out) {
    if (recorded.pid <= 0) { reason_out = "invalid recorded pid"; return false; }
    if (!is_live_child) { reason_out = "recorded process is not a live child"; return false; }
    if (!has_actual_start) { reason_out = "process start time unavailable"; return false; }
    if (std::abs(actual_start_unix - recorded.started_unix) > 2) {
        reason_out = "skipping stale status for pid " + std::to_string(recorded.pid) + " (start time mismatch)";
        return false;
    }
    reason_out = "adopted";
    return true;
}

#if !defined(_WIN32)
namespace {

struct ScopedFd {
    int fd = -1;
    ScopedFd() = default;
    explicit ScopedFd(int f) : fd(f) {}
    ~ScopedFd() { reset(); }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    ScopedFd(ScopedFd&& o) noexcept : fd(o.fd) { o.fd = -1; }
    ScopedFd& operator=(ScopedFd&& o) noexcept {
        if (this != &o) { reset(); fd = o.fd; o.fd = -1; }
        return *this;
    }
    void reset(int f = -1) { if (fd >= 0) ::close(fd); fd = f; }
    int release() { int f = fd; fd = -1; return f; }
    explicit operator bool() const { return fd >= 0; }
};

std::string resolve_path(const std::string& p) {
    char buf[PATH_MAX];
    return ::realpath(p.c_str(), buf) ? std::string(buf) : std::string();
}

std::string resolve_fd(int fd, const std::string& fallback) {
#if defined(__APPLE__)
    char buf[PATH_MAX];
    if (::fcntl(fd, F_GETPATH, buf) == 0) return std::string(buf);
#else
    char buf[PATH_MAX];
    const std::string link = "/proc/self/fd/" + std::to_string(fd);
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof buf);
    if (n > 0 && n < static_cast<ssize_t>(sizeof buf)) return std::string(buf, static_cast<std::size_t>(n));
#endif
    return resolve_path(fallback);
}

std::string read_head_at(int dirfd, const char* name, uid_t uid, std::size_t max) {
    ScopedFd fd(::openat(dirfd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (!fd) return {};
    struct stat st{};
    if (::fstat(fd.fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != uid) return {};
    std::string text(max, '\0');
    std::size_t total = 0;
    while (total < max) {
        const ssize_t n = ::read(fd.fd, &text[total], max - total);
        if (n > 0) total += static_cast<std::size_t>(n);
        else if (n < 0 && errno == EINTR) continue;
        else break;
    }
    text.resize(total);
    return text;
}

std::string cmake_home_at(int dirfd, uid_t uid) {
    const std::string text = read_head_at(dirfd, "CMakeCache.txt", uid, 1024 * 1024);
    if (text.empty()) return {};
    std::istringstream in(text);
    std::string line;
    const std::string key = "CMAKE_HOME_DIRECTORY:INTERNAL=";
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind(key, 0) == 0) return line.substr(key.size());
    }
    return {};
}

std::vector<std::string> process_paths() {
    std::vector<std::string> out;
#if defined(__APPLE__)
    const int count = proc_listallpids(nullptr, 0);
    if (count <= 0) return out;
    std::vector<pid_t> pids(static_cast<std::size_t>(count) + 64);
    const int n = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
    for (int i = 0; i < n; ++i) {
        const pid_t pid = pids[static_cast<std::size_t>(i)];
        if (pid <= 0) continue;
        char program[PROC_PIDPATHINFO_MAXSIZE];
        const bool has_prog = proc_pidpath(pid, program, sizeof program) > 0;
        if (has_prog && is_mdworker_program_path(program)) continue;
        if (has_prog) out.emplace_back(program);
        proc_vnodepathinfo vpi{};
        if (proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &vpi, sizeof vpi) == static_cast<int>(sizeof vpi) &&
            vpi.pvi_cdir.vip_path[0] != 0) {
            out.emplace_back(vpi.pvi_cdir.vip_path);
        }
        const int size = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, nullptr, 0);
        if (size <= 0) continue;
        std::vector<proc_fdinfo> fds(static_cast<std::size_t>(size) / sizeof(proc_fdinfo) + 16);
        const int got = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds.data(), static_cast<int>(fds.size() * sizeof(proc_fdinfo)));
        if (got <= 0) continue;
        for (std::size_t k = 0; k < static_cast<std::size_t>(got) / sizeof(proc_fdinfo); ++k) {
            if (fds[k].proc_fdtype != PROX_FDTYPE_VNODE) continue;
            vnode_fdinfowithpath vi{};
            if (proc_pidfdinfo(pid, fds[k].proc_fd, PROC_PIDFDVNODEPATHINFO, &vi, sizeof vi) ==
                    static_cast<int>(sizeof vi) && vi.pvip.vip_path[0] != 0) {
                out.emplace_back(vi.pvip.vip_path);
            }
        }
    }
#else
    DIR* proc = ::opendir("/proc");
    if (!proc) return out;
    auto read_lnk = [&](const std::string& p) {
        char buf[PATH_MAX];
        const ssize_t len = ::readlink(p.c_str(), buf, sizeof buf - 1);
        if (len > 0 && buf[0] == '/') out.emplace_back(buf, static_cast<std::size_t>(len));
    };
    while (dirent* e = ::readdir(proc)) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        const std::string base = std::string("/proc/") + e->d_name;
        read_lnk(base + "/cwd");
        read_lnk(base + "/exe");
        DIR* fds = ::opendir((base + "/fd").c_str());
        if (!fds) continue;
        while (dirent* f = ::readdir(fds)) {
            if (f->d_name[0] != '.') read_lnk(base + "/fd/" + f->d_name);
        }
        ::closedir(fds);
    }
    ::closedir(proc);
#endif
    return out;
}

std::string find_git_binary() {
    std::string path_env;
    if (core::platform::environment_value("PATH", path_env)) {
        std::istringstream ss(path_env);
        std::string dir;
        while (std::getline(ss, dir, ':')) {
            if (dir.empty()) continue;
            const std::string cand = dir + "/git";
            if (::access(cand.c_str(), X_OK) == 0) return cand;
        }
    }
    for (const char* p : {"/usr/bin/git", "/opt/homebrew/bin/git", "/usr/local/bin/git"}) {
        if (::access(p, X_OK) == 0) return p;
    }
    return {};
}

bool run_git(const std::string& dir, const std::vector<std::string>& args, std::string& stdout_out) {
    stdout_out.clear();
    const std::string git_bin = find_git_binary();
    if (git_bin.empty()) return false;
    Handle a, b;
    if (!core::platform::local_pair(a, b).ok()) return false;
    core::platform::SpawnOptions opts;
    opts.argv = {git_bin, "-C", dir};
    opts.argv.insert(opts.argv.end(), args.begin(), args.end());
    opts.inherit_environment = false;
    for (const std::string& e : core::platform::environment_entries()) {
        if (e.rfind("GIT_", 0) != 0) opts.environment.push_back(e);
    }
    opts.environment.emplace_back("GIT_OPTIONAL_LOCKS=0");
    opts.environment.emplace_back("GIT_TERMINAL_PROMPT=0");
    opts.handles = {{1, b.get()}};
    core::platform::Process proc;
    Status s = core::platform::Process::spawn(opts, proc);
    b.reset();
    if (!s.ok()) return false;
    char buf[4096];
    std::size_t got = 0;
    while (core::platform::read_some(a, buf, sizeof buf, got).ok() && got > 0) stdout_out.append(buf, got);
    core::platform::ExitStatus es;
    if (!proc.wait(es).ok()) return false;
    return !es.signaled && es.code == 0;
}

// The tree's newest time and size, and whether a keep mark is anywhere in it (`keep`; any owner, any type: a mark is
// never missed for being someone else's). As v1.0.80's sumTreeAt (src/server/housekeeping_posix.cpp:177,
// docs/housekeeping.md, "What a person marks"), and stricter: any part of the tree the search cannot examine counts as
// holding a mark, because erase opens such a part up (fchmod) and empties it, so a mark it could not see would go.
// That is a directory that cannot be opened or listed (any error but ENOENT, which is a part already gone), an entry
// that cannot be examined (a 0400 directory lists its names but fstatat fails in it), a read error part way through a
// listing, and a subdirectory owned by another user or on another device (never entered). Links are not followed.
// There is no time or depth bound: the caller runs it off the engine's loop.
void sum_tree_at(int raw_fd, const struct stat& root_st, dev_t expected_dev, uid_t uid,
                 std::int64_t& newest, std::int64_t& bytes, bool& keep) {
    bytes += static_cast<std::int64_t>(root_st.st_blocks) * 512;
    DIR* d = ::fdopendir(raw_fd);
    if (!d) { ::close(raw_fd); keep = true; return; }
    const int d_fd = ::dirfd(d);
    std::vector<std::string> subdirs;
    for (;;) {
        errno = 0;
        dirent* e = ::readdir(d);
        if (e == nullptr) {
            if (errno != 0) keep = true;  // the listing ended on an error, not at its end
            break;
        }
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
        if (std::strcmp(e->d_name, kKeepMark) == 0) keep = true;
        struct stat st{};
        if (::fstatat(d_fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            if (errno != ENOENT) keep = true;
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (st.st_uid != uid || st.st_dev != expected_dev) keep = true;  // could not be searched
            else subdirs.emplace_back(e->d_name);
        } else if (st.st_uid == uid && !S_ISLNK(st.st_mode)) {
            newest = std::max<std::int64_t>(newest, st.st_mtime);
            bytes += static_cast<std::int64_t>(st.st_blocks) * 512;
        }
    }
    for (const std::string& sub : subdirs) {
        struct stat st{};
        ScopedFd child(::openat(d_fd, sub.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!child) {
            if (errno != ENOENT) keep = true;
            continue;
        }
        if (::fstat(child.fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != uid || st.st_dev != expected_dev) {
            keep = true;  // it changed between the listing and the open
            continue;
        }
        sum_tree_at(child.release(), st, expected_dev, uid, newest, bytes, keep);
    }
    ::closedir(d);
}

bool erase_dir_at(int parent_fd, const char* name, dev_t expected_dev, uid_t uid,
                  const std::string& display, int& err_out, std::string& failed_out) {
    auto fail = [&](int e, const std::string& where) {
        if (err_out == 0) { err_out = e; failed_out = where; }
        return false;
    };
    struct stat st{};
    if (::fstatat(parent_fd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) return fail(errno, display);
    if (!S_ISDIR(st.st_mode)) return fail(ENOTDIR, display);
    if (st.st_uid != uid) return fail(EPERM, display);
    if (st.st_dev != expected_dev) return fail(EXDEV, display);
    ScopedFd dir_fd(::openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!dir_fd) return fail(errno, display);
    if (::fstat(dir_fd.fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != uid || st.st_dev != expected_dev) {
        return fail(EPERM, display);
    }
    if ((st.st_mode & S_IRWXU) != S_IRWXU) (void)::fchmod(dir_fd.fd, (st.st_mode & 07777) | S_IRWXU);
    DIR* d = ::fdopendir(dir_fd.release());
    if (!d) return fail(errno, display);
    const int d_fd = ::dirfd(d);
    std::vector<std::string> dirs, files;
    while (dirent* e = ::readdir(d)) {
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
        struct stat cst{};
        const std::string child_path = display + "/" + e->d_name;
        if (::fstatat(d_fd, e->d_name, &cst, AT_SYMLINK_NOFOLLOW) != 0) { fail(errno, child_path); continue; }
        if (cst.st_uid != uid) { fail(EPERM, child_path); continue; }
        if (S_ISDIR(cst.st_mode)) {
            if (cst.st_dev != expected_dev) fail(EXDEV, child_path);
            else dirs.emplace_back(e->d_name);
        } else {
            files.emplace_back(e->d_name);
        }
    }
    for (const std::string& f : files) if (::unlinkat(d_fd, f.c_str(), 0) != 0) fail(errno, display + "/" + f);
    for (const std::string& s : dirs) erase_dir_at(d_fd, s.c_str(), expected_dev, uid, display + "/" + s, err_out, failed_out);
    ::closedir(d);
    if (err_out == 0 && ::unlinkat(parent_fd, name, AT_REMOVEDIR) != 0) fail(errno, display);
    return err_out == 0;
}

class PosixHousekeepFs final : public HousekeepFs {
public:
    PosixHousekeepFs(std::vector<std::string> busy, std::vector<std::string> roots)
        : busy_(std::move(busy)), roots_(sort_longest(std::move(roots))), uid_(::geteuid()) {}

    std::vector<std::string> dirs(const std::string& dir) override {
        std::vector<std::string> out;
        ScopedFd dfd = open_anchored(dir, false);
        if (!dfd) return out;
        DIR* d = ::fdopendir(dfd.release());
        if (!d) return out;
        const int raw = ::dirfd(d);
        while (dirent* e = ::readdir(d)) {
            if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
            struct stat st{};
            if (::fstatat(raw, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
            if (S_ISDIR(st.st_mode) && st.st_uid == uid_) out.emplace_back(e->d_name);
        }
        ::closedir(d);
        std::sort(out.begin(), out.end());
        return out;
    }

    HkFacts facts(const std::string& path, bool deep, bool with_git) override {
        HkFacts f;
        ScopedFd parent_fd;
        std::string leaf;
        if (!open_pinned_parent(path, parent_fd, leaf)) {
            f.symlink_or_escape = true;
            return f;
        }
        struct stat st{};
        if (::fstatat(parent_fd.fd, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0) return f;
        if (S_ISLNK(st.st_mode)) { f.symlink_or_escape = true; return f; }
        if (!S_ISDIR(st.st_mode) || st.st_uid != uid_) return f;
        ScopedFd target_fd(::openat(parent_fd.fd, leaf.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (!target_fd) { f.symlink_or_escape = true; return f; }
        if (::fstat(target_fd.fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != uid_) return f;

        f.exists = true;
        f.resolved = resolve_fd(target_fd.fd, path);
        if (!roots_.empty()) {
            const std::string* r_match = matching_root(path);
            const std::string resolved_root = r_match ? resolve_path(*r_match) : std::string();
            const std::string effective_root = resolved_root.empty() ? (r_match ? *r_match : std::string()) : resolved_root;
            if (effective_root.empty() || f.resolved.empty() || !within(f.resolved, effective_root)) {
                f.symlink_or_escape = true;
                return f;
            }
        }
        f.newest_mtime = st.st_mtime;

        struct stat sub{};
        if (::fstatat(target_fd.fd, "CMakeCache.txt", &sub, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(sub.st_mode) && sub.st_uid == uid_) {
            f.cmake_cache = true;
            const std::string home = cmake_home_at(target_fd.fd, uid_);
            const std::string real = home.empty() ? std::string() : resolve_path(home);
            f.cmake_home = real.empty() ? home : real;
        }
        f.cachedir_tag = read_head_at(target_fd.fd, "CACHEDIR.TAG", uid_, 43) ==
                         "Signature: 8a477f597d28d172789f06886806bc55";
        f.go_cache = ::fstatat(target_fd.fd, "trim.txt", &sub, AT_SYMLINK_NOFOLLOW) == 0 && sub.st_uid == uid_ &&
                     read_head_at(target_fd.fd, "README", uid_, 64)
                         .rfind("This directory holds cached build artifacts from the Go", 0) == 0;
        f.is_git = ::fstatat(target_fd.fd, ".git", &sub, AT_SYMLINK_NOFOLLOW) == 0 && sub.st_uid == uid_;
        f.keep_mark = ::fstatat(target_fd.fd, kKeepMark, &sub, AT_SYMLINK_NOFOLLOW) == 0;
        for (const char* lck : {"package-lock.json", "npm-shrinkwrap.json", "yarn.lock", "pnpm-lock.yaml", "bun.lockb", "bun.lock"}) {
            if (::fstatat(parent_fd.fd, lck, &sub, AT_SYMLINK_NOFOLLOW) == 0) { f.lock_beside = true; break; }
        }
        if (::fstatat(target_fd.fd, "collected", &sub, AT_SYMLINK_NOFOLLOW) == 0 && sub.st_uid == uid_) {
            f.job_collected = true;
            f.collected_at = sub.st_mtime;
        }
        if (deep) {
            const int dup_fd = ::fcntl(target_fd.fd, F_DUPFD_CLOEXEC, 0);
            if (dup_fd >= 0) {
                std::int64_t newest = 0, bytes = 0;
                bool keep = false;
                sum_tree_at(dup_fd, st, st.st_dev, uid_, newest, bytes, keep);
                f.newest_mtime = newest > 0 ? newest : st.st_mtime;
                f.bytes = bytes;
                f.keep_inside = keep;
            }
        }
        const std::string resolved = f.resolved;
        target_fd.reset();
        parent_fd.reset();

        const auto active = process_paths();
        auto inside = [&](const std::string& p) {
            return within(p, path) || (!resolved.empty() && within(p, resolved));
        };
        f.busy = std::any_of(active.begin(), active.end(), inside) || std::any_of(busy_.begin(), busy_.end(), inside);

        if (with_git && f.is_git) {
            const std::string& gd = resolved.empty() ? path : resolved;
            std::string st_out, stash_out, rev_out;
            const bool ok1 = run_git(gd, {"status", "--porcelain", "--untracked-files=normal"}, st_out);
            const bool ok2 = run_git(gd, {"stash", "list"}, stash_out);
            const bool ok3 = run_git(gd, {"rev-list", "-n", "1", "HEAD", "--branches", "--not", "--remotes"}, rev_out);
            f.clean_git = ok1 && st_out.empty() && ok2 && stash_out.empty();
            f.pushed_git = ok3 && rev_out.empty();
        }
        return f;
    }

    bool set_aside(const std::string& path, const std::string& aside_path, std::string& why) override {
        ScopedFd sp, dp;
        std::string sl, dl;
        if (!open_pinned_parent(path, sp, sl) || !open_pinned_parent(aside_path, dp, dl)) {
            why = "parent cannot be anchored safely";
            return false;
        }
        struct stat st{};
        if (::fstatat(sp.fd, sl.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != uid_) {
            why = "source is not an owned regular directory";
            return false;
        }
        struct stat ast{};
        if (::fstatat(dp.fd, dl.c_str(), &ast, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT) {
            why = "aside destination exists or failed";
            return false;
        }
        if (::renameat(sp.fd, sl.c_str(), dp.fd, dl.c_str()) != 0) {
            why = std::strerror(errno);
            return false;
        }
        return true;
    }

    bool erase(const std::string& path, std::string& why) override {
        ScopedFd pf;
        std::string leaf;
        if (!open_pinned_parent(path, pf, leaf)) { why = "cannot anchor path safely"; return false; }
        struct stat st{};
        if (::fstatat(pf.fd, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != uid_) {
            why = "not an owned directory";
            return false;
        }
        int err = 0;
        std::string failed;
        if (!erase_dir_at(pf.fd, leaf.c_str(), st.st_dev, uid_, path, err, failed)) {
            why = failed + ": " + std::strerror(err);
            return false;
        }
        return true;
    }

private:
    std::vector<std::string> busy_;
    std::vector<std::string> roots_;
    uid_t uid_ = 0;

    static std::vector<std::string> sort_longest(std::vector<std::string> roots) {
        roots.erase(std::remove_if(roots.begin(), roots.end(), [](const std::string& r) { return r.empty(); }), roots.end());
        std::sort(roots.begin(), roots.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
        return roots;
    }

    const std::string* matching_root(const std::string& dir) const {
        for (const std::string& r : roots_) if (within(dir, r)) return &r;
        return nullptr;
    }

    ScopedFd open_anchored(const std::string& dir, bool require_owner) const {
        if (dir.empty()) return {};
        if (roots_.empty()) {
            const int fl = O_RDONLY | O_DIRECTORY | O_CLOEXEC | (require_owner ? O_NOFOLLOW : 0);
            ScopedFd fd(::open(dir.c_str(), fl));
            struct stat st{};
            if (!fd || ::fstat(fd.fd, &st) != 0 || !S_ISDIR(st.st_mode)) return {};
            if (require_owner && st.st_uid != uid_) return {};
            return fd;
        }
        const std::string* root = matching_root(dir);
        if (root == nullptr) return {};
        ScopedFd cur(::open(root->c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        struct stat st{};
        if (!cur || ::fstat(cur.fd, &st) != 0 || !S_ISDIR(st.st_mode)) return {};
        std::size_t pos = root->size();
        if (pos < dir.size() && dir[pos] == '/') ++pos;
        while (pos < dir.size()) {
            const std::size_t end = std::min(dir.find('/', pos), dir.size());
            const std::string part = dir.substr(pos, end - pos);
            if (part.empty() || part == "." || part == "..") return {};
            ScopedFd next(::openat(cur.fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (!next || ::fstat(next.fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != uid_) return {};
            cur = std::move(next);
            pos = end + 1;
        }
        return cur;
    }

    bool open_pinned_parent(const std::string& path, ScopedFd& parent_fd, std::string& leaf) const {
        if (!plain_abs(path)) return false;
        const std::size_t slash = path.rfind('/');
        if (slash == std::string::npos) return false;
        const std::string parent = slash == 0 ? std::string("/") : path.substr(0, slash);
        leaf = path.substr(slash + 1);
        if (!roots_.empty()) {
            const bool inside = std::any_of(roots_.begin(), roots_.end(), [&](const std::string& r) {
                return path != r && within(path, r);
            });
            if (!inside) return false;
        }
        parent_fd = open_anchored(parent, roots_.empty());
        return static_cast<bool>(parent_fd);
    }
};

}  // namespace

std::unique_ptr<HousekeepFs> make_posix_housekeep_fs(std::vector<std::string> busy_paths, std::vector<std::string> roots) {
    return std::make_unique<PosixHousekeepFs>(std::move(busy_paths), std::move(roots));
}
#else
namespace {
class NullHousekeepFs final : public HousekeepFs {
public:
    std::vector<std::string> dirs(const std::string&) override { return {}; }
    HkFacts facts(const std::string&, bool, bool) override { return {}; }
    bool set_aside(const std::string&, const std::string&, std::string& why) override { why = "unsupported"; return false; }
    bool erase(const std::string&, std::string& why) override { why = "unsupported"; return false; }
};
}  // namespace
std::unique_ptr<HousekeepFs> make_posix_housekeep_fs(std::vector<std::string>, std::vector<std::string>) {
    return std::make_unique<NullHousekeepFs>();
}
#endif

// ---- Housekeeper ----

Housekeeper::Housekeeper(Clock& clock, AuditLog& audit, HousekeepFs& fs) : clock_(clock), audit_(audit), fs_(fs) {}

namespace {

bool is_kept_path(const std::string& p, const std::vector<std::string>& keep) {
    for (const std::string& k : keep) if (!k.empty() && within(p, normalize_abs(k))) return true;
    return false;
}

// A kept path inside `p` keeps `p` whole, as v1.0.80's managed() (src/server/housekeeping.cpp:181-184): a build tree
// with a pin below its top is neither a candidate nor searched. Roots are exempt (a root holding a pin is still walked).
bool holds_kept_path(const std::string& p, const std::vector<std::string>& keep) {
    for (const std::string& k : keep) if (!k.empty() && within(normalize_abs(k), p)) return true;
    return false;
}

bool classify_dir(const std::string& path, const HkFacts& f, const HkSettings& s, bool under_temp, bool under_jobs,
                  HkKind& kind_out) {
    const std::string name = base_name(path);
    if (starts_with(name, kAsidePrefix)) { kind_out = HkKind::Leftover; return true; }
    if (starts_with(name, kSpillPrefix)) { kind_out = HkKind::Spill; return true; }
    if (under_jobs && f.job_collected) { kind_out = HkKind::Job; return true; }
    if (under_temp) {
        for (const std::string& pref : s.temp_prefixes) {
            if (!pref.empty() && name.rfind(pref, 0) == 0) { kind_out = HkKind::Temp; return true; }
        }
        return false;
    }
    // Always classify a git repository/worktree as Clone BEFORE build/cache markers (fable-whole.md M23),
    // so a checkout containing CMakeCache.txt or CACHEDIR.TAG is never deleted as a 24 h Build/Cache dir.
    if (f.is_git) { kind_out = HkKind::Clone; return true; }
    if (name == "node_modules" && f.lock_beside) { kind_out = HkKind::NodeModules; return true; }
    // A build tree whose source is elsewhere, as v1.0.80 (src/server/housekeeping.cpp:204): its source is not inside it,
    // both as the file system resolves them. proj/build with source proj is a build tree; a folder holding its own
    // source (an in-source build) never is.
    if (f.cmake_cache && !f.cmake_home.empty() && !f.resolved.empty() && !within(f.cmake_home, f.resolved)) {
        kind_out = HkKind::Build;
        return true;
    }
    if (name == "target" && f.cachedir_tag) { kind_out = HkKind::Build; return true; }
    if (base_name(parent_of(path)) == "states" && is_tlc_run(name)) { kind_out = HkKind::Tlc; return true; }
    if (f.go_cache || f.cachedir_tag) { kind_out = HkKind::Cache; return true; }
    return false;
}

bool remove_enabled(HkKind k, const HkSettings& s) {
    switch (k) {
        case HkKind::Build: return s.remove_build;
        case HkKind::NodeModules: return s.remove_node_modules;
        case HkKind::Cache: return s.remove_cache;
        case HkKind::Temp: return s.remove_temp;
        case HkKind::Tlc: return s.remove_tlc;
        case HkKind::Spill: return s.remove_spill;
        case HkKind::Job: return s.remove_jobs;
        case HkKind::Clone: return s.remove_clones;
        case HkKind::Leftover: return true;
    }
    return false;
}

}  // namespace

Status Housekeeper::run(const HkSettings& settings, const std::string& reason, std::vector<HkEntryResult>& results) {
    results.clear();
    struct Candidate { std::string path; HkKind kind; bool under_temp; bool under_jobs; };
    std::vector<Candidate> candidates;

    auto scan_root = [&](const std::string& root, bool under_temp, bool under_jobs) {
        const std::string norm = normalize_abs(root);
        if (is_protected_root(norm, settings.home) || is_kept_path(norm, settings.keep)) return;
        struct Node { std::string path; int depth; };
        std::vector<Node> stack{{norm, 0}};
        while (!stack.empty()) {
            Node cur = std::move(stack.back());
            stack.pop_back();
            if (cur.depth >= settings.max_depth) continue;
            for (const std::string& sub : fs_.dirs(cur.path)) {
                const std::string child = cur.path + "/" + sub;
                if (is_kept_path(child, settings.keep) || holds_kept_path(child, settings.keep)) continue;
                const HkFacts f = fs_.facts(child, false, false);
                if (!f.exists || f.symlink_or_escape || f.keep_mark) continue;
                HkKind kind;
                if (classify_dir(child, f, settings, under_temp, under_jobs, kind)) {
                    candidates.push_back({child, kind, under_temp, under_jobs});
                } else if (!under_temp && !under_jobs) {
                    stack.push_back({child, cur.depth + 1});
                }
            }
        }
    };

    for (const std::string& r : settings.roots) scan_root(r, false, false);
    for (const std::string& t : settings.temps) scan_root(t, true, false);
    if (!settings.jobs_dir.empty()) scan_root(settings.jobs_dir, false, true);

    std::size_t aside_seq = 0;
    const std::int64_t now = clock_.now_seconds();
    for (const Candidate& c : candidates) {
        // Claim step re-checks facts cleanly right before any rename/delete.
        const HkFacts f = fs_.facts(c.path, true, c.kind == HkKind::Clone);
        if (!f.exists || f.symlink_or_escape || f.keep_mark || f.busy) {
            results.push_back({c.path, c.kind, "kept",
                               f.symlink_or_escape ? "symlink or outside root" : (f.busy ? "in use" : "changed"), f.bytes});
            continue;
        }
        if (f.keep_inside || holds_kept_path(c.path, settings.keep)) {
            results.push_back({c.path, c.kind, "kept",
                               std::string("a ") + kKeepMark +
                                   " is inside it, or a part of it could not be searched for one",
                               f.bytes});
            continue;
        }
        HkKind rekind;
        if (!classify_dir(c.path, f, settings, c.under_temp, c.under_jobs, rekind) || rekind != c.kind) {
            results.push_back({c.path, c.kind, "kept", "reclassified", f.bytes});
            continue;
        }
        if (c.kind == HkKind::Cache && f.bytes <= settings.cache_max_bytes) {
            results.push_back({c.path, c.kind, "kept", "below cache_max_bytes", f.bytes});
            continue;
        }
        const std::int64_t ref_time = c.kind == HkKind::Job ? f.collected_at : f.newest_mtime;
        const std::int64_t need_age = c.kind == HkKind::Clone ? settings.clone_quiet_seconds
                                      : (c.kind == HkKind::Job ? settings.job_keep_seconds : settings.quiet_seconds);
        if (now - ref_time < need_age) {
            results.push_back({c.path, c.kind, "kept", "within quiet time", f.bytes});
            continue;
        }
        if (c.kind == HkKind::Clone && (!f.clean_git || !f.pushed_git)) {
            results.push_back({c.path, c.kind, "kept", "uncommitted, stashed or unpushed work", f.bytes});
            continue;
        }
        if (!remove_enabled(c.kind, settings)) {
            results.push_back({c.path, c.kind, "listed", reason, f.bytes});
            (void)audit_.record(AuditKind::housekeep_step, "housekeeper", c.path, "listed", hk_kind_name(c.kind));
            continue;
        }
        if (settings.dry_run) {
            results.push_back({c.path, c.kind, "would remove", reason, f.bytes});
            (void)audit_.record(AuditKind::housekeep_step, "housekeeper", c.path, "would remove", hk_kind_name(c.kind));
            continue;
        }
        if (c.kind == HkKind::Leftover) {
            std::string why;
            const bool ok = fs_.erase(c.path, why);
            results.push_back({c.path, c.kind, ok ? "removed" : "failed", ok ? reason : why, f.bytes});
            (void)audit_.record(AuditKind::housekeep_step, "housekeeper", c.path, ok ? "removed" : "failed", why);
            continue;
        }
        const std::string aside = parent_of(c.path) + "/" + kAsidePrefix + std::to_string(now) + "-" +
                                  std::to_string(++aside_seq) + "-" + base_name(c.path);
        std::string why;
        if (!fs_.set_aside(c.path, aside, why)) {
            results.push_back({c.path, c.kind, "failed", why, f.bytes});
            (void)audit_.record(AuditKind::housekeep_step, "housekeeper", c.path, "failed", why);
            continue;
        }
        // A mark made between the claim's search and now: search the set-aside tree again just before erasing it,
        // and put it back if a mark (or a part that cannot be searched) turned up.
        const HkFacts again = fs_.facts(aside, true, false);
        if (!again.exists) {
            results.push_back({c.path, c.kind, "failed", "it went while it was set aside", f.bytes});
            (void)audit_.record(AuditKind::housekeep_step, "housekeeper", c.path, "failed", "gone while set aside");
            continue;
        }
        if (again.symlink_or_escape || again.keep_mark || again.keep_inside) {
            std::string back_why;
            const bool back = fs_.set_aside(aside, c.path, back_why);
            const std::string kept_why = std::string("a ") + kKeepMark + " appeared in it while it was set aside";
            results.push_back({c.path, c.kind, back ? "kept" : "failed",
                               back ? kept_why : kept_why + "; it is left at " + aside + " (" + back_why + ")", f.bytes});
            (void)audit_.record(AuditKind::housekeep_step, "housekeeper", c.path, back ? "kept" : "failed", kept_why);
            continue;
        }
        const bool ok = fs_.erase(aside, why);
        results.push_back({c.path, c.kind, ok ? "removed" : "failed", ok ? reason : why, f.bytes});
        (void)audit_.record(AuditKind::housekeep_step, "housekeeper", c.path, ok ? "removed" : "failed", hk_kind_name(c.kind));
    }
    return Status{};
}

}  // namespace nexus::app::jobs
