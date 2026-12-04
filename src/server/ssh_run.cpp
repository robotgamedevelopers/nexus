// One nexus_ssh plan run inside nexus-server (server/ssh_run.h; models/SshCall.tla).

#include "server/ssh_run.h"

#include "policy/host.h"
#include "server/fleet_read.h"

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <random>
#include <thread>
#include <vector>

namespace nexus::server {

namespace {

std::string lastPart(const std::string& path) {
    const auto slash = path.rfind('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

} // namespace

SshOutcome runSshCall(const SshCallPlan& plan, const SshRequest& request, const SshCallFolder& folder,
    const std::string& home, SshWorld& world) {
    SshOutcome out;
    const auto fail = [&](const char* phase, const std::string& why) {
        out.phase = phase;
        out.why = why;
    };
    std::string why;
    if (plan.steps.empty()) {
        fail("folder", "The call has no plan.");
        return out;
    }
    if (!world.makeFolder(folder.dir, why)) {
        // Nothing was made: nothing to undo.
        fail("folder", "The call's folder could not be made: " + why);
        return out;
    }
    [&] {
        if (!world.placeKnownHosts(folder.knownHosts, why)) return fail("known", why);
        for (const auto& step : plan.steps) {
            switch (step.kind) {
            case SshStep::Kind::StartAgent: {
                bool started = false;
                if (!world.startAgent(step, plan.agentSocket, started, why))
                    return fail("agent", "The call's ssh-agent did not start: " + why);
                break;
            }
            case SshStep::Kind::LoadKey: {
                const SshRun r = world.run(step, folder.dir, 60, 4096);
                if (r.exit != 0)
                    return fail("key", "The AI's key could not be loaded (nova-secrets exit " + std::to_string(r.exit) +
                        "): " + validUtf8(r.output.substr(0, 400)));
                break;
            }
            case SshStep::Kind::ReadPublicKey: {
                const SshRun r = world.run(step, folder.dir, 30, 4096);
                if (r.exit != 0) return fail("public-key", "The loaded key's public half could not be read.");
                if (!plan.staged.empty() && !world.stage(home, plan.stageFrom, plan.staged, why))
                    return fail("stage", why);
                break;
            }
            case SshStep::Kind::Transfer: {
                const SshRun r = world.run(step, folder.dir, plan.timeoutSeconds, plan.outputLimit);
                out.transferred = r.started;
                out.exit = r.exit;
                out.timedOut = r.timedOut;
                out.cancelled = r.cancelled;
                out.output = r.output;
                out.truncated = r.truncated;
                if (!r.started) return fail("transfer", "ssh could not be started.");
                if (r.exit == 0 && !plan.deliverTo.empty() &&
                    !world.deliver(plan.incoming, home, plan.deliverTo, request.remote, why))
                    return fail("deliver", why);
                out.phase = "transfer";
                break;
            }
            case SshStep::Kind::StopAgent:
                break;   // below, on every path
            }
        }
        out.phase = "done";
    }();
    // Every path that made the folder: the agent stopped first (its key goes with it), then the folder removed.
    world.stopAgent();
    world.removeFolder(folder.dir);
    return out;
}

std::string validUtf8(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    const auto* s = reinterpret_cast<const unsigned char*>(text.data());
    const std::size_t n = text.size();
    for (std::size_t i = 0; i < n;) {
        const unsigned char c = s[i];
        std::size_t len = 0;
        unsigned min = 0;
        if (c < 0x80) len = 1;
        else if (c >= 0xC2 && c <= 0xDF) len = 2, min = 0x80;
        else if (c >= 0xE0 && c <= 0xEF) len = 3, min = 0x800;
        else if (c >= 0xF0 && c <= 0xF4) len = 4, min = 0x10000;
        bool ok = len != 0 && i + len <= n;
        unsigned cp = len == 1 ? c : len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
        for (std::size_t k = 1; ok && k < len; ++k) {
            if ((s[i + k] & 0xC0) != 0x80) ok = false;
            else cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if (ok && len > 1 && (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))) ok = false;
        if (ok) {
            out.append(text, i, len);
            i += len;
        } else {
            out += "\xEF\xBF\xBD";
            ++i;
        }
    }
    return out;
}

std::string sshReceipt(const SshOutcome& o) {
    if (!o.transferred || !o.why.empty()) return {};
    const std::string code = o.timedOut || o.cancelled ? "timeout" : std::to_string(o.exit);
    return code + " " + (o.truncated ? "1" : "0") + "\n" + validUtf8(o.output);
}

std::string sshLogLine(const std::string& ai, const std::string& login, const std::string& host,
    const std::string& action, const SshOutcome* o) {
    std::string result;
    if (o == nullptr) result = "refused";
    else if (o->cancelled) result = "stopped";
    else if (o->timedOut) result = "timeout";
    else if (!o->why.empty()) result = "failed at " + o->phase;
    else result = "exit " + std::to_string(o->exit);
    const auto word = [](const std::string& s) { return s.empty() ? std::string("-") : s; };
    return "nexus ssh: ai=" + word(ai) + " login=" + word(login) + " host=" + word(host) + " action=" + word(action) +
        " result=" + result;
}

AiSshAnswer serveAiSsh(const AiSshServer& server, const AiSshCall& call) {
    AiSshAnswer a;
    const SshCaller caller = aiSshCaller(call.ai, call.unixUser);
    const SshRequest& q = call.request;
    const auto refuse = [&](const std::string& why) {
        a.error = why;
        a.log = sshLogLine(call.ai, caller.login, q.host, q.action, nullptr);
        return a;
    };
    // The request's shape and the caller's login first: nothing is read for a call that cannot run.
    if (std::string why = checkSshRequest(q); !why.empty()) return refuse(why);
    if (aiSshKeyName(call.ai).empty()) return refuse("This AI has no name its key can be named by.");
    if (std::string why = aiLoginRefusal(caller.login, server.person); !why.empty()) return refuse(why);
    std::string text, why;
    if (!server.inventory || !server.inventory(call, text, why))
        return refuse(why.empty() ? std::string("The fleet's inventory could not be read.") : why);
    std::vector<FleetMachine> machines;
    if (!parseMachines(text, machines, why)) return refuse(why);
    policy::Host host("server");
    SshTarget target;
    if (!policySshTarget(host, server.bundle, q.host, machines, {}, target, why, caller.login)) return refuse(why);
    const std::string name = server.folderName ? server.folderName() : std::string();
    if (name.empty()) return refuse("The call's folder could not be named.");
    const SshCallFolder folder{server.callsDir + "/" + name, server.callsDir + "/" + name + "/known_hosts"};
    const SshCallPlan plan = aiSshCallPlan(q, caller, server.person, target, server.key, folder, why);
    if (plan.steps.empty()) return refuse(why);
    const auto world = server.world ? server.world() : nullptr;
    if (!world) return refuse("The call cannot be run here.");
    const SshOutcome outcome = runSshCall(plan, q, folder, call.home, *world);
    a.receipt = sshReceipt(outcome);
    if (a.receipt.empty()) a.error = outcome.why.empty() ? std::string("The call did not run.") : outcome.why;
    a.log = sshLogLine(call.ai, caller.login, q.host, q.action, &outcome);
    return a;
}

std::string programOnPath(const std::string& name, const std::string& path) {
    std::size_t at = 0;
    while (at <= path.size()) {
        const auto end = std::min(path.find(':', at), path.size());
        const std::string dir = path.substr(at, end - at);
        if (!dir.empty() && dir[0] == '/' && ::access((dir + "/" + name).c_str(), X_OK) == 0) return dir + "/" + name;
        at = end + 1;
    }
    return {};
}

std::string sshFolderName() {
    std::random_device random;
    char hex[17] = {};
    for (int i = 0; i < 16; i += 4) std::snprintf(hex + i, 5, "%04x", random() & 0xFFFF);
    return hex;
}

// --- the server's world --------------------------------------------------------------------------------------------

namespace {

// Where an open descriptor is, as the kernel names it.
std::string fdPath(int fd) {
#if defined(__APPLE__)
    char buf[PATH_MAX] = {};
    if (fcntl(fd, F_GETPATH, buf) != 0) return {};
    return buf;
#else
    char buf[PATH_MAX] = {};
    const std::string link = "/proc/self/fd/" + std::to_string(fd);
    const ssize_t n = readlink(link.c_str(), buf, sizeof buf - 1);
    return n < 0 ? std::string() : std::string(buf, static_cast<std::size_t>(n));
#endif
}

bool hasGitPart(const std::string& path) {
    std::size_t start = 0;
    while (start <= path.size()) {
        const auto end = path.find('/', start);
        if (path.substr(start, end == std::string::npos ? std::string::npos : end - start) == ".git") return true;
        if (end == std::string::npos) return false;
        start = end + 1;
    }
    return false;
}

// `real` is `root` or under it, and no part below the root is .git.
bool insideHome(const std::string& root, const std::string& real) {
    if (root.empty() || real.empty()) return false;
    if (real == root) return true;
    const std::string prefix = root.back() == '/' ? root : root + "/";
    return real.compare(0, prefix.size(), prefix) == 0 && !hasGitPart(real.substr(prefix.size()));
}

std::string homeReal(const std::string& home) {
    const int fd = ::open(home.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) return {};
    const std::string real = fdPath(fd);
    ::close(fd);
    return real;
}

std::string joined(const std::string& home, const std::string& path) {
    return !path.empty() && path[0] == '/' ? path : home + "/" + path;
}

bool copyFd(int from, int to) {
    char buf[65536];
    for (;;) {
        const ssize_t n = ::read(from, buf, sizeof buf);
        if (n == 0) return true;
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        for (ssize_t done = 0; done < n;) {
            const ssize_t w = ::write(to, buf + done, static_cast<std::size_t>(n - done));
            if (w < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            done += w;
        }
    }
}

std::vector<char*> cstrings(const std::vector<std::string>& v) {
    std::vector<char*> out;
    for (const auto& s : v) out.push_back(const_cast<char*>(s.c_str()));
    out.push_back(nullptr);
    return out;
}

class PosixWorld final : public SshWorld {
public:
    PosixWorld(std::string knownHostsSource, std::shared_ptr<std::atomic<bool>> cancel)
        : source_(std::move(knownHostsSource)), cancel_(std::move(cancel)) {}
    ~PosixWorld() override { stopAgent(); }

    bool makeFolder(const std::string& dir, std::string& why) override {
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(dir).parent_path(), ec);
        if (::mkdir(dir.c_str(), 0700) != 0) {
            why = dir + ": " + std::strerror(errno);
            return false;
        }
        return true;
    }

    bool placeKnownHosts(const std::string& to, std::string& why) override {
        const int in = ::open(source_.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (in < 0) {
            why = "The person's known_hosts (" + source_ + ") cannot be read: " + std::strerror(errno) +
                ". nexus_ssh checks every host's key against it.";
            return false;
        }
        const int out = ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        const bool ok = out >= 0 && copyFd(in, out);
        if (out >= 0) ::close(out);
        ::close(in);
        if (!ok) why = "The call's known_hosts could not be written.";
        return ok;
    }

    bool startAgent(const SshStep& step, const std::string& socket, bool& started, std::string& why) override {
        agent_ = spawn(step, "/", -1, -1);
        started = agent_ > 0;
        if (agent_ <= 0) {
            why = "ssh-agent could not be started";
            return false;
        }
        for (int i = 0; i < 100; ++i) {   // up to 5 seconds
            struct stat st {};
            if (::lstat(socket.c_str(), &st) == 0 && S_ISSOCK(st.st_mode)) return true;
            int status = 0;
            if (::waitpid(agent_, &status, WNOHANG) == agent_) {
                agent_ = 0;
                why = "ssh-agent ended before its socket was there";
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        why = "ssh-agent's socket did not appear";
        return false;
    }

    SshRun run(const SshStep& step, const std::string& cwd, int timeoutSeconds, std::size_t limit) override {
        SshRun r;
        int pipes[2];
        if (::pipe(pipes) != 0) return r;
        int outFd = -1;
        if (!step.output.empty()) {
            outFd = ::open(step.output.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (outFd < 0) {
                ::close(pipes[0]);
                ::close(pipes[1]);
                return r;
            }
        }
        const pid_t pid = spawn(step, cwd, outFd >= 0 ? outFd : pipes[1], pipes[1]);
        ::close(pipes[1]);
        if (outFd >= 0) ::close(outFd);
        if (pid <= 0) {
            ::close(pipes[0]);
            return r;
        }
        r.started = true;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
        bool open = true;
        char buf[32768];
        for (;;) {
            if (cancel_ && cancel_->load()) {
                r.cancelled = true;
                break;
            }
            if (timeoutSeconds > 0 && std::chrono::steady_clock::now() >= deadline) {
                r.timedOut = true;
                break;
            }
            if (open) {
                pollfd p{pipes[0], POLLIN, 0};
                if (::poll(&p, 1, 200) > 0) {
                    const ssize_t n = ::read(pipes[0], buf, sizeof buf);
                    if (n > 0) {
                        const std::size_t room = limit > r.output.size() ? limit - r.output.size() : 0;
                        r.output.append(buf, std::min<std::size_t>(room, static_cast<std::size_t>(n)));
                        if (static_cast<std::size_t>(n) > room) r.truncated = true;
                        continue;
                    }
                    if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) open = false;
                }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            int status = 0;
            if (!open && ::waitpid(pid, &status, WNOHANG) == pid) {
                r.exit = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
                ::close(pipes[0]);
                return r;
            }
        }
        ::kill(-pid, SIGKILL);
        int status = 0;
        ::waitpid(pid, &status, 0);
        ::close(pipes[0]);
        return r;
    }

    void stopAgent() override {
        if (agent_ <= 0) return;
        ::kill(-agent_, SIGTERM);
        for (int i = 0; i < 40; ++i) {   // up to 2 seconds, then SIGKILL
            int status = 0;
            if (::waitpid(agent_, &status, WNOHANG) == agent_) {
                agent_ = 0;
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        ::kill(-agent_, SIGKILL);
        int status = 0;
        ::waitpid(agent_, &status, 0);
        agent_ = 0;
    }

    bool stage(const std::string& home, const std::string& path, const std::string& to, std::string& why) override {
        const std::string root = homeReal(home);
        const std::string outside = "The file must be in your work directory (" + home + "), outside any .git.";
        if (root.empty()) {
            why = "Your work directory " + home + " cannot be opened.";
            return false;
        }
        const int fd = ::open(joined(home, path).c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            why = path + " is not a file you can read: name a file in your work directory (" + home + ").";
            return false;
        }
        struct stat st {};
        bool ok = ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
        if (!ok) why = path + " is not a file: name a file in your work directory (" + home + ").";
        if (ok && (st.st_nlink != 1 || !insideHome(root, fdPath(fd)))) {
            ok = false;
            why = outside;
        }
        if (ok) {
            const std::string folder = std::filesystem::path(to).parent_path().string();
            ::mkdir(folder.c_str(), 0700);
            const int out = ::open(to.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            ok = out >= 0 && copyFd(fd, out);
            if (out >= 0) ::close(out);
            if (!ok) why = "The file could not be copied for the call.";
        }
        ::close(fd);
        return ok;
    }

    bool deliver(const std::string& from, const std::string& home, const std::string& path, const std::string& remote,
        std::string& why) override {
        const std::string root = homeReal(home);
        if (root.empty()) {
            why = "Your work directory " + home + " cannot be opened.";
            return false;
        }
        const std::string whole = joined(home, path);
        struct stat st {};
        const bool intoFolder = path.back() == '/' || (::stat(whole.c_str(), &st) == 0 && S_ISDIR(st.st_mode));
        std::string folderPath, name;
        if (intoFolder) {
            folderPath = whole;
            std::string r = remote;
            while (!r.empty() && r.back() == '/') r.pop_back();
            name = lastPart(r);
        } else {
            folderPath = std::filesystem::path(whole).parent_path().string();
            name = lastPart(whole);
        }
        if (name.empty() || name == "." || name == ".." || name == ".git" || name == "~") {
            why = intoFolder ? "The remote path names no file: give the file's name in path."
                             : "Name the file itself, not a folder.";
            return false;
        }
        const int folder = ::open(folderPath.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (folder < 0) {
            why = "The folder " + folderPath + " does not exist: make it first, in your work directory (" + home + ").";
            return false;
        }
        bool ok = insideHome(root, fdPath(folder) + "/" + name);
        if (!ok) why = "The file must be in your work directory (" + home + "), outside any .git.";
        int out = -1;
        if (ok) {
            // 0660: on macOS a new file takes the folder's group, the AI user's own, so the AI can write it again.
            out = ::openat(folder, name.c_str(), O_WRONLY | O_CREAT | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC, 0660);
            struct stat os {}, fs {};
            ok = out >= 0 && ::fstat(out, &os) == 0 && S_ISREG(os.st_mode) && os.st_nlink == 1;
            if (!ok) why = "The destination is a link or not a file: name the file itself.";
            // On Linux a new file takes the person's group instead: given the folder's group where the person may, else
            // read and write for all, which reaches only the AI, as its folders are closed to others (o-rwx, "The
            // switch-over" in docs/ai-users.md).
            if (ok && os.st_uid == ::geteuid() && ::fstat(folder, &fs) == 0 && os.st_gid != fs.st_gid &&
                ::fchown(out, static_cast<uid_t>(-1), fs.st_gid) != 0)
                ok = ::fchmod(out, 0666) == 0;
            if (!ok && why.empty()) why = "The file could not be given to you in your work directory.";
        }
        if (ok) {
            const int in = ::open(from.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
            ok = in >= 0 && ::ftruncate(out, 0) == 0 && copyFd(in, out);
            if (in >= 0) ::close(in);
            if (!ok) why = "The file could not be written into your work directory.";
        }
        if (out >= 0) ::close(out);
        ::close(folder);
        return ok;
    }

    void removeFolder(const std::string& dir) override {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

private:
    // fork and exec `step` in its own process group, with its whole environment; standard input /dev/null, standard
    // output `out` and standard error `err` (-1: /dev/null).
    pid_t spawn(const SshStep& step, const std::string& cwd, int out, int err) {
        if (step.argv.empty()) return -1;
        auto argv = cstrings(step.argv);
        auto envp = cstrings(step.environment);
        const pid_t pid = ::fork();
        if (pid > 0) ::setpgid(pid, pid);   // as the child does: a kill of the group never misses it
        if (pid != 0) return pid;
        ::setpgid(0, 0);
        const int null = ::open("/dev/null", O_RDWR);
        ::dup2(null, 0);
        ::dup2(out >= 0 ? out : null, 1);
        ::dup2(err >= 0 ? err : null, 2);
        for (int fd = 3; fd < 1024; ++fd) ::close(fd);
        if (::chdir(cwd.c_str()) != 0) ::_exit(126);
        ::signal(SIGPIPE, SIG_DFL);
        ::execve(argv[0], argv.data(), envp.data());
        ::_exit(127);
    }

    std::string source_;
    std::shared_ptr<std::atomic<bool>> cancel_;
    pid_t agent_ = 0;
};

} // namespace

std::unique_ptr<SshWorld> posixSshWorld(std::string knownHostsSource, std::shared_ptr<std::atomic<bool>> cancel) {
    return std::make_unique<PosixWorld>(std::move(knownHostsSource), std::move(cancel));
}

} // namespace nexus::server
