// nexus keeps house: the real part (server/housekeeping_posix.h, docs/housekeeping.md).

#include "server/housekeeping_posix.h"

#include <dirent.h>
#include <fcntl.h>
#include <ftw.h>
#include <spawn.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#endif

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <sstream>
#include <thread>

extern char** environ;

namespace nexus::housekeeping {

namespace {

bool isDir(const std::string& path) {
    struct stat st{};
    return ::lstat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool exists(const std::string& path, struct stat* out = nullptr) {
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0) return false;
    if (out) *out = st;
    return true;
}

std::string resolve(const std::string& path) {
    char buf[PATH_MAX];
    return ::realpath(path.c_str(), buf) ? std::string(buf) : std::string();
}

std::string readHead(const std::string& path, std::size_t max) {
    std::ifstream in(path, std::ios::binary);
    std::string text(max, '\0');
    in.read(text.data(), static_cast<std::streamsize>(max));
    text.resize(static_cast<std::size_t>(in.gcount()));
    return text;
}

std::string cmakeHomeOf(const std::string& cache) {
    std::ifstream in(cache);
    std::string line;
    const std::string key = "CMAKE_HOME_DIRECTORY:INTERNAL=";
    while (std::getline(in, line))
        if (line.rfind(key, 0) == 0) return line.substr(key.size());
    return {};
}

// The paths every process this user may look at is using: working directories, programs and open files.
std::vector<std::string> processPaths() {
    std::vector<std::string> out;
#if defined(__APPLE__)
    const int count = proc_listallpids(nullptr, 0);
    if (count <= 0) return out;
    std::vector<pid_t> pids(static_cast<std::size_t>(count) + 64);
    const int n = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
    for (int i = 0; i < n; ++i) {
        const pid_t pid = pids[static_cast<std::size_t>(i)];
        if (pid <= 0) continue;
        proc_vnodepathinfo vpi{};
        if (proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &vpi, sizeof vpi) == static_cast<int>(sizeof vpi) &&
            vpi.pvi_cdir.vip_path[0] != 0)
            out.emplace_back(vpi.pvi_cdir.vip_path);
        char program[PROC_PIDPATHINFO_MAXSIZE];
        if (proc_pidpath(pid, program, sizeof program) > 0) out.emplace_back(program);
        const int size = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, nullptr, 0);
        if (size <= 0) continue;
        std::vector<proc_fdinfo> fds(static_cast<std::size_t>(size) / sizeof(proc_fdinfo) + 16);
        const int got = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds.data(), static_cast<int>(fds.size() * sizeof(proc_fdinfo)));
        if (got <= 0) continue;
        for (std::size_t k = 0; k < static_cast<std::size_t>(got) / sizeof(proc_fdinfo); ++k) {
            if (fds[k].proc_fdtype != PROX_FDTYPE_VNODE) continue;
            vnode_fdinfowithpath vi{};
            if (proc_pidfdinfo(pid, fds[k].proc_fd, PROC_PIDFDVNODEPATHINFO, &vi, sizeof vi) ==
                    static_cast<int>(sizeof vi) && vi.pvip.vip_path[0] != 0)
                out.emplace_back(vi.pvip.vip_path);
        }
    }
#else
    DIR* proc = ::opendir("/proc");
    if (!proc) return out;
    auto link = [&](const std::string& path) {
        char buf[PATH_MAX];
        const ssize_t len = ::readlink(path.c_str(), buf, sizeof buf - 1);
        if (len > 0 && buf[0] == '/') out.emplace_back(buf, static_cast<std::size_t>(len));
    };
    while (dirent* e = ::readdir(proc)) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        const std::string base = std::string("/proc/") + e->d_name;
        link(base + "/cwd");
        link(base + "/exe");
        DIR* fds = ::opendir((base + "/fd").c_str());
        if (!fds) continue;
        while (dirent* f = ::readdir(fds))
            if (f->d_name[0] != '.') link(base + "/fd/" + f->d_name);
        ::closedir(fds);
    }
    ::closedir(proc);
#endif
    return out;
}

// The tree's newest file time and size on disk, links not followed, staying on one volume.
thread_local std::int64_t treeNewest = 0;
thread_local std::int64_t treeBytes = 0;
int sumEntry(const char*, const struct stat* st, int type, struct FTW*) {
    if (type != FTW_D && type != FTW_DP && type != FTW_DNR) treeNewest = std::max<std::int64_t>(treeNewest, st->st_mtime);
    if (type != FTW_NS) treeBytes += static_cast<std::int64_t>(st->st_blocks) * 512;
    return 0;
}

int openUp(const char* path, const struct stat* st, int type, struct FTW*) {
    if (type == FTW_D || type == FTW_DNR) ::chmod(path, (st->st_mode & 07777) | S_IRWXU);
    return 0;
}

thread_local int eraseErrno = 0;
thread_local std::string eraseFailed;
int eraseEntry(const char* path, const struct stat*, int type, struct FTW*) {
    const int rc = (type == FTW_DP || type == FTW_D || type == FTW_DNR) ? ::rmdir(path) : ::unlink(path);
    if (rc != 0 && eraseErrno == 0) {
        eraseErrno = errno;
        eraseFailed = path;
    }
    return 0;
}

// A descriptor closed when it goes out of scope.
struct ScopedFd {
    int fd = -1;
    explicit ScopedFd(int f) : fd(f) {}
    ~ScopedFd() {
        if (fd >= 0) ::close(fd);
    }
    ScopedFd(const ScopedFd&) = delete;
    ScopedFd& operator=(const ScopedFd&) = delete;
    explicit operator bool() const { return fd >= 0; }
};

// The most entries and depth the walk of a clone's .git looks at before it gives up (and the clone is kept).
constexpr std::size_t kGitWalkEntries = 200000;
constexpr int kGitWalkDepth = 64;

// Whether everything in the directory open at `fd` (`rel` names it) is this user's alone: no link, no entry another
// user owns, none group or others may write. Empty when so; else the first entry that is not, and why.
std::string ownOnlyAt(int fd, const std::string& rel, uid_t uid, dev_t dev, int depth, std::size_t* count) {
    if (depth > kGitWalkDepth) return rel + " is nested deeper than " + std::to_string(kGitWalkDepth);
    const int dupFd = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (dupFd < 0) return rel + " cannot be read";
    DIR* d = ::fdopendir(dupFd);
    if (!d) {
        ::close(dupFd);
        return rel + " cannot be read";
    }
    std::string why;
    std::vector<std::string> subdirs;
    while (dirent* e = ::readdir(d)) {
        if (std::strcmp(e->d_name, ".") == 0 || std::strcmp(e->d_name, "..") == 0) continue;
        const std::string path = rel + "/" + e->d_name;
        if (++*count > kGitWalkEntries) {
            why = "its .git holds more than " + std::to_string(kGitWalkEntries) + " entries";
            break;
        }
        struct stat st{};
        if (::fstatat(::dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
            why = path + " cannot be read";
            break;
        }
        if (S_ISLNK(st.st_mode)) {
            why = path + " is a symbolic link";
            break;
        }
        if (st.st_uid != uid) {
            why = path + " is owned by user " + std::to_string(st.st_uid) + ", not this one";
            break;
        }
        if (st.st_mode & (S_IWGRP | S_IWOTH)) {
            why = path + " may be written by group or others";
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            if (st.st_dev != dev) {
                why = path + " is on another file system";
                break;
            }
            subdirs.emplace_back(e->d_name);
        }
    }
    if (why.empty()) {
        for (const auto& sub : subdirs) {
            ScopedFd child(::openat(::dirfd(d), sub.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            struct stat st{};
            if (!child || ::fstat(child.fd, &st) != 0 || st.st_uid != uid || (st.st_mode & (S_IWGRP | S_IWOTH))) {
                why = rel + "/" + sub + " changed while it was read";
                break;
            }
            why = ownOnlyAt(child.fd, rel + "/" + sub, uid, dev, depth + 1, count);
            if (!why.empty()) break;
        }
    }
    ::closedir(d);
    return why;
}

// Whether the git config file `name` in the directory open at `dirFd` has an include or includeIf section (any section
// whose name starts with "include", case-folded, so no spelling of one gets by); a file that cannot be read whole counts.
bool configIncludes(int dirFd, const char* name, uid_t uid) {
    struct stat st{};
    if (::fstatat(dirFd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) return false;   // none
    if (!S_ISREG(st.st_mode) || st.st_size > 4 * 1024 * 1024) return true;
    ScopedFd fd(::openat(dirFd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    struct stat fst{};
    if (!fd || ::fstat(fd.fd, &fst) != 0 || !S_ISREG(fst.st_mode) || fst.st_uid != uid) return true;
    std::string text(static_cast<std::size_t>(fst.st_size) + 1, '\0');
    std::size_t total = 0;
    while (total < text.size()) {
        const ssize_t n = ::read(fd.fd, text.data() + total, text.size() - total);
        if (n > 0) total += static_cast<std::size_t>(n);
        else if (n < 0 && errno == EINTR) continue;
        else break;
    }
    text.resize(total);
    if (static_cast<off_t>(text.size()) != fst.st_size) return true;
    std::istringstream in(text);
    std::string line;
    while (std::getline(in, line)) {
        std::size_t i = line.find_first_not_of(" \t\r");
        if (i == std::string::npos || line[i] != '[') continue;
        ++i;
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        std::string section;
        for (; i < line.size() && line[i] != ']' && line[i] != ' ' && line[i] != '\t' && line[i] != '"'; ++i)
            section += static_cast<char>(std::tolower(static_cast<unsigned char>(line[i])));
        if (section.rfind("include", 0) == 0) return true;
    }
    return false;
}

// Why the clone open at `cloneFd` is not provably this user's alone, so that housekeeping runs no git in it; empty
// when it is. git run as this user in a repository someone else can write runs what they planted: a filter driver in
// its config runs on `git status` whatever -c flags are given, as do fsmonitor, hooks and more (2026-12-12). Its
// directory and its .git must be this user's and writable by no one else, its .git a directory of its own (not a
// link, not a gitfile naming another), and nothing in that .git a link, another user's, or group or others' to write.
std::string notOwnOnly(int cloneFd, const struct stat& cloneSt, uid_t uid) {
    if (cloneSt.st_uid != uid) return "its directory is not this user's";
    if (cloneSt.st_mode & (S_IWGRP | S_IWOTH)) return "its directory may be written by group or others";
    struct stat st{};
    if (::fstatat(cloneFd, ".git", &st, AT_SYMLINK_NOFOLLOW) != 0) return "its .git cannot be read";
    if (S_ISLNK(st.st_mode)) return "its .git is a symbolic link";
    if (!S_ISDIR(st.st_mode)) return "its .git is a file naming another repository, not a directory of its own";
    ScopedFd gitFd(::openat(cloneFd, ".git", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (!gitFd || ::fstat(gitFd.fd, &st) != 0) return "its .git cannot be read";
    if (st.st_uid != uid) return ".git is owned by user " + std::to_string(st.st_uid) + ", not this one";
    if (st.st_mode & (S_IWGRP | S_IWOTH)) return ".git may be written by group or others";
    std::size_t count = 0;
    std::string why = ownOnlyAt(gitFd.fd, ".git", uid, st.st_dev, 1, &count);
    if (!why.empty()) return why;
    // What git reads from outside the walk: a common directory named elsewhere, and any file a config includes.
    if (::fstatat(gitFd.fd, "commondir", &st, AT_SYMLINK_NOFOLLOW) == 0)
        return "its .git/commondir names a common directory elsewhere";
    for (const char* config : {"config", "config.worktree"}) {
        if (configIncludes(gitFd.fd, config, uid)) return std::string("its .git/") + config +
            " includes another file (include.path or includeIf)";
    }
    return {};
}

// Runs git with `args` in `dir`, taking no lock and asking nothing; its output, or nullopt when it did not succeed.
// Only ever in a clone under a host root whose .git is this user's alone (notOwnOnly), and even then with no system or
// global config, no hooks and no fsmonitor.
std::optional<std::string> git(const std::string& dir, std::vector<std::string> args) {
    // No signature is ever shown or checked (a stash list is a log): no gpg.program runs.
    args.insert(args.begin(), {"git", "-c", "core.fsmonitor=false", "-c", "core.hooksPath=/dev/null", "-c",
        "log.showSignature=false", "-c", "gpg.program=", "-C", dir});
    int fds[2];
    if (::pipe(fds) != 0) return std::nullopt;
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&files, fds[1], 1);
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&files, fds[0]);
    std::vector<std::string> env;
    for (char** e = environ; e && *e; ++e)
        if (std::strncmp(*e, "GIT_", 4) != 0) env.emplace_back(*e);
    env.emplace_back("GIT_OPTIONAL_LOCKS=0");
    env.emplace_back("GIT_TERMINAL_PROMPT=0");
    env.emplace_back("GIT_CONFIG_NOSYSTEM=1");
    env.emplace_back("GIT_CONFIG_GLOBAL=/dev/null");
    std::vector<char*> argv, envp;
    for (auto& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    for (auto& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    pid_t pid = -1;
    const int rc = posix_spawnp(&pid, "git", &files, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&files);
    ::close(fds[1]);
    std::string out;
    if (rc == 0) {
        char buf[4096];
        ssize_t n;
        while ((n = ::read(fds[0], buf, sizeof buf)) > 0 || (n < 0 && errno == EINTR))
            if (n > 0) out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fds[0]);
    if (rc != 0) return std::nullopt;
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) return std::nullopt;
    return out;
}

class PosixFs : public Fs {
public:
    explicit PosixFs(std::vector<std::string> busy) : busy_(std::move(busy)) {}

    std::vector<std::string> dirs(const std::string& dir) override {
        std::vector<std::string> out;
        DIR* d = ::opendir(dir.c_str());
        if (!d) return out;
        while (dirent* e = ::readdir(d)) {
            const std::string name = e->d_name;
            if (name == "." || name == "..") continue;
            if (e->d_type == DT_DIR || (e->d_type == DT_UNKNOWN && isDir(dir + "/" + name))) out.push_back(name);
        }
        ::closedir(d);
        std::sort(out.begin(), out.end());
        return out;
    }

    Facts facts(const std::string& path, bool deep, bool withGit) override {
        Facts f;
        struct stat st{};
        if (!exists(path, &st) || !S_ISDIR(st.st_mode)) return f;
        f.exists = true;
        f.resolved = resolve(path);
        f.newest = st.st_mtime;
        struct stat cache{};
        if (exists(path + "/CMakeCache.txt", &cache) && S_ISREG(cache.st_mode)) {
            f.cmakeCache = true;
            const std::string home = cmakeHomeOf(path + "/CMakeCache.txt");
            const std::string real = home.empty() ? std::string() : resolve(home);
            f.cmakeHome = real.empty() ? home : real;
        }
        f.cachedirTag = readHead(path + "/CACHEDIR.TAG", 43) == "Signature: 8a477f597d28d172789f06886806bc55";
        f.goCache = exists(path + "/trim.txt") &&
            readHead(path + "/README", 64).rfind("This directory holds cached build artifacts from the Go", 0) == 0;
        f.git = exists(path + "/.git");
        f.keepMark = exists(path + "/" + std::string(kKeepMark));
        const auto slash = path.rfind('/');
        const std::string parent = slash == std::string::npos ? "." : path.substr(0, slash);
        for (const char* lock : {"package-lock.json", "npm-shrinkwrap.json", "yarn.lock", "pnpm-lock.yaml", "bun.lockb",
                 "bun.lock"})
            if (exists(parent + "/" + lock)) f.lockBeside = true;
        struct stat collected{};
        if (exists(path + "/collected", &collected)) {
            f.collected = true;
            f.collectedAt = collected.st_mtime;
        }
        if (deep) {
            treeNewest = 0;
            treeBytes = 0;
            ::nftw(path.c_str(), sumEntry, 64, FTW_PHYS | FTW_MOUNT);
            f.newest = treeNewest;
            f.bytes = treeBytes;
            // A lone empty directory has no file to date it: its own time.
            if (f.newest == 0) f.newest = st.st_mtime;
        }
        f.busy = busy(path, f.resolved);
        // Before any git: is this clone provably this user's alone? If not, no git runs in it at all.
        if (withGit && f.git) {
            ScopedFd cloneFd(::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            struct stat cst{};
            f.gitRefused = !cloneFd || ::fstat(cloneFd.fd, &cst) != 0 ? std::string("it cannot be opened") :
                notOwnOnly(cloneFd.fd, cst, ::geteuid());
        }
        if (withGit && f.git && f.gitRefused.empty()) {
            const auto status = git(path, {"status", "--porcelain", "--untracked-files=normal"});
            const auto stash = git(path, {"stash", "list"});
            f.clean = status && status->empty() && stash && stash->empty();
            const auto unpushed = git(path, {"rev-list", "-n", "1", "HEAD", "--branches", "--not", "--remotes"});
            f.pushed = unpushed && unpushed->empty();
        }
        return f;
    }

    bool setAside(const std::string& path, const std::string& aside, std::string* why) override {
        if (exists(aside)) {
            *why = aside + " already exists";
            return false;
        }
        if (::rename(path.c_str(), aside.c_str()) != 0) {
            *why = std::strerror(errno);
            return false;
        }
        return true;
    }

    bool erase(const std::string& path, std::string* why) override {
        if (!isDir(path)) {
            *why = path + " is not a directory";
            return false;
        }
        // Read-only directories (a Go module cache's) are opened up first, so that what is in them can go.
        ::nftw(path.c_str(), openUp, 64, FTW_PHYS | FTW_MOUNT);
        eraseErrno = 0;
        eraseFailed.clear();
        ::nftw(path.c_str(), eraseEntry, 64, FTW_PHYS | FTW_MOUNT | FTW_DEPTH);
        if (eraseErrno != 0 || exists(path)) {
            *why = eraseFailed.empty() ? std::string("it is still there") :
                eraseFailed + ": " + std::strerror(eraseErrno);
            return false;
        }
        return true;
    }

private:
    bool busy(const std::string& path, const std::string& resolved) {
        // Looked at afresh each time: the judgement at a removal must see what runs now, not at the scan.
        const std::vector<std::string> now = processPaths();
        auto inside = [&](const std::string& p) {
            return within(p, path) || (!resolved.empty() && within(p, resolved));
        };
        return std::any_of(now.begin(), now.end(), inside) || std::any_of(busy_.begin(), busy_.end(), inside);
    }

    std::vector<std::string> busy_;
};

bool writeWhole(const std::string& path, const std::string& text) {
    const std::string tmp = path + ".new";
    {
        std::ofstream out(tmp, std::ios::trunc);
        out << text;
        if (!out) return false;
    }
    return ::rename(tmp.c_str(), path.c_str()) == 0;
}

} // namespace

std::string resolvedPath(const std::string& path) { return resolve(path); }

void keepHostRootsApart(Settings* settings, const std::vector<std::string>& aiDirs, const std::vector<std::string>& temps,
    std::vector<std::string>* dropped) {
    std::vector<std::string> others = settings->aiRoots;
    others.insert(others.end(), aiDirs.begin(), aiDirs.end());
    others.insert(others.end(), settings->temps.begin(), settings->temps.end());
    others.insert(others.end(), temps.begin(), temps.end());
    settings->hostRoots = hostRootsApart(settings->hostRoots, others, resolvedPath, dropped);
}

std::unique_ptr<Fs> makePosixFs(std::vector<std::string> busy) { return std::make_unique<PosixFs>(std::move(busy)); }

std::vector<Space> spaces(const std::vector<std::string>& paths) {
    std::vector<Space> out;
    std::vector<dev_t> seen;
    for (const auto& p : paths) {
        struct stat st{};
        struct statvfs vfs{};
        if (::stat(p.c_str(), &st) != 0 || ::statvfs(p.c_str(), &vfs) != 0) continue;
        if (std::find(seen.begin(), seen.end(), st.st_dev) != seen.end()) continue;
        seen.push_back(st.st_dev);
        out.push_back({p, static_cast<std::int64_t>(vfs.f_bavail) * static_cast<std::int64_t>(vfs.f_frsize),
                       static_cast<std::int64_t>(vfs.f_blocks) * static_cast<std::int64_t>(vfs.f_frsize)});
    }
    return out;
}

// The run's watch on the process that started it: once that is gone (this process handed to another parent), the run
// ends at once, whatever step it is in, so no run outlives a server that ended without ending it (Server::houseEnd).
// The server names itself (--parent, kParentFlag), so a server gone before the run got here is seen too; a run started
// without it (a launchd or systemd timer, a play) watches the parent it found. A removal cut here is finished by the
// next run (Kind::Leftover).
static void watchParent(pid_t parent) {
    std::thread([parent] {
        while (::getppid() == parent) std::this_thread::sleep_for(std::chrono::milliseconds(200));
        constexpr char kGone[] = "nexus-server housekeep-run: the server that started this run is gone; ending it\n";
        (void)!::write(2, kGone, sizeof kGone - 1);
        ::_exit(3);
    }).detach();
}

int runMain(const std::vector<std::string>& given, const std::string& dir, std::uint64_t holdMs) {
    // --parent <pid>: taken off before the run's own arguments are read.
    std::vector<std::string> args;
    pid_t parent = ::getppid();
    for (std::size_t i = 0; i < given.size(); ++i) {
        if (given[i] == kParentFlag && i + 1 < given.size()) {
            parent = static_cast<pid_t>(std::strtol(given[++i].c_str(), nullptr, 10));
            continue;
        }
        args.push_back(given[i]);
    }
    watchParent(parent);
    Settings settings;
    bool dryRun = false;
    std::string reason, why;
    std::vector<std::string> busy;
    if (!parseArgs(args, &settings, &dryRun, &reason, &busy, &why)) {
        std::fprintf(stderr, "nexus-server housekeep-run: %s\n", why.c_str());
        return 2;
    }
    std::vector<std::string> dropped;
    settings = floored(settings, &dropped);
    std::vector<std::string> notApart;
    keepHostRootsApart(&settings, {}, {}, &notApart);
    for (const auto& d : notApart)
        std::fprintf(stderr, "nexus-server housekeep-run: leaves out host root %s: it is, holds or sits in an AI's "
            "directory or a temporary directory (resolved, case-folded); no git runs under it\n", d.c_str());
    for (const auto& d : dropped)
        std::fprintf(stderr, "nexus-server housekeep-run: leaves out %s: never the root, the home directory or above it, "
            "~/.nexus, ~/.ssh, ~/.config, ~/Library or a person's own folder\n", d.c_str());
    // One directory by two names (/tmp and /private/tmp on macOS) is looked at once.
    std::vector<std::string> temps, real;
    for (const auto& t : settings.temps) {
        const std::string r = resolve(t);
        if (r.empty() || std::find(real.begin(), real.end(), r) != real.end()) continue;
        real.push_back(r);
        temps.push_back(t);
    }
    settings.temps = temps;
    // A run is background work: it yields to everything else on the machine.
    ::setpriority(PRIO_PROCESS, 0, 10);
    if (holdMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(holdMs));
    const auto fs = makePosixFs(busy);
    const std::int64_t started = static_cast<std::int64_t>(std::time(nullptr));
    Run run(*fs, settings, started, dryRun, reason);
    const std::string status = dir + "/" + kStatusName;
    writeWhole(status, "housekeeping: running since " + timeText(started) + " (" + reason + (dryRun ? ", dry run" : "") +
        ")\n");
    std::ofstream log(dir + "/" + kLogName, std::ios::app);
    log << timeText(started) << " start " << (dryRun ? "dry run" : "run") << " (" << reason << ")\n" << std::flush;
    bool failed = false;
    std::size_t said = 0;
    while (true) {
        run.setNow(static_cast<std::int64_t>(std::time(nullptr)));
        const bool more = run.step();
        // Every line the step added: a claim's, and the scan's for each clone it runs no git in.
        for (; said < run.lines().size(); ++said) {
            const Line& line = run.lines()[said];
            const std::string text = lineText(line, static_cast<std::int64_t>(std::time(nullptr)));
            log << text << "\n" << std::flush;
            std::printf("%s\n", text.c_str());
            failed = failed || line.outcome == Outcome::Failed;
        }
        if (!more) break;
    }
    const std::string summary = run.summary();
    log << timeText(static_cast<std::int64_t>(std::time(nullptr))) << " end " << summary << "\n";
    std::string text = "housekeeping: last " + summary + ", ended " +
        timeText(static_cast<std::int64_t>(std::time(nullptr))) + "\n";
    for (const auto& l : run.lines()) text += "  " + std::string(outcomeName(l.outcome)) + " " + l.path + " (" +
        kindName(l.kind) + ", " + sizeText(l.bytes) + "): " + l.why + "\n";
    writeWhole(status, text);
    std::printf("%s\n", summary.c_str());
    return failed ? 1 : 0;
}

int statusMain(const std::string& dir) {
    std::ifstream in(dir + "/" + kStatusName);
    if (!in) {
        std::printf("housekeeping: no run yet (the server runs it %s after it starts, then every %s, and at once when a "
            "disk runs low)\n", ageText(Settings{}.firstSeconds).c_str(), ageText(Settings{}.everySeconds).c_str());
        return 0;
    }
    std::stringstream text;
    text << in.rdbuf();
    std::fputs(text.str().c_str(), stdout);
    return 0;
}

} // namespace nexus::housekeeping
