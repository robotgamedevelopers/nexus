// See ai_health.h.

#include "server/ai_health.h"

#include <cctype>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <dlfcn.h>
#include <sys/mount.h>
#include <sys/param.h>
#else
#include <sys/statfs.h>
#endif

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sstream>
#include <system_error>
#include <thread>

#include "driver/protocol.h"
#include "policy/host.h"
#include "server/home.h"
#include "server/one_home.h"
#include "server/login_life.h"
#include "sync/signin.h"

extern char** environ;

namespace nexus::server::health {

namespace {

using sync::Readiness;

#if defined(__APPLE__)
constexpr short kSpawnCloseOthers = POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
constexpr short kSpawnCloseOthers = 0;
#endif

bool has(const std::vector<std::string>& words, const std::string& word) {
    return std::find(words.begin(), words.end(), word) != words.end();
}

// The value after `flag` in `command`, or empty.
std::string after(const std::vector<std::string>& command, const std::string& flag) {
    for (std::size_t i = 0; i + 1 < command.size(); ++i)
        if (command[i] == flag) return command[i + 1];
    return {};
}

bool under(const std::string& path, const std::string& dir) {
    return !dir.empty() && (path == dir || (path.size() > dir.size() && path.compare(0, dir.size(), dir) == 0 &&
                                            path[dir.size()] == '/'));
}

int errnoOf(const std::string& word) {
    if (word == "EPERM") return EPERM;
    if (word == "EACCES") return EACCES;
    if (word == "ENOENT") return ENOENT;
    if (word == "ENOTDIR") return ENOTDIR;
    if (word == "ETIMEDOUT") return ETIMEDOUT;
    return 0;
}

// How a process ended, after "ended ".
std::string howEnded(int status) {
    if (WIFEXITED(status)) return "with status " + std::to_string(WEXITSTATUS(status));
    if (WIFSIGNALED(status)) {
        const char* name = strsignal(WTERMSIG(status));
        return "by signal " + std::to_string(WTERMSIG(status)) + (name != nullptr ? std::string(" (") + name + ")" : "");
    }
    return "(wait status " + std::to_string(status) + ")";
}

// One plain line: control bytes and line breaks become spaces.
std::string line(std::string text) {
    for (char& c : text)
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
    return text;
}

Verdict notReady(std::string check, std::string reason, std::string fix) {
    return Verdict{Readiness::NotReady, line(std::move(reason)), line(std::move(fix)), std::move(check)};
}

// A check that ran out of time: unknown, never not ready (judge). `what` says what was slow.
Verdict timedOut(const Subject& s, std::string check, const std::string& what) {
    return Verdict{Readiness::Unknown, line("the start check timed out, which says nothing of whether " + s.name +
                                            " can start: " + what),
                   line("Nothing to fix for the timeout: the check runs again by itself, and a start that fails says "
                        "so in its session. If it keeps timing out, the machine may be loaded."),
                   std::move(check)};
}

// A reset time (Unix seconds) as the person reads it: "2026-12-08 06:04 UTC".
std::string creditsTime(std::uint64_t at) {
    const auto t = static_cast<std::time_t>(at);
    std::tm tm{};
    gmtime_r(&t, &tm);
    char buffer[32];
    std::strftime(buffer, sizeof buffer, "%Y-%m-%d %H:%M UTC", &tm);
    return buffer;
}

std::string signInFix(const Subject& s) {
    if (sync::hasSignIn(s.accountProvider))
        return "Open " + s.name + "'s tab and press Enter on the sign-in card, or run `nexus-server config sign-in " +
            s.account + "`.";
    return "Sign in the account " + s.account + " (docs/secrets.md, \"Sign-in\").";
}

std::string limitFix(const Subject& s) {
    return "Run " + s.name + " on a machine where its " + s.harness + " driver can enforce the limit (on macOS its "
        "drivers use the system sandbox), or, if you accept the cost, set \"limit\": false for " + s.name +
        " in ais.json and run `nexus-server config reload`: unlimited, " + s.name + " reads and writes everywhere "
        "this user can, not only its directory. nexus never changes the limit for you.";
}

// The verdict for a directory that could not be listed. `asked` false: it was never opened, because macOS privacy
// has no grant for it yet (guarded below), so the reason says so in place of the errno.
Verdict unreadable(const Subject& s, const std::string& what, const std::string& path, int err, FileLook& files,
                   const std::string& home, const std::string& serverPath, bool asked = true) {
    const std::string check = what == "home" ? "home" : "cwd";
    const std::string which = what == "home" ? s.name + "'s home " : s.name + "'s directory ";
    if (err == ENOENT || err == ENOTDIR) {
        return notReady(check, which + path + " does not exist.",
                        "Create it (`mkdir -p " + path + "`), or point " + s.name + " at a directory that exists, "
                        "such as " + defaultHome(home, s.name) + " (ais.json, its instance's \"dir\"), and run "
                        "`nexus-server config reload`.");
    }
    if (err == EPERM && files.mac()) {
        const Place place = files.place(path);
        const std::string where = place == Place::NetworkVolume ? " on a network volume" :
            place == Place::OtherVolume ? " on another volume" :
            place == Place::ProtectedFolder ? " in a protected folder" : "";
        return notReady(check, "macOS privacy does not let nexus-server read " + which + path + where +
                        (asked ? " (Operation not permitted)" : " (no grant yet: nexus did not open it, so macOS put "
                                 "up no prompt)") + ", so " + s.name + " cannot start.",
                        privacyFix(path, place, serverPath, s.name, home));
    }
    if (err == EACCES || err == EPERM) {
        return notReady(check, "nexus-server's user cannot read " + which + path + " (" + std::strerror(err) + ").",
                        "Let this user read it (`chmod u+rx " + path + "`), or point " + s.name + " at a directory "
                        "of its own, such as " + defaultHome(home, s.name) + ".");
    }
    return notReady(check, "nexus-server cannot read " + which + path + " (" + std::strerror(err) + ").",
                    "Point " + s.name + " at a directory on this machine's own disk, such as " +
                    defaultHome(home, s.name) + " (ais.json, its instance's \"dir\"), and run `nexus-server config "
                    "reload`.");
}

// The directories an AI's driver is given to work in and read: its work directory, then its old homes.
std::vector<std::string> guardedDirs(const Subject& s) {
    std::vector<std::string> dirs = {s.cwd};
    dirs.insert(dirs.end(), s.reads.begin(), s.reads.end());
    return dirs;
}

// Whether a word of a command is a program this process can run: absolute or relative is looked at as it is, a bare
// name is looked for on PATH, as posix_spawnp does.
int findProgram(const std::string& program, FileLook& files) {
    if (program.empty()) return ENOENT;
    if (program.find('/') != std::string::npos) return files.executable(program);
    const char* path = std::getenv("PATH");
    std::string dirs = path != nullptr ? path : "/usr/bin:/bin";
    int last = ENOENT;
    std::size_t at = 0;
    while (at <= dirs.size()) {
        const std::size_t end = std::min(dirs.find(':', at), dirs.size());
        const std::string dir = dirs.substr(at, end - at);
        const int e = files.executable((dir.empty() ? "." : dir) + "/" + program);
        if (e == 0) return 0;
        if (e != ENOENT) last = e;
        at = end + 1;
    }
    return last;
}

class RealFiles : public FileLook {
public:
    int listable(const std::string& dir) override {
        const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) return errno;
        DIR* d = ::fdopendir(fd);
        if (d == nullptr) {
            const int e = errno;
            ::close(fd);
            return e;
        }
        errno = 0;
        (void)::readdir(d);
        const int e = errno;
        ::closedir(d);
        return e;
    }
    int executable(const std::string& path) override {
        struct stat st;
        if (::stat(path.c_str(), &st) != 0) return errno;
        if (!S_ISREG(st.st_mode)) return EACCES;
        return ::access(path.c_str(), X_OK) == 0 ? 0 : errno;
    }
    Place place(const std::string& path) override {
        const char* homeEnv = std::getenv("HOME");
        const std::string home = homeEnv != nullptr ? homeEnv : "";
        for (const char* folder : {"/Documents", "/Desktop", "/Downloads"})
            if (!home.empty() && under(path, home + folder)) return Place::ProtectedFolder;
        // A volume under /Volumes is told by its mount point alone: an lstat and a statfs of /Volumes/<name> ask macOS
        // privacy nothing (measured on mini-m5, 2026-12-04, with a disk image: no request reached tccd), where a look
        // inside it, with no grant yet, puts up the prompt this check exists to keep away.
        if (under(path, "/Volumes") && path.size() > std::string("/Volumes/").size()) {
            const std::string::size_type end = path.find('/', std::string("/Volumes/").size());
            const std::string mount = path.substr(0, end);
            struct stat link;
            // /Volumes/Macintosh HD is a link to /: the boot volume, which needs no grant.
            if (::lstat(mount.c_str(), &link) == 0 && S_ISLNK(link.st_mode)) return Place::Ordinary;
            struct statfs fs;
#if defined(__APPLE__)
            if (::statfs(mount.c_str(), &fs) == 0 && (fs.f_flags & MNT_LOCAL) == 0) return Place::NetworkVolume;
#else
            (void)fs;
#endif
            return Place::OtherVolume;
        }
        // The nearest directory statfs can look at: a volume's mount point is, even when its contents are refused.
        std::string at = path;
        while (!at.empty()) {
            struct statfs fs;
            if (::statfs(at.c_str(), &fs) == 0) {
#if defined(__APPLE__)
                if ((fs.f_flags & MNT_LOCAL) == 0) return Place::NetworkVolume;
#endif
                break;
            }
            const std::size_t slash = at.rfind('/');
            if (slash == std::string::npos || slash == 0) break;
            at.resize(slash);
        }
        return under(path, "/Volumes") ? Place::OtherVolume : Place::Ordinary;
    }
    Grant privacy(const std::string& path, Place place) override {
#if defined(__APPLE__)
        // TCC's preflight answers what is recorded for this process's responsible process (the launch agent's server)
        // and never prompts: 0 granted, 1 refused, 2 nothing recorded yet (measured on mini-m5, 2026-12-04). TCC is a
        // private framework, so it is looked up at run time; without it the place is taken as granted, as before this
        // check, and the server's log says so once.
        using Preflight = int (*)(CFStringRef, CFDictionaryRef);
        static Preflight preflight = [] {
            void* tcc = ::dlopen("/System/Library/PrivateFrameworks/TCC.framework/TCC", RTLD_LAZY | RTLD_LOCAL);
            auto f = tcc != nullptr ? reinterpret_cast<Preflight>(::dlsym(tcc, "TCCAccessPreflight")) : nullptr;
            if (f == nullptr)
                std::fprintf(stderr, "nexus-server: macOS privacy's preflight (TCCAccessPreflight) is not on this Mac: "
                             "an AI's directory on another volume is opened unasked, and may put up a prompt\n");
            return f;
        }();
        if (preflight == nullptr) return Grant::Granted;
        auto ask = [](const char* service) {
            CFStringRef name = CFStringCreateWithCString(nullptr, service, kCFStringEncodingUTF8);
            const int answer = preflight(name, nullptr);
            CFRelease(name);
            return answer == 0 ? Grant::Granted : answer == 1 ? Grant::Refused : Grant::Unasked;
        };
        if (ask("kTCCServiceSystemPolicyAllFiles") == Grant::Granted) return Grant::Granted;
        switch (place) {
        case Place::OtherVolume: return ask("kTCCServiceSystemPolicyRemovableVolumes");
        case Place::NetworkVolume: return ask("kTCCServiceSystemPolicyNetworkVolumes");
        case Place::ProtectedFolder: {
            const char* homeEnv = std::getenv("HOME");
            const std::string home = homeEnv != nullptr ? homeEnv : "";
            return ask(under(path, home + "/Desktop") ? "kTCCServiceSystemPolicyDesktopFolder" :
                       under(path, home + "/Downloads") ? "kTCCServiceSystemPolicyDownloadsFolder" :
                       "kTCCServiceSystemPolicyDocumentsFolder");
        }
        case Place::Ordinary: return Grant::Granted;
        }
        return Grant::Unasked;
#else
        (void)path;
        (void)place;
        return Grant::Granted;
#endif
    }
    bool mac() const override {
#if defined(__APPLE__)
        return true;
#else
        return false;
#endif
    }
};

class PosixProbes : public ProbeHost {
public:
    pid_t spawn(const std::vector<std::string>& argv, int* out, std::string* why) override {
        if (argv.empty()) {
            *why = "no program is configured";
            return -1;
        }
        int pipeFds[2] = {-1, -1};
        if (::pipe(pipeFds) != 0) {
            *why = std::string("cannot make its pipe: ") + std::strerror(errno);
            return -1;
        }
        ::fcntl(pipeFds[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(pipeFds[1], F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_addopen(&files, 0, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_adddup2(&files, pipeFds[1], 1);
#if defined(__APPLE__)
        posix_spawn_file_actions_addinherit_np(&files, 2);
#else
        posix_spawn_file_actions_addclosefrom_np(&files, 3);
#endif
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK |
            kSpawnCloseOthers);
        posix_spawnattr_setpgroup(&attr, 0);
        sigset_t defaults;
        sigemptyset(&defaults);
        for (int s : {SIGPIPE, SIGTERM, SIGINT, SIGHUP, SIGCHLD}) sigaddset(&defaults, s);
        posix_spawnattr_setsigdefault(&attr, &defaults);
        sigset_t none;
        sigemptyset(&none);
        posix_spawnattr_setsigmask(&attr, &none);
        std::vector<std::string> args = argv;
        std::vector<char*> raw;
        for (std::string& a : args) raw.push_back(a.data());
        raw.push_back(nullptr);
        pid_t pid = -1;
        const int rc = posix_spawnp(&pid, raw[0], &files, &attr, raw.data(), environ);
        posix_spawn_file_actions_destroy(&files);
        posix_spawnattr_destroy(&attr);
        ::close(pipeFds[1]);
        if (rc != 0) {
            ::close(pipeFds[0]);
            *why = "`" + argv[0] + "`: " + std::strerror(rc);
            return -1;
        }
        ::fcntl(pipeFds[0], F_SETFL, O_NONBLOCK);
        *out = pipeFds[0];
        return pid;
    }
    ssize_t read(int fd, char* data, std::size_t size, int* err) override {
        const ssize_t n = ::read(fd, data, size);
        *err = n < 0 ? errno : 0;
        return n;
    }
    void close(int fd) override { ::close(fd); }
    void killGroup(pid_t pid, int sig) override {
        if (pid > 0) ::kill(-pid, sig);
    }
    bool reaped(pid_t pid, int* status) override {
        int st = 0;
        const pid_t r = ::waitpid(pid, &st, WNOHANG);
        if (r == pid) {
            *status = st;
            return true;
        }
        if (r < 0 && errno == ECHILD) {
            *status = 0;
            return true;
        }
        return false;
    }
};

} // namespace

FileLook& realFiles() {
    static RealFiles files;
    return files;
}

ProbeHost& posixProbes() {
    static PosixProbes host;
    return host;
}

std::string defaultHome(const std::string& home, const std::string& name) {
    return home + "/NexusWorkspaces/" + name;
}

bool makeDefaultHome(const Subject& s) {
    if (!s.defaultDir || !s.here || s.cwd.empty() || s.cwd[0] != '/' || ::access(s.cwd.c_str(), F_OK) == 0 ||
        errno != ENOENT) return false;
    bool made = false;
    for (std::size_t i = 1; i <= s.cwd.size(); ++i) {
        if (i == s.cwd.size() || s.cwd[i] == '/') {
            if (::mkdir(s.cwd.substr(0, i).c_str(), 0700) == 0) made = true;
        }
    }
    return made && ::access(s.cwd.c_str(), F_OK) == 0;
}

void readOldHomes(Subject& s, const std::string& home, const accounts::Registry& registry) {
    if (!s.oldHomes.empty()) s.reads = oldHomesReadable(home, &registry, s.name);
}

std::vector<Subject> subjects(const World& w) {
    std::vector<Subject> out;
    if (w.registry == nullptr) return out;
    for (const accounts::AI& ai : w.registry->ais) {
        Subject s;
        s.name = ai.name;
        s.account = !ai.preferred.empty() ? ai.preferred : ai.accounts.empty() ? std::string() : ai.accounts.front();
        std::string newest, newestIn;
        for (const auto& [name, used] : w.sessions) {
            if (name != ai.name || used.empty() || w.registry->account(used) == nullptr) continue;
            newest = used;
            if (w.signedIn.contains(used)) newestIn = used;
        }
        if (!newest.empty()) {
            s.account = newestIn.empty() ? newest : newestIn;
        } else if (!s.account.empty() && !w.signedIn.contains(s.account)) {
            // No session yet, and its row's default is not signed in (never enrolled, say): another of its accounts
            // that is signed in runs it as well, so it is judged by that one, never called not signed in while it can
            // run (2026-11-30: stella's default codex-main was never enrolled while she worked on codex-space).
            for (const auto& linked : ai.accounts)
                if (w.signedIn.contains(linked) && w.registry->account(linked) != nullptr) { s.account = linked; break; }
        }
        const accounts::Account* account = s.account.empty() ? nullptr : w.registry->account(s.account);
        s.accountProvider = account != nullptr ? account->provider : std::string();
        s.accountSignedIn = !s.account.empty() && w.signedIn.contains(s.account);
        if (const auto out = w.outUntil.find(s.account); out != w.outUntil.end()) s.outUntil = out->second;
        if (const auto cut = w.unreachable.find(s.account); cut != w.unreachable.end()) s.unreachable = cut->second;
        const ResolvedDriver r = resolveDriver(w.table, ai.name, w.tablePath, s.accountProvider);
        s.harness = harnessOf(w.table, ai.name, s.accountProvider);
        s.harnessFromAccount = !w.table.ais.contains(ai.name) && !s.harness.empty();
        s.driverProblem = r.problem;
        s.command = r.command;
        s.cwd = r.cwd;
        s.takesAccount = has(s.command, "--account");
        for (std::size_t i = 1; i + 1 < s.command.size(); ++i)
            if (s.command[i] == "--account" && !s.account.empty()) s.command[i + 1] = s.account;
        if (!ai.instances.empty()) {
            const accounts::Instance& in = ai.instances.front();
            s.instanceMachine = in.machine;
            s.here = sameMachine(in.machine, w.machine, w.hostName);
            s.cwd = in.dir;
        }
        s.defaultDir = s.cwd == defaultHome(w.home, ai.name);
        s.limited = accounts::limitedFor(w.registry, ai.name, s.account);
        s.admin = isAdmin(w.table, w.registry, sync::SessionInfo{ai.name, s.harness, s.account, {}, {}});
        s.keepsOut = w.registry->keepsOut;
        if (takesReadDirs(s.harness)) s.oldHomes = ai.oldHomes;
        if (!w.looksLater) readOldHomes(s, w.home, *w.registry);
        if (account != nullptr && account->requiresVerifiedEmail() && s.takesAccount && !w.verifiedHelper.empty() &&
                !w.authClaude.empty()) {
            s.accountEmail = account->email;
            s.command.insert(s.command.end(), {"--account-email", account->email, "--verified-helper",
                                               w.verifiedHelper, "--auth-claude", w.authClaude});
        } else if (account != nullptr && account->requiresVerifiedEmail() && s.takesAccount &&
                   !w.verifiedHelperRefused.empty()) {
            // The build's helper was refused: not ready, saying which helper and which digest (before), never
            // checked as if it had no verified login.
            s.helperRefused = w.verifiedHelperRefused;
        }
        // Left out deliberately, and only then, when no helper was asked for (a check given no program, whose build
        // is not known) or no Claude CLI is found to name with --auth-claude: the driver's own check then says the
        // account has no login it can use (account.ts readAccount), which is loud.
        // Checked as a start takes it: a memory directory ais.json names must be there (docs/accounts.md).
        if (s.driverProblem.empty()) addMemory(&s.command, s.harness, w.home, w.registry, ai.name);
        if (s.driverProblem.empty()) addMaxSubagents(&s.command, s.harness, w.registry, ai.name);
        out.push_back(std::move(s));
    }
    return out;
}

std::string fingerprint(const Subject& s) {
    std::string f;
    auto put = [&f](const std::string& word) {
        f += std::to_string(word.size());
        f += ':';
        f += word;
    };
    put(s.name);
    put(s.harness);
    put(s.driverProblem.empty() ? "" : "problem");
    put(s.helperRefused);
    for (const std::string& w : s.command) put(w);
    put("|");
    put(s.cwd);
    put(s.instanceMachine);
    put(s.here ? "here" : "away");
    put(s.account);
    put(s.accountProvider);
    put(s.accountSignedIn ? "in" : "out");
    put("credits-until:" + std::to_string(s.outUntil));
    put("unreachable:" + s.unreachable);
    put(s.limited ? "limited" : "free");
    put(s.admin ? "admin" : "sandboxed");
    for (const std::string& d : s.keepsOut) put(d);
    put("old homes");
    for (const std::string& d : s.oldHomes) put(d);
    put("reads");
    for (const std::string& d : s.reads) put(d);
    return f;
}

std::string privacyFix(const std::string& path, Place place, const std::string& serverPath, const std::string& name,
                       const std::string& home) {
    // The one program's grant is made to its application, Nexus.app (docs/builds.md "The privacy grant"): a server
    // whose path is inside an application names that application; any other, the program itself.
    std::string lower = serverPath;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    const std::string::size_type app = lower.rfind(".app/contents/macos/");
    const std::string server = serverPath.empty() ? std::string("nexus-server") :
        app != std::string::npos ? "nexus (" + serverPath.substr(0, app + 4) + ")" :
        "nexus-server (" + serverPath + ")";
    std::string grant;
    if (place == Place::ProtectedFolder) {
        grant = "In System Settings > Privacy & Security > Files & Folders, turn on the folder for " + server +
            ", or add it under Full Disk Access";
    } else {
        grant = "In System Settings > Privacy & Security > Full Disk Access, turn on " + server;
        if (place == Place::OtherVolume) grant += " (or under Files & Folders, its Removable Volumes)";
        if (place == Place::NetworkVolume) grant += " (or under Files & Folders, its Network Volumes)";
    }
    (void)path;
    return grant + "; the check runs again by itself within half a minute. Or move " + name + "'s home to " +
        defaultHome(home, name) + " on this Mac's own disk, which needs no grant.";
}

std::optional<Verdict> before(const Subject& s, FileLook& files, const std::string& home,
                              const std::string& tablePath, const std::string& serverPath) {
    if (!s.here) {
        return notReady("machine", s.name + "'s instance is on the machine " + s.instanceMachine + ", and this "
                        "nexus-server does not start a driver on another machine yet.",
                        "Give " + s.name + " an instance on this machine in ais.json (its first instance is the one "
                        "a new session takes) and run `nexus-server config reload`.");
    }
    if (!s.driverProblem.empty()) {
        if (s.harness.empty()) {
            return notReady("driver", s.name + " has no harness: it links no account, and " + tablePath +
                            " has no `ai " + s.name + "` line.",
                            "Link an account to " + s.name + " in ais.json (its \"accounts\" and \"default\"; the "
                            "account's provider is the harness it runs) and run `nexus-server config reload`.");
        }
        return notReady("driver", s.name + " runs " + s.harness + ", and " + tablePath + " has no `driver " +
                        s.harness + "` line.",
                        "Add a line `driver " + s.harness + " <program> [<argument>...]` to " + tablePath +
                        " (drivers/claude/drivers.example has each harness's line); it is read at each prompt.");
    }
    if (!s.helperRefused.empty()) {
        return notReady("helper", s.name + "'s account " + s.account + " signs in with a verified Claude login, and "
                        "the credential helper its check runs was refused: " + s.helperRefused + ".",
                        "Place that build again (`nexus builds place`), then install it again; until then " + s.name +
                        " is not checked without its verified login.");
    }
    if (s.takesAccount && s.account.empty()) {
        return notReady("account", s.name + " has no account, and its " + s.harness + " driver needs one.",
                        "Link a " + s.harness + " account to " + s.name + " in ais.json (its \"accounts\" and "
                        "\"default\") and run `nexus-server config reload`; then sign it in from " + s.name +
                        "'s tab.");
    }
    if (const int e = findProgram(s.command.front(), files); e != 0) {
        return notReady("driver", s.name + "'s driver program " + s.command.front() + " cannot be run (" +
                        std::strerror(e) + ").",
                        "Correct the `driver " + s.harness + "` line in " + tablePath + ", or install the driver "
                        "there; the file is read at each prompt.");
    }
    if (const std::string binary = after(s.command, "--binary"); !binary.empty()) {
        if (const int e = files.executable(binary); e != 0) {
            return notReady("harness", s.name + "'s harness, " + s.harness + ", is not at " + binary + " (" +
                            std::strerror(e) + ").",
                            "Install " + s.harness + " there, or correct `--binary` in the `driver " + s.harness +
                            "` line of " + tablePath + ".");
        }
    }
    if (s.cwd.empty() || s.cwd[0] != '/') {
        return notReady("cwd", s.name + " has no directory to work in.",
                        "Give " + s.name + " an instance in ais.json with \"dir\": \"" + defaultHome(home, s.name) +
                        "\" and run `nexus-server config reload`.");
    }
    if (const std::string refused = policy::workDirRefusal(probeArgv(s), home); !refused.empty()) {
        return notReady("cwd", s.name + " cannot start: " + refused + ".",
                        "Give " + s.name + " a directory of its own: an instance in ais.json with \"dir\": \"" +
                        defaultHome(home, s.name) + "\" (nexus-server makes it), then `nexus-server config reload`.");
    }
    // Its directory is the directory itself, as the start requires (policy::grantRootsRefusal; Drivers::carryOut).
    if (const std::string refused = s.here ? policy::grantRootsRefusal(probeArgv(s), ::getuid()) : std::string(); !refused.empty()) {
        return notReady("cwd", s.name + " cannot start: " + refused + ".",
                        "Put the directory itself at that name (no link at it or in its path), owned by the person "
                        "nexus runs as, or correct it in ais.json, then `nexus-server config reload`.");
    }
    if (s.limited && (s.cwd == "/" || s.cwd == home || under(home + "/.nexus", s.cwd) || under(s.cwd, home + "/.nexus") ||
                      under(s.cwd, home + "/.ssh"))) {
        return notReady("cwd", s.name + " is limited to its directory, and its directory is " + s.cwd + ", where a "
                        "limited AI may not work (the home directory, the root, or a place that holds nexus's or "
                        "ssh's files).",
                        "Give " + s.name + " a directory of its own: an instance in ais.json with \"dir\": \"" +
                        defaultHome(home, s.name) + "\" (nexus-server makes it), then `nexus-server config reload`.");
    }
    // Nothing in a place macOS privacy guards is opened before the server's grant is there (ai_health.h before).
    if (files.mac()) {
        for (const std::string& dir : guardedDirs(s)) {
            if (const Place p = files.place(dir); p != Place::Ordinary && files.privacy(dir, p) != Grant::Granted)
                return unreadable(s, "cwd", dir, EPERM, files, home, serverPath, false);
        }
    }
    if (const int e = files.listable(s.cwd); e != 0) {
        return unreadable(s, "cwd", s.cwd, e, files, home, serverPath);
    }
    // Out of credits until the reset time its harness gave (the credits book): said as that, with the time, before a
    // sign-in. It is no break (Glenn, 2026-11-30: "No cursor is fine"), so ready, with the reason; its driver is not
    // started to check it (nothing the person did not ask for goes to the account before then: OutOfCredits.tla Held),
    // and a start refused for auth while it is out is no proof of a lost login (Studio, 2026-12-03: emma's account,
    // out until 2026-12-08, read as signed out after a restart whose first start found no network).
    if (s.takesAccount && s.outUntil != 0) {
        return Verdict{Readiness::Ready, line(s.name + "'s account " + s.account + " is out of credits until " +
                                              creditsTime(s.outUntil) + "."),
                       line("Nothing to fix: nexus sends it nothing but your own prompt until then, and its credits "
                            "come back on their own; or switch " + s.name + " to another of its accounts."),
                       "credits"};
    }
    // Its harness could not reach its provider on its last turn (Studio, 2026-12-03, at boot: no DNS yet): the login
    // could not be checked, and is kept. Said as that, never as a sign-in; its turn is retried by the server's
    // recoveries, and a turn that goes well clears it.
    if (s.takesAccount && !s.unreachable.empty()) {
        return notReady("network", s.name + " can't reach its provider, so " + s.name + "'s account " + s.account +
                        " could not be checked; its login is kept: " + s.unreachable,
                        "Nothing to do: nexus tries again by itself once the network is back.");
    }
    // Last: signing in is done in the AI's own tab, which then works only if nothing above stands in the way.
    if (s.takesAccount && !s.accountSignedIn) {
        return notReady("account", s.name + "'s account " + s.account + " is not signed in.", signInFix(s));
    }
    return std::nullopt;
}

std::vector<std::string> probeArgv(const Subject& s, bool deep) {
    std::vector<std::string> argv = s.command;
    argv.insert(argv.end(), {"--cwd", s.cwd});
    if (s.limited) {
        argv.insert(argv.end(), {"--limit", "cwd"});
        for (const std::string& d : s.keepsOut) argv.insert(argv.end(), {"--keep-out", d});
        for (const std::string& d : s.reads) argv.insert(argv.end(), {"--read-dir", d});
    } else if (s.admin) {
        argv.push_back("--no-sandbox");
    }
    argv.push_back("--check");
    if (deep && kProviderCheckHarnesses.contains(s.harness)) argv.push_back("--check-provider");
    return argv;
}

Verdict judge(const Subject& s, const ProbeResult& r, FileLook& files, const std::string& home,
              const std::string& serverPath) {
    if (!r.spawnError.empty()) {
        return notReady("driver", s.name + "'s driver could not be started: " + r.spawnError + ".",
                        "Correct the `driver " + s.harness + "` line in the drivers file, or install the driver there.");
    }
    std::optional<driver::Hello> hello;
    std::optional<driver::Error> error;
    bool ready = false;
    for (const std::string& text : r.lines) {
        const auto decoded = driver::decodeDriverMessage(text);
        if (!decoded.message) continue;
        if (const auto* h = std::get_if<driver::Hello>(&*decoded.message); h != nullptr && !hello) {
            hello = *h;
        } else if (const auto* e = std::get_if<driver::Error>(&*decoded.message); e != nullptr && !error) {
            error = *e;
        } else if (const auto* u = std::get_if<driver::Unknown>(&*decoded.message);
                   u != nullptr && u->kind == driver::kReadyKind) {
            ready = true;
        }
    }
    const bool checks = hello && has(hello->features, driver::kFeatureCheck);
    if (error) {
        const driver::Error& e = *error;
        // A driver from before --check refuses the argument it does not know: that says nothing of the AI. Its AI
        // launcher's own refusals (the AI's definition, its home) and a missing login still do.
        const bool launcher = e.cause.rfind("nexus driver policy:", 0) == 0;
        if (!checks && !launcher && e.code != driver::ErrorCode::NoCredential) {
            return Verdict{Readiness::Unknown, line(s.name + "'s driver is older than this nexus-server's start "
                           "check, so whether " + s.name + " can start is known only at its first prompt."),
                           line("Point the `driver " + s.harness + "` line of the drivers file at the drivers of this "
                                "nexus-server's build (~/.nexus/server/current/drivers)."), "driver"};
        }
        // A step of the check that ran out of time (`errno` ETIMEDOUT: a harness or the credential broker past the
        // driver's deadline) found nothing wrong: it was only slow. A timeout is not a failure (Glenn, 2026-12-04), so
        // it never shows the AI broken: unknown, with what was slow, and checked again by itself; a start that
        // really fails says so in its own session. (Studio, 2026-12-12, load average over 100: nexus-claude-auth took
        // 26 s and exited 0, and every idle tab of rowan's went red on "did not finish within 10 seconds".)
        if (e.errnoName == "ETIMEDOUT") return timedOut(s, e.check.empty() ? "driver" : e.check, e.cause);
        // The provider could not be reached to check the login (the drivers' reach.py): no lost login, and never told
        // as one. Not ready while it lasts; the check runs again by itself (ReadinessBook recheck), deep, since it
        // stopped short of the provider's answer.
        if (e.code == driver::ErrorCode::Unreachable) {
            return notReady("network", s.name + " can't reach its provider, so " + s.name + "'s account " +
                            (s.account.empty() ? std::string("(none)") : s.account) + " could not be checked; its login "
                            "is kept: " + e.cause, "Nothing to do: the check runs again by itself once the network "
                            "is back.");
        }
        if (e.code == driver::ErrorCode::NoCredential || e.check == "account") {
            return notReady("account", s.name + "'s account " + (s.account.empty() ? std::string("(none)") : s.account) +
                            " has no usable login: " + e.cause, signInFix(s));
        }
        if ((e.check == "home" || e.check == "cwd") && !e.path.empty() && errnoOf(e.errnoName) != 0) {
            return unreadable(s, e.check, e.path, errnoOf(e.errnoName), files, home, serverPath);
        }
        if (e.check == "limit") {
            return notReady("limit", s.name + " is limited to its directory, and its " + s.harness + " driver cannot "
                            "keep it there on this machine: " + e.cause, limitFix(s));
        }
        if (e.check == "session") {
            return notReady("session", s.name + " cannot start a conversation: " + e.cause,
                            e.fix.empty() ? "Correct what the reason names; the check runs again by itself." : e.fix);
        }
        if (e.check == "commit") {
            return notReady("commit", s.name + " cannot commit in its own home: " + e.cause,
                            e.fix.empty() ? "Install the drivers of this nexus-server's build "
                            "(~/.nexus/server/current/drivers)." : e.fix);
        }
        if (e.check == "harness") {
            return notReady("harness", s.name + "'s harness, " + s.harness + ", does not start: " + e.cause,
                            e.fix.empty() ? "Reinstall " + s.harness + ", or correct `--binary` in the `driver " +
                            s.harness + "` line of the drivers file." : e.fix);
        }
        return notReady(e.check.empty() ? "driver" : e.check, s.name + "'s driver refused to start: " + e.cause,
                        e.fix.empty() ? "Correct what the reason names, and the check runs again by itself." : e.fix);
    }
    if (!hello) {
        if (r.timedOut) {
            return timedOut(s, "driver", s.name + "'s driver said nothing within " + std::to_string(kProbeMs / 1000) +
                            " s of its start");
        }
        return notReady("driver", s.name + "'s driver ended " + howEnded(r.status) + " before its hello.",
                        "See ~/.nexus/server/server.log for what it wrote; correct the `driver " + s.harness +
                        "` line of the drivers file, or install the driver again.");
    }
    if (hello->protocol != driver::kProtocolVersion) {
        return notReady("driver", s.name + "'s driver speaks protocol " + std::to_string(hello->protocol) +
                        ", and this nexus-server speaks " + std::to_string(driver::kProtocolVersion) + ".",
                        "Install the drivers of this nexus-server's build (~/.nexus/server/current/drivers).");
    }
    if (s.limited && !has(hello->features, "limit")) {
        return notReady("limit", s.name + " is limited to its directory, and its " + s.harness + " driver does not "
                        "say it can keep it there on this machine (its hello lists no \"limit\").", limitFix(s));
    }
    if (ready) return Verdict{Readiness::Ready, {}, {}, {}};
    if (!checks) {
        return Verdict{Readiness::Unknown, line(s.name + "'s driver is older than this nexus-server's start check, "
                       "so whether " + s.name + " can start is known only at its first prompt."),
                       line("Point the `driver " + s.harness + "` line of the drivers file at the drivers of this "
                            "nexus-server's build (~/.nexus/server/current/drivers)."), "driver"};
    }
    if (r.timedOut) {
        return timedOut(s, "harness", s.name + "'s driver did not finish its start check within " +
                        std::to_string(kProbeMs / 1000) + " s: its harness, " + s.harness + ", is slow to start");
    }
    return notReady("driver", s.name + "'s driver ended " + howEnded(r.status) + " without saying it can start.",
                    "See ~/.nexus/server/server.log for what it wrote; install the driver again.");
}

// ---- The probes ----

// ---- The looks before a start ----

namespace {

class LookThreads final : public LookHost {
public:
    bool run(std::function<void()> work, std::string* why) override {
        // The server's signals stay its loop's: the thread takes none, so one always wakes the poll.
        sigset_t all, before;
        sigfillset(&all);
        ::pthread_sigmask(SIG_SETMASK, &all, &before);
        bool started = true;
        try {
            std::thread(std::move(work)).detach();
        } catch (const std::system_error& e) {
            *why = e.what();
            started = false;
        }
        ::pthread_sigmask(SIG_SETMASK, &before, nullptr);
        return started;
    }
};

Verdict lookTimedOut(const Subject& s, std::string what) {
    if (!s.oldHomes.empty()) what += " (or one of its old homes did not)";     // the same look reads them
    Verdict v = timedOut(s, "cwd", what);
    v.fix = line("If a permission dialog is open on this machine's screen, answer it: macOS holds every access to a "
                 "volume while one waits. The check runs again by itself once the directory answers, and a start that "
                 "fails says so in its session.");
    return v;
}

} // namespace

LookHost& lookThreads() {
    static LookThreads threads;
    return threads;
}

void Looks::start(const Ticket& ticket, const Subject& subject, Look look, Millis now) {
    if (fault != Fault::Pile) {
        for (Out& o : out_) {
            if (o.ticket.ai != ticket.ai || o.subject.cwd != subject.cwd) continue;
            // Still held, or its AI was taken out and put back while it ran: what it finds is not this check's.
            o.stuck = true;
            early_.push_back(Done{ticket, subject, lookTimedOut(subject, "a look at " + subject.name + "'s directory " +
                                                                subject.cwd + " is still waiting for it to open"), true});
            return;
        }
    }
    auto slot = std::make_shared<Slot>();
    slot->subject = subject;
    std::string why;
    if (!host_.run([slot, look = std::move(look)] {
            slot->verdict = look(slot->subject);
            slot->done.store(true, std::memory_order_release);
        }, &why)) {
        early_.push_back(Done{ticket, subject, timedOut(subject, "cwd", "no thread could be started for it: " + why),
                              true});
        return;
    }
    out_.push_back(Out{ticket, subject, std::move(slot), now + deadline_, false});
}

std::size_t Looks::waiting() const {
    return early_.size() + static_cast<std::size_t>(std::count_if(out_.begin(), out_.end(),
                                                                  [](const Out& o) { return !o.stuck; }));
}

Looks::At Looks::at(const std::string& ai, const std::string& dir) const {
    for (const Out& o : out_)
        if (o.ticket.ai == ai && o.subject.cwd == dir) return o.stuck ? At::Stuck : At::Waiting;
    return At::None;
}

int Looks::waitMs(Millis now) const {
    if (!early_.empty()) return 0;
    int wait = -1;
    for (const Out& o : out_) {
        // A look that ended is collected within 20 ms, and one held, four times a second.
        const int ms = o.stuck ? 250 : o.deadline > now ? static_cast<int>(std::min<Millis>(o.deadline - now, 20)) : 0;
        wait = wait < 0 ? ms : std::min(wait, ms);
    }
    return wait;
}

Looks::Served Looks::serve(Millis now) {
    Served served;
    served.done = std::move(early_);
    early_.clear();
    for (auto it = out_.begin(); it != out_.end();) {
        Out& o = *it;
        if (o.slot->done.load(std::memory_order_acquire)) {
            if (!o.stuck) {
                served.done.push_back(Done{o.ticket, std::move(o.slot->subject), std::move(o.slot->verdict), false});
            } else if (fault != Fault::Silent) {
                served.back.push_back(o.ticket.ai);
            }
            it = out_.erase(it);
            continue;
        }
        if (!o.stuck && now >= o.deadline && fault != Fault::Wait) {
            o.stuck = true;
            served.done.push_back(Done{o.ticket, o.subject, lookTimedOut(o.subject, o.subject.name + "'s directory " +
                o.subject.cwd + " did not open within " + std::to_string(deadline_ / 1000) + " s"), true});
        }
        ++it;
    }
    return served;
}

Probes::~Probes() {
    for (Running& p : running_) {
        host_.killGroup(p.pid, SIGKILL);
        if (p.out >= 0) host_.close(p.out);
        int status = 0;
        for (int i = 0; i < 100 && !host_.reaped(p.pid, &status); ++i) {
            ::usleep(1000);
        }
    }
}

void Probes::start(const Ticket& ticket, const std::vector<std::string>& argv, Millis now) {
    Running p;
    p.ticket = ticket;
    std::string why;
    p.pid = host_.spawn(argv, &p.out, &why);
    if (p.pid < 0) {
        Done d{ticket, {}};
        d.result.spawnError = why.empty() ? std::string("it could not be started") : why;
        early_.push_back(std::move(d));
        return;
    }
    p.deadline = now + deadline_;
    running_.push_back(std::move(p));
}

std::vector<pollfd> Probes::fds() const {
    std::vector<pollfd> out;
    for (const Running& p : running_)
        if (p.out >= 0 && !p.eof) out.push_back(pollfd{p.out, POLLIN, 0});
    return out;
}

int Probes::waitMs(Millis now) const {
    if (!early_.empty()) return 0;
    int wait = -1;
    for (const Running& p : running_) {
        // An exit is collected within a tenth of a second even when nothing more is written.
        int ms = 100;
        if (!p.killed && p.deadline > now) ms = static_cast<int>(std::min<Millis>(p.deadline - now, 100));
        if (!p.killed && p.deadline <= now) ms = 0;
        wait = wait < 0 ? ms : std::min(wait, ms);
    }
    return wait;
}

std::vector<Probes::Done> Probes::serve(Millis now) {
    std::vector<Done> done = std::move(early_);
    early_.clear();
    for (auto it = running_.begin(); it != running_.end();) {
        Running& p = *it;
        char buf[4096];
        while (p.out >= 0 && !p.eof) {
            int err = 0;
            const ssize_t n = host_.read(p.out, buf, sizeof buf, &err);
            if (n > 0) {
                const std::size_t room = kProbeOutputBytes > p.bytes.size() ? kProbeOutputBytes - p.bytes.size() : 0;
                p.bytes.append(buf, std::min<std::size_t>(room, static_cast<std::size_t>(n)));
                continue;
            }
            if (n == 0 || (err != EAGAIN && err != EWOULDBLOCK && err != EINTR)) {
                p.eof = true;
                host_.close(p.out);
                p.out = -1;
            }
            break;
        }
        if (!p.killed && now >= p.deadline) {
            p.timedOut = true;
            p.killed = true;
            host_.killGroup(p.pid, SIGKILL);
        }
        int status = 0;
        if (host_.reaped(p.pid, &status)) {
            // What it wrote before it ended is still in the pipe: read once more.
            while (p.out >= 0) {
                int err = 0;
                const ssize_t n = host_.read(p.out, buf, sizeof buf, &err);
                if (n > 0) {
                    const std::size_t room = kProbeOutputBytes > p.bytes.size() ? kProbeOutputBytes - p.bytes.size() : 0;
                    p.bytes.append(buf, std::min<std::size_t>(room, static_cast<std::size_t>(n)));
                    continue;
                }
                host_.close(p.out);
                p.out = -1;
            }
            if (p.killed) host_.killGroup(p.pid, SIGKILL);   // what it started, still in its group
            Done d{p.ticket, {}};
            d.result.timedOut = p.timedOut;
            d.result.exited = !p.timedOut;
            d.result.status = status;
            std::istringstream lines(p.bytes);
            for (std::string l; std::getline(lines, l);) {
                if (!l.empty() && l.back() == '\r') l.pop_back();
                d.result.lines.push_back(std::move(l));
            }
            done.push_back(std::move(d));
            it = running_.erase(it);
            continue;
        }
        ++it;
    }
    return done;
}

// ---- The table ----

std::string stateWord(Readiness r) {
    switch (r) {
        case Readiness::Ready: return "ready";
        case Readiness::NotReady: return "not ready";
        case Readiness::Checking: return "checking";
        case Readiness::Unknown: break;
    }
    return "unknown";
}

std::string table(const std::vector<Row>& rows) {
    std::size_t nameW = 2, harnessW = 7, stateW = 5;
    for (const Row& r : rows) {
        nameW = std::max(nameW, r.name.size());
        harnessW = std::max(harnessW, r.harness.size());
        stateW = std::max(stateW, r.state.size());
    }
    auto pad = [](const std::string& s, std::size_t w) { return s + std::string(w > s.size() ? w - s.size() : 0, ' '); };
    std::string out = pad("AI", nameW) + "  " + pad("harness", harnessW) + "  " + pad("state", stateW) + "  why / fix\n";
    for (const Row& r : rows) {
        out += pad(r.name, nameW) + "  " + pad(r.harness.empty() ? "-" : r.harness, harnessW) + "  " +
            pad(r.state, stateW);
        if (!r.reason.empty()) out += "  " + r.reason;
        out += "\n";
        if (!r.fix.empty()) out += std::string(nameW + harnessW + stateW + 6, ' ') + "fix: " + r.fix + "\n";
    }
    return out;
}

std::string rowsText(const std::vector<Row>& rows, bool settled) {
    auto field = [](std::string s) {
        for (char& c : s)
            if (c == '\t' || c == '\n' || c == '\r') c = ' ';
        return s;
    };
    std::string out = settled ? "OK settled\n" : "OK checking\n";
    for (const Row& r : rows) {
        out += "ai\t" + field(r.name) + "\t" + field(r.harness) + "\t" + field(r.state) + "\t" + field(r.check) + "\t" +
            field(r.reason) + "\t" + field(r.fix) + "\n";
    }
    return out + "END\n";
}

bool parseRows(const std::string& text, std::vector<Row>* rows, bool* settled) {
    std::istringstream in(text);
    std::string first;
    if (!std::getline(in, first) || (first != "OK settled" && first != "OK checking")) return false;
    *settled = first == "OK settled";
    rows->clear();
    for (std::string l; std::getline(in, l);) {
        if (l == "END") return true;
        std::vector<std::string> f;
        std::size_t at = 0;
        while (true) {
            const std::size_t tab = l.find('\t', at);
            f.push_back(l.substr(at, tab == std::string::npos ? std::string::npos : tab - at));
            if (tab == std::string::npos) break;
            at = tab + 1;
        }
        if (f.size() != 7 || f[0] != "ai") return false;
        rows->push_back(Row{f[1], f[2], f[3], f[5], f[6], f[4]});
    }
    return false;
}

bool accountSignedIn(const accounts::Account& a, const std::string& home, const std::string& logins,
                     std::uint64_t wallMs) {
    if (a.requiresVerifiedEmail()) return hasVerifiedClaude(logins + "/" + a.name, a.email);
    if (sync::enrollsByHelper(a.provider)) return hasEnrollment(home, a.provider, a.name);
    const std::string file = sync::loginFile(a.provider);
    return !file.empty() && loginLive(a.provider, inspectLogin(logins + "/" + a.name + "/" + file), wallMs);
}

} // namespace nexus::server::health
