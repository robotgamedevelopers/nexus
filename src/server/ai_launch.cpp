#include "server/ai_launch.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>

#include "server/driver_jobs.h"

extern char** environ;

namespace nexus::server::aiuser {

namespace {

#if defined(__APPLE__)
constexpr bool kMacos = true;
#else
constexpr bool kMacos = false;
#endif

std::string parentOf(const std::string& p) {
    const auto slash = p.rfind('/');
    return slash == std::string::npos || slash == 0 ? std::string("/") : p.substr(0, slash);
}

} // namespace

std::string thisProgram() {
    char buf[PATH_MAX] = {};
#if defined(__APPLE__)
    std::uint32_t size = sizeof buf;
    if (_NSGetExecutablePath(buf, &size) != 0) return {};
#else
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return {};
    buf[n] = '\0';
#endif
    char real[PATH_MAX] = {};
    return ::realpath(buf, real) != nullptr ? std::string(real) : std::string(buf);
}

namespace {

bool readFile(const std::string& path, std::string* out, std::size_t max) {
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st {};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || static_cast<std::size_t>(st.st_size) > max) {
        ::close(fd);
        return false;
    }
    out->clear();
    char buf[16384];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        out->append(buf, static_cast<std::size_t>(n));
        if (out->size() > max) break;
    }
    ::close(fd);
    return out->size() <= max;
}

// Write path atomically, 0600, synced, through a temporary file beside it.
bool writeFile(const std::string& path, const std::string& content, std::string* why) {
    const std::string tmp = path + ".nexus-tmp-" + std::to_string(::getpid());
    ::unlink(tmp.c_str());
    const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        *why = "cannot write " + tmp + ": " + std::strerror(errno);
        return false;
    }
    std::size_t at = 0;
    bool ok = true;
    while (at < content.size()) {
        const ssize_t n = ::write(fd, content.data() + at, content.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ok = false;
            break;
        }
        at += static_cast<std::size_t>(n);
    }
    ok = ok && ::fchmod(fd, 0600) == 0 && ::fsync(fd) == 0;
    ::close(fd);
    if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
        *why = "cannot write " + path + ": " + std::strerror(errno);
        ::unlink(tmp.c_str());
        return false;
    }
    if (const int d = ::open(parentOf(path).c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC); d >= 0) {
        ::fsync(d);
        ::close(d);
    }
    return true;
}

bool writeAll(int fd, const std::string& text) {
    std::size_t at = 0;
    while (at < text.size()) {
        const ssize_t n = ::write(fd, text.data() + at, text.size() - at);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) {
            struct pollfd p {fd, POLLOUT, 0};
            ::poll(&p, 1, 1000);
            continue;
        }
        if (n <= 0) return false;
        at += static_cast<std::size_t>(n);
    }
    return true;
}

// A directory of this user's, private: made 0700 when missing, refused when it is a link, another's, or open to others.
bool privateDir(const std::string& dir, std::string* why) {
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        *why = "cannot make " + dir + ": " + std::strerror(errno);
        return false;
    }
    struct stat st {};
    if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid()) {
        *why = dir + " is not a directory of this user's";
        return false;
    }
    if ((st.st_mode & 077) != 0 && ::chmod(dir.c_str(), 0700) != 0) {
        *why = "cannot make " + dir + " private: " + std::strerror(errno);
        return false;
    }
    return true;
}

bool privatePath(const std::string& base, const std::string& rel, std::string* why) {
    std::string at = base;
    std::size_t from = 0;
    while (true) {
        const auto slash = rel.find('/', from);
        if (slash == std::string::npos) return true;
        at += "/" + rel.substr(from, slash - from);
        if (!privateDir(at, why)) return false;
        from = slash + 1;
    }
}

int runArgv(const std::vector<std::string>& argv) {
    std::vector<std::string> args = argv;
    std::vector<char*> raw;
    for (std::string& a : args) raw.push_back(a.data());
    raw.push_back(nullptr);
    pid_t pid = -1;
    if (posix_spawnp(&pid, raw[0], nullptr, nullptr, raw.data(), environ) != 0) return 127;
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}

// ---- The launcher ----

volatile sig_atomic_t gSignalled = 0;
int gWake[2] = {-1, -1};

void onSignal(int sig) {
    gSignalled = sig;
    const char c = static_cast<char>(sig);
    [[maybe_unused]] const ssize_t n = ::write(gWake[1], &c, 1);
}

struct Held {
    std::string rel, path;
    std::string acked;       // the stamp the server holds (seeded, or acknowledged since)
    std::string sent;        // the stamp last sent back
    struct timespec mtime {};
    off_t size = -1;
};

std::string seededPath(const std::string& harness) { return harness + "/.nexus-seeded"; }

std::map<std::string, std::string> readSeeded(const std::string& harness) {
    std::map<std::string, std::string> out;
    std::string text;
    if (!readFile(seededPath(harness), &text, 64 * 1024)) return out;
    std::size_t at = 0;
    while (at < text.size()) {
        const auto nl = text.find('\n', at);
        const std::string line = text.substr(at, nl == std::string::npos ? std::string::npos : nl - at);
        at = nl == std::string::npos ? text.size() : nl + 1;
        const auto sp = line.rfind(' ');
        if (sp != std::string::npos) out[line.substr(0, sp)] = line.substr(sp + 1);
    }
    return out;
}

// False (and said on standard error) when the stamps could not be written: a launch then must not go on, or the next
// one could write the server's older copy over a renewal it cannot tell from it.
bool writeSeeded(const std::string& harness, const std::vector<Held>& held) {
    std::string text;
    for (const Held& h : held)
        if (!h.acked.empty()) text += h.rel + " " + h.acked + "\n";
    std::string why;
    if (text.empty()) return ::unlink(seededPath(harness).c_str()) == 0 || errno == ENOENT;
    if (writeFile(seededPath(harness), text, &why)) return true;
    std::fprintf(stderr, "nexus ai-launch: %s\n", why.c_str());
    return false;
}

bool statOf(const std::string& path, struct timespec* mtime, off_t* size) {
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
#if defined(__APPLE__)
    *mtime = st.st_mtimespec;
#else
    *mtime = st.st_mtim;
#endif
    *size = st.st_size;
    return true;
}

int refuse(const std::vector<std::string>& why) {
    for (const std::string& w : why) std::fprintf(stderr, "nexus ai-launch: refused: %s\n", w.c_str());
    return 126;
}

} // namespace

std::string personName() {
    const struct passwd* pw = ::getpwuid(::getuid());
    return pw != nullptr ? std::string(pw->pw_name) : std::string();
}

std::string personGroup() {
    const struct passwd* pw = ::getpwuid(::getuid());
    const struct group* gr = pw != nullptr ? ::getgrgid(pw->pw_gid) : nullptr;
    return gr != nullptr ? std::string(gr->gr_name) : std::string();
}

int launchMain(int argc, char** argv) {
    // The bench test's options (tests/server/ai_user_bench.cpp): the channel on a Unix socket, and a home of the
    // test's own. The sudo rule fixes the argv to `ai-launch <user>` alone, so no launch nexus makes can give them.
    std::string channelPath, homeOverride;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (std::strcmp(argv[i], "--channel") == 0) channelPath = argv[i + 1];
        else if (std::strcmp(argv[i], "--home") == 0) homeOverride = argv[i + 1];
        else argc = -1;
    }
    if (argc < 1 || argc % 2 != 1) return refuse({"usage: nexus server ai-launch <user> (sudo starts it; nothing else does)"});
    if (!channelPath.empty()) {
        const int s = ::socket(AF_UNIX, SOCK_STREAM, 0);
        struct sockaddr_un addr {};
        addr.sun_family = AF_UNIX;
        if (s < 0 || channelPath.size() >= sizeof addr.sun_path) return refuse({"cannot reach " + channelPath});
        std::memcpy(addr.sun_path, channelPath.c_str(), channelPath.size());
        if (::connect(s, reinterpret_cast<const struct sockaddr*>(&addr), sizeof addr) != 0 ||
                ::dup2(s, kChannelFd) < 0) {
            return refuse({"cannot reach " + channelPath + ": " + std::strerror(errno)});
        }
        if (s != kChannelFd) ::close(s);
    }
    // Nothing of the server's place is kept: sudo leaves the working directory as it was, inside the person's home.
    if (::chdir("/") != 0) return refuse({std::string("cannot leave the server's directory: ") + std::strerror(errno)});
    const std::string user = argv[0];
    const struct passwd* pw = ::getpwnam(user.c_str());
    if (pw == nullptr) return refuse({"there is no user " + user});
    if (::getuid() != pw->pw_uid || ::geteuid() != pw->pw_uid || pw->pw_uid == 0) {
        return refuse({"this launcher runs only as " + user + " (uid " + std::to_string(pw->pw_uid) +
                       "), started by sudo; it runs as uid " + std::to_string(::getuid())});
    }
    // The runtime root this launcher was published into: <root>/bin/nexus, or <root>/<X>.app/Contents/MacOS/<X> (the
    // signed bundle, which bin/nexus links to); its own path resolved either way.
    const std::string self = thisProgram();
    const std::string root = runtimeRootOf(self);
    // The spec, to its end line.
    std::string text;
    {
        char buf[65536];
        while (text.find("\nend\n") == std::string::npos) {
            const ssize_t n = ::read(kChannelFd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return refuse({"the launch channel (descriptor 4) ended before the launch did"});
            text.append(buf, static_cast<std::size_t>(n));
            if (text.size() > kMaxSpec * 2 + 4096) return refuse({"the launch is larger than nexus ever sends"});
        }
    }
    Spec spec;
    std::string why;
    if (!decodeSpec(text, &spec, &why)) return refuse({why});
    if (const auto refusals = specRefusals(spec, user, root); !refusals.empty()) return refuse(refusals);
    ::fcntl(kChannelFd, F_SETFD, FD_CLOEXEC);
    ::fcntl(kHoldFd, F_SETFD, FD_CLOEXEC);

    const std::string home = homeOverride.empty() ? std::string(pw->pw_dir) : homeOverride;
    const std::string harness = home + "/.nexus/server/harness/" + spec.provider + "/" + spec.account;
    const std::string tmp = home + "/.nexus/tmp";
    for (const std::string& d : {home + "/.nexus", home + "/.nexus/server", home + "/.nexus/server/harness",
                                 home + "/.nexus/server/harness/" + spec.provider, harness, tmp}) {
        if (!privateDir(d, &why)) return refuse({why});
    }

    // The login: seeded by the first launch to hold the account, kept by the others (models/AIUser.tla Seed).
    std::vector<Held> held;
    for (const std::string& rel : loginFiles(spec.provider)) held.push_back(Held{rel, harness + "/" + rel, {}, {}, {}, -1});
    const int gate = ::open((harness + "/.nexus-launch.gate").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    const int life = ::open((harness + "/.nexus-launch.life").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (gate < 0 || life < 0) return refuse({"cannot open the launch locks in " + harness + ": " + std::strerror(errno)});
    std::vector<std::string> keep;   // left files to send back first
    ::flock(gate, LOCK_EX);
    auto seeded = readSeeded(harness);
    if (::flock(life, LOCK_EX | LOCK_NB) == 0) {
        for (Held& h : held) {
            const LoginFile* given = nullptr;
            for (const LoginFile& l : spec.logins)
                if (l.rel == h.rel) given = &l;
            std::string left;
            const bool hasLeft = readFile(h.path, &left, kMaxLogin);
            const auto s = seeded.find(h.rel);
            if (given == nullptr) {
                // The server holds no login for the account (signed out): what an earlier launch left goes, or the
                // account would go on running here, and its next renewal would bring the login back.
                if (hasLeft && ::unlink(h.path.c_str()) != 0) {
                    ::flock(gate, LOCK_UN);
                    return refuse({"cannot take away " + h.path + ", left after a sign-out: " + std::strerror(errno)});
                }
                continue;
            }
            const std::string storeStamp = stamp(given->content);
            if (seedDecision(storeStamp, hasLeft ? &left : nullptr, s != seeded.end() ? &s->second : nullptr) ==
                    Seed::Keep) {
                h.acked = storeStamp;
                keep.push_back(h.rel);
                continue;
            }
            if (!privatePath(harness, h.rel, &why) || !writeFile(h.path, given->content, &why)) {
                ::flock(gate, LOCK_UN);
                return refuse({why});
            }
            h.acked = storeStamp;
        }
        for (const LoginFile& l : spec.logins) {
            std::string now;
            if (l.rel == kReceipt && (!readFile(harness + "/" + l.rel, &now, kMaxLogin) || now != l.content) &&
                    !writeFile(harness + "/" + l.rel, l.content, &why)) {
                std::fprintf(stderr, "nexus ai-launch: %s\n", why.c_str());
            }
        }
        if (!writeSeeded(harness, held)) {
            ::flock(gate, LOCK_UN);
            return refuse({"cannot record what was seeded in " + harness});
        }
        ::flock(life, LOCK_SH);
    } else {
        ::flock(life, LOCK_SH);
        for (Held& h : held) {
            const auto s = seeded.find(h.rel);
            if (s != seeded.end()) h.acked = s->second;
        }
    }
    ::flock(gate, LOCK_UN);
    for (Held& h : held) {
        if (!statOf(h.path, &h.mtime, &h.size)) h.size = -1;
        h.sent = h.acked;
    }

    // The driver's environment: the user's own, the allow-listed variables, the wall widened by the user's own places.
    std::vector<std::string> env = {"HOME=" + home, "USER=" + user, "LOGNAME=" + user,
        "SHELL=" + std::string(pw->pw_shell != nullptr ? pw->pw_shell : "/bin/sh"),
        std::string("PATH=") + (kMacos ? "/opt/homebrew/bin:/usr/local/bin:" : "/usr/local/bin:") +
            "/usr/bin:/bin:/usr/sbin:/sbin",
        "TMPDIR=" + tmp, "TMPPREFIX=" + tmp + "/zsh"};
    bool sawRead = false, sawWrite = false;
    for (std::string kv : spec.env) {
        if (kv.rfind("NEXUS_WALL_READ=", 0) == 0) {
            kv += (kv.back() == '=' ? "" : ":") + root + ":" + home + "/.nexus";
            sawRead = true;
        } else if (kv.rfind("NEXUS_WALL_WRITE=", 0) == 0) {
            kv += (kv.back() == '=' ? "" : ":") + home + "/.nexus/server/harness/" + spec.provider + ":" + tmp;
            sawWrite = true;
        }
        env.push_back(kv);
    }
    if (!sawRead) env.push_back("NEXUS_WALL_READ=" + root + ":" + home + "/.nexus");
    if (!sawWrite) env.push_back("NEXUS_WALL_WRITE=" + home + "/.nexus/server/harness/" + spec.provider + ":" + tmp);

    if (::pipe(gWake) != 0) return refuse({std::string("cannot make a pipe: ") + std::strerror(errno)});
    for (int fd : gWake) {
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        ::fcntl(fd, F_SETFL, O_NONBLOCK);
    }
    struct sigaction sa {};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    for (int s : {SIGTERM, SIGINT, SIGHUP, SIGQUIT, SIGUSR1, SIGUSR2}) ::sigaction(s, &sa, nullptr);
    ::signal(SIGPIPE, SIG_IGN);
    const pid_t parent = ::getppid();

    std::vector<std::string> args = spec.argv;
    std::vector<char*> rawArgs;
    for (std::string& a : args) rawArgs.push_back(a.data());
    rawArgs.push_back(nullptr);
    std::vector<char*> rawEnv;
    for (std::string& e : env) rawEnv.push_back(e.data());
    rawEnv.push_back(nullptr);
    const pid_t driver = ::fork();
    if (driver < 0) return refuse({std::string("cannot start the driver: ") + std::strerror(errno)});
    if (driver == 0) {
        ::setpgid(0, 0);
        struct sigaction dfl {};
        dfl.sa_handler = SIG_DFL;
        for (int s : {SIGTERM, SIGINT, SIGHUP, SIGQUIT, SIGUSR1, SIGUSR2, SIGPIPE}) ::sigaction(s, &dfl, nullptr);
        if (::chdir(spec.cwd.c_str()) != 0 && ::chdir(home.c_str()) != 0) _exit(126);
        ::execve(rawArgs[0], rawArgs.data(), rawEnv.data());
        std::fprintf(stderr, "nexus ai-launch: cannot run %s: %s\n", rawArgs[0], std::strerror(errno));
        _exit(127);
    }
    ::setpgid(driver, driver);

    bool channel = true;
    std::string inbox;
    auto sendBack = [&](Held& h) {
        std::string content;
        if (!channel || !readFile(h.path, &content, kMaxLogin)) return;
        const std::string st = stamp(content);
        if (st == h.sent) return;
        if (writeAll(kChannelFd, backLine(h.rel, content))) h.sent = st;
        else channel = false;
    };
    auto readChannel = [&](int timeoutMs) {
        if (!channel) return;
        struct pollfd p {kChannelFd, POLLIN, 0};
        if (::poll(&p, 1, timeoutMs) <= 0) return;
        char buf[4096];
        const ssize_t n = ::read(kChannelFd, buf, sizeof buf);
        if (n <= 0) {
            if (n == 0 || errno != EINTR) channel = false;
            return;
        }
        inbox.append(buf, static_cast<std::size_t>(n));
        for (std::size_t nl; (nl = inbox.find('\n')) != std::string::npos;) {
            Line l;
            if (parseLine(inbox.substr(0, nl), &l) && l.kind == "ok") {
                for (Held& h : held)
                    if (h.rel == l.rel) h.acked = l.value;
                ::flock(gate, LOCK_EX);
                writeSeeded(harness, held);
                ::flock(gate, LOCK_UN);
            } else if (parseLine(inbox.substr(0, nl), &l) && l.kind == "no") {
                std::fprintf(stderr, "nexus ai-launch: the server did not take %s back: %s\n", l.rel.c_str(),
                             l.value.c_str());
            }
            inbox.erase(0, nl + 1);
        }
    };
    for (const std::string& rel : keep)
        for (Held& h : held)
            if (h.rel == rel) {
                h.sent.clear();
                sendBack(h);
            }

    Tracked tracked;
    int status = 0;
    bool ended = false;
    auto lastLook = std::chrono::steady_clock::now();
    while (!ended) {
        struct pollfd fds[2] = {{gWake[0], POLLIN, 0}, {channel ? kChannelFd : -1, POLLIN, 0}};
        ::poll(fds, 2, 500);
        if (fds[0].revents & POLLIN) {
            char c[16];
            while (::read(gWake[0], c, sizeof c) > 0) {
            }
        }
        if (const int sig = gSignalled; sig != 0) {
            gSignalled = 0;
            ::killpg(driver, sig);
        }
        if (channel && (fds[1].revents & (POLLIN | POLLHUP))) readChannel(0);
        const pid_t got = ::waitpid(driver, &status, WNOHANG);
        if (got == driver) ended = true;
        // sudo gone (the server's SIGKILL of the driver's group reaches sudo, never this user's processes): end it all.
        if (!ended && ::getppid() != parent) {
            tracked = track(tracked, userProcesses(), driver);
            ::killpg(driver, SIGKILL);
        }
        for (Held& h : held) {
            struct timespec m {};
            off_t size = -1;
            if (statOf(h.path, &m, &size) && (size != h.size || m.tv_sec != h.mtime.tv_sec || m.tv_nsec != h.mtime.tv_nsec)) {
                h.mtime = m;
                h.size = size;
                sendBack(h);
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (now - lastLook >= std::chrono::milliseconds(kJobRefreshMs)) {
            tracked = track(tracked, userProcesses(), driver);
            lastLook = now;
        }
    }
    // The driver's whole tree goes with it (models/DriverEnd.tla), as the server ends a driver of its own user's.
    tracked = track(tracked, userProcesses(), driver);
    const EndPlan plan = planEnd(tracked, driver);
    for (pid_t g : plan.groups) ::killpg(g, SIGKILL);
    for (pid_t p : plan.pids) ::kill(p, SIGKILL);
    ::killpg(driver, SIGKILL);
    for (Held& h : held) sendBack(h);
    for (int i = 0; i < 20 && channel; ++i) {
        bool all = true;
        for (const Held& h : held)
            if (!h.sent.empty() && h.sent != h.acked) all = false;
        if (all) break;
        readChannel(100);
    }
    // The last launch holding the account takes its login away; only what the server holds (acknowledged) goes.
    ::flock(gate, LOCK_EX);
    ::flock(life, LOCK_UN);
    if (::flock(life, LOCK_EX | LOCK_NB) == 0) {
        bool left = false;
        for (Held& h : held) {
            std::string content;
            if (!readFile(h.path, &content, kMaxLogin)) continue;
            if (takeAway(stamp(content), h.acked)) {
                ::unlink(h.path.c_str());
                h.acked.clear();
            } else {
                left = true;
            }
        }
        if (!left) ::unlink(seededPath(harness).c_str());
        else writeSeeded(harness, held);
        ::flock(life, LOCK_UN);
    }
    ::flock(gate, LOCK_UN);
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1;
}

// ---- The server's side ----

std::vector<LoginFile> readLogins(const std::string& provider, const std::string& storeHarness) {
    std::vector<LoginFile> out;
    std::vector<std::string> rels = loginFiles(provider);
    rels.push_back(kReceipt);
    for (const std::string& rel : rels) {
        std::string content;
        if (readFile(storeHarness + "/" + rel, &content, kMaxLogin)) out.push_back(LoginFile{rel, content});
    }
    return out;
}

void serveChannel(int fd, Spec spec, std::string storeHarness) {
    const std::string text = encodeSpec(spec);
    for (LoginFile& l : spec.logins) std::fill(l.content.begin(), l.content.end(), '\0');
    if (!writeAll(fd, text)) {
        ::close(fd);
        return;
    }
    const auto files = loginFiles(spec.provider);
    std::string inbox;
    char buf[65536];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        inbox.append(buf, static_cast<std::size_t>(n));
        if (inbox.size() > kMaxLogin * 2 + 4096) break;
        for (std::size_t nl; (nl = inbox.find('\n')) != std::string::npos;) {
            Line l;
            const bool ok = parseLine(inbox.substr(0, nl), &l);
            inbox.erase(0, nl + 1);
            if (!ok || l.kind != "back") continue;
            std::string why;
            if (std::find(files.begin(), files.end(), l.rel) == files.end() || l.value.empty() ||
                    l.value.size() > kMaxLogin) {
                writeAll(fd, noLine(l.rel, "not a " + spec.provider + " login file"));
            } else if (!writeFile(storeHarness + "/" + l.rel, l.value, &why)) {
                std::fprintf(stderr, "nexus-server: %s's renewed %s login was not kept: %s\n", spec.user.c_str(),
                             spec.account.c_str(), why.c_str());
                writeAll(fd, noLine(l.rel, why));
            } else {
                std::fprintf(stderr, "nexus-server: %s's %s login came back from its harness (renewed), kept\n",
                             spec.user.c_str(), spec.account.c_str());
                writeAll(fd, okLine(l.rel, stamp(l.value)));
            }
            std::fill(l.value.begin(), l.value.end(), '\0');
        }
    }
    ::close(fd);
}

pid_t spawnAsUser(const Spec& spec, const std::string& root, const std::string& storeHarness, int hold, int* in,
                  int* out, std::string* why) {
    // Nothing open of the server's reaches the other user, whose processes may read the launcher's descriptors (Linux
    // /proc/<pid>/fd): no build hold (the driver runs from the runtime's copy, which needs none: hold is unused), no
    // log file as standard error (a pipe the server copies into its own), and the working directory /.
    (void)hold;
    int toChild[2] = {-1, -1}, fromChild[2] = {-1, -1}, chan[2] = {-1, -1}, err[2] = {-1, -1};
    auto closeAll = [&] {
        for (int fd : {toChild[0], toChild[1], fromChild[0], fromChild[1], chan[0], chan[1], err[0], err[1]})
            if (fd >= 0) ::close(fd);
    };
    if (::pipe(toChild) != 0 || ::pipe(fromChild) != 0 || ::socketpair(AF_UNIX, SOCK_STREAM, 0, chan) != 0 ||
            ::pipe(err) != 0) {
        *why = std::string("cannot make its pipes: ") + std::strerror(errno);
        closeAll();
        return -1;
    }
    for (int fd : {toChild[0], toChild[1], fromChild[0], fromChild[1], chan[0], chan[1], err[0], err[1]})
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, toChild[0], 0);
    posix_spawn_file_actions_adddup2(&files, fromChild[1], 1);
    posix_spawn_file_actions_adddup2(&files, err[1], 2);
    posix_spawn_file_actions_addopen(&files, kHoldFd, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&files, chan[1], kChannelFd);
#if defined(__APPLE__)
    posix_spawn_file_actions_addchdir(&files, "/");
#else
    posix_spawn_file_actions_addchdir_np(&files, "/");
    posix_spawn_file_actions_addclosefrom_np(&files, kChannelFd + 1);
#endif
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    short flags = POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK;
#if defined(__APPLE__)
    flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#endif
    posix_spawnattr_setflags(&attr, flags);
    posix_spawnattr_setpgroup(&attr, 0);
    sigset_t defaults;
    sigemptyset(&defaults);
    for (int s : {SIGPIPE, SIGTERM, SIGINT, SIGHUP, SIGCHLD}) sigaddset(&defaults, s);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attr, &none);
    std::vector<std::string> args = launchArgv(root, spec.user);
    std::vector<char*> raw;
    for (std::string& a : args) raw.push_back(a.data());
    raw.push_back(nullptr);
    // sudo resets the environment for the launcher anyway (env_reset); it is given none of the server's.
    std::string path = "PATH=/usr/bin:/bin:/usr/sbin:/sbin";
    char* envp[] = {path.data(), nullptr};
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, raw[0], &files, &attr, raw.data(), envp);
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    ::close(toChild[0]);
    ::close(fromChild[1]);
    ::close(chan[1]);
    ::close(err[1]);
    if (rc != 0) {
        ::close(toChild[1]);
        ::close(fromChild[0]);
        ::close(chan[0]);
        ::close(err[0]);
        *why = std::string("`") + kSudo + "`: " + std::strerror(rc);
        return -1;
    }
    ::fcntl(toChild[1], F_SETFL, O_NONBLOCK);
    ::fcntl(fromChild[0], F_SETFL, O_NONBLOCK);
    *in = toChild[1];
    *out = fromChild[0];
    std::thread(serveChannel, chan[0], spec, storeHarness).detach();
    std::thread([fd = err[0]] {
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            for (ssize_t done = 0; done < n;) {
                const ssize_t w = ::write(2, buf + done, static_cast<std::size_t>(n - done));
                if (w <= 0 && errno != EINTR) break;
                if (w > 0) done += w;
            }
        }
        ::close(fd);
    }).detach();
    return pid;
}

// ---- The runtime ----

namespace {

std::string unitStamp(const std::string& path) {
    char real[PATH_MAX] = {};
    struct stat st {};
    if (::realpath(path.c_str(), real) == nullptr || ::stat(real, &st) != 0) return {};
#if defined(__APPLE__)
    const auto m = st.st_mtimespec;
#else
    const auto m = st.st_mtim;
#endif
    return std::string(real) + " " + std::to_string(st.st_ino) + " " + std::to_string(st.st_size) + " " +
           std::to_string(m.tv_sec) + "." + std::to_string(m.tv_nsec) + "\n";
}

bool groupDir(const std::string& dir, gid_t gid, std::string* why) {
    if (::mkdir(dir.c_str(), 0750) != 0 && errno != EEXIST) {
        *why = "cannot make " + dir + ": " + std::strerror(errno);
        return false;
    }
    struct stat st {};
    if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != ::getuid()) {
        *why = dir + " is not a directory of " + personName() + "'s: nexus publishes nothing into a directory another "
               "user made (remove it as an admin, then start the AI again)";
        return false;
    }
    if (::chown(dir.c_str(), static_cast<uid_t>(-1), gid) != 0 || ::chmod(dir.c_str(), 0750) != 0) {
        *why = "cannot give " + dir + " to the group " + kGroup + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

bool groupPath(const std::string& root, const std::string& sub, gid_t gid, std::string* why) {
    std::string at = root;
    std::size_t from = 1;
    while (from <= sub.size()) {
        const auto slash = sub.find('/', from);
        at = root + sub.substr(0, slash);
        if (!groupDir(at, gid, why)) return false;
        if (slash == std::string::npos) break;
        from = slash + 1;
    }
    return true;
}

bool copyTree(const std::string& from, const std::string& to, bool file, std::string* why) {
    std::vector<std::string> argv = kMacos ? std::vector<std::string>{"/bin/cp", "-pc"}
                                           : std::vector<std::string>{"cp", "-p", "--reflink=auto"};
    if (!file) argv.push_back("-R");
    argv.push_back(from);
    argv.push_back(to);
    if (runArgv(argv) != 0) {
        *why = "cannot copy " + from + " to " + to + " (cp failed, above)";
        return false;
    }
    if (runArgv({"chgrp", "-R", kGroup, to}) != 0 || runArgv({"chmod", "-R", "g+rX,g-w,o-rwx", to}) != 0) {
        *why = "cannot give " + to + " to the group " + kGroup;
        return false;
    }
    return true;
}

std::string baseName(const std::string& path) {
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// `link` made a symbolic link to `target`, replaced in one rename (a launch never finds it missing); kept when it is
// already that link.
bool linkProgram(const std::string& target, const std::string& link, std::string* why) {
    // Kept only when it is that link and the person's own: anything else at that name is replaced.
    char was[PATH_MAX] = {};
    struct stat st {};
    const ssize_t n = ::readlink(link.c_str(), was, sizeof was - 1);
    if (n > 0 && std::string(was, static_cast<std::size_t>(n)) == target && ::lstat(link.c_str(), &st) == 0 &&
            S_ISLNK(st.st_mode) && st.st_uid == ::getuid()) {
        return true;
    }
    const std::string next = link + ".nexus-new-" + std::to_string(::getpid());
    ::unlink(next.c_str());
    if (::symlink(target.c_str(), next.c_str()) != 0 || ::rename(next.c_str(), link.c_str()) != 0) {
        *why = "cannot link " + link + " to " + target + ": " + std::strerror(errno);
        ::unlink(next.c_str());
        return false;
    }
    return true;
}

} // namespace

bool publish(const std::string& root, const std::string& self, const std::vector<std::string>& units, bool force,
             std::string* why, std::vector<std::string>* did) {
    const struct group* gr = ::getgrnam(kGroup);
    if (gr == nullptr) {
        *why = std::string("there is no group ") + kGroup + " on this machine (docs/ai-users.md, \"The users\")";
        return false;
    }
    const gid_t gid = gr->gr_gid;
    if (!groupDir(root, gid, why) || !groupDir(root + "/bin", gid, why) || !groupDir(root + "/mirror", gid, why)) {
        return false;
    }
    const int lock = ::open((root + "/.publish.lock").c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0) {
        *why = "cannot open " + root + "/.publish.lock: " + std::strerror(errno);
        return false;
    }
    ::flock(lock, LOCK_EX);
    auto done = [&](bool ok) {
        ::close(lock);
        return ok;
    };
    // `stamped`: the file whose stamp says the copy is current (the source itself, or a bundle's executable).
    auto fresh = [&](const std::string& source, const std::string& dest, bool file, const std::string& stamped) {
        const std::string st = unitStamp(stamped);
        if (st.empty()) {
            *why = "cannot read " + source + ": " + std::strerror(errno);
            return false;
        }
        // The copy is current only when it, and its stamp, are the person's own and of the kind published: anything
        // else at those names (another's, a link, a file for a directory) is replaced, never trusted.
        auto mine = [](const std::string& path, bool dir) {
            struct stat ls {};
            return ::lstat(path.c_str(), &ls) == 0 && ls.st_uid == ::getuid() &&
                   (dir ? S_ISDIR(ls.st_mode) : S_ISREG(ls.st_mode));
        };
        std::string was;
        if (!force && mine(dest, !file) && mine(dest + ".nexus-stamp", false) &&
                readFile(dest + ".nexus-stamp", &was, 64 * 1024) && was == st) {
            return true;
        }
        const std::string next = dest + ".nexus-new-" + std::to_string(::getpid());
        const std::string old = dest + ".nexus-old-" + std::to_string(::getpid());
        runArgv({"rm", "-rf", next});
        if (!copyTree(source, next, file, why)) return false;
        const bool had = ::rename(dest.c_str(), old.c_str()) == 0;
        if (::rename(next.c_str(), dest.c_str()) != 0) {
            *why = "cannot put " + dest + " in place: " + std::strerror(errno);
            if (had) ::rename(old.c_str(), dest.c_str());
            return false;
        }
        if (had) runArgv({"rm", "-rf", old});
        if (!writeFile(dest + ".nexus-stamp", st, why)) return false;
        if (did != nullptr) did->push_back(dest);
        return true;
    };
    // A program inside a signed macOS bundle (Nexus.app/Contents/MacOS/Nexus) is killed by the kernel when copied out
    // alone: its signature seals the bundle's Info.plist and resources (measured 2026-12-11, exit 137, "invalid
    // Info.plist"). The whole bundle is published beside bin/, and bin/nexus, the path the sudo rule names, is a link
    // to its program; a lone program is copied as before.
    const std::string bundle = bundleOf(self);
    if (bundle.empty()) {
        if (!fresh(self, runtimeProgram(root), true, self)) return done(false);
        ::chmod(runtimeProgram(root).c_str(), 0750);
    } else {
        const std::string dest = root + "/" + baseName(bundle);
        if (!fresh(bundle, dest, false, self)) return done(false);
        if (!linkProgram(dest + self.substr(bundle.size()), runtimeProgram(root), why)) return done(false);
    }
    for (const std::string& unit : units) {
        if (!groupPath(root + "/mirror", parentOf(unit), gid, why)) return done(false);
        if (!fresh(unit, mirrorOf(root, unit), false, unit)) return done(false);
    }
    return done(true);
}

} // namespace nexus::server::aiuser
