#include "server/bus_listener.h"

#include "launch_mode.h"
#include "socket_temp.h"
#include "server/bus_attachment.h"
#include "server/bus_frame.h"
#include "sync/bus_peer.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace nexus::server {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
// The restart wait after a hook exits, the cap on the refused restart's doubling, and nova-bus's --exec deadline for one
// delivery are the policy's (policy/limits.h bus_retry_ms, bus_refused_retry_cap_ms, bus_delivery_timeout_ms), members
// of BusListeners (bus_listener.h), whose defaults are today's values until the server gives it the policy's.
// A refused delivery (a signed-out account, a busy queue) ends the hook by design: its helper exits nonzero so the
// message stays on the bus. BusInbox already reported why, once. Restart after 1 s, doubling each time the same
// inbox refuses again, up to 30 s; an admitted message resets it. A flat 2 s restart respawned nova-bus and logged
// "hook exited" every 2 s for as long as an account stayed signed out (Studio, 2026-11-29).
// How long a hook asked to release its inbox (SIGTERM) is waited for before it is killed. nova-bus's own bound on a
// clean exit is its read (readBlock, 1 s), an --exec helper's end (WaitDelay, 1 s) and the release of its presence key
// (cleanupTimeout, 2 s): 4 s. The wait used to be 2.5 s, short of that, so a hook releasing over a slow Redis was
// killed with its key still set, and the next server's hook waited out the key's 30 s (models/BusRelease.tla Kill).
constexpr auto kReleaseWait = 5s;
// What the server log says of a delivery cut before it was taken.
constexpr char kCutAtDeadline[] = "a delivery was not taken within nova-bus's 8 s --exec deadline; it stays on the bus "
                                  "and is tried again (a body too large to arrive and be put in place in 8 s is never "
                                  "delivered)";
constexpr char kNarrowSocket[] = "the system refused a delivery socket of 1 MiB each way (raise kern.ipc.maxsockbuf "
                                 "on macOS, net.core.wmem_max and rmem_max on Linux); the message stays on the bus";
constexpr char kCutShort[] = "a delivery ended before its whole message arrived (nova-bus's 8 s --exec deadline, or "
                             "its helper's end); it stays on the bus and is tried again (a body too large to arrive "
                             "in 8 s is never delivered)";

void closeFd(int& fd) {
    if (fd >= 0) ::close(std::exchange(fd, -1));
}

bool prepareFd(int fd, bool nonblocking = true) {
    return ::fcntl(fd, F_SETFD, FD_CLOEXEC) == 0 &&
           (!nonblocking || ::fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
}

bool socketAddress(const std::string& path, sockaddr_un* address) {
    if (path.empty() || path.size() >= sizeof address->sun_path || path.find('\0') != std::string::npos) return false;
    address->sun_family = AF_UNIX;
    std::memcpy(address->sun_path, path.c_str(), path.size() + 1);
    return true;
}

bool loopback(std::string_view address) {
    if (!address.starts_with("127.0.0.1:")) return false;
    address.remove_prefix(sizeof("127.0.0.1:") - 1);
    unsigned port = 0;
    const auto [end, ec] = std::from_chars(address.data(), address.data() + address.size(), port);
    return ec == std::errc() && end == address.data() + address.size() && port > 0 && port <= 65535;
}

bool busName(std::string_view s) {
    return !s.empty() && s.find_first_not_of(sync::kBusPeerCharacters) == s.npos;
}

bool ownedHelper(int fd, pid_t group) {
    pid_t pid = -1;
#ifdef __APPLE__
    socklen_t size = sizeof pid;
    if (::getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &size) != 0 || size != sizeof pid) return false;
#else
    struct ucred peer {};
    socklen_t size = sizeof peer;
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) != 0 || size != sizeof peer) return false;
    pid = peer.pid;
#endif
    return group > 0 && pid > 0 && ::getpgid(pid) == group;
}

bool safeWrites(int fd) {
#ifdef SO_NOSIGPIPE
    int on = 1;
    return ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on) == 0;
#else
    (void)fd;
    return true;
#endif
}

} // namespace

bool widenBusSocket(int fd) {
    for (int option : {SO_SNDBUF, SO_RCVBUF}) {
        int size = kBusSocketBuffer;
        if (::setsockopt(fd, SOL_SOCKET, option, &size, sizeof size) != 0) return false;
        socklen_t length = sizeof size;
        if (::getsockopt(fd, SOL_SOCKET, option, &size, &length) != 0) return false;
        if (size < static_cast<int>(kBusStageBuffer)) {
            errno = ENOBUFS;
            return false;
        }
    }
    return true;
}

namespace {

ssize_t writeSocket(int fd, const char* bytes, std::size_t size) {
#ifdef MSG_NOSIGNAL
    return ::send(fd, bytes, size, MSG_NOSIGNAL);
#else
    return ::send(fd, bytes, size, 0);
#endif
}

// What changes when a file is replaced or made: its device, inode, size and modification time; empty when it is not
// there.
std::string fileSignature(const std::string& path) {
    struct stat s{};
    if (path.empty() || ::stat(path.c_str(), &s) != 0) return {};
    return std::to_string(s.st_dev) + ":" + std::to_string(s.st_ino) + ":" + std::to_string(s.st_size) + ":" +
           std::to_string(static_cast<long long>(s.st_mtime));
}

std::string quote(std::string_view s) {
    std::string result{"'"};
    for (char c : s) {
        if (c == '\'') result += "'\\''";
        else result.push_back(c);
    }
    return result + "'";
}

} // namespace

struct BusListeners::Hook {
    std::string name, address, directory, path;
    BusFrame frame;
    // Read a staging buffer at a time: a long body crosses in big reads, well inside nova-bus's 8 s.
    std::vector<char> incoming = std::vector<char>(kBusStageBuffer);
    // Where a long body is staged as it arrives: the server's staging directory, else this hook's private one.
    int listenFd = -1, output = -1, connection = -1, stagingFd = -1;
    pid_t pid = -1;
    bool complete = false, awaitingFlush = false, badFrameReported = false, stagingReported = false;
    // refused: this hook's current helper was told Retry, so its exit is expected. refusals: in a row, for the backoff.
    bool refused = false;
    int refusals = 0;
    // Whether this inbox's claim of its name runs the rehook now or waits for a delivery it takes (BusClaimGate).
    BusClaimGate gate;
    // With the prefixed names: the hook said its nova-bus does not know --nexus-server (tooOld), or refused it for want
    // of the server's mark (markRefused). parked: not started again until the file watched changes (park).
    bool tooOld = false, markRefused = false, parked = false;
    // The names this hook was last started with: prefixed (nexus/<name>) or bare, for what it says when it waits.
    bool prefixedNames = false;
    std::string watched, watchedSignature, parkedWhy;
    Clock::time_point retryAt{}, deadline{};
    std::string lastFailure, statusPrefix;

    Hook(std::string inbox, std::string redis) : name(std::move(inbox)), address(std::move(redis)) {}
    ~Hook() { stop(); }

    void disconnect() {
        closeFd(connection);
        frame.reset(stagingFd);
        complete = false;
        awaitingFlush = false;
    }

    void closeInbox() {
        disconnect();
        frame.reset(-1);
        closeFd(stagingFd);
        statusPrefix.clear();
        closeFd(listenFd);
        if (!path.empty()) ::unlink(path.c_str());
        if (!directory.empty()) ::rmdir(directory.c_str());
        path.clear();
        directory.clear();
    }

    // Asked to release (models/BusRelease.tla Term): the socket revoked at once, then SIGTERM, on which nova-bus
    // releases its presence key and exits 0. The hook is waited for until it has exited (reapStopped), and killed only
    // past the wait.
    void retire(Clock::duration wait) {
        closeInbox();
        if (pid > 0) ::kill(-pid, SIGTERM);
        deadline = Clock::now() + wait;
    }

    void stop() {
        closeInbox();
        closeFd(output);
        if (pid > 0) {
            // The pid remains ours until reaped. Include any in-flight --exec helper.
            ::kill(-pid, SIGKILL);
            while (::waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
            pid = -1;
        }
    }

    bool started() const {
        if (pid <= 0) return false;
        siginfo_t info{};
        int rc;
        do {
            rc = ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT);
        } while (rc < 0 && errno == EINTR);
        return rc == 0 && info.si_pid == 0;
    }

    void reportOnce(const std::string& name, const std::string& issue,
                    const std::function<void(const std::string&)>& report) {
        if (report && lastFailure != issue) report("message bus for " + name + ": " + issue);
        lastFailure = issue;
    }

    // The hook retries a lost Redis connection without exiting. Recognize its fixed status
    // prefixes so that outage is visible even if no message arrives. Never log its output.
    // True when the hook claimed its name (HOOK OK, once per hook process: BusListeners::setClaimed).
    bool drainStatus(const std::string& name, const std::function<void(const std::string&)>& report) {
        bool claimed = false;
        char bytes[4096];
        for (int i = 0; i < 4; ++i) {
            const ssize_t n = ::read(output, bytes, sizeof bytes);
            if (n <= 0) return claimed;
            for (char c : std::string_view(bytes, static_cast<std::size_t>(n))) {
                if (c != '\n') {
                    if (statusPrefix.size() < 64) statusPrefix += c;
                    continue;
                }
                if (statusPrefix.starts_with("HOOK WAIT name=")) {
                    reportOnce(name, sync::busInboxHeldLine(name, prefixedNames), report);
                } else if (statusPrefix.starts_with("nova-bus hook: redis") ||
                           statusPrefix.starts_with("nova-bus hook: cannot reach")) {
                    reportOnce(name, "the bus is unavailable; check its Redis endpoint and credentials", report);
                } else if (statusPrefix.starts_with("HOOK OK name=") || statusPrefix.starts_with("HOOK RECONNECTED name=")) {
                    claimed = claimed || statusPrefix.starts_with("HOOK OK name=");
                    lastFailure.clear();
                } else if (sync::novaBusTooOld(statusPrefix)) {
                    tooOld = true;
                } else if (statusPrefix.starts_with("nova-bus hook: --nexus-server refused")) {
                    markRefused = true;
                }
                statusPrefix.clear();
            }
        }
        return claimed;
    }

    std::string start(const std::string& home, const std::string& self, const std::string& name,
                      const std::string& launcher, bool prefixed, int stagingDir) {
        tooOld = markRefused = false;
        prefixedNames = prefixed;
        if (!home.starts_with('/') || !self.starts_with('/')) return "the home and server executable must be absolute paths";
        std::string temp = socketTempRoot() + "/nexus-bus-XXXXXX";
        if (!::mkdtemp(temp.data())) return "cannot create a private directory for delivery under " + socketTempRoot();
        directory = temp;
        path = directory + "/receive";
        closeFd(stagingFd);
        stagingFd = stagingDir >= 0 ? ::fcntl(stagingDir, F_DUPFD_CLOEXEC, 3)
                                    : ::open(directory.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC);
        if (stagingFd < 0) return "cannot open the directory where a long message's body is staged";
        frame.reset(stagingFd);
        sockaddr_un local{};
        listenFd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (!socketAddress(path, &local) || listenFd < 0 || !prepareFd(listenFd) ||
            ::bind(listenFd, reinterpret_cast<const sockaddr*>(&local), sizeof local) != 0 ||
            ::chmod(path.c_str(), 0600) != 0 || ::listen(listenFd, 4) != 0) return "cannot open the inbox's private socket";

        // The hook detects its reader's disappearance if nexus-server crashes. Never route
        // its stdout or stderr into the transcript or copy their possibly sensitive contents.
        int pipes[2];
        if (::pipe(pipes) < 0) return "cannot open a pipe for the hook";
        output = pipes[0];
        int writer = pipes[1];
        if (!prepareFd(output) || !prepareFd(writer, false)) {
            closeFd(writer);
            return "cannot configure the hook's pipe";
        }

        std::vector<std::string> args;
        if (launcher.empty()) {
            args = {home + "/.local/bin/nova-secrets", "exec", "--only", "NOVA_BUS_PASSWORD", "--",
                    home + "/.local/bin/nova-bus"};
        } else {
            args = {launcher};
        }
        args.push_back("hook");
        const auto as = sync::outsideBusAs(name, prefixed);
        args.insert(args.end(), as.begin(), as.end());
        args.insert(args.end(), {"--exec", "exec " + quote(self) + " " + std::string(kServerModeWord) + " bus-deliver " +
                                               quote(path)});
        std::array<std::string, 4> env{"HOME=" + home, "PATH=/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin",
                                       "NOVA_BUS_REDIS=" + address, "NOVA_BUS_USER=bus"};
        std::vector<char*> argv, envp;
        for (auto& arg : args) argv.push_back(arg.data());
        for (auto& item : env) envp.push_back(item.data());
        argv.push_back(nullptr);
        envp.push_back(nullptr);

        posix_spawn_file_actions_t files;
        posix_spawnattr_t attr;
        int rc = posix_spawn_file_actions_init(&files);
        if (rc == 0) {
            rc = posix_spawnattr_init(&attr);
            if (rc == 0) {
                // A separate session also prevents a same-uid sibling from joining this hook's group.
                short flags = POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
                sigset_t empty, defaults;
                sigemptyset(&empty);
                sigemptyset(&defaults);
                for (int s : {SIGPIPE, SIGTERM, SIGHUP, SIGINT, SIGCHLD}) sigaddset(&defaults, s);
                rc = posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
                if (!rc) rc = posix_spawn_file_actions_adddup2(&files, writer, 1);
                if (!rc) rc = posix_spawn_file_actions_adddup2(&files, writer, 2);
#ifdef __APPLE__
                flags |= POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
                if (!rc) rc = posix_spawn_file_actions_addclosefrom_np(&files, 3);
#endif
                if (!rc) rc = posix_spawnattr_setflags(&attr, flags);
                if (!rc) rc = posix_spawnattr_setsigmask(&attr, &empty);
                if (!rc) rc = posix_spawnattr_setsigdefault(&attr, &defaults);
                pid_t child = -1;
                if (!rc) rc = ::posix_spawn(&child, args.front().c_str(), &files, &attr, argv.data(), envp.data());
                if (rc == 0) pid = child;
                posix_spawnattr_destroy(&attr);
            }
            posix_spawn_file_actions_destroy(&files);
        }
        closeFd(writer);
        return rc ? "cannot start the authenticated bus hook: " + std::string(std::strerror(rc)) : "";
    }

    bool receive(const std::string& name, const Accept& accept,
                 const std::function<void(const std::string&)>& report, Clock::duration deliveryTimeout) {
        if (connection < 0) {
            const int fd = ::accept(listenFd, nullptr, nullptr);
            if (fd < 0) return false;
            if (!prepareFd(fd) || !safeWrites(fd) || !ownedHelper(fd, pid)) {
                ::close(fd);
                return false;
            }
            // Refused only if the system will not give a delivery's socket a stage buffer each way: said, so a long
            // message that then crosses too slowly for nova-bus's 8 s is never a mystery (kBusSocketBuffer).
            if (!widenBusSocket(fd)) {
                reportOnce(name, kNarrowSocket, report);
                ::close(fd);
                return false;
            }
            connection = fd;
            deadline = Clock::now() + deliveryTimeout;
        }
        if (awaitingFlush) return false;
        // A delivery cut (nova-bus's 8 s deadline, the helper's end) stays on the bus and comes again whole, never
        // lost or taken twice. A body too large to arrive and be put in place in 8 s on this machine never fits: said,
        // once, as each cut is (docs/accounts.md, "Message bus ownership").
        if (Clock::now() >= deadline) {
            reportOnce(name, kCutAtDeadline, report);
            disconnect();
            return false;
        }
        // Share a serving pass fairly among large incoming messages and the rest of the server.
        for (int read = 0; !complete && read < 32; ++read) {
            const ssize_t n = ::recv(connection, incoming.data(), incoming.size(), 0);
            if (n == 0) {
                if (!frame.ended()) {
                    reportOnce(name, kCutShort, report);
                    disconnect();
                    return false;
                }
                complete = true; // the helper half-closed after forwarding one complete message
            } else if (n < 0) {
                if (errno == EINTR) continue;
                if (errno != EAGAIN && errno != EWOULDBLOCK) disconnect();
                return false;
            } else if (const auto fed = frame.feed({incoming.data(), static_cast<std::size_t>(n)}); fed != BusFrame::Fed::Ok) {
                // A body of any size is taken (staged as it arrives): what is refused is an envelope that is not one.
                if (fed == BusFrame::Fed::Invalid && report && !badFrameReported) {
                    report("message bus for " + name + ": the pending message has an invalid envelope (its ids, its "
                           "sender, or a subject over 1 MiB); correct the message on the bus");
                    badFrameReported = true;
                }
                // Its body could not be staged (a full disk): cut, so it stays on the bus and comes again.
                if (fed == BusFrame::Fed::Storage && report && !stagingReported) {
                    report("message bus for " + name + ": " + frame.problem() + "; the message stays on the bus and "
                           "is delivered again");
                    stagingReported = true;
                }
                disconnect();
                return false;
            }
        }
        if (!complete) return false;
        switch (accept(name, frame.message())) {
        case BusAccept::Admit: awaitingFlush = true; refused = false; refusals = 0; return true;
        case BusAccept::Retry: refused = true; disconnect(); return false;
        case BusAccept::Wait: return false;
        }
        return false;
    }
};

BusListeners::BusListeners(std::string home, std::string self, std::function<void(const std::string&)> report)
    : home_(std::move(home)), self_(std::move(self)), report_(std::move(report)), releaseWait_(kReleaseWait) {}
BusListeners::~BusListeners() { release(); }

void BusListeners::release() {
    configure({});
    while (!stopping_.empty()) {
        reapStopped();
        if (!stopping_.empty()) ::poll(nullptr, 0, 10);
    }
}

void endBusThenServices(BusListeners& bus, const std::function<void()>& stopServices) {
    bus.release();
    stopServices();
}

void BusListeners::reapStopped() {
    std::erase_if(stopping_, [this](const auto& hook) {
        if (!hook->started()) return true;
        if (Clock::now() < hook->deadline) return false;
        // Past the wait: the hook is killed (its destructor), and Redis keeps its presence key until the key's TTL.
        if (report_) report_("message bus for " + hook->name + ": the hook did not exit within " +
                             std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(releaseWait_).count()) +
                             " ms of being asked to release its inbox, so it was killed; the next hook for it may wait "
                             "up to 30 s for its presence to lapse");
        return true;
    });
}

void BusListeners::configure(const std::map<std::string, std::string>& addresses) {
    for (auto it = hooks_.begin(); it != hooks_.end();) {
        const auto wanted = addresses.find(it->first);
        if (wanted != addresses.end() && wanted->second == it->second->address) {
            // A parked hook is started again once the file it waits for has changed: nova-bus replaced, the mark made.
            Hook& hook = *it->second;
            if (hook.parked && fileSignature(hook.watched) != hook.watchedSignature) {
                hook.parked = false;
                hook.retryAt = Clock::now();
                if (report_) report_("message bus for " + it->first + ": " + hook.watched + " changed; hooking it again");
            }
            ++it;
            continue;
        }
        it->second->retire(releaseWait_);
        stopping_.push_back(std::move(it->second));
        it = hooks_.erase(it);
    }
    for (const auto& [name, address] : addresses) {
        if (hooks_.contains(name)) continue;
        if (!busName(name) || !loopback(address)) {
            if (report_) report_("invalid message bus grant; use an inbox name and a loopback Redis port");
            continue;
        }
        hooks_.emplace(name, std::make_unique<Hook>(name, address));
    }
}

void BusListeners::claim(Hook& hook, const std::string& name) {
    switch (hook.gate.claimed(hook.refusals > 0)) {
    case BusClaimGate::Claim::Run:
        if (claimed_) claimed_(name);
        return;
    case BusClaimGate::Claim::HoldSaid:
        if (report_)
            report_("message bus for " + name + ": its hook claims the name, but each delivery to it is refused (the "
                    "reason is said above), so the hook ends and is started again; the sprint rehook waits until a "
                    "delivery is taken, and runs then");
        return;
    case BusClaimGate::Claim::Hold: return;
    }
}

void BusListeners::park(Hook& hook, const std::string& name) {
    hook.stop();
    hook.parked = true;
    if (hook.tooOld) {
        hook.watched = launcher_.empty() ? home_ + "/.local/bin/nova-bus" : launcher_;
        hook.parkedWhy = "nova-bus here does not take " + std::string(sync::kNexusServerFlag) + ", which the prefixed bus "
                         "names need (" + std::string(sync::kPrefixedNamesNeed) + "); the inbox is hooked again when " +
                         hook.watched + " changes";
    } else {
        hook.watched = busNamesMarkPath(home_);
        hook.parkedWhy = "nova-bus refused " + std::string(sync::kNexusServerFlag) + ": it could not read the server's "
                         "mark " + hook.watched + " (a regular file of this login's, mode 0600, in a folder only this "
                         "login writes; the deploy creates it); the inbox is hooked again when it changes";
    }
    hook.watchedSignature = fileSignature(hook.watched);
    if (report_) report_("message bus for " + name + ": " + hook.parkedWhy);
}

std::string BusListeners::namesStatus() const {
    if (!prefixed_) return "message bus names: bare, each AI by its own name";
    std::string line = "message bus names: prefixed, nexus/<name>";
    if (const auto problem = busNamesMarkProblem(home_); !problem.empty()) return line + "; " + problem;
    for (const auto& [name, hook] : hooks_)
        if (hook->parked) return line + "; " + name + ": " + hook->parkedWhy;
    return line;
}

std::string busNamesMarkPath(const std::string& home) { return home + "/.config/nova-bus/nexus-server"; }

std::string busNamesMarkProblem(const std::string& home) {
    const std::string mark = busNamesMarkPath(home);
    const std::string folder = mark.substr(0, mark.rfind('/'));
    const std::string creates = "; the deploy creates it (the server never does), and nova-bus acts as nexus/<name> "
                                "only where it is";
    struct stat dir{}, file{};
    if (::lstat(folder.c_str(), &dir) != 0 || ::lstat(mark.c_str(), &file) != 0)
        return "the bus-names setting is prefixed, but " + mark + " is missing" + creates;
    if (!S_ISDIR(dir.st_mode) || dir.st_uid != ::getuid() || (dir.st_mode & 022) != 0)
        return "the bus-names setting is prefixed, but " + folder + " is not a folder only this login writes" + creates;
    if (!S_ISREG(file.st_mode) || file.st_uid != ::getuid() || (file.st_mode & 077) != 0)
        return "the bus-names setting is prefixed, but " + mark + " is not a regular file of this login's with mode "
               "0600" + creates;
    return {};
}

std::vector<pollfd> BusListeners::fds() const {
    std::vector<pollfd> result;
    for (const auto& [name, hook] : hooks_) {
        (void)name;
        for (int fd : {hook->listenFd, hook->output, hook->complete ? -1 : hook->connection}) {
            if (fd >= 0) result.push_back({fd, POLLIN, 0});
        }
    }
    return result;
}

int BusListeners::waitMs() const {
    int wait = stopping_.empty() ? INT_MAX : 25;
    const auto now = Clock::now();
    for (const auto& [name, hook] : hooks_) {
        (void)name;
        if (hook->parked) continue;   // started again only by configure, when what it waits for changes
        if (hook->pid > 0) {
            // A child exit or new hook traffic wakes poll. Recheck deadlines even if a pipe stays held.
            wait = std::min(wait, hook->complete ? 25 : 1000);
        } else if (hook->retryAt <= now) {
            return 0;
        } else {
            wait = std::min(wait, static_cast<int>(std::chrono::ceil<std::chrono::milliseconds>(hook->retryAt - now).count()));
        }
    }
    return wait;
}

std::chrono::steady_clock::duration BusListeners::refusedRetryAfter(int refusals, std::chrono::steady_clock::duration cap) {
    const auto wait = std::chrono::seconds(1) * (1LL << std::min(std::max(refusals, 1) - 1, 5));
    return std::min<Clock::duration>(wait, cap);
}

bool BusListeners::serve(const Accept& accept) {
    reapStopped();
    bool accepted = false;
    for (auto& [name, hook] : hooks_) {
        std::string failure;
        if (hook->pid > 0) {
            if (hook->drainStatus(name, report_)) claim(*hook, name);
            // One look at the hook's process per pass. Two looks let the hook exit between them: a hook told Retry
            // exits by design, and its exit, seen by the second look but not the first, was reported as a failure
            // ("hook exited") and restarted on the failure's 2 s, not the refusal's backoff (CI, 2026-11-30: three
            // runs of bus_listener_functional, macOS and Linux).
            const bool running = runningCheck_ ? runningCheck_(hook->pid, hook->started()) : hook->started();
            // Gone: what it said before it exited is all in its pipe now, which the drain before the look may have
            // missed (an older nova-bus's refusal of --nexus-server is said, then it exits at once).
            if (!running && hook->drainStatus(name, report_)) claim(*hook, name);
            if (!running && hook->refused) {
                hook->stop();
                hook->refused = false;
                hook->retryAt = Clock::now() + refusedRetryAfter(++hook->refusals, refusedRetryCap_);
                continue;
            }
            if (!running && (hook->tooOld || hook->markRefused)) {
                park(*hook, name);
                continue;
            }
            if (!running) failure = "hook exited; check the Redis endpoint, bus credentials and inbox ownership";
        } else if (hook->parked) {
            continue;
        } else if (Clock::now() >= hook->retryAt) {
            // The prefixed names need the server's mark: without it nova-bus refuses every hook, so none is started,
            // and what is missing is said once (and in the status) until it is there.
            if (const auto problem = prefixed_ ? busNamesMarkProblem(home_) : std::string(); !problem.empty()) {
                if (report_ && problem != markReported_) report_(problem + "; no inbox is hooked until it is");
                markReported_ = problem;
                hook->retryAt = Clock::now() + retry_;
                continue;
            }
            if (!markReported_.empty() && report_) report_("the server's mark is in place; the inboxes are hooked as nexus/<name>");
            markReported_.clear();
            failure = hook->start(home_, self_, name, launcher_, prefixed_, stagingDir_);
        }
        if (!failure.empty()) {
            if (report_ && failure != hook->lastFailure) report_("message bus for " + name + ": " + failure + "; retrying");
            hook->lastFailure = failure;
            hook->stop();
            hook->retryAt = Clock::now() + retry_;
        } else if (hook->pid > 0 && hook->receive(name, accept, report_, deliveryTimeout_)) {
            accepted = true;
            // Taken, on a hook that stays: the claim held while the inbox refused runs now (BusClaimGate).
            if (hook->gate.admitted() && claimed_) claimed_(name);
        }
    }
    return accepted;
}

void BusListeners::flushed() {
    for (auto& [name, hook] : hooks_) {
        (void)name;
        if (!hook->awaitingFlush) continue;
        // A missing response leaves the delivery pending for replay; the durable record already exists.
        ssize_t written;
        do {
            written = writeSocket(hook->connection, "K", 1);
        } while (written < 0 && errno == EINTR);
        hook->disconnect();
        hook->lastFailure.clear();
        hook->badFrameReported = false;
        hook->stagingReported = false;
    }
}

int busDeliver(const std::string& path) {
    sockaddr_un local{};
    if (!socketAddress(path, &local)) return 1;
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 1;
    // nova-bus also enforces its --exec deadline from outside this process.
    timeval timeout{8, 0};
    bool ok = safeWrites(fd) && widenBusSocket(fd) &&
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) == 0 &&
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout) == 0 &&
        ::connect(fd, reinterpret_cast<const sockaddr*>(&local), sizeof local) == 0;
    std::vector<char> buffer(kBusStageBuffer);
    char* bytes = buffer.data();
    while (ok) {
        const ssize_t n = ::read(STDIN_FILENO, bytes, buffer.size());
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) break;
        // Any length is passed on: the server stages a long body as it arrives (server/bus_frame.h).
        if (n < 0) { ok = false; break; }
        std::size_t sent = 0;
        while (sent < static_cast<std::size_t>(n)) {
            const ssize_t out = writeSocket(fd, bytes + sent, static_cast<std::size_t>(n) - sent);
            if (out < 0 && errno == EINTR) continue;
            if (out <= 0) { ok = false; break; }
            sent += static_cast<std::size_t>(out);
        }
    }
    char receipt = 0;
    if (ok && ::shutdown(fd, SHUT_WR) == 0) {
        ssize_t n;
        do { n = ::recv(fd, &receipt, 1, 0); } while (n < 0 && errno == EINTR);
        ok = n == 1 && receipt == 'K';
    } else ok = false;
    closeFd(fd);
    return ok ? 0 : 1;
}

} // namespace nexus::server
