// Launch agent (server/launch_agent.h): the agent that runs the server, found and started through launchd.

#include "server/launch_agent.h"

#include "launch_mode.h"
#include "pr/json.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <memory>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace nexus::server::launch {

namespace {

std::string trimSlash(std::string p) {
    while (p.size() > 1 && p.back() == '/') {
        p.pop_back();
    }
    return p;
}

std::string text(const PrJson* doc, PrJsonValueIndex i) {
    const PrStringView v = prJsonString(doc, i);
    return std::string(v.data ? v.data : "", v.size);
}

// Runs `argv` with no input; its standard output into `*out` when given (at most 1 MiB), its standard error dropped.
// The exit status, or -1 when it could not run or ended on a signal.
int run(const std::vector<std::string>& args, std::string* out) {
    int pipeFds[2] = {-1, -1};
    if (out != nullptr) {
        if (::pipe(pipeFds) != 0) return -1;
        if (::fcntl(pipeFds[0], F_SETFD, FD_CLOEXEC) != 0 || ::fcntl(pipeFds[1], F_SETFD, FD_CLOEXEC) != 0) {
            ::close(pipeFds[0]);
            ::close(pipeFds[1]);
            return -1;
        }
    }
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
    if (out != nullptr) {
        posix_spawn_file_actions_adddup2(&files, pipeFds[1], 1);
        posix_spawn_file_actions_addclose(&files, pipeFds[0]);
        posix_spawn_file_actions_addclose(&files, pipeFds[1]);
    } else {
        posix_spawn_file_actions_addopen(&files, 1, "/dev/null", O_WRONLY, 0);
    }
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
#if defined(__APPLE__)
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
#else
    posix_spawn_file_actions_addclosefrom_np(&files, 3);
#endif
    std::vector<std::string> owned = args;
    std::vector<char*> argv;
    for (std::string& a : owned) {
        argv.push_back(a.data());
    }
    argv.push_back(nullptr);
    pid_t pid = -1;
    const int rc = ::posix_spawn(&pid, owned[0].c_str(), &files, &attr, argv.data(), environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&files);
    if (out != nullptr) {
        ::close(pipeFds[1]);
    }
    if (rc != 0) {
        if (out != nullptr) {
            ::close(pipeFds[0]);
        }
        return -1;
    }
    if (out != nullptr) {
        char buf[4096];
        for (;;) {
            const ssize_t n = ::read(pipeFds[0], buf, sizeof buf);
            if (n > 0) {
                if (out->size() < (1u << 20)) {
                    out->append(buf, static_cast<std::size_t>(n));
                }
            } else if (n == 0 || errno != EINTR) {
                break;
            }
        }
        ::close(pipeFds[0]);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

// Every agent in the seam's agents directory whose plist reads.
std::vector<Agent> agentsIn(const Seam& seam) {
    std::vector<Agent> agents;
    if (DIR* d = ::opendir(seam.agentsDir.c_str())) {
        std::vector<std::string> names;
        while (const dirent* e = ::readdir(d)) {
            const std::string n = e->d_name;
            if (n.size() > 6 && n.compare(n.size() - 6, 6, ".plist") == 0 && n[0] != '.') {
                names.push_back(n);
            }
        }
        ::closedir(d);
        std::sort(names.begin(), names.end());
        for (const std::string& n : names) {
            std::string json;
            if (run({seam.plutil, "-convert", "json", "-o", "-", seam.agentsDir + "/" + n}, &json) == 0) {
                if (std::optional<Agent> a = readAgentJson(json)) {
                    agents.push_back(std::move(*a));
                }
            }
        }
    }
    return agents;
}

} // namespace

std::optional<Agent> readAgentJson(std::string_view json) {
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (!doc || !prJsonParse(doc.get(), {json.data(), json.size()}, nullptr) ||
        prJsonKind(doc.get(), 0) != PrJsonKind_Object) {
        return std::nullopt;
    }
    Agent a;
    const PrJsonValueIndex label = prJsonMember(doc.get(), 0, {"Label", 5});
    if (label == kPrJsonMissing || prJsonKind(doc.get(), label) != PrJsonKind_String) {
        return std::nullopt;
    }
    a.label = text(doc.get(), label);
    const PrJsonValueIndex args = prJsonMember(doc.get(), 0, {"ProgramArguments", 16});
    if (args != kPrJsonMissing && prJsonKind(doc.get(), args) == PrJsonKind_Array) {
        for (auto i = prJsonFirst(doc.get(), args); i != kPrJsonMissing; i = prJsonAfter(doc.get(), args, i)) {
            if (prJsonKind(doc.get(), i) != PrJsonKind_String) {
                return std::nullopt;
            }
            a.args.push_back(text(doc.get(), i));
        }
    }
    const PrJsonValueIndex program = prJsonMember(doc.get(), 0, {"Program", 7});
    if (program != kPrJsonMissing && prJsonKind(doc.get(), program) == PrJsonKind_String) {
        if (a.args.empty()) {
            a.args.push_back(text(doc.get(), program));
        } else {
            a.args[0] = text(doc.get(), program);   // Program names what runs; ProgramArguments[0] is then argv[0]
        }
    }
    if (a.label.empty() || a.args.empty()) {
        return std::nullopt;
    }
    return a;
}

namespace {

// Where the server's verb is in `a`'s arguments, 0 when `a` does not run the server: the compatibility name
// (`nexus-server <verb>`, or `nexus-server server <verb>`), or the one program by its name, Nexus (the macOS
// application's executable) or nexus, with the server word (`Nexus server <verb>`; launch_mode.h).
std::size_t serverVerbAt(const Agent& a) {
    if (a.args.size() < 2) {
        return 0;
    }
    const std::string_view name = programName(a.args[0]);
    const bool word = a.args[1] == kServerModeWord;
    if (name == kServerName) {
        return word ? (a.args.size() > 2 ? 2 : 0) : 1;
    }
    if ((name == "Nexus" || name == "nexus") && word && a.args.size() > 2) {
        return 2;
    }
    return 0;
}

} // namespace

bool runsServerFor(const Agent& a, const std::string& serverDir, const std::string& home) {
    const std::size_t verb = serverVerbAt(a);
    if (verb == 0 || (a.args[verb] != "serve" && a.args[verb] != "supervise")) {
        return false;
    }
    std::string dir = trimSlash(home) + "/.nexus/server";
    for (std::size_t i = verb + 1; i + 1 < a.args.size(); ++i) {
        if (a.args[i] == "--dir") {
            dir = a.args[i + 1];
        }
    }
    return trimSlash(dir) == trimSlash(serverDir);
}

bool supervises(const Agent& a) {
    const std::size_t verb = serverVerbAt(a);
    return verb != 0 && a.args[verb] == "supervise";
}

std::optional<std::string> agentFor(const std::vector<Agent>& agents, const std::string& serverDir,
                                    const std::string& home) {
    std::optional<std::string> best;
    for (const Agent& a : agents) {
        if (runsServerFor(a, serverDir, home) && (!best || a.label < *best)) {
            best = a.label;
        }
    }
    return best;
}

std::string serviceTarget(uid_t uid, const std::string& label) {
    return "gui/" + std::to_string(uid) + "/" + label;
}

bool throughAgent(const std::optional<std::string>& label, bool loaded, const std::string& ownLabel) {
    return label.has_value() && loaded && ownLabel != *label;
}

Seam defaultSeam(const std::string& home) {
    Seam s;
#if defined(__APPLE__)
    s.enabled = !home.empty();
#endif
    s.agentsDir = home.empty() ? std::string() : trimSlash(home) + "/Library/LaunchAgents";
    s.uid = ::getuid();
    s.home = home;
    if (const char* own = std::getenv("XPC_SERVICE_NAME")) {
        s.ownLabel = own;
    }
    return s;
}

std::optional<std::string> Launcher::agentToStart(const std::string& serverDir, const std::string& home,
                                                 bool* supervising) const {
    if (supervising != nullptr) {
        *supervising = false;
    }
    if (!seam_.enabled || seam_.agentsDir.empty()) {
        return std::nullopt;
    }
    const std::vector<Agent> agents = agentsIn(seam_);
    const std::optional<std::string> label = agentFor(agents, serverDir, home);
    if (!label) {
        return std::nullopt;
    }
    const bool loaded = run({seam_.launchctl, "print", serviceTarget(seam_.uid, *label)}, nullptr) == 0;
    if (!throughAgent(label, loaded, seam_.ownLabel)) {
        return std::nullopt;
    }
    if (supervising != nullptr) {
        for (const Agent& a : agents) {
            if (a.label == *label && runsServerFor(a, serverDir, home)) {
                *supervising = supervises(a);
                break;
            }
        }
    }
    return label;
}

bool Launcher::kickstart(const std::string& label, std::string* why, bool restart) const {
    const std::string target = serviceTarget(seam_.uid, label);
    const int rc = restart ? run({seam_.launchctl, "kickstart", "-k", target}, nullptr)
                           : run({seam_.launchctl, "kickstart", target}, nullptr);
    if (rc != 0) {
        *why = "`" + seam_.launchctl + (restart ? " kickstart -k " : " kickstart ") + target + "` failed (" +
               (rc < 0 ? std::string("it did not run") : "exit " + std::to_string(rc)) + ")";
        return false;
    }
    return true;
}

int runTool(const std::vector<std::string>& args, std::string* out) {
    return run(args, out);
}

pid_t parsePrintPid(const std::string& text) {
    // `launchctl print` names the job's process on a line of its own, `\tpid = <n>`, while it runs.
    std::size_t at = 0;
    while (at < text.size()) {
        std::size_t end = text.find('\n', at);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(at, end - at);
        at = end + 1;
        const std::size_t first = line.find_first_not_of(" \t");
        if (first == std::string::npos || line.compare(first, 6, "pid = ") != 0) {
            continue;
        }
        const std::string digits = line.substr(first + 6);
        if (digits.empty() || digits.size() > 9 || digits.find_first_not_of("0123456789") != std::string::npos) {
            return 0;
        }
        return static_cast<pid_t>(std::stol(digits));
    }
    return 0;
}

std::optional<std::string> Launcher::agentOf(const std::string& serverDir, const std::string& home, bool* loaded,
                                             bool* supervising) const {
    *loaded = false;
    *supervising = false;
    if (!seam_.enabled || seam_.agentsDir.empty()) {
        return std::nullopt;
    }
    const std::vector<Agent> agents = agentsIn(seam_);
    const std::optional<std::string> label = agentFor(agents, serverDir, home);
    if (!label) {
        return std::nullopt;
    }
    *loaded = run({seam_.launchctl, "print", serviceTarget(seam_.uid, *label)}, nullptr) == 0;
    for (const Agent& a : agents) {
        if (a.label == *label && runsServerFor(a, serverDir, home)) {
            *supervising = supervises(a);
            break;
        }
    }
    return label;
}

pid_t Launcher::jobPid(const std::string& label) const {
    std::string text;
    if (run({seam_.launchctl, "print", serviceTarget(seam_.uid, label)}, &text) != 0) {
        return 0;
    }
    return parsePrintPid(text);
}

} // namespace nexus::server::launch
