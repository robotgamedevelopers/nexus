#include "server/swap.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstring>

#include "launch_mode.h"
#include "server/builds.h"
#include "server/swap_record.h"

extern char** environ;

namespace nexus::server {

bool takesSwap(const builds::Formats& formats, std::uint32_t version) {
    const builds::Format* f = builds::findFormat(formats, kSwapFormatName);
    return f != nullptr && readsSwapRecord(version, f->writes);
}

bool swapBackBinary(const std::string& serverDir, const std::string& from, const std::string& binary, std::string* why) {
    if (!builds::isHash(from)) {
        *why = "it names no placed build it came from";
        return false;
    }
    builds::Manifest m;
    const store::Status s = builds::checkBuild(serverDir + "/builds", from, &m);
    if (!s.is_ok()) {
        *why = "build " + from + ", which it came from, does not check: " + s.message();
        return false;
    }
    const std::string own = serverDir + "/builds/" + from + "/bin/nexus-server";
    char* ownReal = ::realpath(own.c_str(), nullptr);
    char* named = ::realpath(binary.c_str(), nullptr);
    const bool same = ownReal != nullptr && named != nullptr && std::strcmp(ownReal, named) == 0;
    ::free(ownReal);
    ::free(named);
    if (!same) {
        *why = "the binary it names, " + binary.substr(0, 256) + ", is not build " + from + "'s nexus-server";
        return false;
    }
    return true;
}

namespace {

// The checks a swap target meets but the read-back of its bytes, over its manifest `m` as read (`s`).
bool swapTargetFrom(const store::Status& s, const builds::Manifest& m, const std::string& serverDir,
                    const std::string& hash, std::string* binary, std::string* why, std::uint32_t version,
                    const std::string& runningBuild) {
    if (!s.is_ok()) {
        *why = "build " + hash + " cannot be swapped to: " + s.message();
        return false;
    }
    if (!m.tested) {
        *why = "build " + hash + " is placed untested";
        return false;
    }
    if (!takesSwap(m.formats, version)) {
        *why = "build " + hash + " does not take a swap (its formats state no " + std::string(kSwapFormatName) +
            " at version " + std::to_string(version) + " or later)";
        return false;
    }
    // The formats rule (docs/builds.md), as `current` keeps it: the target reads what the build running (this program)
    // writes. A handover makes its target current first, but a swap asked of the server directly would skip it.
    builds::Formats running;
    std::string formatsWhy;
    if (!builds::readFormats(builds::thisBuildFormats(), &running, &formatsWhy)) {
        *why = "this build's own formats do not read: " + formatsWhy;
        return false;
    }
    if (std::string refusal = builds::formatsRefusal(m.formats, hash, running, runningBuild); !refusal.empty()) {
        *why = refusal;
        return false;
    }
    // SWAP-11: restoreAll can commit (and compact) before driver adoption refuses the swap. The old image
    // returns by exec, without a builds back disk check. Require the same formats rule on that return trip.
    for (const auto& name : builds::kCheckedFormats) {
        const auto* target = builds::findFormat(m.formats, name);
        if (!target) continue;
        const auto* reader = builds::findFormat(running, name);
        if (reader && reader->writes >= target->reader) continue;
        const std::string from = runningBuild.empty() ? "the running build" : "the running build " + runningBuild;
        *why = "cannot --swap-back: target build " + hash + " can write " + name + " requiring reader " +
            std::to_string(target->reader) + ", but " + from +
            (reader ? " reads only through " + std::to_string(reader->writes) : " states no such format");
        return false;
    }
    *binary = serverDir + "/builds/" + hash + "/bin/nexus-server";
    return true;
}

bool swapHashRefusal(const std::string& runningBuild, const std::string& hash, std::string* why) {
    if (!builds::isHash(hash)) {
        *why = "`" + hash.substr(0, 80) + "` is not a build's hash";
        return true;
    }
    if (hash == runningBuild) {
        *why = "build " + hash + " is the build running";
        return true;
    }
    return false;
}

} // namespace

bool swapTargetStill(const std::string& serverDir, const std::string& runningBuild, const std::string& hash,
                     const std::string& binary, std::string* why, std::uint32_t version) {
    if (swapHashRefusal(runningBuild, hash, why)) return false;
    builds::Manifest m;
    store::Status s = builds::readBuildManifest(serverDir + "/builds", hash, &m);
    if (s.is_ok()) s = builds::statBuild(serverDir + "/builds", hash, m);
    std::string again;
    if (!swapTargetFrom(s, m, serverDir, hash, &again, why, version, runningBuild)) return false;
    if (again != binary) {
        *why = "build " + hash + "'s binary is no longer " + binary;
        return false;
    }
    return true;
}

bool swapTarget(const std::string& serverDir, const std::string& runningBuild, const std::string& hash,
                std::string* binary, std::string* why, std::uint32_t version) {
    if (swapHashRefusal(runningBuild, hash, why)) return false;
    builds::Manifest m;
    const store::Status s = builds::checkBuild(serverDir + "/builds", hash, &m);
    return swapTargetFrom(s, m, serverDir, hash, binary, why, version, runningBuild);
}

bool swapTargetAsked(const std::string& serverDir, const std::string& runningBuild, const std::string& hash,
                     std::string* binary, std::string* why, std::uint32_t version) {
    if (swapHashRefusal(runningBuild, hash, why)) return false;
    builds::Manifest m;
    const store::Status s = builds::readBuildManifest(serverDir + "/builds", hash, &m);
    return swapTargetFrom(s, m, serverDir, hash, binary, why, version, runningBuild);
}

std::string swapReadBack(const std::string& serverDir, const std::string& hash) {
    builds::Manifest m;
    const store::Status s = builds::checkBuild(serverDir + "/builds", hash, &m);
    return s.is_ok() ? std::string() : s.message();
}

SwapCheck::SwapCheck(Spawn spawn, Fault fault) : spawn_(std::move(spawn)), fault_(fault) {
    if (!spawn_) {
        spawn_ = [](ReadBack readBack) { return std::async(std::launch::async, std::move(readBack)); };
    }
}

void SwapCheck::start(const std::string& target, ReadBack readBack) {
    clear();
    target_ = target;
    why_.clear();
    if (fault_ == Fault::Inline) {
        // The code before 2026-12-04: the read-back run here, inside the request, on the loop.
        std::promise<std::string> done;
        done.set_value(readBack());
        running_ = done.get_future();
        state_ = State::Running;
        return;
    }
    try {
        running_ = spawn_(std::move(readBack));
        state_ = State::Running;
    } catch (const std::system_error& e) {
        state_ = State::Damaged;
        why_ = std::string("its read-back could not be started (") + e.what() + ")";
    }
}

void SwapCheck::look() {
    using namespace std::chrono_literals;
    std::erase_if(dropped_, [](const std::future<std::string>& f) { return f.wait_for(0ms) == std::future_status::ready; });
    if (state_ != State::Running || !running_.valid() || running_.wait_for(0ms) != std::future_status::ready) return;
    why_ = running_.get();
    state_ = why_.empty() ? State::Whole : State::Damaged;
}

void SwapCheck::clear() {
    if (running_.valid()) dropped_.push_back(std::move(running_));
    running_ = {};
    target_.clear();
    why_.clear();
    state_ = State::None;
}

bool askSwap(std::string* pendingTarget, std::string* pendingBinary, const std::string& hash, const std::string& binary) {
    if (!binary.empty()) {
        *pendingTarget = hash;
        *pendingBinary = binary;
        return false;
    }
    const bool givenUp = !pendingTarget->empty();
    pendingTarget->clear();
    pendingBinary->clear();
    return givenUp;
}

std::string drainRefusal(const std::string& pendingTarget) {
    if (pendingTarget.empty()) return std::string();
    return "ERROR a swap to build " + pendingTarget + " is pending: `drain` is refused until it ends (carried out, "
           "or given up at its deadline, when this server drains by itself); `stop` ends the server now";
}

std::string swapPointRefusal(const SwapPoint& p) {
    if (p.stopping) return "the server is stopping";
    if (p.targetChecking) return "the build swapped to is still being read back against its manifest";
    if (!p.drivers.empty()) return p.drivers;
    if (p.secretOpen) return "a secret request is open";
    if (p.secretHeld) return "a pasted value is held until its file is written";
    if (p.signInRunning) return "a sign-in is running";
    if (p.usageRunning) return "a usage refresh is running";
    if (p.stopsQueued) return "a stop-turn is not yet applied";
    if (!p.lockHeld) return "the store's lock is held on no descriptor that can be handed on";
    if (p.pushRunning) return "a config push is running";
    if (p.harnessStepRunning) return "a harness update step is running";
    return std::string();
}

SwapVerdict swapVerdict(bool asked, bool late, bool atPoint) {
    if (!asked) return SwapVerdict::None;
    if (atPoint) return SwapVerdict::Swap;
    return late ? SwapVerdict::Abandon : SwapVerdict::Wait;
}

namespace {

bool kindOf(int fd, mode_t want, const char* kind, const std::string& what, std::string* why) {
    struct stat st;
    if (fd < 0 || ::fstat(fd, &st) != 0) {
        *why = what + " (descriptor " + std::to_string(fd) + ") is not open";
        return false;
    }
    if ((st.st_mode & S_IFMT) != want) {
        *why = what + " (descriptor " + std::to_string(fd) + ") is not " + kind;
        return false;
    }
    return true;
}

} // namespace

bool checkSwapDescriptors(const SwapRecord& record, std::string* why) {
    if (!kindOf(record.storeLock, S_IFDIR, "a directory", "the store's lock", why)) return false;
    if (record.dir >= 0 && !kindOf(record.dir, S_IFDIR, "a directory", "the server's directory", why)) return false;
    for (const SwapSession& s : record.sessions) {
        if (!s.process) continue;
        const std::string who = "session " + std::to_string(s.id) + "'s driver's ";
        if (s.process->in >= 0 && !kindOf(s.process->in, S_IFIFO, "a pipe", who + "input", why)) return false;
        if (s.process->out >= 0 && !kindOf(s.process->out, S_IFIFO, "a pipe", who + "output", why)) return false;
    }
    for (const SwapService& s : record.services) {
        if (s.control >= 0 && !kindOf(s.control, S_IFSOCK, "a socket", "service " + s.name + "'s lifetime socket", why))
            return false;
    }
    return true;
}

bool closeOnExec(const std::vector<int>& fds, bool on, std::string* why) {
    for (const int fd : fds) {
        const int flags = ::fcntl(fd, F_GETFD);
        if (flags < 0 || ::fcntl(fd, F_SETFD, on ? (flags | FD_CLOEXEC) : (flags & ~FD_CLOEXEC)) != 0) {
            *why = "descriptor " + std::to_string(fd) + ": close-on-exec could not be " + (on ? "set" : "cleared") +
                ": " + std::strerror(errno);
            return false;
        }
    }
    return true;
}

int writeSwapFile(const std::string& dir, const std::string& text, std::string* why) {
    std::string path = dir + "/.swap-XXXXXX";
    const int fd = ::mkstemp(path.data());
    if (fd < 0) {
        *why = "cannot make the swap record's file in " + dir + ": " + std::strerror(errno);
        return -1;
    }
    if (::unlink(path.c_str()) != 0) {
        *why = "cannot unlink the swap record's file " + path + ": " + std::strerror(errno);
        ::close(fd);
        return -1;
    }
    std::size_t done = 0;
    while (done < text.size()) {
        const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            *why = "cannot write the swap record: " + std::string(std::strerror(errno));
            ::close(fd);
            return -1;
        }
        done += static_cast<std::size_t>(n);
    }
    if (::lseek(fd, 0, SEEK_SET) != 0) {
        *why = "cannot rewind the swap record: " + std::string(std::strerror(errno));
        ::close(fd);
        return -1;
    }
    // Close-on-exec until the exec that carries it (Server::swapNow clears it just before): nothing else started
    // meanwhile inherits it.
    std::string ignored;
    if (!closeOnExec({fd}, true, &ignored)) {
        *why = ignored;
        ::close(fd);
        return -1;
    }
    return fd;
}

bool readSwapFile(int fd, std::string* text, std::string* why) {
    text->clear();
    if (::lseek(fd, 0, SEEK_SET) != 0) {
        *why = "the swap record (descriptor " + std::to_string(fd) + ") cannot be read from its start: " +
            std::strerror(errno);
        return false;
    }
    char buf[64 * 1024];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) {
            *why = "the swap record (descriptor " + std::to_string(fd) + ") cannot be read: " + std::strerror(errno);
            return false;
        }
        if (n == 0) break;
        text->append(buf, static_cast<std::size_t>(n));
    }
    return true;
}

std::vector<std::string> swapArgv(const std::string& binary, const std::string& dir, int fd, bool back) {
    std::vector<std::string> argv{binary};
    // The one program under its own name (Nexus.app/Contents/MacOS/Nexus, bin/nexus) is the window without the server
    // word; under the name nexus-server (the link every build has, or a build from before the one program, which does
    // not know the word) it is the server by its name.
    if (programName(binary) != kServerName) argv.emplace_back(kServerModeWord);
    for (std::string a : {std::string("serve"), std::string("--dir"), dir, std::string("--swap"), std::to_string(fd)})
        argv.push_back(std::move(a));
    if (back) argv.push_back("--swap-back");
    return argv;
}

void execSwap(const std::vector<std::string>& argv, std::string* why) {
    std::vector<char*> args;
    for (const std::string& a : argv) args.push_back(const_cast<char*>(a.c_str()));
    args.push_back(nullptr);
    ::execve(args[0], args.data(), environ);
    *why = "exec " + argv[0] + ": " + std::strerror(errno);
}

} // namespace nexus::server
