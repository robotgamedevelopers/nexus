// Install (server/install.h; docs/builds.md "Install"; models/Install.tla).

#include "server/install.h"

#include "launch_mode.h"

#include "server/builds.h"
#include "server/launch_agent.h"
#include "server/supervision.h"
#include "server/swap_format.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <poll.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#if defined(__linux__)
#include <sys/wait.h>
#endif
#include <climits>
#include <cstdlib>
#include <thread>
#include <unistd.h>

#if defined(__APPLE__)
#include <Security/AuthSession.h>
#include <libproc.h>
#include <sys/proc_info.h>
#include <sys/sysctl.h>
#endif

namespace nexus::server::install {

using store::Status;

namespace {

std::uint64_t steadyMs() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

std::string trimSlash(std::string p) {
    while (p.size() > 1 && p.back() == '/') {
        p.pop_back();
    }
    return p;
}

bool readPid(const std::string& text, pid_t* out) {
    if (text.empty() || text.size() > 10) {
        return false;
    }
    long long v = 0;
    for (char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        v = v * 10 + (c - '0');
    }
    if (v <= 0 || v > 0x7fffffff) {
        return false;
    }
    *out = static_cast<pid_t>(v);
    return true;
}

bool readId(const std::string& text, std::uint64_t* out) {
    if (text.empty() || text.size() > 19) {
        return false;
    }
    std::uint64_t v = 0;
    for (char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        v = v * 10 + static_cast<std::uint64_t>(c - '0');
    }
    *out = v;
    return true;
}

} // namespace

std::string formatProcesses(const Processes& p) {
    std::string out = "pid " + std::to_string(p.pid) + "\n" + "session " + p.session + "\n";
    for (const auto& [id, pid] : p.drivers) {
        out += "driver " + std::to_string(id) + " " + std::to_string(pid) + "\n";
    }
    for (const auto& [name, pid] : p.services) {
        out += "service " + name + " " + std::to_string(pid) + "\n";
    }
    for (const auto& [id, pid] : p.retired) {
        out += "retired " + std::to_string(id) + " " + std::to_string(pid) + "\n";
    }
    for (const std::uint64_t id : p.closed) {
        out += "closed " + std::to_string(id) + "\n";
    }
    return out + "OK\n";
}

bool readProcesses(const std::string& text, Processes* out, std::string* why) {
    *out = Processes{};
    std::istringstream in(text);
    std::string line;
    bool havePid = false;
    bool haveSession = false;
    bool ended = false;
    while (std::getline(in, line)) {
        if (ended) {
            if (!line.empty()) {
                *why = "a line after `OK`: `" + line + "`";
                return false;
            }
            continue;
        }
        if (line == "OK") {
            ended = true;
            continue;
        }
        std::istringstream words(line);
        std::string key;
        std::string a;
        std::string b;
        std::string extra;
        words >> key >> a >> b >> extra;
        if (!extra.empty()) {
            *why = "a line with more words than it has: `" + line + "`";
            return false;
        }
        if (key == "pid" && b.empty() && !havePid && readPid(a, &out->pid)) {
            havePid = true;
        } else if (key == "session" && b.empty() && !haveSession && (a == "login" || a == "background")) {
            out->session = a;
            haveSession = true;
        } else if (key == "driver") {
            std::uint64_t id = 0;
            pid_t pid = 0;
            if (!readId(a, &id) || !readPid(b, &pid) || !out->drivers.emplace(id, pid).second) {
                *why = "a driver line that does not read: `" + line + "`";
                return false;
            }
        } else if (key == "service") {
            pid_t pid = 0;
            if (a.empty() || !readPid(b, &pid) || !out->services.emplace(a, pid).second) {
                *why = "a service line that does not read: `" + line + "`";
                return false;
            }
        } else if (key == "retired") {
            std::uint64_t id = 0;
            pid_t pid = 0;
            if (!readId(a, &id) || !readPid(b, &pid) || !out->retired.emplace(id, pid).second) {
                *why = "a retired line that does not read: `" + line + "`";
                return false;
            }
        } else if (key == "closed") {
            std::uint64_t id = 0;
            if (!readId(a, &id) || !b.empty() || !out->closed.insert(id).second) {
                *why = "a closed line that does not read: `" + line + "`";
                return false;
            }
        } else {
            *why = "a line that does not read: `" + line + "`";
            return false;
        }
    }
    if (!ended) {
        *why = "no `OK` at its end";
        return false;
    }
    if (!havePid || !haveSession) {
        *why = "no `pid` or no `session` line";
        return false;
    }
    return true;
}

std::string thisSession() {
#if defined(__APPLE__)
    SecuritySessionId id = 0;
    SessionAttributeBits bits = 0;
    if (SessionGetInfo(callerSecuritySession, &id, &bits) == errSessionSuccess && (bits & sessionHasGraphicAccess) != 0) {
        return "login";
    }
    return "background";
#else
    std::ifstream in("/proc/self/cgroup");
    const std::string user = "/user@" + std::to_string(::getuid()) + ".service/";
    std::string line;
    while (std::getline(in, line)) {
        if (line.find(user) != std::string::npos) {
            return "login";
        }
    }
    return "background";
#endif
}

// ---- the engine ----

Engine::Engine(std::string serverDir, std::string home, Manager& manager, Os& os, Control& control,
               HandoverRun handover, Options options)
    : serverDir_(trimSlash(std::move(serverDir))),
      home_(std::move(home)),
      manager_(manager),
      os_(os),
      control_(control),
      handover_(std::move(handover)),
      options_(std::move(options)) {}

void Engine::emit(const char* event) {
    if (options_.hook) {
        options_.hook(event);
    }
}

std::uint64_t Engine::now() const {
    return options_.now_ms ? options_.now_ms() : steadyMs();
}

void Engine::pause(std::uint64_t ms) const {
    if (options_.sleep_ms) {
        options_.sleep_ms(ms);
    } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
}

bool Engine::underJob(pid_t pid, const Job& job) {
    return pid > 0 && job.pid > 0 && (pid == job.pid || os_.parent(pid) == job.pid);
}

bool Engine::buildStates(const std::string& hash, const char* name, std::uint32_t version) {
    if (options_.build_states) {
        return options_.build_states(hash, name, version);
    }
    std::ifstream in(serverDir_ + "/builds/" + hash + "/formats");
    if (!in) {
        return false;
    }
    std::ostringstream text;
    text << in.rdbuf();
    builds::Formats formats;
    std::string why;
    if (!builds::readFormats(text.str(), &formats, &why)) {
        return false;
    }
    const builds::Format* f = builds::findFormat(formats, name);
    return f != nullptr && f->writes >= version;
}

bool Engine::supervisorKeepsSwap(const Job& job, std::string* why) {
    if (job.keepsSwap) {
        if (!*job.keepsSwap) {
            *why = "the service manager says it does not";
        }
        return *job.keepsSwap;
    }
    if (job.pid <= 0) {
        *why = job.name + " is not running";
        return false;
    }
    // The build of the file the job's process runs: <server dir>/builds/<hash>/..., however it was started (a link to
    // current, the PATH link). A supervisor run from anywhere else is not one install can vouch for.
    const std::string hash = buildOf(job.pid);
    if (hash.empty()) {
        const std::string exe = os_.exe(job.pid);
        *why = "its process (" + std::to_string(job.pid) + ") runs " + (exe.empty() ? std::string("a file it cannot read") : exe) +
               ", not a placed build";
        return false;
    }
    if (!buildStates(hash, kSuperviseSwapFormatName, kSuperviseSwapVersion)) {
        *why = "its process (" + std::to_string(job.pid) + ") runs build " + hash + ", from before the swap (its formats "
               "state no " + kSuperviseSwapFormatName + "): it would drain a swapped server as stale, and end it with its "
               "work at the drain's deadline";
        return false;
    }
    return true;
}

std::string Engine::buildOf(pid_t pid) {
    const std::string exe = os_.exe(pid);
    char resolved[PATH_MAX];
    const std::string buildsDir = serverDir_ + "/builds";
    const std::string root = ::realpath(buildsDir.c_str(), resolved) != nullptr ? std::string(resolved) : buildsDir;
    const std::string prefix = root + "/";
    if (exe.rfind(prefix, 0) != 0) {
        return std::string();
    }
    return exe.substr(prefix.size(), exe.find('/', prefix.size()) - prefix.size());
}

bool Engine::inspect(const Job& job, const std::string& target, Result& r) {
    before_ = Before{};
    if (std::string why; !supervisorKeepsSwap(job, &why) && job.pid > 0) {
        before_.staleSupervisor = job.pid;
        before_.staleWhy = why;
    }
    // The job's supervisor finishes a start (it resumes handover/state once the handover's lock is free). One of
    // another build may not read the target's files: on 2026-11-30 an older supervisor found the target damaged,
    // stopped it and halted, and nothing served. So it is ended once its server has gone, and the job starts a
    // supervisor of the target's own build; with --interrupt always (models/Install.tla StopSup, NeverHalts).
    if (job.pid > 0 && before_.staleSupervisor == 0) {
        const std::string supBuild = buildOf(job.pid);
        if (options_.interrupt) {
            before_.otherSupervisor = job.pid;
            before_.otherWhy = "--interrupt starts the target under a supervisor of its own build";
        } else if (!supBuild.empty() && supBuild != target && options_.fault != Fault::KeepUnreader) {
            before_.otherSupervisor = job.pid;
            before_.otherWhy = "it runs build " + supBuild + ", not the target";
        }
    }
    ServerSeen seen;
    const Status s = control_.status(&seen);
    if (!s.is_ok()) {
        r.err.push_back(s.message());
        return false;
    }
    before_.serving = seen.serving && !seen.legacy;
    if (!before_.serving) {
        if (seen.serving) {
            r.out.push_back("a server from before placed builds serves: it is drained and the job starts the target");
        }
        return true;
    }
    before_.build = seen.build;
    before_.pid = seen.pid;
    std::string why;
    before_.known = control_.processes(&before_.processes, &before_.known, &why);
    if (!before_.known && !why.empty()) {
        r.err.push_back("the running server's `processes` did not read: " + why);
        return false;
    }
    if (before_.pid == 0 && before_.known) {
        before_.pid = before_.processes.pid;
    }
    if (before_.pid == 0) {
        // A server from before the swap says no process: it cannot be swapped, so it drains, and the job's supervisor
        // starts the target.
        return true;
    }
    before_.outside = !underJob(before_.pid, job);
    if (before_.outside) {
        const pid_t parent = os_.parent(before_.pid);
        if (parent > 1) {
            launch::Agent a{"", os_.args(parent)};
            if (launch::runsServerFor(a, serverDir_, home_) && launch::supervises(a)) {
                before_.outsideSupervisor = parent;
            }
        }
    }
    return true;
}

bool Engine::endSupervisor(pid_t* who, const char* what, std::string* why) {
    const pid_t sup = *who;
    if (sup <= 0 || !os_.alive(sup)) {
        *who = 0;
        return true;
    }
    // The same process still (not a pid used again): a supervisor of this directory.
    launch::Agent a{"", os_.args(sup)};
    if (!launch::runsServerFor(a, serverDir_, home_) || !launch::supervises(a)) {
        *who = 0;
        return true;
    }
    for (int sig : {SIGTERM, SIGKILL}) {
        if (!os_.signal(sup, sig) && os_.alive(sup)) {
            *why = std::string("cannot end ") + what + " (process " + std::to_string(sup) + "): " + std::strerror(errno);
            return false;
        }
        const std::uint64_t began = now();
        const std::uint64_t limit = sig == SIGTERM ? options_.supervisor_end_ms : 5'000;
        while (os_.alive(sup) && now() - began < limit) {
            pause(kPollMs);
        }
        if (!os_.alive(sup)) {
            *who = 0;
            return true;
        }
    }
    *why = std::string(what) + " (process " + std::to_string(sup) + ") did not end on SIGTERM or SIGKILL";
    return false;
}

bool Engine::startThroughManager(std::string* why) {
    // The server has gone (drained at a quiet point, or none ran): its work ended with nothing open.
    emit("drained");
    // A supervisor that would take the server back up outside the job, or the job's own from before the swap, is ended
    // now that its server has gone, so nothing it ran ends: the job starts a supervisor of the current build, which
    // finishes the handover (and keeps a swapped server at the next install).
    // The job's supervisor of another build, or any with --interrupt, likewise: the job starts one of the target's.
    if (before_.outsideSupervisor > 0 || before_.staleSupervisor > 0 || before_.otherSupervisor > 0) {
        if (!endSupervisor(&before_.outsideSupervisor, "the supervisor running outside the service manager", why) ||
            !endSupervisor(&before_.staleSupervisor, "the service manager's supervisor from before the swap", why) ||
            !endSupervisor(&before_.otherSupervisor, "the service manager's supervisor", why)) {
            return false;
        }
        emit("sup-ended");
    }
    if (!manager_.start(why)) {
        return false;
    }
    emit("started");
    return true;
}

bool Engine::confirm(const std::string& target, const Job& job, std::vector<std::string>* problems) {
    ServerSeen seen;
    const Status s = control_.status(&seen);
    if (!s.is_ok()) {
        problems->push_back(s.message());
        return false;
    }
    if (!seen.serving || seen.legacy || seen.build != target || seen.draining) {
        problems->push_back(!seen.serving ? std::string("no server answers SERVING")
                                          : "the server serves " + (seen.build.empty() ? std::string("none") : seen.build) +
                                                (seen.draining ? " and is draining" : "") + ", not " + target);
        return false;
    }
    if (seen.pid == 0) {
        problems->push_back("the server does not say its process on `status`");
        return false;
    }
    bool ok = true;
    if (!underJob(seen.pid, job)) {
        problems->push_back("the server (process " + std::to_string(seen.pid) + ") does not run under " + job.name +
                            (job.pid > 0 ? " (process " + std::to_string(job.pid) + ")" : std::string(", which is not running")));
        ok = false;
    }
    Processes after;
    bool known = false;
    std::string why;
    if (!control_.processes(&after, &known, &why)) {
        problems->push_back(known || !why.empty() ? "its `processes` did not read: " + why
                                                  : std::string("it does not answer `processes`"));
        return false;
    }
    if (after.session != options_.session) {
        problems->push_back("it runs in a " + after.session + " session" +
                            (options_.session == "login" ? ", where the login keychain is not readable"
                                                          : ", not the " + options_.session + " session"));
        ok = false;
    }
    before_.retiredAtIdle.clear();
    before_.closedDuring.clear();
    if (before_.serving && before_.pid == seen.pid && before_.known) {
        for (const auto& [id, pid] : before_.processes.drivers) {
            const auto it = after.drivers.find(id);
            if (it == after.drivers.end() || it->second != pid || !os_.alive(pid)) {
                // Retired at idle by the target (Supervisor::retireStale): it ended at a quiet point by the server's
                // own rule, nothing of its work cut, so it went through the swap as the server means it to
                // (Install.tla Confirm; the planted retired-lost reads it as lost and rolls a good build back).
                const auto rt = after.retired.find(id);
                if (options_.fault != Fault::RetiredLost && rt != after.retired.end() && rt->second == pid) {
                    before_.retiredAtIdle.push_back(id);
                    continue;
                }
                // Its session archived (or closed) by the person during the install: the close ended the driver, as
                // it asks, and nothing of the install cut it (Install.tla Confirm, witness archived-lost).
                if (options_.fault != Fault::ArchivedLost && after.closed.contains(id) &&
                    after.drivers.find(id) == after.drivers.end()) {
                    before_.closedDuring.push_back(id);
                    continue;
                }
                problems->push_back("session " + std::to_string(id) + "'s driver (process " + std::to_string(pid) +
                                    ") did not go on through the swap");
                ok = false;
            }
        }
        for (const auto& [name, pid] : before_.processes.services) {
            const auto it = after.services.find(name);
            if (it == after.services.end() || it->second != pid || !os_.alive(pid)) {
                problems->push_back("service " + name + " (process " + std::to_string(pid) +
                                    ") did not go on through the swap");
                ok = false;
            }
        }
    }
    return ok;
}

int Engine::run(const std::string& hash, Result& r) {
    std::string why;
    const std::optional<Job> job = manager_.find(&why);
    if (!job || !job->loaded || !job->supervises) {
        if (!why.empty()) {
            r.err.push_back(why);
            r.exit = kExitFailed;
        } else {
            r.err.push_back(
                !job ? "no service manager job runs the server for " + serverDir_ +
                           ": install never starts a server itself. Write the unit with `nexus-server supervise unit` "
                           "(docs/builds.md \"OS service units\") and load it, then install again"
                : !job->loaded ? job->name + " is not loaded: load it (launchctl bootstrap, systemctl --user enable "
                                             "--now), then install again"
                               : job->name + " runs `nexus-server serve`, not `supervise`: write the unit with "
                                             "`nexus-server supervise unit`, load it, then install again");
            r.exit = kExitRefused;
        }
        emit("refused");
        return r.exit;
    }
    if (!inspect(*job, hash, r)) {
        r.exit = kExitFailed;
        emit("failed");
        return r.exit;
    }
    emit("inspected");
    // The canary's baseline: each AI's readiness on the build before, from its own drivers, before anything changes.
    if (options_.canary && options_.fault != Fault::NoCanary && before_.serving && !before_.build.empty() &&
        before_.build != hash) {
        before_.canaryRan = options_.canary(before_.build, &before_.ready, &before_.canaryWhy);
        // An AI the build before could not be checked for counts as not ready before, so the target is not held to it:
        // said, naming the build and why, never dropped from the comparison silently (the studio, 2026-12-08).
        if (before_.canaryRan) {
            for (const std::string& line : uncheckedLines(before_.ready, before_.build, "before")) r.err.push_back(line);
            if (std::string line = nothingComparedLine(before_.ready, before_.build); !line.empty()) {
                r.err.push_back(line);
            }
        }
    }
    if (before_.outside) {
        r.out.push_back("the server (process " + std::to_string(before_.pid) + ") runs outside " + job->name +
                        (before_.outsideSupervisor > 0
                             ? ", under a supervisor of its own (process " + std::to_string(before_.outsideSupervisor) + ")"
                             : std::string()) +
                        ": it drains at a quiet point and " + job->name + " starts the target");
    }
    if (before_.staleSupervisor > 0 && !before_.outside && before_.serving) {
        r.out.push_back("not swapped: " + job->name + "'s supervisor " + before_.staleWhy + ". The server drains at a "
                        "quiet point instead, and then the supervisor is ended and " + job->name + " starts the target "
                        "under a supervisor that keeps a swap");
    }
    if (options_.fault == Fault::EarlyStop && before_.outsideSupervisor > 0) {
        std::string ew;
        (void)endSupervisor(&before_.outsideSupervisor, "the supervisor running outside the service manager", &ew);
        emit("sup-ended");
    }
    std::vector<std::string> out;
    std::vector<std::string> err;
    if (options_.interrupt) {
        r.out.push_back("--interrupt: no swap; work that outlasts the drain's grace is stopped, and " + job->name +
                        " starts the target under a supervisor of its own build");
    } else if (before_.otherSupervisor > 0) {
        r.out.push_back(job->name + "'s supervisor " + before_.otherWhy + ": if the server is replaced rather than "
                        "swapped, the supervisor is ended once the server has gone and " + job->name +
                        " starts the target under a supervisor of its own build");
    }
    const int hc = handover_(hash, swapAllowed(), options_.interrupt, &out, &err);
    r.out.insert(r.out.end(), out.begin(), out.end());
    r.err.insert(r.err.end(), err.begin(), err.end());
    if (hc == handover::kExitDeferred) {
        r.exit = kExitDeferred;
        emit("deferred");
        return r.exit;
    }
    if (hc == handover::kExitRolledBack) {
        r.exit = kExitRolledBack;
        emit("rolled-back");
        return r.exit;
    }
    if (hc != handover::kExitOk) {
        r.exit = hc == handover::kExitRefused || hc == handover::kExitBusy || hc == handover::kExitUsage ? hc : kExitFailed;
        emit("failed");
        return r.exit;
    }
    emit("handed");
    if (options_.fault == Fault::NoConfirm) {
        r.out.push_back("installed " + hash);
        r.exit = kExitOk;
        emit("confirmed");
        return r.exit;
    }
    std::string jw;
    const std::optional<Job> now = manager_.find(&jw);
    std::vector<std::string> problems;
    if (now && confirm(hash, *now, &problems)) {
        ServerSeen seen;
        (void)control_.status(&seen);
        const bool swapped = before_.serving && before_.pid == seen.pid;
        emit("canary");
        std::vector<std::string> lost;
        if (!canary(hash, swapped, &lost, r)) {
            for (const std::string& p : lost) {
                r.err.push_back(p);
            }
            emit("rollback");
            return rollback(hash, now, r);
        }
        r.out.push_back("installed " + hash + ": serving under " + now->name + " (process " + std::to_string(seen.pid) +
                        "), in the " + options_.session + " session");
        if (swapped) {
            const std::size_t retired = before_.retiredAtIdle.size();
            const std::size_t closed = before_.closedDuring.size();
            std::string line = "swapped in place: " +
                               std::to_string(before_.processes.drivers.size() - retired - closed) +
                               " drivers and " + std::to_string(before_.processes.services.size()) +
                               " services went on, the same processes";
            if (retired > 0) {
                std::string ids;
                for (const std::uint64_t id : before_.retiredAtIdle) {
                    ids += (ids.empty() ? "" : ", ") + std::to_string(id);
                }
                line += "; " + std::to_string(retired) + " idle driver" + (retired == 1 ? "" : "s") +
                        " of the build before retired at idle (session" + (retired == 1 ? " " : "s ") + ids +
                        "): nothing of " + (retired == 1 ? "its" : "their") + " work was cut, and " +
                        (retired == 1 ? "its" : "each one's") + " next prompt starts a driver of " + hash;
            }
            if (closed > 0) {
                std::string ids;
                for (const std::uint64_t id : before_.closedDuring) ids += (ids.empty() ? "" : ", ") + std::to_string(id);
                line += "; " + std::to_string(closed) + " driver" + (closed == 1 ? "" : "s") + " ended by the person's "
                        "archive of " + (closed == 1 ? "its session" : "their sessions") + " during the install (session" +
                        (closed == 1 ? " " : "s ") + ids + ")";
            }
            r.out.push_back(line);
        } else if (before_.serving &&
                   std::find(r.out.begin(), r.out.end(), handover::kSwapEndedServer) != r.out.end()) {
            // The swap ended the server (the handover's own line, above): the target serves now, started afresh by the
            // job, but every driver of the server before ended with it, and their work was cut. A failed install,
            // said so, never a quiet point (the studio, 2026-12-05).
            r.err.push_back("FAILED: the swap ended the server (process " + std::to_string(before_.pid) + ") and its " +
                            std::to_string(before_.processes.drivers.size()) + " drivers; " + hash +
                            " serves now, started afresh by " + now->name + ", but any turn or background work those "
                            "drivers ran was cut. See server.log for why the swap failed");
            r.exit = kExitFailed;
            emit("failed");
            return r.exit;
        } else if (before_.serving) {
            // Said only when it is true: a handover whose --interrupt stopped running work said so (its own line,
            // above), and this line says the same, never "a quiet point" (Rowan, 2026-12-02: an scp cut at 73 of 104
            // MB under "no turn or background agent was open").
            const bool cut = std::find(r.out.begin(), r.out.end(), handover::kInterruptStoppedWork) != r.out.end();
            r.out.push_back(cut ? "handed over by --interrupt: the work still running after the grace was stopped; "
                                  "drivers start again at the next prompt, and services were started again by the new "
                                  "server"
                                : "handed over at a quiet point: no turn or background work (agent, shell or monitor) "
                                  "was running; drivers start again at the next prompt, and services were started "
                                  "again by the new server");
        }
        r.exit = kExitOk;
        emit("confirmed");
        return r.exit;
    }
    if (!now) {
        problems.push_back(jw.empty() ? "the service manager's job is gone" : jw);
    }
    for (const std::string& p : problems) {
        r.err.push_back("not confirmed: " + p);
    }
    emit("rollback");
    return rollback(hash, now, r);
}

// The canary (models/Install.tla Canary): each AI's driver of the target, started fresh from its build, against each
// AI's readiness on the build before (inspect ran it there). Never the drivers the server runs: after a swap those
// were adopted and still run the build before's code (witness canary-adopted).
bool Engine::canary(const std::string& target, bool swapped, std::vector<std::string>* problems, Result& r) {
    if (!options_.canary || options_.fault == Fault::NoCanary) {
        return true;
    }
    if (!before_.canaryRan) {
        r.out.push_back("canary: " + (before_.canaryWhy.empty() ? std::string("no build served before") : before_.canaryWhy) +
                        ", so no AI's readiness before to compare with");
        return true;
    }
    const std::string build = options_.fault == Fault::CanaryAdopted && swapped ? before_.build : target;
    std::vector<AIReady> after;
    std::string why;
    std::vector<std::string> lost;
    if (!options_.canary(build, &after, &why)) {
        lost.push_back("the canary could not check the target's drivers: " + why);
    } else {
        lost = lostReadiness(before_.ready, after);
        for (const std::string& line : uncheckedLines(after, target, "after")) r.err.push_back(line);
    }
    if (lost.empty()) {
        const bool compared =
            std::any_of(before_.ready.begin(), before_.ready.end(), [](const AIReady& a) { return a.ready; });
        if (!compared) {
            // Nothing was ready before (nothingComparedLine said why): never claimed as "every AI ready before".
            r.out.push_back("canary: 0 AIs compared on " + target + ": none was ready before (" +
                            std::to_string(after.size()) + " checked, their drivers started from the build, no provider "
                            "asked)");
            return true;
        }
        r.out.push_back("canary: every AI ready before is ready on " + target + " (" + std::to_string(after.size()) +
                        " checked, their drivers started from the build, no provider asked)");
        return true;
    }
    std::string line;
    for (const std::string& l : lost) {
        line += (line.empty() ? "" : "; ") + l;
    }
    if (options_.force) {
        r.err.push_back("kept with --force, though the canary found the target stops " + line);
        return true;
    }
    problems->push_back("not kept: the target stops " + line);
    return false;
}

int Engine::rollback(const std::string& hash, const std::optional<Job>& now, Result& r) {
    if (!before_.serving || before_.build.empty() || before_.build == hash) {
        r.err.push_back("no other build served before, so there is nothing to roll back to");
        r.exit = kExitFailed;
        emit("failed");
        return r.exit;
    }
    // Back to the build before only by a swap, the same process and its work going on (models/Install.tla
    // RollbackSwap). A server that serves and cannot be swapped back is left serving the target: a rollback never ends
    // work (NeverCutsWork, witness rollback-stop; the studio, 2026-11-30: a rollback that could not swap was ended by
    // its supervisor with every turn). Only with no server serving does the job start the build before.
    ServerSeen seen;
    (void)control_.status(&seen);
    std::string cannot;
    if (seen.serving) {
        std::string sw;
        if (!now) {
            cannot = "the service manager's job is gone";
        } else if (!underJob(seen.pid, *now)) {
            cannot = "it runs outside " + now->name;
        } else if (!supervisorKeepsSwap(*now, &sw)) {
            cannot = now->name + "'s supervisor " + sw;
        } else if (!buildStates(before_.build, kSwapFormatName, kSwapRecordOldest)) {
            cannot = "build " + before_.build + " takes no swap";
        }
    }
    if (!cannot.empty() && options_.fault != Fault::RollbackStop) {
        r.err.push_back("not rolled back: the server (process " + std::to_string(seen.pid) + ") serves " +
                        (seen.build.empty() ? std::string("its build") : seen.build) + " and cannot be swapped back to " +
                        before_.build + " (" + cannot + "), and a rollback never stops work: it serves on, nothing was "
                        "ended. Fix what the confirm or the canary found, then install again, or roll back at a quiet point with "
                        "`nexus-server install " + before_.build + "`");
        r.exit = kExitFailed;
        emit("failed");
        return r.exit;
    }
    const bool swapBack = seen.serving && cannot.empty();
    // A swap back ends no supervisor: the job's supervisor kept the swap and supervised the build rolled back to before
    // the install, so it reads it, and the swap needs no start. A start asked in the swap's gap (its answer lost) only
    // starts the job if it is not running, never restarts it, so the server swapping back and its work go on
    // (models/Install.tla RollbackSwap, witness rollback-restart; the studio, 2026-12-02: the job's supervisor, of the
    // build before and so "not the target", was ended mid-swap, its server and three turns with it, and the job
    // kickstarted).
    if (swapBack && options_.fault != Fault::RollbackRestart) {
        before_.otherSupervisor = 0;
    }
    std::vector<std::string> rout;
    std::vector<std::string> rerr;
    const int rc = handover_(before_.build, swapBack, false, &rout, &rerr);
    r.out.insert(r.out.end(), rout.begin(), rout.end());
    r.err.insert(r.err.end(), rerr.begin(), rerr.end());
    if (rc == handover::kExitOk) {
        r.out.push_back("rolled back to " + before_.build + ", which serves");
        r.exit = kExitRolledBack;
        emit("rolled-back");
        return r.exit;
    }
    r.err.push_back("the rollback to " + before_.build + " did not finish (handover exit " + std::to_string(rc) +
                    "); `nexus-server handover status`");
    r.exit = kExitFailed;
    emit("failed");
    return r.exit;
}

std::string pinDriversToBuild(const std::string& text, const std::string& serverDir, const std::string& build) {
    const std::string from = trimSlash(serverDir) + "/current/";
    const std::string to = trimSlash(serverDir) + "/builds/" + build + "/";
    std::string out;
    std::size_t at = 0;
    for (std::size_t hit = text.find(from); hit != std::string::npos; hit = text.find(from, at)) {
        out.append(text, at, hit - at);
        out += to;
        at = hit + from.size();
    }
    out.append(text, at, std::string::npos);
    return out;
}

std::vector<std::string> lostReadiness(const std::vector<AIReady>& before, const std::vector<AIReady>& after) {
    std::vector<std::string> lost;
    for (const AIReady& a : after) {
        if (a.ready) {
            continue;
        }
        const bool wasReady = std::any_of(before.begin(), before.end(),
                                          [&](const AIReady& b) { return b.name == a.name && b.ready; });
        if (wasReady) {
            lost.push_back(a.name + ": " + (a.reason.empty() ? std::string("not ready") : a.reason));
        }
    }
    // An AI ready before that the target's check does not list at all is lost too: its driver line is gone.
    for (const AIReady& b : before) {
        const bool listed = std::any_of(after.begin(), after.end(), [&](const AIReady& a) { return a.name == b.name; });
        if (b.ready && !listed) {
            lost.push_back(b.name + ": the target's check does not list it");
        }
    }
    return lost;
}

std::string nothingComparedLine(const std::vector<AIReady>& before, const std::string& build) {
    if (before.empty()) return "canary: no AI is configured on " + build + ", so nothing was compared";
    std::string why;
    for (const AIReady& a : before) {
        if (a.ready) return std::string();
        why += (why.empty() ? "" : "; ") + a.name + ": " + (a.reason.empty() ? std::string("not ready") : a.reason);
    }
    return "canary: no AI was ready before on " + build + ", so nothing was compared: " + why;
}

std::vector<std::string> uncheckedLines(const std::vector<AIReady>& ais, const std::string& build, const std::string& when) {
    std::vector<std::string> causes;                   // in the order first met
    std::map<std::string, std::string> names;          // cause: the AIs, comma-separated
    for (const AIReady& a : ais) {
        if (a.unchecked.empty()) continue;
        if (!names.contains(a.unchecked)) causes.push_back(a.unchecked);
        std::string& list = names[a.unchecked];
        list += (list.empty() ? "" : ", ") + a.name;
    }
    std::vector<std::string> lines;
    for (const std::string& cause : causes) {
        lines.push_back("canary: " + names[cause] + " not checked " + when + " on " + build + ": " + cause);
    }
    return lines;
}

// ---- the real ports ----

namespace {

// Runs a tool with no input; its output in *out. Exit status, or -1.
int tool(const std::vector<std::string>& args, std::string* out) {
    return launch::runTool(args, out);
}

std::string firstExisting(std::initializer_list<const char*> paths) {
    for (const char* p : paths) {
        if (::access(p, X_OK) == 0) {
            return p;
        }
    }
    return std::string();
}

class LaunchdManager final : public Manager {
public:
    LaunchdManager(std::string serverDir, std::string home)
        : serverDir_(std::move(serverDir)), home_(std::move(home)), launcher_(launch::defaultSeam(home_)) {}

    std::optional<Job> find(std::string* why) override {
        (void)why;
        bool loaded = false;
        bool supervising = false;
        const std::optional<std::string> label = launcher_.agentOf(serverDir_, home_, &loaded, &supervising);
        if (!label) {
            return std::nullopt;
        }
        label_ = *label;
        Job j;
        j.kind = "launchd";
        j.name = launch::serviceTarget(launcher_.seam().uid, *label);
        j.loaded = loaded;
        j.supervises = supervising;
        j.pid = loaded ? launcher_.jobPid(*label) : 0;
        return j;
    }

    bool start(std::string* why) override {
        if (label_.empty()) {
            std::string fw;
            if (!find(&fw) || label_.empty()) {
                *why = "no launch agent runs the server for " + serverDir_;
                return false;
            }
        }
        return launcher_.kickstart(label_, why, false);
    }

private:
    std::string serverDir_;
    std::string home_;
    launch::Launcher launcher_;
    std::string label_;
};

class SystemdManager final : public Manager {
public:
    SystemdManager(std::string serverDir, std::string home)
        : serverDir_(std::move(serverDir)), home_(std::move(home)),
          systemctl_(firstExisting({"/usr/bin/systemctl", "/bin/systemctl"})) {
        const supervision::ServiceUnitPaths up =
            supervision::serviceUnitPaths(serverDir_, home_, trimSlash(home_) + "/.nexus/server");
        unit_ = up.systemdUnitName + ".service";
    }

    std::optional<Job> find(std::string* why) override {
        if (systemctl_.empty()) {
            *why = "no systemctl on this machine: install starts the server only through its service manager";
            return std::nullopt;
        }
        std::string text;
        const int rc = tool({systemctl_, "--user", "show", unit_, "-p", "LoadState", "-p", "MainPID", "-p",
                             "ExecStart"}, &text);
        if (rc != 0) {
            *why = "`systemctl --user show " + unit_ + "` failed (" +
                   (rc < 0 ? std::string("it did not run") : "exit " + std::to_string(rc)) +
                   "): is the user's systemd manager running (lingering on)?";
            return std::nullopt;
        }
        Job j;
        if (!readSystemdShow(text, &j)) {
            return std::nullopt;
        }
        j.kind = "systemd";
        j.name = unit_;
        return j;
    }

    bool start(std::string* why) override {
        const int rc = tool({systemctl_, "--user", "start", unit_}, nullptr);
        if (rc != 0) {
            *why = "`systemctl --user start " + unit_ + "` failed (" +
                   (rc < 0 ? std::string("it did not run") : "exit " + std::to_string(rc)) + ")";
            return false;
        }
        return true;
    }

private:
    std::string serverDir_;
    std::string home_;
    std::string systemctl_;
    std::string unit_;
};

class RealOs final : public Os {
public:
    pid_t parent(pid_t pid) override {
#if defined(__APPLE__)
        proc_bsdinfo info{};
        if (::proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof info) != static_cast<int>(sizeof info)) {
            return 0;
        }
        return static_cast<pid_t>(info.pbi_ppid);
#else
        std::string state;
        pid_t ppid = 0;
        if (statOf(pid, &state, &ppid)) return ppid;
#if defined(__linux__)
        // ProtectProc=invisible can hide even our own non-dumpable server.
        // The kernel can still confirm an exact live child. Never reap it
        // here: its supervisor owns the exit status.
        siginfo_t info{};
        if (pid > 0 && ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0 &&
            info.si_pid == 0) {
            return ::getpid();
        }
#endif
        return 0;
#endif
    }

    bool alive(pid_t pid) override {
        if (pid <= 0 || (::kill(pid, 0) != 0 && errno != EPERM)) {
            return false;
        }
#if defined(__APPLE__)
        proc_bsdinfo info{};
        if (::proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof info) == static_cast<int>(sizeof info)) {
            return info.pbi_status != SZOMB;
        }
        return true;
#else
        std::string state;
        pid_t ppid = 0;
        return !statOf(pid, &state, &ppid) || state != "Z";
#endif
    }

    std::vector<std::string> args(pid_t pid) override {
        std::vector<std::string> out;
#if defined(__APPLE__)
        int mib[3] = {CTL_KERN, KERN_PROCARGS2, static_cast<int>(pid)};
        std::size_t size = 0;
        if (::sysctl(mib, 3, nullptr, &size, nullptr, 0) != 0 || size < sizeof(int)) {
            return out;
        }
        std::vector<char> buf(size);
        if (::sysctl(mib, 3, buf.data(), &size, nullptr, 0) != 0 || size < sizeof(int)) {
            return out;
        }
        int argc = 0;
        std::memcpy(&argc, buf.data(), sizeof argc);
        std::size_t at = sizeof argc;
        while (at < size && buf[at] != '\0') {
            ++at;   // the executable's path
        }
        while (at < size && buf[at] == '\0') {
            ++at;
        }
        for (int i = 0; i < argc && at < size; ++i) {
            const std::size_t begin = at;
            while (at < size && buf[at] != '\0') {
                ++at;
            }
            out.emplace_back(buf.data() + begin, at - begin);
            ++at;
        }
#else
        std::ifstream in("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
        std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::size_t begin = 0;
        for (std::size_t i = 0; i < all.size(); ++i) {
            if (all[i] == '\0') {
                out.push_back(all.substr(begin, i - begin));
                begin = i + 1;
            }
        }
#endif
        return out;
    }

    bool signal(pid_t pid, int sig) override {
        return pid > 1 && ::kill(pid, sig) == 0;
    }

    std::string exe(pid_t pid) override {
        std::string path;
#if defined(__APPLE__)
        char buf[PROC_PIDPATHINFO_MAXSIZE];
        if (pid > 0 && ::proc_pidpath(pid, buf, sizeof buf) > 0) {
            path = buf;
        }
#else
        char buf[PATH_MAX];
        const std::string link = "/proc/" + std::to_string(pid) + "/exe";
        const ssize_t n = pid > 0 ? ::readlink(link.c_str(), buf, sizeof buf - 1) : -1;
        if (n > 0) {
            path.assign(buf, static_cast<std::size_t>(n));
        }
#endif
        char resolved[PATH_MAX];
        if (!path.empty() && ::realpath(path.c_str(), resolved) != nullptr) {
            path = resolved;
        }
        return path;
    }

private:
#if !defined(__APPLE__)
    static bool statOf(pid_t pid, std::string* state, pid_t* ppid) {
        std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
        std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const std::size_t close = all.rfind(')');
        if (close == std::string::npos) {
            return false;
        }
        std::istringstream rest(all.substr(close + 1));
        long long p = 0;
        if (!(rest >> *state >> p)) {
            return false;
        }
        *ppid = static_cast<pid_t>(p);
        return true;
    }
#endif
};

bool connectTo(const std::string& path, int* out) {
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof addr.sun_path) {
        errno = ENAMETOOLONG;
        return false;
    }
    std::memcpy(addr.sun_path, path.data(), path.size());
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return false;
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
        return false;
    }
    *out = fd;
    return true;
}

class SocketControl final : public Control {
public:
    explicit SocketControl(std::string serverDir)
        : socketPath_(serverDir + "/server.sock"), port_(handover::makePosixServerPort(serverDir)) {}

    Status status(ServerSeen* out) override { return port_->probe(out); }

    bool processes(Processes* out, bool* known, std::string* why) override {
        *known = false;
        int fd = -1;
        if (!connectTo(socketPath_, &fd)) {
            *why = "connect " + socketPath_ + ": " + std::strerror(errno);
            return false;
        }
        const std::string request = "processes\n";
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags |= MSG_NOSIGNAL;
#endif
        std::string text;
        bool ok = ::send(fd, request.data(), request.size(), flags) == static_cast<ssize_t>(request.size());
        const std::uint64_t began = steadyMs();
        while (ok) {
            if (text.rfind("OK\n") != std::string::npos && (text == "OK\n" || text.size() >= 4)) {
                const std::size_t at = text.rfind("OK\n");
                if (at == 0 || text[at - 1] == '\n') {
                    break;
                }
            }
            if (text.rfind("ERROR", 0) == 0 && text.find('\n') != std::string::npos) {
                break;
            }
            const std::uint64_t spent = steadyMs() - began;
            if (spent >= 4000 || text.size() > (1u << 20)) {
                ok = false;
                break;
            }
            pollfd pfd{fd, POLLIN, 0};
            const int pr = ::poll(&pfd, 1, static_cast<int>(4000 - spent));
            if (pr < 0 && errno == EINTR) {
                continue;
            }
            if (pr <= 0) {
                ok = false;
                break;
            }
            char buf[4096];
            const ssize_t n = ::read(fd, buf, sizeof buf);
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                ok = false;
                break;
            }
            text.append(buf, static_cast<std::size_t>(n));
        }
        ::close(fd);
        if (!ok) {
            *why = "no whole answer to `processes` on " + socketPath_;
            return false;
        }
        if (text.rfind("ERROR unknown request;", 0) == 0) {
            why->clear();
            return false;
        }
        if (text.rfind("ERROR", 0) == 0) {
            *known = true;
            *why = text.substr(0, text.find('\n'));
            return false;
        }
        *known = true;
        return readProcesses(text, out, why);
    }

private:
    std::string socketPath_;
    std::unique_ptr<handover::ServerPort> port_;
};

// The handover's ports, as install wraps them.
class GatedPlacement final : public handover::PlacementPort {
public:
    GatedPlacement(std::unique_ptr<handover::PlacementPort> inner, bool allowSwap)
        : inner_(std::move(inner)), allowSwap_(allowSwap) {}
    int active(std::string* c, std::string* p, builds::Result& r) override { return inner_->active(c, p, r); }
    int checkSwitch(const std::string& h, builds::Result& r, bool u) override { return inner_->checkSwitch(h, r, u); }
    int makeCurrent(const std::string& h, builds::Result& r, bool u) override { return inner_->makeCurrent(h, r, u); }
    int rollback(const std::string& h, builds::Result& r) override { return inner_->rollback(h, r); }
    bool takesSwap(const std::string& h) override { return allowSwap_ && inner_->takesSwap(h); }

private:
    std::unique_ptr<handover::PlacementPort> inner_;
    bool allowSwap_;
};

class ManagedStart final : public handover::ServerPort {
public:
    ManagedStart(std::unique_ptr<handover::ServerPort> inner, Engine& engine)
        : inner_(std::move(inner)), engine_(engine) {}
    Status probe(ServerSeen* out) override { return inner_->probe(out); }
    handover::DrainReply requestDrain(std::string* why) override { return inner_->requestDrain(why); }
    handover::SwapReply requestSwap(const std::string& h, std::string* why) override {
        return inner_->requestSwap(h, why);
    }
    bool alive(pid_t pid) override { return inner_->alive(pid); }
    Status stop() override { return inner_->stop(); }
    // Never forks: the manager's job starts the server, and its supervisor finishes the handover (Delegated).
    handover::StartReply stepStart(const std::string& expectedBuild, std::uint64_t elapsed_ms, std::uint64_t limit_ms,
                                   std::string* why) override {
        (void)expectedBuild;
        (void)elapsed_ms;
        (void)limit_ms;
        return engine_.startThroughManager(why) ? handover::StartReply::Delegated : handover::StartReply::Failed;
    }
    void keepStarted() override {}
    void abortStarted() override {}

private:
    std::unique_ptr<handover::ServerPort> inner_;
    Engine& engine_;
};

} // namespace

bool readSystemdShow(const std::string& text, Job* out) {
    std::istringstream in(text);
    std::string line;
    bool any = false;
    while (std::getline(in, line)) {
        if (line.rfind("LoadState=", 0) == 0) {
            out->loaded = line.substr(10) == "loaded";
            any = true;
        } else if (line.rfind("MainPID=", 0) == 0) {
            pid_t pid = 0;
            out->pid = readPid(line.substr(8), &pid) ? pid : 0;
        } else if (line.rfind("ExecStart=", 0) == 0) {
            // ExecStart={ path=/…/nexus ; argv[]=/…/nexus server supervise --dir … ; … }, the one program with the server
            // word (launch_mode.h), or a unit from before it, argv[]=/…/nexus-server supervise --dir …
            const std::size_t argv = line.find("argv[]=");
            std::istringstream words(argv == std::string::npos ? std::string() : line.substr(argv + 7));
            std::string program, verb;
            words >> program >> verb;
            if (verb == kServerModeWord) {
                words >> verb;
            }
            out->supervises = !program.empty() && verb == "supervise";
        }
    }
    return any;
}

std::unique_ptr<Manager> makeManager(const std::string& serverDir, const std::string& home) {
#if defined(__APPLE__)
    return std::make_unique<LaunchdManager>(trimSlash(serverDir), home);
#else
    return std::make_unique<SystemdManager>(trimSlash(serverDir), home);
#endif
}

std::unique_ptr<Os> makeOs() {
    return std::make_unique<RealOs>();
}

std::unique_ptr<Control> makeControl(const std::string& serverDir) {
    return std::make_unique<SocketControl>(trimSlash(serverDir));
}

std::string help() {
    return "nexus-server install <build-dir|hash> [--evidence <file>] [--interrupt] [--force] [--dir DIR]\n"
           "  puts a tested build in place of the running server, under the service manager, from any session:\n"
           "  1. check: a build directory is placed with its evidence (`builds place`; refused without it), a hash\n"
           "     must be placed and tested\n"
           "  2. find: the launch agent in gui/<uid> (macOS) or the systemd user unit (Linux) whose job is\n"
           "     `nexus-server supervise --dir DIR`; refused when there is none (install never starts a server itself)\n"
           "  3. inspect: the running server's process, drivers and services, and whether it runs under that job\n"
           "  4. handover: a server under the job swaps in place (every driver, turn, background agent and service goes\n"
           "     on); one outside it, or of a build that takes no swap, drains at a quiet point (never cutting work: a\n"
           "     drain that outlasts its deadline defers, exit 6), an outside supervisor is then ended, and the job\n"
           "     starts the target; the job's supervisor is ended first when it runs another build than the target\n"
           "     --interrupt: no swap; a drain whose work outlasts the grace has that work stopped, and the job starts\n"
           "     the target under a supervisor of its own build\n"
           "  5. confirm: SERVING on the target under the job, in the login session (keychain readable), and after a\n"
           "     swap the same process with every driver and service it had\n"
           "  6. canary: each AI's driver of the target, started fresh from its build (never a driver the server\n"
           "     adopted), lists its tools and passes its health check with no provider asked; an AI ready on the build\n"
           "     before and not on the target is named with why, and the target is not kept\n"
           "     --force: kept even so, saying which AIs it stops\n"
           "  7. otherwise roll back to the build that served before, through the same path, and exit 5\n"
           "exit statuses: 0 installed, 1 failed, 2 usage, 3 refused, 4 busy, 5 rolled back, 6 deferred\n";
}

int command(const std::string& serverDir, const std::string& home, const std::vector<std::string>& args, Result& r,
            Canary canary) {
    r = Result{};
    ::signal(SIGPIPE, SIG_IGN);
    std::string target;
    std::string evidence;
    bool interrupt = false;
    bool force = false;
    for (std::size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--evidence" && i + 1 < args.size()) {
            evidence = args[++i];
        } else if (args[i] == "--interrupt") {
            interrupt = true;
        } else if (args[i] == "--force") {
            force = true;
        } else if (target.empty() && !args[i].empty() && args[i][0] != '-') {
            target = args[i];
        } else {
            target.clear();
            break;
        }
    }
    if (target == "help") {
        std::istringstream in(help());
        std::string line;
        while (std::getline(in, line)) {
            r.out.push_back(line);
        }
        return r.exit = kExitOk;
    }
    if (target.empty()) {
        r.err.push_back("usage: nexus-server install <build-dir|hash> [--evidence <file>] [--interrupt] [--force] [--dir DIR]");
        return r.exit = kExitUsage;
    }
    const std::string dir = trimSlash(serverDir);

    // check: placed and tested.
    std::string hash;
    struct stat st{};
    if (::stat(target.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) {
        if (evidence.empty()) {
            r.err.push_back("no --evidence for " + target + ": an untested build is never installed");
            return r.exit = kExitRefused;
        }
        const Status hs = builds::hashTree(target, &hash);
        if (!hs.is_ok()) {
            r.err.push_back(hs.message());
            return r.exit = kExitRefused;
        }
        builds::Builds b(dir, {});
        builds::Result br;
        const int pc = b.place(target, evidence, br);
        r.out.insert(r.out.end(), br.out.begin(), br.out.end());
        r.err.insert(r.err.end(), br.err.begin(), br.err.end());
        if (pc != builds::kExitOk) {
            return r.exit = pc;
        }
    } else if (builds::isHash(target)) {
        if (!evidence.empty()) {
            r.err.push_back("--evidence goes with a build directory; " + target + " is a placed build's hash");
            return r.exit = kExitUsage;
        }
        hash = target;
    } else {
        r.err.push_back(target + " is neither a build directory nor a build's hash (64 hex digits)");
        return r.exit = kExitUsage;
    }
    builds::Manifest m;
    const Status cs = builds::checkBuild(dir + "/builds", hash, &m);
    if (!cs.is_ok()) {
        r.err.push_back(cs.code() == Status::Code::NotFound ? "build " + hash + " is not placed" : cs.message());
        return r.exit = cs.code() == Status::Code::NotFound ? kExitRefused : kExitFailed;
    }
    if (!m.tested) {
        r.err.push_back("build " + hash + " is placed untested: an untested build is never installed");
        return r.exit = kExitRefused;
    }

#if !defined(__APPLE__)
    // systemctl --user from ssh finds the user's manager by XDG_RUNTIME_DIR, which a session without pam_systemd lacks.
    if (std::getenv("XDG_RUNTIME_DIR") == nullptr) {
        const std::string runtime = "/run/user/" + std::to_string(::getuid());
        ::setenv("XDG_RUNTIME_DIR", runtime.c_str(), 0);
    }
#endif
    std::unique_ptr<Manager> manager = makeManager(dir, home);
    Options options;
    options.interrupt = interrupt;
    options.force = force;
    options.canary = std::move(canary);
    return installPlaced(dir, home, hash, *manager, r, std::move(options));
}

int installPlaced(const std::string& serverDir, const std::string& home, const std::string& hash, Manager& manager,
                  Result& r, Options options) {
    const std::string dir = trimSlash(serverDir);
    std::unique_ptr<Os> os = makeOs();
    std::unique_ptr<Control> control = makeControl(dir);
    Engine* enginePtr = nullptr;
    const auto wrapServer = options.wrap_server;
    HandoverRun run = [&](const std::string& h, bool allowSwap, bool interrupt, std::vector<std::string>* out,
                          std::vector<std::string>* err) {
        handover::Options ho;
        ho.wrap_placement = [allowSwap](std::unique_ptr<handover::PlacementPort> inner)
            -> std::unique_ptr<handover::PlacementPort> {
            return std::make_unique<GatedPlacement>(std::move(inner), allowSwap);
        };
        ho.wrap_server = [&](std::unique_ptr<handover::ServerPort> inner) -> std::unique_ptr<handover::ServerPort> {
            if (wrapServer) inner = wrapServer(std::move(inner));
            return std::make_unique<ManagedStart>(std::move(inner), *enginePtr);
        };
        handover::Result hr;
        const std::vector<std::string> args =
            interrupt ? std::vector<std::string>{h, "--interrupt"} : std::vector<std::string>{h};
        const int rc = handover::command(dir, args, ho, hr);
        out->insert(out->end(), hr.out.begin(), hr.out.end());
        err->insert(err->end(), hr.err.begin(), hr.err.end());
        return rc;
    };
    Engine engine(dir, home, manager, *os, *control, run, std::move(options));
    enginePtr = &engine;
    return engine.run(hash, r);
}

} // namespace nexus::server::install
