// Handover (server/handover.h): durable, resumable handover state machine under an OS lock
// (models/handover/Handover.tla).

#include "server/handover.h"
#include "server/bounded_log.h"
#include "server/home.h"
#include "server/supervise_state.h"
#include "server/swap.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif

extern char** environ;

namespace nexus::server::handover {

using store::Status;

namespace {

std::string homeDir() {
    const char* h = std::getenv("HOME");
    return h != nullptr ? std::string(h) : std::string();
}

constexpr const char* kStateHeader = "nexus-handover 1";
constexpr int kSocketTimeoutMs = 4000;
constexpr std::size_t kMaxLineBytes = 4096;

std::uint64_t steadyMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

void realSleep(std::uint64_t ms) {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

// The placed build whose program the process `pid` runs (<serverDir>/builds/<hash>/...), or empty when it runs anything
// else or cannot be read.
std::string buildOfProcess(const std::string& serverDir, pid_t pid) {
    std::string exe;
#if defined(__APPLE__)
    char buf[PROC_PIDPATHINFO_MAXSIZE];
    if (pid > 0 && ::proc_pidpath(pid, buf, sizeof buf) > 0) {
        exe = buf;
    }
#else
    char buf[PATH_MAX];
    const std::string link = "/proc/" + std::to_string(pid) + "/exe";
    const ssize_t n = pid > 0 ? ::readlink(link.c_str(), buf, sizeof buf - 1) : -1;
    if (n > 0) {
        exe.assign(buf, static_cast<std::size_t>(n));
    }
#endif
    char resolved[PATH_MAX];
    const std::string buildsDir = serverDir + "/builds";
    const std::string root = ::realpath(buildsDir.c_str(), resolved) != nullptr ? std::string(resolved) : buildsDir;
    const std::string prefix = root + "/";
    if (exe.rfind(prefix, 0) != 0) {
        return std::string();
    }
    return exe.substr(prefix.size(), exe.find('/', prefix.size()) - prefix.size());
}

std::string uniqueSuffix() {
    static std::atomic<std::uint64_t> counter{0};
    return std::to_string(::getpid()) + "-" + std::to_string(++counter);
}

int exitOf(const Status& s) {
    switch (s.code()) {
    case Status::Code::Ok:
        return kExitOk;
    case Status::Code::Refused:
        return kExitRefused;
    case Status::Code::Busy:
        return kExitBusy;
    case Status::Code::NotFound:
    case Status::Code::Failed:
        return kExitFailed;
    }
    return kExitFailed;
}

store::Bytes toBytes(const std::string& s) {
    return store::Bytes(reinterpret_cast<const std::uint8_t*>(s.data()),
                        reinterpret_cast<const std::uint8_t*>(s.data()) + s.size());
}

std::string fromBytes(const store::Bytes& b) {
    return std::string(reinterpret_cast<const char*>(b.data()), b.size());
}

std::string siblingSuperviseDir(const std::string& handoverDir) {
    const std::size_t slash = handoverDir.rfind('/');
    if (slash == std::string::npos) {
        return supervision::kSuperviseDir;
    }
    return handoverDir.substr(0, slash + 1) + supervision::kSuperviseDir;
}

class BuildsPlacement final : public PlacementPort {
public:
    BuildsPlacement(std::string serverDir, builds::Options options)
        : serverDir_(std::move(serverDir)), options_(std::move(options)) {}

    int active(std::string* current, std::string* previous, builds::Result& r) override {
        builds::Builds b(serverDir_, options_);
        return b.active(current, previous, r);
    }

    int checkSwitch(const std::string& hash, builds::Result& r, bool allowUntested) override {
        builds::Builds b(serverDir_, options_);
        return b.checkSwitch(hash, r, allowUntested);
    }

    int makeCurrent(const std::string& hash, builds::Result& r, bool allowUntested) override {
        builds::Builds b(serverDir_, options_);
        return b.makeCurrent(hash, r, allowUntested);
    }

    int rollback(const std::string& hash, builds::Result& r) override {
        builds::Builds b(serverDir_, options_);
        return b.rollbackTo(hash, r);
    }

    bool takesSwap(const std::string& hash) override {
        builds::Manifest m;
        return builds::checkBuild(serverDir_ + "/builds", hash, &m).is_ok() && nexus::server::takesSwap(m.formats, kSwapRecordOldest);
    }

private:
    std::string serverDir_;
    builds::Options options_;
};

bool socketAddress(const std::string& path, sockaddr_un* addr) {
    std::memset(addr, 0, sizeof *addr);
    addr->sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof addr->sun_path) {
        return false;
    }
    std::memcpy(addr->sun_path, path.data(), path.size());
    return true;
}

int connectUnix(const std::string& path) {
    sockaddr_un addr;
    if (!socketAddress(path, &addr)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    const int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        const int e = errno;
        ::close(fd);
        errno = e;
        return -1;
    }
    return fd;
}

bool sendAll(int fd, const std::string& text) {
    std::size_t off = 0;
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    while (off < text.size()) {
        const ssize_t n = ::send(fd, text.data() + off, text.size() - off, flags);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    return true;
}

struct LineReader {
    std::string buf;
    bool timedOut = false;  // the last readLine ended at its timeout, the peer connected and silent

    bool readLine(int fd, std::string* out, int timeoutMs) {
        out->clear();
        timedOut = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        for (;;) {
            const std::size_t nl = buf.find('\n');
            if (nl != std::string::npos) {
                *out = buf.substr(0, nl);
                if (!out->empty() && out->back() == '\r') {
                    out->pop_back();
                }
                buf.erase(0, nl + 1);
                return true;
            }
            if (buf.size() > kMaxLineBytes) {
                return false;
            }
            const auto rem = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - std::chrono::steady_clock::now());
            if (rem.count() <= 0) {
                timedOut = true;
                return false;
            }
            pollfd pfd{fd, POLLIN, 0};
            const int pr = ::poll(&pfd, 1, static_cast<int>(rem.count()));
            if (pr < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            if (pr == 0) {
                timedOut = true;
                return false;
            }
            char chunk[512];
            const ssize_t n = ::read(fd, chunk, sizeof chunk);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                return false;
            }
            if (n == 0) {
                return false;
            }
            buf.append(chunk, static_cast<std::size_t>(n));
        }
    }
};

class PosixServerPort final : public ServerPort {
public:
    PosixServerPort(std::string serverDir, std::function<std::uint64_t()> now_ms,
                    std::function<void(std::uint64_t)> sleep_ms, pid_t* adopted_pid_out, launch::Seam launch)
        : launcher_(std::move(launch)),
          serverDir_(std::move(serverDir)),
          socketPath_(serverDir_ + "/server.sock"),
          logPath_(serverDir_ + "/server.log"),
          programPath_(serverDir_ + "/" + builds::kStable + "/" + builds::kProgram),
          now_(now_ms ? std::move(now_ms) : std::function<std::uint64_t()>(steadyMs)),
          sleep_(sleep_ms ? std::move(sleep_ms) : std::function<void(std::uint64_t)>(realSleep)),
          adoptedOut_(adopted_pid_out) {}

    ~PosixServerPort() override {
        abortStarted();
    }

    bool starterReads(const std::string& hash, std::string* why) override {
        bool supervising = false;
        const std::optional<std::string> label =
            launcher_.agentToStart(serverDir_, launcher_.seam().home, &supervising);
        if (!label || !supervising) {
            return true;
        }
        // None running: launchd starts the agent's program, `current`'s own, once the target is current.
        const pid_t pid = launcher_.jobPid(*label);
        const std::string build = pid > 0 ? buildOfProcess(serverDir_, pid) : std::string();
        if (build.empty() || build == hash) {
            return true;
        }
        const std::string program = serverDir_ + "/builds/" + build + "/" + builds::kProgram;
        std::string out;
        const int rc = launch::runTool({program, "builds", "verify", hash, "--dir", serverDir_}, &out);
        if (rc == 0) {
            return true;
        }
        std::string said = out.substr(0, out.find('\n'));
        *why = "nothing was changed: the launch agent's supervisor (" + *label + ", pid " + std::to_string(pid) +
               ") runs build " + build + ", which cannot read " + hash + " (" +
               (said.empty() ? "its `builds verify` exited " + std::to_string(rc) : said) +
               "), so it would not start it after the stop. `nexus-server install " + hash +
               "` starts a supervisor of the target's own build";
        return false;
    }

    Status probe(ServerSeen* out) override {
        *out = ServerSeen{};
        sockaddr_un addr;
        if (!socketAddress(socketPath_, &addr)) {
            return Status::failed(socketPath_ + " is longer than a Unix socket's address holds");
        }
        const int fd = connectUnix(socketPath_);
        if (fd < 0) {
            if (errno == ENOENT || errno == ECONNREFUSED || errno == ECONNRESET) {
                return Status::ok();
            }
            return Status::failed("connect " + socketPath_ + ": " + std::strerror(errno));
        }
        LineReader reader;
        std::string first;
        std::string second;
        const bool ok = sendAll(fd, "status\n") && reader.readLine(fd, &first, kSocketTimeoutMs);
        bool hasSecond = false;
        if (ok && first == "SERVING") {
            hasSecond = reader.readLine(fd, &second, kSocketTimeoutMs);
        }
        // A server that takes a swap says its process third (statusPidLine); one from before closes after two lines.
        std::string third;
        const bool hasThird = hasSecond && reader.readLine(fd, &third, kSocketTimeoutMs);
        ::close(fd);
        if (!ok) {
            // A server closing its socket (stopping or ended) drops queued connections unanswered: closed, not held.
            // Connected and silent past the timeout is a server whose loop is held (busy): it still holds its socket,
            // and is neither exec'ing nor gone (the studio, 2026-12-04: a loop held some 30 s took the `swap`, and the
            // handover had read its silence as the exec's gap).
            out->held = reader.timedOut && first.empty();
            return Status::ok();
        }
        if (first != "SERVING") {
            return Status::ok();
        }
        if (!parseStatusLines(first, second, hasSecond, out)) {
            return Status::failed("the server on " + socketPath_ + " answered `status` with malformed build line `" +
                                  second + "`");
        }
        if (hasThird && !parseStatusPid(third, out)) {
            return Status::failed("the server on " + socketPath_ + " answered `status` with malformed process line `" +
                                  third + "`");
        }
        return Status::ok();
    }

    DrainReply requestDrain(std::string* why) override {
        const int fd = connectUnix(socketPath_);
        if (fd < 0) {
            if (errno == ENOENT || errno == ECONNREFUSED || errno == ECONNRESET) {
                return DrainReply::Closed;
            }
            *why = std::string("connect ") + socketPath_ + ": " + std::strerror(errno);
            return DrainReply::Failed;
        }
        LineReader reader;
        std::string reply;
        const bool ok = sendAll(fd, "drain\n") && reader.readLine(fd, &reply, kSocketTimeoutMs);
        ::close(fd);
        if (!ok) {
            return DrainReply::Closed;
        }
        if (reply == "OK") {
            return DrainReply::Accepted;
        }
        if (reply.rfind("ERROR unknown request;", 0) == 0) {
            return DrainReply::UnknownRequest;
        }
        *why = "the server on " + socketPath_ + " answered `drain` with: " + reply;
        return DrainReply::Failed;
    }

    SwapReply requestSwap(const std::string& hash, std::string* why) override {
        const int fd = connectUnix(socketPath_);
        if (fd < 0) {
            if (errno == ENOENT || errno == ECONNREFUSED || errno == ECONNRESET) {
                return SwapReply::Closed;
            }
            *why = std::string("connect ") + socketPath_ + ": " + std::strerror(errno);
            return SwapReply::Failed;
        }
        LineReader reader;
        std::string reply;
        const bool ok = sendAll(fd, "swap " + hash + "\n") && reader.readLine(fd, &reply, kSocketTimeoutMs);
        ::close(fd);
        if (!ok) {
            return SwapReply::Closed;
        }
        if (reply == "OK") {
            return SwapReply::Accepted;
        }
        if (reply.rfind("ERROR unknown request;", 0) == 0) {
            return SwapReply::UnknownRequest;
        }
        if (reply.rfind("ERROR ", 0) == 0) {
            *why = reply.substr(6);
            return SwapReply::Refused;
        }
        *why = "the server on " + socketPath_ + " answered `swap` with: " + reply;
        return SwapReply::Failed;
    }

    bool alive(pid_t pid) override {
        return pid > 0 && (::kill(pid, 0) == 0 || errno == EPERM);
    }

    // A handover's stop is `handover-stop`: the server exits as a drained one does (kDrainExit) and leaves
    // `supervise/stopped` alone, so the supervisor starts the next build (Handover.tla HInterruptMarksStopped). A
    // server from before it answers `ERROR unknown request;` and is sent `stop`, whose marker the start clears.
    Status stop() override {
        for (const char* request : {"handover-stop", "stop"}) {
            const int fd = connectUnix(socketPath_);
            if (fd < 0) {
                if (errno == ENOENT || errno == ECONNREFUSED || errno == ECONNRESET) {
                    return Status::ok();
                }
                return Status::failed("connect " + socketPath_ + ": " + std::strerror(errno));
            }
            LineReader reader;
            std::string reply;
            const bool ok = sendAll(fd, std::string(request) + "\n") && reader.readLine(fd, &reply, kSocketTimeoutMs);
            ::close(fd);
            if (ok && reply.rfind("ERROR unknown request;", 0) == 0 && std::strcmp(request, "stop") != 0) {
                continue;
            }
            if (ok && reply != "OK") {
                return Status::failed("the server on " + socketPath_ + " answered `" + request + "` with: " + reply);
            }
            break;
        }
        const std::uint64_t began = now_();
        while (now_() - began < 5000) {
            ServerSeen seen;
            const Status ps = probe(&seen);
            if (!ps.is_ok()) {
                return ps;
            }
            if (!seen.serving && ::access(socketPath_.c_str(), F_OK) != 0) {
                return Status::ok();
            }
            sleep_(kPollMs);
        }
        ServerSeen still;
        if (probe(&still).is_ok() && still.serving) {
            return Status::failed("the server on " + socketPath_ + " did not stop within 5 s");
        }
        return Status::ok();
    }

    StartReply stepStart(const std::string& expectedBuild, std::uint64_t elapsed_ms, std::uint64_t limit_ms,
                         std::string* why) override {
        if (!spawned_) {
            std::string spawnWhy;
            bool throughAgent = false;
            if (!spawnServer(&spawnWhy, &throughAgent)) {
                *why = spawnWhy;
                return StartReply::Failed;
            }
            spawned_ = true;
            if (throughAgent) {
                return StartReply::Delegated;
            }
        }
        if (child_ > 0) {
            int status = 0;
            const pid_t done = ::waitpid(child_, &status, WNOHANG);
            if (done == child_) {
                child_ = -1;
                // Exit 0 on `serve` means another server already answered SERVING (start_order.h kRefusedExit); the
                // next probe checks that server's build. Any other exit means the started build failed before serving.
                const bool anotherServing = WIFEXITED(status) && WEXITSTATUS(status) == 0;
                if (!anotherServing) {
                    *why = "build " + expectedBuild + " exited " +
                           (WIFEXITED(status) ? "with code " + std::to_string(WEXITSTATUS(status))
                                              : "on signal " + std::to_string(WTERMSIG(status))) +
                           " without serving; see " + logPath_;
                    return StartReply::Failed;
                }
            }
        }
        if (elapsed_ms >= limit_ms) {
            *why = "build " + expectedBuild + " did not answer SERVING on " + socketPath_ + " within " +
                   std::to_string(limit_ms) + " ms; see " + logPath_;
            return StartReply::Failed;
        }
        return StartReply::Waiting;
    }

    void keepStarted() override {
        if (adoptedOut_ != nullptr && child_ > 0) {
            *adoptedOut_ = child_;
        }
        child_ = -1;
        spawned_ = false;
    }

    void abortStarted() override {
        if (child_ > 0) {
            int status = 0;
            if (::waitpid(child_, &status, WNOHANG) == 0) {
                ::kill(-child_, SIGKILL);
                ::kill(child_, SIGKILL);
                while (::waitpid(child_, &status, 0) < 0 && errno == EINTR) {
                }
            }
            child_ = -1;
        }
        spawned_ = false;
    }

private:
    // The server is started by its launchd agent where one runs it (server/launch_agent.h): never forked into the
    // session that ran this command, whose keychain may be locked; there is no child to wait on or end. An agent whose
    // job is `supervise` starts it only once the handover lock is free, resuming `handover/state` (`*throughAgent`:
    // StartReply::Delegated). One whose job is `serve` starts it at once, and the probe sees it serve, or the start
    // times out.
    bool spawnServer(std::string* why, bool* throughAgent) {
        *throughAgent = false;
        bool supervising = false;
        if (const std::optional<std::string> label =
                launcher_.agentToStart(serverDir_, launcher_.seam().home, &supervising)) {
            std::string kickWhy;
            if (!launcher_.kickstart(*label, &kickWhy, !supervising)) {
                *why = "cannot start the server through its launch agent " + *label + ": " + kickWhy;
                return false;
            }
            child_ = -1;
            *throughAgent = supervising;
            return true;
        }
        const int logFd = logstamp::openServerLog(logPath_); // O_NOFOLLOW
        if (logFd < 0) {
            *why = std::string("cannot open server.log: ") + std::strerror(errno);
            return false;
        }
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&files, logFd, 1);
        posix_spawn_file_actions_adddup2(&files, 1, 2);
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
#if defined(__APPLE__)
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_CLOEXEC_DEFAULT);
#else
        posix_spawn_file_actions_addclosefrom_np(&files, 3);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
#endif
        std::vector<std::string> args = {programPath_, "serve", "--dir", serverDir_};
        std::vector<char*> argv;
        for (std::string& a : args) {
            argv.push_back(a.data());
        }
        argv.push_back(nullptr);
        pid_t pid = -1;
        const int rc = ::posix_spawn(&pid, programPath_.c_str(), &files, &attr, argv.data(), environ);
        ::close(logFd);
        posix_spawn_file_actions_destroy(&files);
        posix_spawnattr_destroy(&attr);
        if (rc != 0) {
            *why = "cannot start `" + programPath_ + " serve`: " + std::strerror(rc);
            return false;
        }
        child_ = pid;
        return true;
    }

    launch::Launcher launcher_;
    std::string serverDir_;
    std::string socketPath_;
    std::string logPath_;
    std::string programPath_;
    std::function<std::uint64_t()> now_;
    std::function<void(std::uint64_t)> sleep_;
    pid_t* adoptedOut_ = nullptr;
    pid_t child_ = -1;
    bool spawned_ = false;
};

} // namespace

const char* stageName(Stage s) {
    switch (s) {
    case Stage::Switching:
        return "switching";
    case Stage::Draining:
        return "draining";
    case Stage::Starting:
        return "starting";
    case Stage::RollingBack:
        return "rolling-back";
    }
    return "switching";
}

bool parseStage(const std::string& text, Stage* out) {
    if (text == "switching") {
        *out = Stage::Switching;
        return true;
    }
    if (text == "draining") {
        *out = Stage::Draining;
        return true;
    }
    if (text == "starting") {
        *out = Stage::Starting;
        return true;
    }
    if (text == "rolling-back") {
        *out = Stage::RollingBack;
        return true;
    }
    return false;
}

std::string formatState(const StateRecord& rec) {
    return std::string(kStateHeader) + "\n" +
           "target " + rec.target + "\n" +
           "previous " + (rec.previous.empty() ? std::string("none") : rec.previous) + "\n" +
           "stage " + stageName(rec.stage) + "\n" +
           "end\n";
}

bool readState(const std::string& text, StateRecord* out, std::string* why) {
    *out = StateRecord{};
    std::istringstream in(text);
    std::string line;
    if (!std::getline(in, line)) {
        *why = "the handover state file is empty";
        return false;
    }
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    if (line != kStateHeader) {
        *why = "expected header `" + std::string(kStateHeader) + "`, found `" + line + "`";
        return false;
    }
    bool haveTarget = false;
    bool havePrevious = false;
    bool haveStage = false;
    bool haveEnd = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (haveEnd) {
            if (!line.empty()) {
                *why = "unexpected line after `end`";
                return false;
            }
            continue;
        }
        if (line == "end") {
            haveEnd = true;
            continue;
        }
        if (line.rfind("target ", 0) == 0) {
            if (haveTarget) {
                *why = "duplicate `target` line";
                return false;
            }
            const std::string h = line.substr(7);
            if (!builds::isHash(h)) {
                *why = "invalid target hash `" + h + "`";
                return false;
            }
            out->target = h;
            haveTarget = true;
        } else if (line.rfind("previous ", 0) == 0) {
            if (havePrevious) {
                *why = "duplicate `previous` line";
                return false;
            }
            const std::string p = line.substr(9);
            if (p != "none" && !builds::isHash(p)) {
                *why = "invalid previous hash `" + p + "`";
                return false;
            }
            out->previous = (p == "none") ? std::string() : p;
            havePrevious = true;
        } else if (line.rfind("stage ", 0) == 0) {
            if (haveStage) {
                *why = "duplicate `stage` line";
                return false;
            }
            const std::string s = line.substr(6);
            if (!parseStage(s, &out->stage)) {
                *why = "unknown stage `" + s + "`";
                return false;
            }
            haveStage = true;
        } else {
            *why = "unknown line `" + line + "`";
            return false;
        }
    }
    if (!haveEnd) {
        *why = "missing `end` line (torn write)";
        return false;
    }
    if (!haveTarget || !havePrevious || !haveStage) {
        *why = "missing required field (`target`, `previous` or `stage`)";
        return false;
    }
    return true;
}

struct Handover::Run {
    Handover& h;
    Result& r;
    std::string statePath;
    std::unique_ptr<store::FileLock> hold;
    bool pastLock = false;

    Run(Handover& handover, Result& result)
        : h(handover), r(result), statePath(handover.handoverDir_ + "/" + kStateFile) {}

    ~Run() {
        h.server_.abortStarted();
        hold.reset();
        h.locked_ = false;
        h.phase_ = "idle";
    }

    bool fault(Fault f) const { return h.options_.fault == f; }
    std::uint64_t now() const { return h.options_.now_ms ? h.options_.now_ms() : steadyMs(); }
    void pause(std::uint64_t ms) const {
        if (h.options_.sleep_ms) {
            h.options_.sleep_ms(ms);
        } else {
            realSleep(ms);
        }
    }

    void at(const char* step) {
        h.phase_ = step;
        if (h.options_.hook) {
            h.options_.hook(step);
        }
    }

    int finish(const Status& s, bool explicitExit = false, int code = kExitOk) {
        if (pastLock) {
            at("unlock");
            hold.reset();
            h.locked_ = false;
            pastLock = false;
        }
        h.phase_ = "idle";
        if (h.options_.hook) {
            h.options_.hook("idle");
        }
        if (explicitExit) {
            if (!s.is_ok()) {
                r.err.push_back(s.message());
            }
            r.exit = code;
            return r.exit;
        }
        if (!s.is_ok()) {
            r.err.push_back(s.message());
        }
        r.exit = exitOf(s);
        return r.exit;
    }

    Status writeStage(const char* wpc, Stage st, const char* spc, const std::string& rtgt, const std::string& rprev) {
        at(wpc);
        if (fault(Fault::InMemoryOnly)) {
            return Status::ok();
        }
        const store::Bytes bytes = toBytes(formatState(StateRecord{rtgt, rprev, st}));
        const std::string tmp = h.handoverDir_ + "/" + kStateTmpPrefix + uniqueSuffix();
        Status s;
        if (fault(Fault::NoSync)) {
            s = h.fs_.create(tmp);
            if (s.is_ok()) {
                s = h.fs_.append(tmp, bytes);
            }
        } else {
            s = h.fs_.write_new(tmp, bytes);
        }
        if (!s.is_ok()) {
            (void)h.fs_.remove(tmp);
            return s;
        }
        s = h.fs_.rename(tmp, statePath);
        if (!s.is_ok()) {
            (void)h.fs_.remove(tmp);
            return s;
        }
        if (!fault(Fault::NoSync)) {
            at(spc);
            s = h.fs_.sync_dir(h.handoverDir_);
            if (!s.is_ok()) {
                return s;
            }
        }
        return Status::ok();
    }

    // Takes the exclusive lock on `handover/` (waiting up to lock_wait_ms), settles it and removes `.state-*` leftovers
    // (Handover.tla LockTry, LockGiveUp, Settle, CleanOne).
    Status acquire() {
        at("lock");
        Status s;
        if (h.options_.lock_already_held) {
            h.locked_ = true;
        } else if (!fault(Fault::NoLock)) {
            const std::uint64_t waitBegan = now();
            for (;;) {
                s = h.fs_.lock(h.handoverDir_, store::LockMode::Exclusive, hold);
                if (s.is_ok()) {
                    h.locked_ = true;
                    break;
                }
                if (s.code() != Status::Code::Busy) {
                    return s;
                }
                if (now() - waitBegan >= h.options_.lock_wait_ms) {
                    return Status::busy("another handover holds the lock on " + h.handoverDir_ +
                                        " and did not finish within " +
                                        std::to_string(h.options_.lock_wait_ms / 1000) +
                                        " s; run `nexus-server handover status` or try again once it ends");
                }
                pause(kLockRetryMs);
            }
        }
        pastLock = true;

        at("settle");
        s = h.fs_.sync_dir(h.handoverDir_);
        if (!s.is_ok()) {
            return s;
        }
        std::vector<std::string> entries;
        s = h.fs_.list(h.handoverDir_, entries);
        if (!s.is_ok()) {
            return s;
        }
        std::vector<std::string> leftovers;
        for (const std::string& n : entries) {
            if (n.rfind(kStateTmpPrefix, 0) == 0) {
                leftovers.push_back(n);
            }
        }
        std::sort(leftovers.begin(), leftovers.end());
        for (const std::string& n : leftovers) {
            at("clean");
            s = h.fs_.remove(h.handoverDir_ + "/" + n);
            if (!s.is_ok() && s.code() != Status::Code::NotFound) {
                return s;
            }
        }
        return Status::ok();
    }

    // Hands the lock to the launch agent's supervisor, which resumes `handover/state` once it is free (Handover.tla
    // StartStep and StartRollback, `~Forks(a)`).
    void releaseToAgent() {
        hold.reset();
        h.locked_ = false;
        pastLock = false;
    }

    // Whether a start the launch agent took is awaited without the lock: not when the caller holds it for us (the
    // supervisor's own rollback, which is the agent's job and never delegates) or under the reversed fault.
    bool awaitsAgent() const { return !h.options_.lock_already_held && !fault(Fault::HoldLockStart); }

    // A start is an explicit start: it clears `supervise/stopped`, which a stop of the old server (an older server's
    // `stop`, or the person's) may have left, so the supervisor a start is handed to starts it (Handover.tla StartStep;
    // the studio, 2026-11-29: `--interrupt`'s `stop` left the marker and the agent's supervisor exited `stopped`).
    void clearStopForStart() {
        if (!fault(Fault::StopMarks) && !fault(Fault::InMemoryOnly)) {
            (void)supervision::noteHandoverStart(h.fs_, siblingSuperviseDir(h.handoverDir_));
        }
    }

    int execute(bool isTo, const std::string& requestedHash, bool interrupt = false) {
        r = Result{};
        if (isTo && !builds::isHash(requestedHash)) {
            return finish(Status::refused("`" + requestedHash +
                                          "` is not a build's hash (64 hex digits; `nexus-server builds list`)"));
        }
        Status s = h.fs_.private_dir(h.handoverDir_);
        if (!s.is_ok()) {
            return finish(s);
        }

        s = acquire();
        if (!s.is_ok()) {
            return finish(s);
        }

        enum class Step {
            Inspect,
            WSwitch,
            Switch,
            WDrain,
            Drain,
            WStart,
            Start,
            WRollback,
            Rollback,
            StartRb,
            Clear,
            Await,
            Unlock,
        };

        Step next = Step::Inspect;
        std::string rtgt;
        std::string rprev;
        bool didOwn = false;
        bool resumingExplicit = false;
        std::string startFailWhy;
        Status outcome = Status::ok();
        bool explicitExit = false;
        int explicitCode = kExitOk;
        bool deferred = false;   // a withdrawn drain deferred this run's own handover (kExitDeferred)

        auto adoptBuildsFailure = [&](const builds::Result& br) {
            for (const std::string& e : br.err) {
                r.err.push_back(e);
            }
            explicitExit = true;
            explicitCode = br.exit;
            next = Step::Unlock;
        };

        while (next != Step::Unlock) {
            switch (next) {
            case Step::Inspect: {
                at("inspect");
                startFailWhy.clear();
                store::Bytes raw;
                const Status rs = h.fs_.read_all(statePath, raw);
                if (!rs.is_ok() && rs.code() != Status::Code::NotFound) {
                    outcome = rs;
                    next = Step::Unlock;
                    break;
                }
                const bool hasState = rs.is_ok();
                if (hasState && !(fault(Fault::OverwritePrev) && isTo)) {
                    StateRecord rec;
                    std::string why;
                    if (!readState(fromBytes(raw), &rec, &why)) {
                        outcome = Status::failed(statePath + " is damaged: " + why);
                        next = Step::Unlock;
                        break;
                    }
                    rtgt = rec.target;
                    rprev = rec.previous;
                    resumingExplicit = true;
                    didOwn = (!isTo || requestedHash == rec.target);
                    switch (rec.stage) {
                    case Stage::Switching:
                        next = Step::Switch;
                        break;
                    case Stage::Draining:
                        next = Step::Drain;
                        break;
                    case Stage::Starting:
                        next = Step::Start;
                        break;
                    case Stage::RollingBack:
                        next = Step::Rollback;
                        break;
                    }
                    break;
                }

                std::string cur;
                std::string prev;
                builds::Result br;
                if (h.placement_.active(&cur, &prev, br) != builds::kExitOk) {
                    didOwn = true;
                    adoptBuildsFailure(br);
                    break;
                }

                if (!isTo) {
                    didOwn = true;
                    if (cur.empty()) {
                        outcome = Status::refused(
                            "no build is current (`nexus-server builds current <hash>` chooses one)");
                        next = Step::Unlock;
                        break;
                    }
                    ServerSeen seen;
                    const Status ps = h.server_.probe(&seen);
                    if (!ps.is_ok()) {
                        outcome = ps;
                        next = Step::Unlock;
                        break;
                    }
                    if (seen.serving && !seen.legacy && seen.build == cur && !seen.draining) {
                        r.out.push_back("already serving " + cur);
                        next = Step::Unlock;
                        break;
                    }
                    builds::Result cr;
                    if (h.placement_.checkSwitch(cur, cr, fault(Fault::AllowUntested)) != builds::kExitOk) {
                        adoptBuildsFailure(cr);
                        break;
                    }
                    rtgt = cur;
                    rprev.clear();
                    next = seen.serving ? Step::WDrain : Step::WStart;
                    break;
                }

                didOwn = true;
                builds::Result cr;
                if (h.placement_.checkSwitch(requestedHash, cr, fault(Fault::AllowUntested)) != builds::kExitOk) {
                    adoptBuildsFailure(cr);
                    break;
                }
                // Before anything changes: the supervisor that will start the target must be able to read it
                // (Handover.tla Inspect `unread`; the studio, 2026-11-30: an older supervisor found the target damaged
                // and halted).
                if (std::string why; !fault(Fault::StarterUnread) && !h.server_.starterReads(requestedHash, &why)) {
                    outcome = Status::refused(why);
                    next = Step::Unlock;
                    break;
                }
                if (!fault(Fault::InMemoryOnly)) {
                    (void)supervision::noteHandoverBegin(h.fs_, siblingSuperviseDir(h.handoverDir_));
                }
                ServerSeen seen;
                const Status ps = h.server_.probe(&seen);
                if (!ps.is_ok()) {
                    outcome = ps;
                    next = Step::Unlock;
                    break;
                }
                if (cur == requestedHash && seen.serving && !seen.legacy && seen.build == requestedHash &&
                    !seen.draining) {
                    if (!fault(Fault::InMemoryOnly)) {
                        (void)supervision::noteHandoverTarget(h.fs_, siblingSuperviseDir(h.handoverDir_),
                                                              requestedHash);
                    }
                    r.out.push_back("already serving " + requestedHash);
                    next = Step::Unlock;
                    break;
                }
                rtgt = requestedHash;
                rprev = (cur != requestedHash) ? cur : std::string();
                next = Step::WSwitch;
                break;
            }

            case Step::WSwitch: {
                s = writeStage("wswitch", Stage::Switching, "sswitch", rtgt, rprev);
                if (!s.is_ok()) {
                    outcome = s;
                    next = Step::Unlock;
                } else {
                    next = Step::Switch;
                }
                break;
            }

            case Step::Switch: {
                at("switch");
                builds::Result br;
                if (h.placement_.makeCurrent(rtgt, br, fault(Fault::AllowUntested)) != builds::kExitOk) {
                    adoptBuildsFailure(br);
                    if (br.exit == builds::kExitRefused && !resumingExplicit) {
                        didOwn = true;
                        next = Step::Clear;
                    }
                } else {
                    next = Step::WDrain;
                }
                break;
            }

            case Step::WDrain: {
                s = writeStage("wdrain", Stage::Draining, "sdrain", rtgt, rprev);
                if (!s.is_ok()) {
                    outcome = s;
                    next = Step::Unlock;
                } else {
                    next = Step::Drain;
                }
                break;
            }

            case Step::Drain: {
                // "drain" asks (Handover.tla DrainStep), then each poll is "drain_wait" (DrainWait). Having asked, a
                // server serving on without draining has withdrawn the drain: its work outlasted the deadline.
                // A server that takes a swap (its `status` says its pid) is asked `swap <hash>` instead of `drain`
                // (Swappable, SrvSwap; docs/builds.md "The swap"): it drains until its swap point, then execs the
                // target in the same process, and nothing it runs ends. While it execs its socket is away: the process
                // still running, that is the swap, never a server gone, and the target is never started beside it.
                const std::uint64_t drainBegan = now();
                bool asked = false;
                pid_t swapPid = 0;          // the process swapping (asked, or seen saying `swapping`), 0 for none
                pid_t lastPid = 0;          // the process last seen serving, 0 for none or a server before the swap
                std::uint64_t gapBegan = 0; // when its socket went away
                bool inGap = false;
                for (;;) {
                    at(asked ? "drain_wait" : "drain");
                    ServerSeen seen;
                    const Status ps = h.server_.probe(&seen);
                    if (!ps.is_ok()) {
                        outcome = ps;
                        next = Step::Unlock;
                        break;
                    }
                    // Held: connected, and its loop has not answered (busy: the studio, 2026-12-04, a loop held some
                    // 30 s took the `swap` late, swapped at its swap point 12 s on and served the target, while this
                    // read its silence as the exec's gap and failed the install). The server is there, holding its
                    // socket: neither exec'ing nor gone, so nothing is started beside it and the exec's limit does not
                    // run. It is waited for under the drain's own deadline; past it the handover fails, saying so.
                    if (!seen.serving && seen.held) {
                        inGap = false;
                        if (now() - drainBegan < h.options_.drain_wait_ms) {
                            pause(h.options_.poll_ms);
                            continue;
                        }
                        const pid_t held = swapPid > 0 ? swapPid : lastPid;
                        outcome = Status::failed(
                            "the server" + (held > 0 ? " (process " + std::to_string(held) + ")" : std::string()) +
                            (swapPid > 0 ? " asked to swap to " + rtgt : std::string(" asked to drain")) +
                            " takes connections on its socket but has not answered `status` for the drain's " +
                            std::to_string(h.options_.drain_wait_ms / 1000) +
                            " s: its loop is held. Nothing was started beside it and nothing was stopped; " +
                            rtgt + " is not serving. See its log, server.log");
                        next = Step::Unlock;
                        break;
                    }
                    if (!seen.serving && swapPid > 0 && h.server_.alive(swapPid)) {
                        if (!inGap) {
                            inGap = true;
                            gapBegan = now();
                        }
                        if (now() - gapBegan < h.options_.start_wait_ms) {
                            pause(h.options_.poll_ms);
                            continue;
                        }
                        outcome = Status::failed(
                            "the server (process " + std::to_string(swapPid) + ") swapping to " + rtgt +
                            " has had no socket that answers for " + std::to_string(h.options_.start_wait_ms / 1000) +
                            " s; it still runs, so nothing was started beside it. See its log, server.log");
                        next = Step::Unlock;
                        break;
                    }
                    if (!seen.serving) {
                        // The process asked to swap is gone without serving again: the swap ended it, and its
                        // drivers with it. The start brings the server back; the line makes sure nothing after says
                        // the handover came at a quiet point.
                        if (swapPid > 0) {
                            r.out.push_back(kSwapEndedServer);
                            r.err.push_back("the server (process " + std::to_string(swapPid) + ") asked to swap to " +
                                            rtgt + " ended without serving again; see server.log");
                        }
                        next = Step::WStart;
                        break;
                    }
                    inGap = false;
                    lastPid = seen.pid;
                    // A swap it took and has not carried out (asked by this command or one before it that ended) is
                    // waited for (Handover.tla DrainStep, DrainWait: srv.to # 0). A server that took one says so on every
                    // `status` until it execs, so serving without saying it, the swap is over: carried out, given up
                    // at its deadline, or refused by the target (the image exec'd back drains). Until then nothing
                    // times out here: the server gives the swap up by itself at its deadline.
                    swapPid = seen.swapping.empty() ? 0 : seen.pid;
                    if (!seen.swapping.empty()) {
                        asked = true;
                        pause(h.options_.poll_ms);
                        continue;
                    }
                    if (!seen.legacy && seen.build == rtgt && !seen.draining) {
                        if (didOwn) {
                            if ((isTo || resumingExplicit) && !fault(Fault::InMemoryOnly)) {
                                (void)supervision::noteHandoverTarget(h.fs_, siblingSuperviseDir(h.handoverDir_), rtgt);
                            }
                            r.out.push_back("serving " + rtgt +
                                            (rprev.empty() ? std::string() : " (previous " + rprev + ")"));
                        }
                        next = Step::Clear;
                        break;
                    }
                    const bool timedOut = now() - drainBegan >= h.options_.drain_wait_ms;
                    // `--interrupt` gives a draining server interrupt_grace_ms to reach a quiet point by itself, then
                    // stops it: the operator's override does not wait out the drain's deadline (Handover.tla DrainWait).
                    const bool graceOver =
                        interrupt && seen.draining && now() - drainBegan >= h.options_.interrupt_grace_ms;
                    if (asked && (!seen.draining || timedOut || graceOver)) {
                        if (interrupt || fault(Fault::DeferStops)) {
                            // The operator's override: stop the work the drain (running or withdrawn) kept.
                            const Status ss = h.server_.stop();
                            if (!ss.is_ok()) {
                                outcome = ss;
                                next = Step::Unlock;
                            } else {
                                r.out.push_back(kInterruptStoppedWork);
                                next = Step::WStart;
                            }
                            break;
                        }
                        // Deferred: nothing is stopped. builds/active goes back to the build still serving; a server
                        // still draining past this wait is left to hand over at its own quiet point.
                        const bool back = !seen.draining && !rprev.empty() && !seen.legacy && seen.build == rprev;
                        const std::string why =
                            (seen.draining ? "the server was still draining after " +
                                                 std::to_string(h.options_.drain_wait_ms / 1000) +
                                                 " s; it hands over by itself once its work ends"
                                           : std::string("work was still running when the drain's deadline passed (an "
                                                         "open turn or a background agent), so the server withdrew "
                                                         "the drain and serves on")) +
                            "; not handed over to " + rtgt + ", nothing was cut" +
                            (back ? "; current is back on " + rprev : std::string()) +
                            ". Hand over again at a quiet point, or with --interrupt to stop that work";
                        r.err.push_back(why);
                        if (didOwn) {
                            deferred = true;
                            explicitExit = true;
                            explicitCode = kExitDeferred;
                        }
                        next = back ? Step::WRollback : Step::Clear;
                        break;
                    }
                    if (!asked) {
                        if (seen.legacy || fault(Fault::StopCuts)) {
                            const Status ss = h.server_.stop();
                            if (!ss.is_ok()) {
                                outcome = ss;
                                next = Step::Unlock;
                            } else {
                                next = Step::WStart;
                            }
                            break;
                        }
                        asked = true;
                        bool drainAsked = false;
                        // Swappable: the server takes a swap (its status says its pid), and so does the target.
                        // `--interrupt` never asks one: the operator's override drains, stops the work after its
                        // grace and starts the target fresh, so nothing depends on the running build reading the target
                        // (Handover.tla DrainStep, InterruptNeverSwaps).
                        if ((!interrupt || fault(Fault::InterruptSwaps)) && seen.pid > 0 && seen.build != rtgt &&
                            (h.placement_.takesSwap(rtgt) || fault(Fault::SwapToOlder))) {
                            std::string why;
                            const SwapReply sr = h.server_.requestSwap(rtgt, &why);
                            if (sr == SwapReply::Accepted) {
                                swapPid = seen.pid;
                                drainAsked = true;
                            } else if (sr == SwapReply::Refused) {
                                // It drains instead, as it was asked to: the handover goes on as a drain's.
                                r.err.push_back("the server did not swap to " + rtgt + " (" + why + ")");
                                drainAsked = true;
                            } else if (sr == SwapReply::Failed) {
                                outcome = Status::failed(why);
                                next = Step::Unlock;
                                break;
                            } else if (sr == SwapReply::Closed) {
                                // No answer: it is going or gone, or it took the swap and its answer was lost (a
                                // server busy past the socket's timeout answers after this stopped reading; the
                                // studio's rollback, 2026-12-02, its loop held by its bus hooks' rehooks). The swap
                                // may be under way, as Handover.tla DrainStep has it once asked, so the process asked
                                // is watched as a swap's: while it runs, a socket away is its exec, and nothing is
                                // started beside it; gone, the next probe says so. Before, the gap read as a server
                                // gone, and install ended the job's supervisor and with it the swapped server.
                                swapPid = seen.pid;
                                asked = false;
                                drainAsked = true;
                            }
                        }
                        if (!drainAsked && !seen.draining) {
                            std::string why;
                            const DrainReply dr = h.server_.requestDrain(&why);
                            if (dr == DrainReply::UnknownRequest) {
                                const Status ss = h.server_.stop();
                                if (!ss.is_ok()) {
                                    outcome = ss;
                                    next = Step::Unlock;
                                } else {
                                    next = Step::WStart;
                                }
                                break;
                            }
                            if (dr == DrainReply::Failed) {
                                outcome = Status::failed(why);
                                next = Step::Unlock;
                                break;
                            }
                            if (dr == DrainReply::Closed) {
                                asked = false;  // it is going or gone: the next probe says which
                            }
                        }
                    }
                    pause(h.options_.poll_ms);
                }
                break;
            }

            case Step::WStart: {
                s = writeStage("wstart", Stage::Starting, "sstart", rtgt, rprev);
                if (!s.is_ok()) {
                    outcome = s;
                    next = Step::Unlock;
                } else {
                    next = Step::Start;
                }
                break;
            }

            case Step::Start: {
                h.server_.abortStarted();
                const std::uint64_t startBegan = now();
                for (;;) {
                    at("start");
                    clearStopForStart();
                    ServerSeen seen;
                    const Status ps = h.server_.probe(&seen);
                    if (!ps.is_ok()) {
                        h.server_.abortStarted();
                        outcome = ps;
                        next = Step::Unlock;
                        break;
                    }
                    if (seen.serving && !seen.legacy && seen.build == rtgt && !seen.draining) {
                        h.server_.keepStarted();
                        if (didOwn) {
                            if ((isTo || resumingExplicit) && !fault(Fault::InMemoryOnly)) {
                                (void)supervision::noteHandoverTarget(h.fs_, siblingSuperviseDir(h.handoverDir_), rtgt);
                            }
                            r.out.push_back("serving " + rtgt +
                                            (rprev.empty() ? std::string() : " (previous " + rprev + ")"));
                        }
                        next = Step::Clear;
                        break;
                    }
                    if (seen.serving) {
                        h.server_.abortStarted();
                        next = Step::WDrain;
                        break;
                    }
                    std::string why;
                    const StartReply sr =
                        h.server_.stepStart(rtgt, now() - startBegan, h.options_.start_wait_ms, &why);
                    if (sr == StartReply::Delegated && awaitsAgent()) {
                        releaseToAgent();
                        next = Step::Await;
                        break;
                    }
                    if (sr == StartReply::Failed) {
                        h.server_.abortStarted();
                        startFailWhy = why;
                        if (fault(Fault::NoRollback) || rprev.empty()) {
                            if (didOwn) {
                                outcome = Status::failed(
                                    why + (rprev.empty() ? " (there is no previous build to roll back to)" : ""));
                            }
                            next = Step::Clear;
                        } else {
                            next = Step::WRollback;
                        }
                        break;
                    }
                    pause(h.options_.poll_ms);
                }
                break;
            }

            case Step::WRollback: {
                s = writeStage("wrollback", Stage::RollingBack, "srollback", rtgt, rprev);
                if (!s.is_ok()) {
                    outcome = s;
                    next = Step::Unlock;
                } else {
                    next = Step::Rollback;
                }
                break;
            }

            case Step::Rollback: {
                at("rollback");
                h.server_.abortStarted();
                ServerSeen seen;
                if (h.server_.probe(&seen).is_ok() && seen.serving &&
                    (seen.legacy || seen.build != rprev || seen.draining)) {
                    (void)h.server_.stop();
                }
                builds::Result br;
                const int rbRc = h.placement_.rollback(rprev, br);
                if (rbRc == builds::kExitOk) {
                    next = Step::StartRb;
                } else if (rbRc == builds::kExitRefused) {
                    for (const std::string& e : br.err) {
                        r.err.push_back(e);
                    }
                    // A refused rollback of a handover resumed first (not this run's own) is not this run's outcome.
                    if (didOwn) {
                        explicitExit = true;
                        explicitCode = kExitRefused;
                    }
                    next = Step::Clear;
                } else {
                    adoptBuildsFailure(br);
                }
                break;
            }

            case Step::StartRb: {
                h.server_.abortStarted();
                const std::uint64_t rbBegan = now();
                for (;;) {
                    at("start_rb");
                    clearStopForStart();
                    ServerSeen seen;
                    const Status ps = h.server_.probe(&seen);
                    if (!ps.is_ok()) {
                        h.server_.abortStarted();
                        outcome = ps;
                        next = Step::Unlock;
                        break;
                    }
                    if (seen.serving && !seen.legacy && seen.build == rprev && !seen.draining) {
                        h.server_.keepStarted();
                        if (deferred) {
                            r.out.push_back("deferred: still serving " + rprev);
                        } else if (didOwn) {
                            r.out.push_back("rolled back to " + rprev);
                            if (isTo) {
                                r.err.push_back(
                                    (startFailWhy.empty() ? ("build " + rtgt + " did not reach SERVING")
                                                          : startFailWhy) +
                                    "; rolled back to " + rprev + ", which is serving");
                                explicitExit = true;
                                explicitCode = kExitRolledBack;
                            }
                        }
                        next = Step::Clear;
                        break;
                    }
                    if (seen.serving) {
                        h.server_.abortStarted();
                        outcome = Status::failed("while rolling back to " + rprev + ", another build answered on " +
                                                 h.handoverDir_);
                        next = Step::Unlock;
                        break;
                    }
                    std::string why;
                    const StartReply sr =
                        h.server_.stepStart(rprev, now() - rbBegan, h.options_.start_wait_ms, &why);
                    if (sr == StartReply::Delegated && awaitsAgent()) {
                        releaseToAgent();
                        next = Step::Await;
                        break;
                    }
                    if (sr == StartReply::Failed) {
                        h.server_.abortStarted();
                        outcome = Status::failed((startFailWhy.empty() ? std::string() : startFailWhy + "; and ") +
                                                 "rollback to " + rprev + " failed: " + why);
                        next = Step::Unlock;
                        break;
                    }
                    pause(h.options_.poll_ms);
                }
                break;
            }

            case Step::Clear: {
                at("clear");
                s = h.fs_.remove(statePath);
                if (!s.is_ok() && s.code() != Status::Code::NotFound) {
                    outcome = s;
                    next = Step::Unlock;
                    break;
                }
                if (!fault(Fault::NoSync)) {
                    at("sclear");
                    s = h.fs_.sync_dir(h.handoverDir_);
                    if (!s.is_ok()) {
                        outcome = s;
                        next = Step::Unlock;
                        break;
                    }
                }
                if (!didOwn) {
                    // The handover resumed first is done: on with this run's own, which is not a resume.
                    resumingExplicit = false;
                }
                next = didOwn ? Step::Unlock : Step::Inspect;
                break;
            }

            case Step::Await: {
                // `current` as it is now (empty when it does not read).
                const auto currentNow = [&] {
                    std::string c;
                    std::string p;
                    builds::Result cbr;
                    if (h.placement_.active(&c, &p, cbr) != builds::kExitOk) c.clear();
                    return c;
                };
                // The launch agent's supervisor resumes `handover/state` under the lock this run released; the run
                // takes no step on disk or on the server until that record is gone (Handover.tla Await).
                const std::uint64_t awaitBegan = now();
                for (;;) {
                    at("await");
                    store::Bytes raw;
                    const Status rs = h.fs_.read_all(statePath, raw);
                    if (!rs.is_ok() && rs.code() != Status::Code::NotFound) {
                        outcome = rs;
                        next = Step::Unlock;
                        break;
                    }
                    if (!rs.is_ok()) {
                        if (!didOwn) {
                            // The handover resumed first is done: on with this run's own, under the lock again.
                            s = acquire();
                            if (!s.is_ok()) {
                                outcome = s;
                                next = Step::Unlock;
                            } else {
                                resumingExplicit = false;
                                next = Step::Inspect;
                            }
                            break;
                        }
                        ServerSeen seen;
                        const Status ps = h.server_.probe(&seen);
                        if (!ps.is_ok()) {
                            outcome = ps;
                        } else if (seen.serving && !seen.legacy && !seen.draining && seen.build == rtgt) {
                            r.out.push_back("serving " + rtgt +
                                            (rprev.empty() ? std::string() : " (previous " + rprev + ")"));
                        } else if (seen.serving && !seen.legacy && !seen.draining && !rprev.empty() &&
                                   seen.build == rprev) {
                            r.out.push_back(deferred ? "deferred: still serving " + rprev : "rolled back to " + rprev);
                            if (isTo && !deferred) {
                                r.err.push_back("build " + rtgt + " did not reach SERVING through the launch agent; "
                                                "rolled back to " + rprev + ", which is serving (see " +
                                                h.handoverDir_ + "/../server.log)");
                                explicitExit = true;
                                explicitCode = kExitRolledBack;
                            }
                        } else if (const std::string laterCur = currentNow();
                                   !fault(Fault::AwaitSupersededFails) && !laterCur.empty() && laterCur != rtgt &&
                                   laterCur != rprev) {
                            // `current` is neither this handover's target nor its previous: a later handover has made
                            // another build current since the launch agent finished this one (only a handover moves
                            // it past both), so what serves now is that one's doing, not a failure of this one
                            // (Handover.tla Await, StartServes).
                            r.out.push_back("build " + rtgt + " was put in place by the launch agent; a later handover "
                                            "has since made " + laterCur + " current");
                        } else {
                            outcome = Status::failed(
                                "the launch agent finished the handover to " + rtgt + " but " +
                                (!seen.serving ? std::string("no server answers SERVING")
                                               : seen.legacy ? std::string("a legacy server serves")
                                                             : "build " + (seen.build.empty() ? std::string("none")
                                                                                              : seen.build) +
                                                                   (seen.draining ? " is draining" : " serves")) +
                                "; `nexus-server handover status`");
                        }
                        next = Step::Unlock;
                        break;
                    }
                    if (now() - awaitBegan >= h.options_.agent_wait_ms) {
                        outcome = Status::failed(
                            "the server's launch agent did not finish the handover to " + rtgt + " within " +
                            std::to_string(h.options_.agent_wait_ms / 1000) + " s; " + statePath +
                            " stays for its supervisor or `nexus-server handover resume` to finish "
                            "(`nexus-server handover status`)" +
                            (supervision::hasStoppedMarker(h.fs_, siblingSuperviseDir(h.handoverDir_))
                                 ? "; supervise/stopped is set, so a supervisor from before 2026-11-29 will not start "
                                   "one: `nexus-server supervise --start`"
                                 : std::string()) +
                            "; the supervisor says why in " + h.handoverDir_ + "/../server.log");
                        next = Step::Unlock;
                        break;
                    }
                    pause(h.options_.poll_ms);
                }
                break;
            }

            case Step::Unlock:
                break;
            }
        }

        return finish(outcome, explicitExit, explicitCode);
    }
};

Handover::Handover(store::Fs& fs, PlacementPort& placement, ServerPort& server, std::string handoverDir,
                   Options options)
    : fs_(fs),
      placement_(placement),
      server_(server),
      handoverDir_(std::move(handoverDir)),
      options_(std::move(options)) {}

Handover::~Handover() = default;

int Handover::to(const std::string& hash, Result& r, bool interrupt) {
    Run run(*this, r);
    return run.execute(true, hash, interrupt);
}

int Handover::resume(Result& r) {
    Run run(*this, r);
    return run.execute(false, std::string());
}

int Handover::status(Result& r) {
    r = Result{};
    std::string cur;
    std::string prev;
    builds::Result br;
    if (placement_.active(&cur, &prev, br) != builds::kExitOk) {
        r.err = br.err;
        r.exit = br.exit;
        return r.exit;
    }

    ServerSeen seen;
    const Status ps = server_.probe(&seen);
    if (!ps.is_ok()) {
        r.err.push_back(ps.message());
        r.exit = exitOf(ps);
        return r.exit;
    }

    std::unique_ptr<store::FileLock> sharedHold;
    const Status ls = fs_.lock(handoverDir_, store::LockMode::Shared, sharedHold);
    const bool lockBusy = ls.code() == Status::Code::Busy || ls.code() == Status::Code::Refused;
    if (!ls.is_ok() && ls.code() != Status::Code::NotFound && !lockBusy) {
        r.err.push_back(ls.message());
        r.exit = exitOf(ls);
        return r.exit;
    }

    store::Bytes raw;
    const Status rs = fs_.read_all(handoverDir_ + "/" + kStateFile, raw);
    if (!rs.is_ok() && rs.code() != Status::Code::NotFound) {
        r.err.push_back(rs.message());
        r.exit = exitOf(rs);
        return r.exit;
    }
    if (rs.is_ok()) {
        StateRecord rec;
        std::string why;
        if (!readState(fromBytes(raw), &rec, &why)) {
            if (lockBusy) {
                r.out.push_back("handover running");
            } else {
                r.err.push_back(handoverDir_ + "/" + kStateFile + " is damaged: " + why);
                r.exit = kExitFailed;
                return r.exit;
            }
        } else {
            r.out.push_back(std::string("handover ") + (lockBusy ? "running " : "interrupted ") +
                            stageName(rec.stage) + " target " + rec.target + " previous " +
                            (rec.previous.empty() ? std::string("none") : rec.previous));
        }
    } else if (lockBusy) {
        r.out.push_back("handover running");
    } else {
        r.out.push_back("handover idle");
    }

    r.out.push_back("current " + (cur.empty() ? std::string("none") : cur) + " previous " +
                    (prev.empty() ? std::string("none") : prev));
    if (!seen.serving) {
        r.out.push_back("server stopped");
    } else if (seen.legacy) {
        r.out.push_back("server serving legacy");
    } else {
        r.out.push_back("server " + std::string(seen.draining ? "draining " : "serving ") +
                        (seen.build.empty() ? std::string("none") : seen.build));
    }
    r.exit = kExitOk;
    return r.exit;
}

std::unique_ptr<PlacementPort> makeBuildsPlacement(const std::string& serverDir, const builds::Options& options) {
    return std::make_unique<BuildsPlacement>(serverDir, options);
}

std::unique_ptr<ServerPort> makePosixServerPort(const std::string& serverDir,
                                                const std::function<std::uint64_t()>& now_ms,
                                                const std::function<void(std::uint64_t)>& sleep_ms,
                                                pid_t* adopted_pid_out, const launch::Seam& launch) {
    return std::make_unique<PosixServerPort>(serverDir, now_ms, sleep_ms, adopted_pid_out, launch);
}

std::string help(const std::string& verb) {
    if (verb.empty() || verb == "help") {
        return "nexus-server handover: replace the running server with a placed build under an OS lock\n"
               "  handover <hash> [--interrupt]\n"
               "                     switch current to <hash>, drain the running server at a quiet point,\n"
               "                     start <hash>, and roll back to previous if <hash> does not reach SERVING;\n"
               "                     work outlasting the drain is never cut (exit 6) unless --interrupt\n"
               "  handover [resume]  finish any interrupted handover in DIR/handover/state, or start\n"
               "                     DIR/builds/active's current build if it is not serving\n"
               "  handover status    print DIR/handover/state, current/previous, and the running server\n"
               "  handover help [<verb>]\n"
               "exit statuses: 0 ok, 1 failed, 2 usage, 3 refused, 4 busy, 5 rolled back to previous,\n"
               "  6 deferred: work still running, nothing cut, the old build serves on\n";
    }
    if (verb == "to" || verb == "switch") {
        return "nexus-server handover <hash> [--interrupt] [--dir DIR]\n"
               "  1. takes the exclusive flock on DIR/handover, syncs it, removes .state-* leftovers,\n"
               "     and finishes resuming any interrupted DIR/handover/state first\n"
               "  2. checks <hash> (placed, whole, tested, compatible formats), writes stage switching,\n"
               "     and switches DIR/builds/active to (<hash>, previous)\n"
               "  3. writes stage draining and drains the running server (or stops a pre-drain server): it exits\n"
               "     once no turn is open, no driver is starting and no background agent runs. Work still running\n"
               "     at its 10-minute deadline is not cut: the server withdraws the drain and serves on, current\n"
               "     goes back to the build serving, and handover exits 6. --interrupt instead gives a draining\n"
               "     server 10 s, then stops it (handover-stop: exit 75, no supervise/stopped)\n"
               "  4. writes stage starting and starts DIR/current/bin/nexus-server serve --dir DIR\n"
               "  5. if <hash> fails to answer SERVING within the start limit, writes stage rolling-back,\n"
               "     switches DIR/builds/active back to previous, starts previous, and exits 5\n";
    }
    if (verb == "resume") {
        return "nexus-server handover [resume] [--dir DIR]\n"
               "  takes the exclusive flock on DIR/handover and resumes whatever stage DIR/handover/state\n"
               "  records (switching, draining, starting or rolling-back); with no state file, drains any\n"
               "  other running build and starts DIR/builds/active's current build. Exits 0 once serving.\n";
    }
    if (verb == "status") {
        return "nexus-server handover status [--dir DIR]\n"
               "  reads DIR/handover/state, DIR/builds/active and the running server's control socket\n"
               "  without changing anything on disk.\n";
    }
    return std::string();
}

int command(const std::string& serverDir, const std::vector<std::string>& given, const Options& options, Result& r) {
    r = Result{};
    ::signal(SIGPIPE, SIG_IGN);
    // `--interrupt`, with a build's hash only: the operator's override that may stop work a withdrawn drain kept.
    std::vector<std::string> args;
    bool interrupt = false;
    for (const std::string& a : given) {
        if (a == "--interrupt") {
            interrupt = true;
        } else {
            args.push_back(a);
        }
    }
    if (interrupt && (args.size() != 1 || args[0] == "resume" || args[0] == "status" || args[0] == "help")) {
        r.err.push_back("usage: nexus-server handover <hash> --interrupt [--dir DIR] (`--interrupt` goes with a "
                        "build's hash only)");
        r.exit = kExitUsage;
        return r.exit;
    }
    if (args.size() > 2) {
        r.err.push_back("usage: nexus-server handover [<hash>|resume|status|help] [--dir DIR]");
        r.exit = kExitUsage;
        return r.exit;
    }
    if (!args.empty() && args[0] == "help") {
        const std::string text = help(args.size() == 2 ? args[1] : std::string());
        if (text.empty()) {
            r.err.push_back("unknown handover verb `" + args[1] + "` (`nexus-server handover help`)");
            r.exit = kExitUsage;
            return r.exit;
        }
        std::istringstream in(text);
        std::string line;
        while (std::getline(in, line)) {
            r.out.push_back(line);
        }
        r.exit = kExitOk;
        return r.exit;
    }
    if (args.size() == 2) {
        r.err.push_back("usage: nexus-server handover [<hash>|resume|status|help] [--dir DIR]");
        r.exit = kExitUsage;
        return r.exit;
    }

    store::PosixOptions fsOpts;
    fsOpts.now_ms = options.now_ms;
    fsOpts.sleep_ms = options.sleep_ms;
    fsOpts.test_fs_type = options.test_fs_type;
    fsOpts.test_locks_ignored = options.test_locks_ignored;
    std::unique_ptr<store::Fs> fs = store::make_posix_fs(fsOpts);

    builds::Options bOpts;
    bOpts.now_ms = options.now_ms;
    bOpts.sleep_ms = options.sleep_ms;
    bOpts.lock_wait_ms = options.lock_wait_ms;
    bOpts.test_fs_type = options.test_fs_type;
    bOpts.test_locks_ignored = options.test_locks_ignored;
    if (options.adopted_pid_out != nullptr) {
        *options.adopted_pid_out = -1;
    }
    std::unique_ptr<PlacementPort> placement = makeBuildsPlacement(serverDir, bOpts);
    std::unique_ptr<ServerPort> server =
        makePosixServerPort(serverDir, options.now_ms, options.sleep_ms, options.adopted_pid_out,
                            options.launch ? *options.launch : launch::defaultSeam(homeDir()));
    if (options.wrap_placement) {
        placement = options.wrap_placement(std::move(placement));
    }
    if (options.wrap_server) {
        server = options.wrap_server(std::move(server));
    }

    const bool statusVerb = (!args.empty() && args[0] == "status");
    if (!statusVerb && !options.lock_already_held) {
        if (const char* envHome = std::getenv("HOME"); envHome != nullptr && *envHome != '\0') {
            std::string h = envHome;
            while (h.size() > 1 && h.back() == '/') {
                h.pop_back();
            }
            const std::string top = h + "/.nexus";
            std::string sdir = serverDir;
            while (sdir.size() > 1 && sdir.back() == '/') {
                sdir.pop_back();
            }
            // The layout from before ~/.nexus/server is refused, never moved (server/home.h oldLayoutRefusal).
            if (sdir == top + "/server") {
                if (const std::string old = oldLayoutRefusal(top, sdir); !old.empty()) {
                    r.err.push_back(old);
                    r.exit = kExitRefused;
                    return r.exit;
                }
            }
        }
    }

    Handover engine(*fs, *placement, *server, serverDir + "/" + kHandoverDir, options);
    if (args.empty() || args[0] == "resume") {
        return engine.resume(r);
    }
    if (args[0] == "status") {
        return engine.status(r);
    }
    return engine.to(args[0], r, interrupt);
}

} // namespace nexus::server::handover
