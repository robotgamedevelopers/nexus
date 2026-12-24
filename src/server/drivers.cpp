#include "server/drivers.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif
#include <unistd.h>

#include <algorithm>
#include <charconv>
#include <climits>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <filesystem>

#include "pr/json.h"
#include <memory>
#include <sstream>
#include <type_traits>
#include <variant>

#include "server/ai_health.h"
#include "server/driver_messages.h"
#include "sync/bus_peer.h"
#include "sync/client.h"
#include "sync/notes.h"
#include "server/home.h"
#include "server/one_home.h"
#include "sync/bus_envelope.h"
#include "policy/host.h"

extern char** environ;

namespace nexus::server {

namespace {

// posix_spawn's way to start a child with no descriptor of ours but the ones its file actions name: on macOS the flag
// POSIX_SPAWN_CLOEXEC_DEFAULT (and addinherit_np for one to keep as it is); on Linux, glibc's addclosefrom_np(3) after
// the other file actions, which leaves 0 to 2 as they are.
// How long a due wake refused for a cause that may pass waits before it is tried again (Drivers::serveWakes).
constexpr std::uint64_t kWakeRetryMs = 60'000;

#if defined(__APPLE__)
constexpr short kSpawnCloseOthers = POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
constexpr short kSpawnCloseOthers = 0;
#endif
// The descriptor a driver holds its build on (Options::buildHold).
constexpr int kDriverBuildHoldFd = 3;

sync::EntryRef entry(EntryKind kind, std::string text, bool continues = false) {
    return std::make_shared<const sync::SessionEntry>(sync::SessionEntry{kind, std::move(text), true, 0, 0, false, continues});
}

// How a process ended, as a notice says it after "ada's driver ".
std::string howEnded(int status) {
    if (WIFEXITED(status)) {
        return "exited with status " + std::to_string(WEXITSTATUS(status));
    }
    if (WIFSIGNALED(status)) {
        const char* name = strsignal(WTERMSIG(status));
        return "was ended by signal " + std::to_string(WTERMSIG(status)) + (name != nullptr ? std::string(" (") +
            name + ")" : std::string());
    }
    return "ended (wait status " + std::to_string(status) + ")";
}

// One output after another, as one: the effects and commands in order, the latest of the rest.
void append(Output& into, Output from) {
    for (Effect& e : from.effects) {
        into.effects.push_back(std::move(e));
    }
    into.durable = into.durable || from.durable;
    for (Command& c : from.commands) {
        into.commands.push_back(std::move(c));
    }
    if (from.credential) {
        into.credential = std::move(from.credential);
    }
    if (from.sessionCostUsd) {
        into.sessionCostUsd = from.sessionCostUsd;
    }
    if (from.signedIn) {
        into.signedIn = from.signedIn;
        into.account = from.account;
    }
    for (const auto& [minutes, used] : from.quota) {
        into.quota[minutes] = used;
        into.account = from.account;
    }
    if (from.usageLimit) {
        into.usageLimit = true;
        into.account = from.account;
        if (from.limitResetAt != 0) into.limitResetAt = from.limitResetAt;
        if (into.answeredOn == from.account) into.answeredOn.reset();
    } else if (from.answeredOn) {
        if (into.account.empty() || into.account == *from.answeredOn) {
            into.usageLimit = false;
            into.limitResetAt = 0;
        }
        into.answeredOn = from.answeredOn;
    }
    for (auto& g : from.goals) into.goals.push_back(std::move(g));
    if (from.harnessName) into.harnessName = std::move(from.harnessName);
    into.staleRetired = into.staleRetired || from.staleRetired;
    for (std::string& note : from.notes) {
        into.notes.push_back(std::move(note));
    }
    into.taken += from.taken;
    // What was written to the driver: the hub's delivered marks and the open turn's messages (Drivers::changes) follow
    // it, merged or not.
    for (std::string& text : from.busWritten) into.busWritten.push_back(std::move(text));
    for (std::string& id : from.busIds) into.busIds.push_back(std::move(id));
    if (from.friendNotesAt) into.friendNotesAt = from.friendNotesAt;
}

// The temporary directories a process wall writes (Glenn, 2026-11-30: "and tmp dirs"): TMPDIR as given and resolved,
// the login's own temporary directory (macOS: /private/var/folders/<a>/<b>, TMPDIR's parent), /tmp and /private/tmp.
std::vector<std::string> wallTemp(const char* tmpdir) {
    std::vector<std::string> out;
    auto add = [&](std::string p) {
        while (p.size() > 1 && p.back() == '/') p.pop_back();
        if (!p.empty() && std::find(out.begin(), out.end(), p) == out.end()) out.push_back(std::move(p));
    };
    if (tmpdir != nullptr && tmpdir[0] == '/') {
        std::string given(tmpdir);
        add(given);
        std::error_code ec;
        const auto real = std::filesystem::canonical(given, ec);
        if (!ec) {
            add(real.string());
            // /private/var/folders/<a>/<b>/T: the login's directory is its parent.
            const auto parent = real.parent_path().string();
            if (parent.rfind("/private/var/folders/", 0) == 0 && real.filename() == "T") add(parent);
        }
    }
    add("/tmp");
    add("/private/tmp");
    return out;
}

// The temporary directory of its own for the AI working in `cwd` (policy::aiTemp), inside this server's TMPDIR as the
// file system resolves it (or /tmp): made private to this login if it is not there, and refused (empty, with `why`
// naming it and the reason) unless it is a directory of ours, not a link, that no one else can enter. Its name is its
// own real path by how it is made: the root resolved, and one name under it that is no link.
std::string ownTemp(const std::string& cwd, std::string* why) {
    std::string unused;
    std::string& reason = why != nullptr ? *why : unused;
    reason.clear();
    const char* given = std::getenv("TMPDIR");
    const std::string from = given != nullptr && given[0] == '/' ? given : "/tmp";
    std::error_code ec;
    const auto root = std::filesystem::canonical(from, ec);
    if (ec) {
        reason = "the temporary directory the server would make it in, " + from + ", does not resolve (" + ec.message() + ")";
        return {};
    }
    const std::string dir = policy::aiTemp(root.string(), cwd);
    if (dir.empty()) {
        reason = "it has no directory of its own to name one after";
        return {};
    }
    if (::mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        reason = dir + " could not be made (" + std::strerror(errno) + ")";
        return {};
    }
    struct stat st {};
    if (::lstat(dir.c_str(), &st) != 0) reason = dir + " cannot be looked at (" + std::strerror(errno) + ")";
    else if (S_ISLNK(st.st_mode)) reason = dir + " is a symbolic link";
    else if (!S_ISDIR(st.st_mode)) reason = dir + " is not a directory";
    else if (st.st_uid != ::getuid())
        reason = dir + " belongs to another user (uid " + std::to_string(st.st_uid) + "), not the person nexus runs as";
    else if ((st.st_mode & 022) != 0)
        // Others could write in it, so what is in it may not be the AI's: refused, for the person to remove.
        reason = dir + " can be written by other users";
    else if ((st.st_mode & 077) != 0) {
        // Ours and a directory, others only able to read or enter it (a chmod, a copy kept with its mode): made private
        // again, through the directory itself (opened with no link followed, and the one just looked at), never by its
        // name. v1.0.80 took such a directory for none and started the AI without one; a start now needs it, so it is
        // not left refusing every start until a person changes its mode.
        const int fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        struct stat at {};
        if (fd < 0 || ::fstat(fd, &at) != 0 || at.st_dev != st.st_dev || at.st_ino != st.st_ino || ::fchmod(fd, 0700) != 0)
            reason = dir + " can be entered by other users, and could not be made private again";
        if (fd >= 0) ::close(fd);
    }
    if (!reason.empty()) return {};
    return dir;
}

// Starts `argv` with its standard input and output on pipes (ours non-blocking), its standard error this process's,
// in a process group of its own, with default signal handling and no other descriptor of ours. Returns the pid, or -1
// with why. `env` (NAME=VALUE) goes over this process's environment.
pid_t spawnDriver(const std::vector<std::string>& argv, const std::vector<std::string>& env, int* in, int* out,
    std::string* why, int hold = -1) {
    if (argv.empty()) {
        *why = "no program is configured";
        return -1;
    }
    int toChild[2] = {-1, -1};
    int fromChild[2] = {-1, -1};
    if (::pipe(toChild) != 0 || ::pipe(fromChild) != 0) {
        *why = std::string("cannot make its pipes: ") + std::strerror(errno);
        for (int fd : {toChild[0], toChild[1], fromChild[0], fromChild[1]}) {
            if (fd >= 0) {
                ::close(fd);
            }
        }
        return -1;
    }
    for (int fd : {toChild[0], toChild[1], fromChild[0], fromChild[1]}) {
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, toChild[0], 0);
    posix_spawn_file_actions_adddup2(&files, fromChild[1], 1);
    // The build's hold, as descriptor 3 (a dup shares the lock): held by the driver for as long as it lives. A hold
    // that is descriptor 3 already is inherited as it is: on macOS a dup2 of a descriptor onto itself is no file action
    // POSIX_SPAWN_CLOEXEC_DEFAULT counts, so its close-on-exec would close it (glibc's clears the flag instead).
#if defined(__APPLE__)
    if (hold == kDriverBuildHoldFd) posix_spawn_file_actions_addinherit_np(&files, hold);
    else if (hold >= 0) posix_spawn_file_actions_adddup2(&files, hold, kDriverBuildHoldFd);
    posix_spawn_file_actions_addinherit_np(&files, 2);
#else
    if (hold >= 0) posix_spawn_file_actions_adddup2(&files, hold, kDriverBuildHoldFd);
    posix_spawn_file_actions_addclosefrom_np(&files, hold >= 0 ? kDriverBuildHoldFd + 1 : 3);
#endif
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK |
        kSpawnCloseOthers);
    posix_spawnattr_setpgroup(&attr, 0);
    sigset_t defaults;
    sigemptyset(&defaults);
    for (int s : {SIGPIPE, SIGTERM, SIGINT, SIGHUP, SIGCHLD}) {
        sigaddset(&defaults, s);
    }
    posix_spawnattr_setsigdefault(&attr, &defaults);
    sigset_t none;
    sigemptyset(&none);
    posix_spawnattr_setsigmask(&attr, &none);
    std::vector<std::string> args = argv;
    std::vector<char*> raw;
    for (std::string& a : args) {
        raw.push_back(a.data());
    }
    raw.push_back(nullptr);
    // This process's environment, each NAME in `env` replaced by its NAME=VALUE there.
    std::vector<std::string> vars = env;
    for (char** e = environ; e != nullptr && *e != nullptr; ++e) {
        const std::string_view kv(*e);
        const auto name = kv.substr(0, kv.find('=') + 1);
        if (std::none_of(env.begin(), env.end(), [&](const std::string& v) { return v.compare(0, name.size(), name) == 0; }))
            vars.emplace_back(kv);
    }
    std::vector<char*> envp;
    for (std::string& v : vars) envp.push_back(v.data());
    envp.push_back(nullptr);
    pid_t pid = -1;
    const int rc = posix_spawnp(&pid, raw[0], &files, &attr, raw.data(), envp.data());
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    ::close(toChild[0]);
    ::close(fromChild[1]);
    if (rc != 0) {
        ::close(toChild[1]);
        ::close(fromChild[0]);
        *why = "`" + argv[0] + "`: " + std::strerror(rc);
        return -1;
    }
    ::fcntl(toChild[1], F_SETFL, O_NONBLOCK);
    ::fcntl(fromChild[0], F_SETFL, O_NONBLOCK);
    *in = toChild[1];
    *out = fromChild[0];
    return pid;
}

// The most of the conversation a summary carries. A judgement, not measured: enough of its recent turns to pick up
// from, far within the protocol's line limit with the hub's longest prompt after it.
constexpr std::size_t kSummaryBytes = 16 * 1024;

// The end of `text` that fits in `bytes`, cut at a UTF-8 character's start.
std::string tailOf(const std::string& text, std::size_t bytes) {
    if (text.size() <= bytes) {
        return text;
    }
    std::size_t from = text.size() - bytes;
    while (from < text.size() && (static_cast<unsigned char>(text[from]) & 0xC0) == 0x80) {
        ++from;
    }
    return text.substr(from);
}

// What goes before the prompt of a driver started afresh on another account or in another directory: the conversation's newest entries,
// oldest first, within kSummaryBytes, each said whose it is, its lines indented under that (sync::summaryLines). Only
// the turns before `prompt`: the transcript already ends with it (the person's entry, shown when it left the queue,
// and what followed it), and the send carries it after.
std::string summaryOf(const std::string& aiName, const sync::StoredSession& session,
                      const std::string& prompt, const std::vector<std::string>* waiting = nullptr) {
    const auto& transcript = session.transcript;
    using Position = std::vector<sync::EntryRef>::const_reverse_iterator;
    const auto submitted = [&](Position pos) -> const std::string* {
        const auto& entry = **pos;
        if (entry.kind == EntryKind::Person) return &entry.text;
        if (entry.kind != EntryKind::Bus) return nullptr;
        const auto index = static_cast<std::size_t>(pos.base() - transcript.begin() - 1);
        const auto bus = session.busPrompts.find(index);
        return bus == session.busPrompts.end() ? nullptr : &bus->second;
    };
    const auto matches = [&](Position pos, const std::string& text) {
        const auto* input = submitted(pos);
        return input && *input == text;
    };
    bool busRequest = false;
    auto before = transcript.rbegin();
    if (waiting == nullptr) {
        while (before != transcript.rend() && !matches(before, prompt)) {
            ++before;
        }
        if (before == transcript.rend()) {
            before = transcript.rbegin();
        } else {
            busRequest = (*before)->kind == EntryKind::Bus;
            ++before;
        }
    }
    std::size_t later = waiting == nullptr ? 0 : waiting->size();
    bool skippedRequest = false;
    std::vector<std::string> parts;
    // Preserve recent tool outcomes even after a large streamed reply consumed the text budget.
    std::size_t toolsLeft = waiting == nullptr ? 0 : kSummaryBytes / 4;
    std::size_t textLeft = kSummaryBytes - toolsLeft;
    for (auto it = before; it != transcript.rend() && (textLeft || toolsLeft); ++it) {
        if (waiting != nullptr) {
            // Later submissions are already visible in the transcript and will get their own turns.
            if (later != 0 && matches(it, (*waiting)[later - 1])) {
                --later;
                continue;
            }
            if (!skippedRequest && matches(it, prompt)) {
                skippedRequest = true;   // the continuation always includes the original request in full
                continue;
            }
            if ((*it)->kind == EntryKind::Notice) {
                continue;
            }
        }
        const char* who = (*it)->kind == EntryKind::Person ? "The person" :
            (*it)->kind == EntryKind::AI ? "You" : (*it)->kind == EntryKind::Tool ? "Tool activity" :
            (*it)->kind == EntryKind::Bus ? "Message bus" : "nexus";
        std::size_t& left = waiting != nullptr && (*it)->kind == EntryKind::Tool ? toolsLeft : textLeft;
        std::string part = std::string(who) + ": ";
        if (left <= part.size() + 1) {
            left = 0;
            continue;
        }
        // The bus envelope holds the subject and attachment path that the small display body may omit.
        const auto* envelope = (*it)->kind == EntryKind::Bus ? submitted(it) : nullptr;
        part += tailOf(sync::summaryLines(envelope ? *envelope : (*it)->text), left - part.size() - 1) + "\n";
        left -= part.size();
        parts.push_back(std::move(part));
    }
    std::string text = "[nexus: this conversation with " + aiName + " continues in a fresh harness session. "
        "Its newest entries so far, oldest first:]\n";
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        text += *it;
    }
    if (waiting != nullptr) return text;
    return text + (busRequest ? "[nexus: the bus message follows.]\n\n" : "[nexus: the person's prompt follows.]\n\n");
}

// This user's processes (server/driver_jobs.h ProcRow): macOS from libproc (proc_listallpids, PROC_PIDTBSDINFO), Linux
// from /proc/<pid>/stat. A process that ends while it is read is left out. Its start time tells a reused pid apart.
std::vector<ProcRow> userProcesses() {
    std::vector<ProcRow> rows;
    const uid_t me = ::getuid();
#if defined(__APPLE__)
    std::vector<pid_t> pids(4096);
    for (;;) {
        const int n = proc_listallpids(pids.data(), static_cast<int>(pids.size() * sizeof(pid_t)));
        if (n < 0) return rows;
        if (static_cast<std::size_t>(n) < pids.size()) {
            pids.resize(static_cast<std::size_t>(n));
            break;
        }
        pids.resize(pids.size() * 2);
    }
    for (pid_t pid : pids) {
        if (pid <= 1) continue;
        struct proc_bsdinfo info{};
        if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof info) != static_cast<int>(sizeof info)) continue;
        if (info.pbi_uid != me) continue;
        rows.push_back(ProcRow{pid, static_cast<pid_t>(info.pbi_ppid), static_cast<pid_t>(info.pbi_pgid),
            info.pbi_start_tvsec * 1'000'000ull + info.pbi_start_tvusec, info.pbi_comm});
    }
#else
    namespace fs = std::filesystem;
    std::error_code ec;
    for (const fs::directory_entry& e : fs::directory_iterator("/proc", ec)) {
        const std::string name = e.path().filename().string();
        if (name.empty() || name.find_first_not_of("0123456789") != std::string::npos) continue;
        struct stat st{};
        if (::stat(e.path().c_str(), &st) != 0 || st.st_uid != me) continue;
        std::ifstream in(e.path() / "stat");
        std::string line;
        if (!std::getline(in, line)) continue;
        // pid (comm) state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime stime cutime cstime
        // priority nice threads itrealvalue starttime: the name may hold spaces and parentheses, so it is read to
        // the last ')'.
        const auto open = line.find('('), close = line.rfind(')');
        if (open == std::string::npos || close == std::string::npos || close < open) continue;
        std::istringstream rest(line.substr(close + 1));
        std::string state;
        long long ppid = 0, pgrp = 0, skip = 0;
        unsigned long long start = 0;
        rest >> state >> ppid >> pgrp;
        for (int i = 0; i < 16 && rest; ++i) rest >> skip;
        rest >> start;
        if (!rest || state == "Z") continue;
        rows.push_back(ProcRow{static_cast<pid_t>(std::stol(name)), static_cast<pid_t>(ppid), static_cast<pid_t>(pgrp),
            start, line.substr(open + 1, close - open - 1)});
    }
#endif
    return rows;
}

class PosixHost : public Drivers::Host {
public:
    int hold = -1;  // Options::buildHold
    pid_t spawn(const std::vector<std::string>& argv, int* in, int* out, std::string* why) override {
        return spawnDriver(argv, {}, in, out, why, hold);
    }
    pid_t spawn(const std::vector<std::string>& argv, const std::vector<std::string>& env, int* in, int* out,
        std::string* why) override {
        return spawnDriver(argv, env, in, out, why, hold);
    }
    ssize_t write(int fd, const char* data, std::size_t size, int* err) override {
        const ssize_t n = ::write(fd, data, size);
        *err = n < 0 ? errno : 0;
        return n;
    }
    ssize_t read(int fd, char* data, std::size_t size, int* err) override {
        const ssize_t n = ::read(fd, data, size);
        *err = n < 0 ? errno : 0;
        return n;
    }
    void close(int fd) override { ::close(fd); }
    void killGroup(pid_t pid, int sig) override { ::killpg(pid, sig); }
    bool exited(pid_t pid) override {
        siginfo_t info{};
        return ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT) == 0 && info.si_pid == pid;
    }
    std::string reap(pid_t pid) override {
        int status = 0;
        while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        return howEnded(status);
    }
    std::vector<ProcRow> processes() override { return userProcesses(); }
    void killOne(pid_t pid, int sig) override { ::kill(pid, sig); }
};

PosixHost& posixHost() {
    static PosixHost host;
    return host;
}

} // namespace

Drivers::Drivers(const sync::SessionStore& store, Options options)
    : store_(store), options_(std::move(options)), host_(options_.host != nullptr ? options_.host : &posixHost()),
      relay_(options_.home, options_.busRun, options_.busSpawn) {
    if (options_.host == nullptr) posixHost().hold = options_.buildHold;
}

void Drivers::log(sync::SessionId id, const std::string& what) const {
    if (options_.logged) options_.logged("session " + std::to_string(id) + ": " + what);
    if (!options_.quiet) {
        std::fprintf(stderr, "nexus-server: session %llu: %s\n", static_cast<unsigned long long>(id), what.c_str());
    }
}

void Drivers::attach(sync::Hub& hub) {
    hub_ = &hub;
    // A delivery's receipt says DELIVERED only for what the harness took in (Hub::busDelivery; rough edge re-ad3be78a).
    hub.setHeldOf([this](sync::SessionId id) -> std::vector<std::pair<std::string, std::optional<std::uint64_t>>> {
        const auto slot = slots_.find(id);
        if (slot == slots_.end()) return {};
        return slot->second.sup.held(options_.clock());
    });
}

Drivers::~Drivers() {
    if (hub_ != nullptr) hub_->setHeldOf({});
    for (auto& [id, t] : slots_) {
        if (!t.proc) {
            continue;
        }
        if (t.proc->in >= 0) {
            host_->close(t.proc->in);
        }
        if (t.proc->out >= 0) {
            host_->close(t.proc->out);
        }
        // Every process it started goes with it, now: nothing waits for a grace here (models/DriverEnd.tla).
        lookAtTrees(t.proc.get());
        sweeps_.push_back(Sweep{id, planEnd(t.proc->tracked, t.proc->pid), 0, {}, false});
        host_->killGroup(t.proc->pid, SIGKILL);
        host_->reap(t.proc->pid);
    }
    sweep(0, true);
}

void Drivers::lookAtTrees(Process* only) {
    const std::vector<ProcRow> table = host_->processes();
    if (table.empty()) return;
    // Each look keeps what ended on its own of the background jobs it followed, for what endJobs tells the AI.
    const auto look = [&](Process& p) {
        Tracked next = track(p.tracked, table, p.pid);
        for (const ProcRow& r : p.tracked)
            if (r.job && p.finished.size() < kMaxEndedWork &&
                std::none_of(next.begin(), next.end(),
                             [&](const ProcRow& x) { return x.pid == r.pid && x.start == r.start; }))
                p.finished.push_back(r);
        p.tracked = std::move(next);
    };
    if (only != nullptr) {
        look(*only);
        return;
    }
    for (auto& [id, t] : slots_) {
        if (t.proc) look(*t.proc);
    }
}

void Drivers::endTree(sync::SessionId id, Slot& t, Millis now) {
    std::vector<std::string> lines;
    (void)endJobs(id, *t.proc, now, &lines);
    // The AI is told at its next prompt, once, even across a restart (Supervisor::noteEndedWork, durable); the person
    // has nothing to do, and endJobs's log line has it (AGENTS.md "The server writes nothing of its own into a
    // conversation").
    if (!lines.empty()) t.sup.noteEndedWork(std::move(lines));
}

EndPlan Drivers::endJobs(sync::SessionId id, Process& p, Millis now, std::vector<std::string>* lines) {
    lookAtTrees(&p);
    // The harness's background jobs (its shells, monitors and what runs in their groups), nothing else of the tree; never
    // nexus's own program (an install the AI ran) nor what it started (planEnd; models/DriverEnd.tla Spared).
    const EndPlan plan = planEnd(p.tracked, p.pid);
    for (pid_t g : plan.groups) host_->killGroup(g, SIGTERM);
    for (pid_t pid : plan.pids) host_->killOne(pid, SIGTERM);
    log(id, "driver " + std::to_string(p.pid) + " ended: " + (plan.targets.empty() ? std::string("no background job it "
        "started was still running") : describeEnded(plan.targets) + " of its background jobs ended with it (SIGTERM, "
        "then SIGKILL after " + std::to_string(options_.timing.termGrace) + " ms)"));
    const std::string at = sync::utcOf(wallNow());
    if (!plan.targets.empty()) sweeps_.push_back(Sweep{id, plan, now + options_.timing.termGrace, at, false});
    if (lines != nullptr) *lines = endedWorkLines(p.finished, p.tracked, plan, p.pid, at);
    return plan;
}

void Drivers::sweep(Millis now, bool all) {
    if (sweeps_.empty()) return;
    std::vector<ProcRow> table;
    bool read = false;
    std::vector<Sweep> again;
    // What the reads show, applied once the walk over sweeps_ is done (a run may end a driver, which adds a sweep).
    std::vector<std::pair<sync::SessionId, std::vector<std::pair<std::string, std::string>>>> evidence;
    for (auto it = sweeps_.begin(); it != sweeps_.end();) {
        if (!all && now < it->deadline) {
            ++it;
            continue;
        }
        if (!read) {
            table = host_->processes();
            read = true;
        }
        // A read that failed (no rows) is no evidence: nothing is killed on it, and what the AI was told stays
        // "outcome unknown" (endedWorkLines).
        if (table.empty()) {
            if (!all)
                log(it->id, describeEnded(it->plan.targets) + ": the process table could not be read; their outcome "
                    "is unknown");
            it = sweeps_.erase(it);
            continue;
        }
        // What still runs of what the end signalled (by pid and start: the driver is gone, and a pid may name another
        // process now); a group only while a member it hit still runs in it.
        const Tracked left = stillRunning(it->plan.targets, table);
        // Fresh evidence: each target this read shows gone (the same pid and start) ended; the AI is told so, durably,
        // in place of "outcome unknown" (Supervisor::endedWorkSeen). Never on the destructor's last pass.
        if (!all) {
            if (slots_.contains(it->id)) {
                const std::string at = sync::utcOf(wallNow());
                std::vector<std::pair<std::string, std::string>> seen;
                for (const ProcRow& r : it->plan.targets) {
                    const bool running =
                        std::any_of(left.begin(), left.end(), [&](const ProcRow& x) { return x.pid == r.pid; });
                    const std::string key = jobKey(r);
                    if (!running)
                        seen.emplace_back(key, key + ": ended: nexus asked it to stop at " + it->asked + ", and it was "
                                          "gone at " + at);
                    else if (it->killed)
                        seen.emplace_back(key, key + ": unknown: still running at " + at + ", after nexus asked it to "
                                          "stop at " + it->asked + " and then killed it (SIGKILL)");
                }
                if (!seen.empty()) evidence.emplace_back(it->id, std::move(seen));
            }
        }
        if (!left.empty() && !it->killed) {
            for (pid_t g : it->plan.groups)
                if (std::any_of(left.begin(), left.end(), [&](const ProcRow& r) { return r.pgid == g; }))
                    host_->killGroup(g, SIGKILL);
            for (pid_t pid : it->plan.pids)
                if (std::any_of(left.begin(), left.end(), [&](const ProcRow& r) { return r.pid == pid; }))
                    host_->killOne(pid, SIGKILL);
            log(it->id, describeEnded(left) + " still running after the grace: SIGKILL");
            // One more read after the kill, for evidence of each one's end (not on the destructor's last pass).
            if (!all) {
                Sweep next = *it;
                next.plan.targets = left;
                next.killed = true;
                next.deadline = now + kKillLookMs;
                again.push_back(std::move(next));
            }
        } else if (!left.empty() && !all) {
            log(it->id, describeEnded(left) + " still running after SIGKILL: their outcome is unknown");
        }
        it = sweeps_.erase(it);
    }
    for (Sweep& s : again) sweeps_.push_back(std::move(s));
    for (auto& [id, seen] : evidence)
        if (auto slot = slots_.find(id); slot != slots_.end())
            (void)run(id, slot->second.sup.endedWorkSeen(std::move(seen)), now, false);
}

bool Drivers::sessionAdmin(sync::SessionId id) const {
    const sync::StoredSession* stored = store_.find(id);
    return stored != nullptr && adminOf(stored->info);
}

std::string Drivers::aiOf(sync::SessionId id) const {
    const sync::StoredSession* stored = store_.find(id);
    if (stored == nullptr) return std::string();
    sessionAIs_[id] = stored->info.aiName;
    return stored->info.aiName;
}

// With no registry held (the committed files did not read at the start) no AI is known to be in ais.json, so
// none is listed: the deny direction, as limitedFor reads no registry as limited (models/Supervisor.tla NoSendUnknown).
bool Drivers::listed(sync::SessionId id) const {
    const accounts::Registry* registry = hub_ != nullptr ? hub_->accounts() : nullptr;
    return (hub_ && hub_->isPrimary(id)) || (registry && registry->aiNamed(aiOf(id)));
}

// The session's driver with each pinned program replaced by the real file it named when its harness's update began
// (pinPrograms; models/HarnessUpdate.tla Program).
ResolvedDriver Drivers::resolve(sync::SessionId id) const {
    ResolvedDriver r = resolveUnpinned(id);
    if (!pins_.empty()) {
        bool named = false;
        for (std::string& word : r.command) {
            if (const auto pin = pins_.find(word); pin != pins_.end()) {
                word = pin->second;
                named = true;
            }
        }
        // A Claude driver line from before setup wrote --claude names no program, and its driver finds its own claude
        // (drivers/claude/src/claude.ts claudeToRun): during an update, which would then run the version being tried.
        // The start names the pinned file, as a line written now does, so that no live install's Claude update waits
        // for a hand edit of its drivers file (harness_update.h pinHolds).
        if (!named && pinHarness_ == "claude" && pins_.size() == 1 && r.problem.empty() && !r.command.empty() &&
                std::find(r.command.begin(), r.command.end(), "--claude") == r.command.end()) {
            const sync::StoredSession* stored = store_.find(id);
            if (stored != nullptr && stored->info.harness == "claude") {
                r.command.push_back("--claude");
                r.command.push_back(pins_.begin()->second);
            }
        }
    }
    return r;
}

void Drivers::pinPrograms(std::map<std::string, std::string> pins, std::string harness) {
    if (pins == pins_ && harness == pinHarness_) return;
    pins_ = std::move(pins);
    pinHarness_ = std::move(harness);
    // Every session's next start is told the command it runs now; a driver alive keeps its own (Supervisor::configure).
    std::vector<sync::SessionId> ids;
    for (const auto& [id, slot] : slots_) ids.push_back(id);
    for (const sync::SessionId id : ids) showResolved(id, resolve(id));
}

bool Drivers::harnessQuiet(const std::string& harness, std::string* why) const {
    if (pendingSup_) {
        *why = "a send is between its step and its commit";
        return false;
    }
    for (const auto& [id, t] : slots_) {
        if (!t.sup.holdsWork() || sessionHarness(id) != harness) continue;
        *why = "session " + std::to_string(id) + " (" + aiOf(id) + ") works";
        return false;
    }
    return true;
}

// The session's driver: its AI's line of the drivers file. The supervisor binds any `--account` argument at
// process start. A command that takes an account starts for a session with one only: a session on no account (one
// whose AI had no signed-in account left when its own was unlinked) gets the reason and how to link one. A session
// using a provider other than its AI's configured harness needs an account on that harness.
ResolvedDriver Drivers::resolveUnpinned(sync::SessionId id) const {
    const std::string aiName = aiOf(id);
    DriverTable table;
    const sync::StoredSession* stored = store_.find(id);
    ResolvedDriver r = resolveAI(aiName, &table, stored != nullptr ? stored->info.account : std::string());
    const bool primary = hub_ && hub_->isPrimary(id);
    if (primary && stored) {
        if (!table.errors.empty() || !table.primary || !table.primary->matches(stored->info) ||
                !table.primaryDrivers.contains(table.primary->harness))
            return {{}, {}, "The primary harness configuration changed. Reconnect to the current workspace."};
        r = {table.primaryDrivers.at(table.primary->harness), table.primary->cwd, {}};
        if (std::find(r.command.begin(), r.command.end(), "--account") == r.command.end())
            r.command.insert(r.command.end(), {"--account", stored->info.account});
        if (!table.primary->resume.empty() && stored->driver.nextTurn == 1 && stored->driver.session.empty())
            r.command.insert(r.command.end(), {"--resume", table.primary->resume});
    }
    if (!r.problem.empty() || stored == nullptr) {
        return r;
    }
    const sync::SessionInfo& info = stored->info;
    const bool takesAccount = std::find(r.command.begin(), r.command.end(), "--account") != r.command.end();
    auto refuse = [&](const std::string& problem) {
        r.problem = problem;
        r.command.clear();
        return r;
    };
    // The session's instance (none named: its AI's default): its machine must be this server's (a driver on another
    // machine is roadmap work, docs/roadmap.sexp), and its directory is where the driver works.
    if (const accounts::Instance* in = instanceOf(info)) {
        if (!sameMachine(in->machine, options_.machine, options_.hostName)) {
            const std::string here = options_.machine.empty() ? std::string("a machine with no name (gethostname "
                "failed, and the server's config sets no machine)") : options_.machine;
            return refuse("Session " + std::to_string(id) + " belongs to " + aiName + "'s instance " + in->name +
                ", on the machine " + in->machine + ", and this server runs on " + here + "; nexus-server does not "
                "yet start a driver on another machine, so the prompt was not sent. Make a session of an instance of " +
                aiName + " on this machine, or add one in ais.json (docs/accounts.md)" +
                (options_.machine.empty() ? std::string(", and set `machine <name>` in the server's config") : "") +
                ".");
        }
        r.cwd = in->dir;
    }
    if (info.account.empty()) {
        if (takesAccount && hub_ != nullptr && hub_->accounts() != nullptr) {
            return refuse("Session " + std::to_string(id) + " with " + aiName + " runs on no account, and " +
                aiName + "'s driver needs one, so the prompt was not sent. Link an account to " + aiName +
                " in ais.json (its \"accounts\", and its \"default\") and run `nexus-server config reload`, then "
                "set this session to it; docs/accounts.md says how.");
        }
        return r;
    }
    // The account's provider, where the server holds accounts (before them, an account is any name, of no provider).
    const accounts::Account* held = hub_ != nullptr && hub_->accounts() != nullptr ?
        hub_->accounts()->account(info.account) : nullptr;
    const std::string harness = primary ? info.harness : harnessOf(table, aiName, accountHarness(aiName, info.account));
    if (held != nullptr && held->provider != harness) {
        return refuse("Session " + std::to_string(id) + " runs on the account " + info.account + ", whose provider is " +
            held->provider + ", but " + aiName + "'s driver in " + options_.table + " is " + harness + "'s, and "
            "nexus-server has no " + held->provider + " driver for it yet, so the prompt was not sent. Set the "
            "session to one of " + aiName + "'s " + harness + " accounts.");
    }
    if (held != nullptr && held->requiresVerifiedEmail()) {
        if (!takesAccount || options_.verifiedHelper.empty() || options_.authClaude.empty()) {
            return refuse("Configure the Claude sign-in helper, Claude executable and driver --account for " +
                          held->name + " to verify its email.");
        }
        r.command.insert(r.command.end(), {"--account-email", held->email, "--verified-helper", options_.verifiedHelper,
                                           "--auth-claude", options_.authClaude});
    }
    // The AI's own memory, the same whatever account the session is on (docs/accounts.md, "Where an AI's memory lives").
    addMemory(&r.command, harness, options_.home, hub_ != nullptr ? hub_->accounts() : nullptr, aiName);
    // How many sub-agents it runs at once (ais.json "max_subagents"), handed to its harness by its driver.
    if (held && held->maxConcurrentTurns && harness == "codex")
        r.command.insert(r.command.end(), {"--account-capacity", std::to_string(*held->maxConcurrentTurns)});
    addMaxSubagents(&r.command, harness, hub_ != nullptr ? hub_->accounts() : nullptr, aiName);
    return r;
}

// The instance a session belongs to, as the hub holds its AI: the one it names, or its AI's default (its
// first) when it names none. Null when the hub holds no accounts, the AI has no instances, or (until the hub settles
// it) the one named is gone.
const accounts::Instance* Drivers::instanceOf(const sync::SessionInfo& info) const {
    const accounts::AI* fr = hub_ != nullptr && hub_->accounts() != nullptr ?
        hub_->accounts()->aiNamed(info.aiName) : nullptr;
    if (fr == nullptr) {
        return nullptr;
    }
    if (info.instance.empty()) {
        return fr->instances.empty() ? nullptr : &fr->instances.front();
    }
    return fr->instance(info.instance);
}

// Whether the session's driver starts limited to its directory: the server decides, from the accounts and AIs it
// holds (accounts::limitedFor: the AI's "limit", always for an API-billed account, and limited when it holds none).
// An admin (isAdmin) is never limited: the primary conversation, in no ais.json, is limited unless it is admin.
bool Drivers::limitedOf(const sync::SessionInfo& info) const {
    return !adminOf(info) && accounts::limitedFor(hub_ != nullptr ? hub_->accounts() : nullptr, info.aiName, info.account);
}

// Whether the session runs as admin, with no sandbox: isAdmin (server/driver_table.h) over the drivers file as it is
// now (one that does not read is a table with an error: no primary is admin) and the accounts and AIs held.
bool Drivers::adminOf(const sync::SessionInfo& info) const {
    std::string problem;
    DriverTable table = readDriverTable(problem);
    if (!problem.empty()) table.errors.push_back(problem);
    return isAdmin(table, hub_ != nullptr ? hub_->accounts() : nullptr, info);
}

// The directories a limited driver keeps out on top of its own (ais.json "limit_keeps_out"); none without files.
std::vector<std::string> Drivers::keepsOut() const {
    return hub_ != nullptr && hub_->accounts() != nullptr ? hub_->accounts()->keepsOut : std::vector<std::string>{};
}

std::vector<std::string> Drivers::readsOf(const std::string& aiName, const std::string& harness) const {
    if (!takesReadDirs(harness)) {
        return {};
    }
    std::vector<std::string> missing;
    std::vector<std::string> out = oldHomesReadable(options_.home, hub_ != nullptr ? hub_->accounts() : nullptr, aiName,
                                                    &missing);
    for (const std::string& m : missing) {
        std::fprintf(stderr, "nexus-server: %s's old home %s is not there now; its driver starts without it\n",
                     aiName.c_str(), m.c_str());
    }
    return out;
}

std::vector<std::string> Drivers::wallEnv(const std::vector<std::string>& argv, std::vector<std::string>* refusedOut,
    std::string* tempRefused) const {
    if (tempRefused != nullptr) tempRefused->clear();
    policy::WallContext context;
    context.home = options_.home;
    std::string problem;
    const DriverTable table = readDriverTable(problem);
    for (const auto& [name, ai] : table.ais)
        if (!ai.cwd.empty()) context.aiDirs.push_back(ai.cwd);
    // The admins' directories on this machine (isAdmin): no other AI's wall writes them. The installing AI made admin
    // by setup (primary-admin): its workspace; an AI of ais.json, asked of the AI alone (no account).
    std::vector<std::string> adminDirs;
    const accounts::Registry* registry = hub_ != nullptr ? hub_->accounts() : nullptr;
    if (table.primary && !table.primary->cwd.empty() && isAdmin(table, registry, table.primary->session()))
        adminDirs.push_back(table.primary->cwd);
    if (registry != nullptr)
        for (const auto& ai : registry->ais) {
            const bool admin = isAdmin(table, registry, sync::SessionInfo{ai.name, {}, {}, {}, {}});
            if (admin) {
                const auto row = table.ais.find(ai.name);
                if (row != table.ais.end() && !row->second.cwd.empty()) adminDirs.push_back(row->second.cwd);
            }
            for (const auto& in : ai.instances)
                if (!in.dir.empty() && sameMachine(in.machine, options_.machine, options_.hostName)) {
                    context.aiDirs.push_back(in.dir);
                    if (admin) adminDirs.push_back(in.dir);
                }
        }
    context.temp = wallTemp(std::getenv("TMPDIR"));
    if (!options_.sandbox.empty()) context.install.push_back(std::filesystem::path(options_.sandbox).parent_path().parent_path().string());
    if (!options_.home.empty()) context.harnessState.push_back(options_.home + "/.nexus/server/harness");
    policy::ProcessWall wall;
    std::string why;
    if (hub_ != nullptr) wall = hub_->processWall(context, why);
    else why = "no hub is attached";
    if (!why.empty()) std::fprintf(stderr, "nexus-server: the process wall is empty (nothing is granted): %s\n", why.c_str());
    // An AI not configured admin gets a temporary directory of its own (policy::aiTemp), its TMPDIR, and no other:
    // never /tmp, /private/tmp or the login's whole temporary directory, where other AIs' and the person's files are.
    std::vector<std::string> temp = context.temp;
    std::vector<std::string> extra;
    if (std::find(argv.begin(), argv.end(), "--no-sandbox") == argv.end()) {
        std::string cwd;
        for (std::size_t i = 1; i + 1 < argv.size(); ++i)
            if (argv[i] == "--cwd") cwd = argv[i + 1];
        temp.clear();
        std::string why;
        const std::string own = ownTemp(cwd, &why);
        if (!own.empty()) {
            temp.push_back(own);
            extra = {"TMPDIR=" + own, "TMPPREFIX=" + own + "/zsh"};
        } else {
            // No temporary directory of its own: the caller does not start it (carryOut). It is never left to the
            // server's own TMPDIR, which its driver would inherit and its wall then write: the login's whole
            // temporary directory, where other AIs' and the person's files are. Named empty here, so a caller that
            // went on would hand the driver none.
            std::fprintf(stderr, "nexus-server: no temporary directory of its own for the AI in %s: %s\n",
                cwd.c_str(), why.c_str());
            if (tempRefused != nullptr) *tempRefused = why;
            extra = {"TMPDIR="};
        }
    }
    // Every place an AI's tools write: each AI's directory, each AI's memory directory and the temporary directories.
    // A configured directory inside one is refused (policy::configuredDirRefusal), since that AI could rename it and put
    // a link in its place. The launcher adds the registry's homes and writable_dirs (policy/ai_identity.py write_grants).
    std::vector<std::string> writers = context.aiDirs;
    writers.insert(writers.end(), context.temp.begin(), context.temp.end());
    writers.insert(writers.end(), temp.begin(), temp.end());
    if (registry != nullptr)
        for (const auto& ai : registry->ais)
            if (registry->memoryOn(ai.name))
                if (const std::string memory = aiMemoryDir(options_.home, registry, ai.name); !memory.empty())
                    writers.push_back(memory);
    std::vector<std::string> refused;
    wall = policy::limitedWall(wall, argv, temp, context.home, writers, &refused);
    for (const std::string& r : refused)
        std::fprintf(stderr, "nexus-server: the wall does not grant %s\n", r.c_str());
    if (refusedOut != nullptr) *refusedOut = refused;
    wall = policy::adminKeptOut(wall, argv, adminDirs, temp, context.home);
    std::vector<std::string> env = {std::string(policy::kWallReadVariable) + "=" + policy::joinWall(wall.read),
            std::string(policy::kWallWriteVariable) + "=" + policy::joinWall(wall.write),
            std::string(policy::kWallDenyVariable) + "=" + policy::joinWall(wall.deny)};
    env.insert(env.end(), extra.begin(), extra.end());
    // The one list of directories an AI writes, from this server (each AI's directory in ais.json, its instances', the
    // temporary ones): the launcher adds the registry's homes and writable_dirs (policy/ai_identity.py write_grants)
    // and hands the whole list on to the driver, so every layer refuses a configured directory inside the same ones.
    std::vector<std::string> leftOut;
    env.push_back(std::string(policy::kAIWritersVariable) + "=" + policy::aiWritersList(writers, &leftOut));
    for (const std::string& l : leftOut)
        std::fprintf(stderr, "nexus-server: %s leaves out %s\n", policy::kAIWritersVariable, l.c_str());
    env.push_back("NEXUS_CATALOG_DIR=" + (std::filesystem::path(options_.table).parent_path() / "catalogs").string());
    // A nexus_* answer too large for one turn: a head, and the whole of it in a file the AI's wall reads (its work
    // dir), which housekeeping removes (docs/housekeeping.md, "tool output"). Every harness's driver, admin or not.
    env.push_back(std::string(policy::kToolAnswerVariable) + "=" +
        (options_.toolAnswer.empty() ? policy::toolAnswerEnv(policy::ServerLimits{}) : options_.toolAnswer));
    env.push_back(std::string(policy::kChildStallVariable) + "=" + std::to_string(options_.childStallMs));
    return env;
}

void Drivers::wallDirs(std::vector<std::string>* aiDirs, std::vector<std::string>* temp) const {
    aiDirs->clear();
    std::string problem;
    const DriverTable table = readDriverTable(problem);
    for (const auto& [name, ai] : table.ais)
        if (!ai.cwd.empty()) aiDirs->push_back(ai.cwd);
    if (const accounts::Registry* registry = hub_ != nullptr ? hub_->accounts() : nullptr)
        for (const auto& ai : registry->ais)
            for (const auto& in : ai.instances)
                if (!in.dir.empty() && sameMachine(in.machine, options_.machine, options_.hostName))
                    aiDirs->push_back(in.dir);
    *temp = wallTemp(std::getenv("TMPDIR"));
}

bool Drivers::imageScope(sync::SessionId id, ImageScope* scope, std::string* why) const {
    return fileScope(id, scope, why);
}

bool Drivers::fileScope(sync::SessionId id, ImageScope* scope, std::string* why) const {
    *scope = {};
    const sync::StoredSession* stored = store_.find(id);
    if (stored == nullptr) {
        *why = "this server holds no session " + std::to_string(id);
        return false;
    }
    const ResolvedDriver driver = resolve(id);
    const Config c = config(id, driver);
    if (!c.here) {
        *why = "session " + std::to_string(id) + "'s AI works on another machine; its images are there";
        return false;
    }
    if (driver.cwd.empty() || driver.cwd[0] != '/' || driver.cwd == "/") {
        *why = driver.problem.empty() ? "session " + std::to_string(id) + " has no working directory to show images "
            "from" : driver.problem;
        return false;
    }
    scope->roots.push_back(driver.cwd);
    scope->denied = homeDenied(options_.home);
    for (const auto& d : keepsOut()) scope->denied.push_back(d);
    // Another AI's directory inside this one is that AI's, not this session's.
    if (const accounts::Registry* registry = hub_ != nullptr ? hub_->accounts() : nullptr) {
        const accounts::Instance* own = instanceOf(stored->info);
        for (const auto& ai : registry->ais)
            for (const auto& in : ai.instances) {
                if (&in == own || in.dir == driver.cwd || in.dir.size() <= driver.cwd.size() + 1 ||
                    in.dir.compare(0, driver.cwd.size() + 1, driver.cwd + "/") != 0) continue;
                if (ai.name == stored->info.aiName) continue;   // this AI's own other instance
                scope->denied.push_back(in.dir);
            }
    }
    return true;
}

DriverTable Drivers::readDriverTable(std::string& problem) const {
    std::string text;
    if (options_.readTable) {
        if (!options_.readTable(&text, &problem)) return {};
    } else {
        std::ifstream in(options_.tableNow ? options_.tableNow() : options_.table);
        if (in) {
            std::ostringstream all;
            all << in.rdbuf();
            text = all.str();
        } else if (errno != ENOENT) {
            problem = "nexus-server cannot read " + options_.table + " (" + std::strerror(errno) +
                "). Make the file readable by this user.";
            return {};
        }
    }
    DriverTable table = parseDriverTable(text, options_.home);
    // Old names said once each time they change, not at every prompt that reads the file.
    std::string notice = oldNamesNotice(table, options_.table);
    if (notice != oldNamesSaid_) {
        if (!notice.empty()) std::fprintf(stderr, "nexus-server: %s\n", notice.c_str());
        oldNamesSaid_ = std::move(notice);
    }
    return table;
}

std::optional<sync::AccountRoutes> Drivers::accountRoutes() const {
    std::string problem;
    const DriverTable table = readDriverTable(problem);
    sync::AccountRoutes routes;
    if (problem.empty()) {
        for (const auto& [name, row] : table.ais) {
            const auto driver = table.drivers.find(row.harness);
            if (driver != table.drivers.end() &&
                    std::find(driver->second.begin(), driver->second.end(), "--account") != driver->second.end())
                routes.emplace(name, row.harness);
        }
    }
    return routes;
}

std::string Drivers::accountHarness(const std::string& aiName, const std::string& account) const {
    const accounts::Registry* registry = hub_ != nullptr ? hub_->accounts() : nullptr;
    if (registry == nullptr) return {};
    std::string name = account;
    if (name.empty()) {
        const accounts::AI* ai = registry->aiNamed(aiName);
        if (ai == nullptr) return {};
        name = !ai->preferred.empty() ? ai->preferred : ai->accounts.empty() ? std::string() : ai->accounts.front();
    }
    const accounts::Account* held = registry->account(name);
    return held == nullptr ? std::string() : held->provider;
}

ResolvedDriver Drivers::resolveAI(const std::string& aiName, DriverTable* table, const std::string& account) const {
    std::string problem;
    DriverTable parsed = readDriverTable(problem);
    if (!problem.empty()) {
        ResolvedDriver r;
        r.problem = std::move(problem);
        return r;
    }
    ResolvedDriver r = resolveDriver(parsed, aiName, options_.table, accountHarness(aiName, account));
    if (table != nullptr) {
        *table = std::move(parsed);
    }
    return r;
}

sync::SessionInfo Drivers::defaults(const std::string& aiName) const {
    // A server without a roster uses the legacy harness default. A named account supplies its own provider.
    return sync::SessionInfo{aiName, sync::kDefaultHarness, {}, {}, {}};
}

Config Drivers::config(sync::SessionId id, const ResolvedDriver& driver) const {
    Config c;
    const sync::StoredSession* stored = store_.find(id);
    c.name = aiOf(id);
    if (stored != nullptr) {
        c.model = stored->info.model;
        c.effort = stored->info.effort;
        c.account = stored->info.account;
        c.autoAccount = stored->info.autoAccount;
    }
    c.command = driver.command;
    c.cwd = driver.cwd;
    c.keepsOut = keepsOut();
    c.reads = readsOf(c.name, stored != nullptr ? stored->info.harness : std::string());
    if (stored != nullptr) {
        const accounts::Instance* in = instanceOf(stored->info);
        c.here = in == nullptr || sameMachine(in->machine, options_.machine, options_.hostName);
        c.limited = limitedOf(stored->info);
        c.admin = adminOf(stored->info);
    } else {
        c.limited = true;   // a session the store does not hold: limited, the safe direction
    }
    c.present = listed(id);
    c.wallMs = options_.wall;
    // Out of credits on its account before this server started (the credits book): out from the start.
    if (options_.wall && !c.account.empty()) {
        if (const std::uint64_t until = creditsBook_.until(c.account, options_.wall() / 1000); until != 0)
            c.outAtStart = sync::Credits{true, until, c.account};
    }
    c.summarize = [this, id, name = c.name](const std::string& prompt) {
        const sync::StoredSession* s = store_.find(id);
        return s == nullptr ? std::string() : summaryOf(name, *s, prompt);
    };
    // Coming back (docs/coming-back.md): the AI's presence and its return summary, both the hub's.
    if (hub_) {
        c.presence = [this, name = c.name] { return hub_->presenceOf(name).duty; };
        // Stay stopped (Hub::stopped): the person's stop of the AI, which only the person's prompt ends.
        c.stopped = [this, name = c.name] { return hub_->stopped(name); };
        c.returnSummary = [this, id](const std::vector<std::string>& waiting) { return hub_->returnSummary(id, &waiting); };
        c.interrupted = [this, id](const std::string& why) { hub_->interrupted(id, why); };
        c.readyFriendNotes = [this, id](std::uint64_t* at) { return hub_->takeNotesCheck(id, at); };
    }
    c.continuationContext = [this, id, name = c.name] {
        const sync::StoredSession* s = store_.find(id);
        return s == nullptr ? std::string() :
            summaryOf(name, *s, s->driver.continuationPrompt, &s->driver.waiting);
    };
    c.configured = options_.table;
    c.timing = options_.timing;
    c.maxFailedStarts = options_.maxFailedStarts;
    c.maxRecoveries = options_.maxRecoveries;
    c.recoveryWindow = options_.recoveryWindow;
    c.recoveryBackoff = options_.recoveryBackoff;
    c.maxEntryBytes = hub_->limits().text;
    return c;
}

void Drivers::setLimits(const policy::ServerLimits& l) {
    options_.timing.hello = l.helloMs;
    options_.timing.stop = l.stopMs;
    options_.timing.endGrace = l.endGraceMs;
    options_.timing.termGrace = l.termGraceMs;
    options_.timing.limitRefusalGrace = l.limitRefusalGraceMs;
    options_.maxFailedStarts = static_cast<int>(l.maxFailedStarts);
    options_.maxRecoveries = static_cast<int>(l.maxRecoveries);
    options_.recoveryWindow = l.recoveryWindowMs;
    options_.recoveryBackoff.assign(l.recoveryBackoffMs.begin(), l.recoveryBackoffMs.end());
    options_.toolAnswer = policy::toolAnswerEnv(l);
    options_.childStallMs = l.childStallMs;
    options_.stall = StallLimits{l.turnStallMs, static_cast<std::uint32_t>(l.turnStallMessages)};
    for (auto& [id, slot] : slots_) {
        slot.sup.adopt(options_.timing, options_.maxFailedStarts, options_.maxRecoveries, options_.recoveryWindow,
                       options_.recoveryBackoff);
    }
}

bool Drivers::start(Millis now) {
    started_ = true;
    // Before any supervisor is made: the accounts that were out of credits when the server stopped (config).
    if (!options_.creditsBook.empty() && options_.wall)
        creditsBook_ = loadCreditsBook(options_.creditsBook, options_.wall() / 1000);
    // The server started again: each conversation that had a turn is owed its return summary (docs/coming-back.md).
    if (hub_) hub_->serverStarted();
    for (sync::SessionId id : store_.ids()) {
        if (!startSession(id, now)) return false;
    }
    if (hub_ && hub_->accounts()) hub_->observeFriends();
    return true;
}

// One session as a start finds it in the store (start(), and a session whose swap record entry was dropped: endDropped):
// shown idle or down when nothing waits, else a supervisor over its durable state, which recovers an open turn as after
// a restart. False when the store did not take a step.
bool Drivers::startSession(sync::SessionId id, Millis now) {
    const sync::StoredSession* stored = store_.find(id);
    sync::DriverState state = stored->driver;
    const ResolvedDriver r = resolve(id);
    const bool outInBook = options_.wall && stored != nullptr && !stored->info.account.empty() &&
        creditsBook_.until(stored->info.account, options_.wall() / 1000) != 0;
    if (state.openTurn == 0 && !state.working && state.waiting.empty() && state.continuationPrompt.empty() &&
        (!outInBook || !r.problem.empty() || !listed(id)) &&
        (stored->queue.empty() || !r.problem.empty() || !listed(id))) {
        // Nothing to run, or only queued prompts and no driver to give them (they stay queued, as they are): the
        // session shows idle, or down when its AI has no driver configured or is not in ais.json.
        showResolved(id, r);
        return true;
    }
    // A turn a restart cut: the messages from other AIs written in it wait again, given once more under their own ids
    // and saying so (their bytes may not have reached the driver before the server died: Hub::cutTurnMail;
    // models/BusMail.tla Crash). To an AI no longer of this nexus, each goes back to its sender instead.
    if (state.openTurn != 0 && hub_ != nullptr) {
        const auto cut = hub_->cutTurnMail(id, state);
        if (!cut) {
            log(id, "the store did not take a step of giving a cut turn's messages again");
            return false;
        }
        const bool gone = hub_->accounts() != nullptr && hub_->accounts()->aiNamed(stored->info.aiName) == nullptr;
        std::vector<std::string> replay;
        for (const sync::Hub::CutMail& c : *cut) {
            if (!gone) {
                replay.push_back(sync::Hub::replayPrompt(c.prompt));
                continue;
            }
            // The notice to its sender and the RETURNED mark in one record (Hub::returnCutMail).
            if (!hub_->returnCutMail(id, c, stored->info.aiName)) {
                log(id, "the store did not take the return of message " + c.id + " to its sender");
                return false;
            }
        }
        sync::Hub::putBack(state, replay, isServerPrompt);
    }
    std::string dropped;
    if (!r.problem.empty() && !state.waiting.empty()) {
        // Messages from other AIs stay, held with the session until its driver resolves again (the supervisor starts
        // nothing without one): given to it already, they have nowhere else to go. The rest cannot be sent.
        std::vector<std::string> kept;
        std::size_t lost = 0;
        for (std::string& w : state.waiting) {
            if (sync::busPrompt(w)) kept.push_back(std::move(w));
            else ++lost;
        }
        if (lost != 0)
            dropped = std::to_string(lost) + " prompt" + (lost == 1 ? "" : "s") + " waiting for " +
                stored->info.aiName + " when nexus-server stopped could not be sent: " + r.problem;
        state.waiting = std::move(kept);
        state.waitingGoals.clear();
    }
    Output out;
    slots_.emplace(id, Slot(Supervisor(config(id, r), state, now, &out, stored->queue)));
    if (!dropped.empty()) {
        out.effects.push_back(Effect{Effect::What::Notice, dropped, 0});
        out.durable = true;
    }
    if (!run(id, std::move(out), now, false)) {
        return false;
    }
    return true;
}

// The session's supervisor as the action in progress changes it: a copy of the one running, or a new one over what the
// store holds, kept aside until the hub has committed the action (sent()).
Supervisor& Drivers::pending(sync::SessionId id, const ResolvedDriver& driver, Millis now) {
    auto it = slots_.find(id);
    if (it != slots_.end()) {
        pendingSup_ = it->second.sup;
        // An AI whose driver no longer resolves has none: what is queued stays queued until it has one again. Its
        // directory stays the session's: a driver that does not resolve, or whose AI is out of ais.json (so
        // its instances are not read), names none, and a driver already running or waiting there is not moved by it.
        const bool none = !driver.problem.empty();
        const bool keepCwd = none || !listed(id);
        append(pendingOut_, pendingSup_->configure(none ? std::vector<std::string>{} : driver.command,
            keepCwd ? pendingSup_->cwd() : driver.cwd, options_.table, now));
    } else {
        const sync::StoredSession* stored = store_.find(id);
        pendingSup_.emplace(config(id, driver), stored != nullptr ? stored->driver : sync::DriverState{}, now,
            &pendingOut_, stored != nullptr ? stored->queue : std::vector<std::string>{});
    }
    return *pendingSup_;
}

std::vector<sync::SessionChange> Drivers::send(sync::SessionId id, const std::string& prompt) {
    return preparePrompt(id, prompt, nullptr, true);
}

std::vector<sync::SessionChange> Drivers::sendGoal(sync::SessionId id, const std::string& prompt) {
    return preparePrompt(id, prompt, nullptr, true, sessionHarness(id) == "codex");
}

std::vector<sync::SessionChange> Drivers::remind(sync::SessionId id, const std::string& prompt) {
    return preparePrompt(id, prompt, nullptr, false);
}

// Read from each harness itself (docs/goals.md, "Per harness", with the build and the evidence): Claude Code 2.1.322
// (claude-agent-sdk 0.3.322) runs /goal <condition> and /goal clear in a non-interactive session and says "Goal set: ...";
// Codex performs thread-scoped goal RPCs and reports the resulting state. Grok 1.0.92 reports its native goal through ACP goal_updated.
std::string Drivers::nativeGoal(sync::SessionId id, const sync::SessionInfo&) const {
    const auto harness = sessionHarness(id);
    return harness == "claude" || harness == "codex" || harness == "grok" ? "/goal" : std::string();
}

bool Drivers::busHeld(sync::SessionId id) const {
    const auto it = slots_.find(id);
    return it != slots_.end() && it->second.sup.creditsHeld();
}

std::vector<sync::SessionChange> Drivers::prepareBus(sync::SessionId id, const std::string& prompt, std::string& why) {
    why.clear();
    busPeer_ = false;
    return preparePrompt(id, prompt, &why, false);
}

std::vector<sync::SessionChange> Drivers::preparePrompt(sync::SessionId id, const std::string& prompt,
                                                       std::string* busRefusal, bool person, bool goalCommand) {
    const Millis now = options_.clock();
    pendingSup_.reset();
    pendingOut_ = Output{};
    pendingDelivered_ = 0;
    // An AI with no driver gets that notice first (what to fix in the drivers file); one with a driver but out of
    // ais.json gets the notice that says how to put it back.
    const ResolvedDriver r = resolve(id);
    if (!r.problem.empty()) {
        if (busRefusal) {
            *busRefusal = r.problem;
            return {};
        }
        return {sync::SessionChange{entry(EntryKind::Person, prompt), {}}, sync::SessionChange{entry(EntryKind::Notice,
            r.problem), {}}};
    }
    if (!listed(id)) {
        if (busRefusal) {
            *busRefusal = "The message bus recipient is not in the current AI roster.";
            return {};
        }
        const std::string name = aiOf(id);
        const bool none = hub_ == nullptr || hub_->accounts() == nullptr;
        return {sync::SessionChange{entry(EntryKind::Person, prompt), {}}, sync::SessionChange{entry(EntryKind::Notice,
            none ? "nexus-server holds no AIs list (its committed accounts.json and ais.json did not read "
                "when it started; server.log says why), so it does not know whether " + name + " is in it, and the "
                "prompt was not sent. Fix the files and run `nexus-server config reload` (docs/accounts.md); this "
                "session and its queued prompts are kept." :
            name + " is not in ais.json, so the prompt was not sent. Add " + name + " to ais.json and run "
            "`nexus-server config reload` (docs/accounts.md); this session and its queued prompts are kept."), {}}};
    }
    Supervisor& sup = pending(id, r, now);
    if (!person && sup.creditsHeld()) {
        // Out of credits until the reset time the harness gave: nothing but the person's own prompt goes to the account
        // before then (Supervisor::creditsHeld; OutOfCredits.tla Held). The same holds until a provider's stated wait
        // passes (OutOfCredits.tla waits). A bus message stays in its inbox and is
        // delivered again later; a goal reminder is skipped, and the next comes at its time.
        pendingSup_.reset();
        pendingOut_ = Output{};
        if (busRefusal) *busRefusal = sup.outHeld()
            ? "The recipient's account is out of credits until its reset time. Delivery will retry."
            : "The recipient's provider asked to wait after a rate limit. Delivery will retry once the wait passes.";
        return {};
    }
    // Into the turn that runs when its driver takes a message there (its hello named steer): the person, or another
    // AI over the bus, reaches the AI at its next tool boundary instead of after the whole turn (models/Steering.tla
    // Steer; models/TurnStop.tla Steer, Accept). Otherwise, or when the turn cannot take it, it waits as the next prompt.
    // A driver adopted from an older build, idle, is retired first: this prompt starts one of this build.
    retireStale(id, sup, pendingOut_, now);
    // An adopted driver may predate goalCommand and read a marked steer as model input.
    // A retiring driver takes no input; pending prompts already go to its replacement.
    if (goalCommand && sup.staleBuild() && sup.phase() != Phase::Ending && sup.phase() != Phase::None) {
        pendingSup_.reset();
        pendingOut_ = Output{};
        // Not written into the conversation: the server log says it (AGENTS.md; Glenn, 2026-12-04: "log only.").
        log(id, "goal command not sent: the driver is still running an older build; /goal again once its replacement "
            "starts");
        return {{entry(EntryKind::Person, prompt), {}}};
    }
    // Another AI's message never overtakes an older one that waits (Supervisor::bus).
    const bool into = sup.phase() == Phase::Working && sup.driverSteers();
    // Delivered into the turn that runs (written into it, or waiting behind it): the stall watch counts it once the
    // step is committed (sent; server/turn_stall.h). The prompt that opens a turn is not counted.
    const std::uint64_t deliveredInto =
        sup.phase() == Phase::Working || sup.phase() == Phase::Stopping ? sup.state().openTurn : 0;
    // Another AI's message over the bus is peer talk where it opens a turn or goes into one (Supervisor::bus,
    // models/PeerTalk.tla).
    auto submitted = busRefusal ? sup.bus(prompt, now) : into ? sup.steer(prompt, now, goalCommand, person) :
        sup.prompt(prompt, now, person, goalCommand);
    if (busRefusal) {
        // The admission (the Prompt effect) comes before any effects of starting or advancing the turn; a steer that
        // could not go into the turn may first say why it waits. A refused bus message stays in its inbox. An admitted
        // one has its attributed entry written by the hub.
        const auto admitted = std::find_if(submitted.effects.begin(), submitted.effects.end(),
            [](const Effect& e) { return e.what == Effect::What::Prompt; });
        if (admitted == submitted.effects.end()) {
            *busRefusal = submitted.effects.empty() ? "The driver could not admit the message." : submitted.effects.front().text;
            return {};
        }
        busPeer_ = admitted->peer;
        submitted.effects.erase(admitted);
    }
    append(pendingOut_, std::move(submitted));
    pendingDelivered_ = deliveredInto;
    return changes(pendingOut_, sup, 0, id);
}

// The prompt at the end of the queue first: the supervisor's output follows it, and takes from the head.
std::vector<sync::SessionChange> Drivers::queue(sync::SessionId id, const std::string& prompt) {
    return prepareQueued(id, prompt, false);
}

std::vector<sync::SessionChange> Drivers::queueGoal(sync::SessionId id, const std::string& prompt) {
    return sessionHarness(id) == "codex" ? prepareQueued(id, prompt, true) : sendGoal(id, prompt);
}

std::vector<sync::SessionChange> Drivers::prepareQueued(sync::SessionId id, const std::string& prompt, bool goalCommand) {
    const Millis now = options_.clock();
    pendingSup_.reset();
    pendingOut_ = Output{};
    std::vector<sync::SessionChange> out = {sync::SessionChange{nullptr, prompt}};
    const ResolvedDriver r = resolve(id);
    if ((!r.problem.empty() || !listed(id)) && slots_.find(id) == slots_.end()) {
        if (goalCommand) {
            const auto* stored = store_.find(id);
            auto state = stored->driver;
            state.queuedGoals.push_back(stored->queue.size());
            out.push_back({nullptr, {}, std::move(state)});
        }
        return out;     // no driver to give it to, or its AI not in ais.json: it stays queued until then
    }
    Supervisor& sup = pending(id, r, now);
    retireStale(id, sup, pendingOut_, now);   // a stale driver idle: the queued prompt starts one of this build
    if (goalCommand && sup.staleBuild() && sup.phase() != Phase::Ending && sup.phase() != Phase::None) {
        pendingSup_.reset();
        pendingOut_ = Output{};
        // Not written into the conversation: the server log says it (AGENTS.md; Glenn, 2026-12-04: "log only.").
        log(id, "goal command not queued: the driver is still running an older build; /goal again once its "
            "replacement starts");
        return {};
    }
    append(pendingOut_, sup.queued(prompt, now, goalCommand));
    for (sync::SessionChange& c : changes(pendingOut_, sup, 0, id)) {
        out.push_back(std::move(c));
    }
    return out;
}

// A stop of an open turn changes nothing in the store: its stop line is written once the hub has counted the action.
std::string Drivers::aiInfo(const std::string& name) const {
    if (name.empty() || name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-") != std::string::npos)
        return {};
    const auto dir = std::filesystem::path(options_.table).parent_path();
    std::ifstream input(dir / "ai-info" / (name + ".json"), std::ios::binary);
    // friend-info: where a launcher from before the friend names became AI still writes it. The word stays here only.
    if (!input) input.open(dir / "friend-info" / (name + ".json"), std::ios::binary);
    if (!input) return {};
    std::string data(16385, '\0');
    input.read(data.data(), static_cast<std::streamsize>(data.size()));
    data.resize(static_cast<size_t>(input.gcount()));
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> doc(prJsonCreate(), prJsonDestroy);
    if (data.size() > 16384 || !prJsonParse(doc.get(), {data.data(), data.size()}, nullptr) ||
        prJsonKind(doc.get(), 0) != PrJsonKind_Object) return {};
    return data;
}

std::string Drivers::catalog(const sync::SessionInfo& info) const {
    if (info.harness.empty() || info.harness.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos)
        return {};
    const auto now = options_.clock();
    auto& cached = catalogs_[{info.harness, info.account}];
    if (now < cached.nextRead) return cached.json;
    cached.nextRead = now + 1000;
    cached.json.clear();
    const auto root = std::filesystem::path(options_.table).parent_path() / "catalogs";
    const auto name = info.harness + ".json";
    std::ifstream input;
    if (accounts::isName(info.account)) input.open(root / "accounts" / info.account / name, std::ios::binary);
    if (!input.is_open()) input.open(root / name, std::ios::binary);
    if (!input) return {};
    std::string json(16385, '\0');
    input.read(json.data(), static_cast<std::streamsize>(json.size()));
    json.resize(static_cast<size_t>(input.gcount()));
    if (json.size() > 16384) return {};
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> parsed(prJsonCreate(), prJsonDestroy);
    if (!prJsonParse(parsed.get(), {json.data(), json.size()}, nullptr) ||
            prJsonKind(parsed.get(), prJsonMember(parsed.get(), 0, {"models", 6})) != PrJsonKind_Object) return {};
    const auto account = prJsonString(parsed.get(), prJsonMember(parsed.get(), 0, {"account", 7}));
    if (account.data && std::string_view(account.data, account.size) != info.account) return {};
    cached.json = std::move(json);
    return cached.json;
}

std::vector<sync::SessionChange> Drivers::resetContext(sync::SessionId id, const sync::DriverState& state, bool compact) {
    pendingSup_.reset();
    pendingOut_ = {};
    auto slot = slots_.find(id);
    if (slot == slots_.end()) return Responder::resetContext(id, state, compact);
    pendingSup_ = slot->second.sup;
    pendingOut_ = pendingSup_->resetContext(compact, options_.clock());
    return changes(pendingOut_, *pendingSup_, 0, id);
}

std::vector<sync::SessionChange> Drivers::stop(sync::SessionId id) {
    pendingSup_.reset();
    pendingOut_ = Output{};
    auto it = slots_.find(id);
    if (it == slots_.end()) {
        log(id, "stop: no driver runs, nothing to stop");
        return {};      // no supervisor: no driver runs for the id, so nothing to stop
    }
    // Every stop is logged with what it did, so that a stop that never arrived is told from one that did nothing.
    const Phase before = it->second.sup.phase();
    const std::uint64_t turn = it->second.sup.state().openTurn;
    pendingSup_ = it->second.sup;
    append(pendingOut_, pendingSup_->stop(options_.clock()));
    log(id, before == Phase::Working ? "stop: turn " + std::to_string(turn) + " is being stopped"
        : before == Phase::Stopping ? "stop: turn " + std::to_string(turn) + " is already being stopped"
        : pendingOut_.effects.empty() ? "stop: no turn running, nothing to stop"
        : "stop: the waiting work was cancelled");
    return changes(pendingOut_, *pendingSup_, 0, id);
}

std::vector<sync::SessionChange> Drivers::blankSlate(sync::SessionId id, std::size_t queued,
                                                    const sync::DriverState& state, const std::string& clearGoal) {
    auto it = slots_.find(id);
    if (it == slots_.end()) {
        log(id, "blank slate: no driver runs; " + std::to_string(queued) + " queued prompt(s) dropped" +
            (clearGoal.empty() ? std::string() : "; its harness's goal is cleared before the person's next prompt"));
        pendingSup_.reset();
        pendingOut_ = Output{};
        std::vector<sync::SessionChange> changes(queued, sync::takeQueued());
        sync::DriverState after = sync::blankDriverState(state);
        // The harness's native goal: its clear waits first, a goal command of its own (Supervisor::blankSlate).
        if (!clearGoal.empty()) {
            for (auto& pos : after.waitingGoals) ++pos;
            if (sessionHarness(id) == "codex") after.waitingGoals.insert(after.waitingGoals.begin(), 0);
            after.waiting.insert(after.waiting.begin(), std::string(kPendingGoalClear) + clearGoal);
        }
        if (!(after == state)) changes.push_back({nullptr, {}, std::move(after)});
        return changes;
    }
    pendingSup_.reset();
    pendingOut_ = Output{};
    const Phase before = it->second.sup.phase();
    const std::uint64_t turn = it->second.sup.state().openTurn;
    pendingSup_ = it->second.sup;
    append(pendingOut_, pendingSup_->blankSlate(options_.clock(), clearGoal, sessionHarness(id) == "codex"));
    log(id, std::string("blank slate: ") +
        (before == Phase::Working ? "turn " + std::to_string(turn) + " is being stopped"
         : before == Phase::Stopping ? "turn " + std::to_string(turn) + " is already being stopped"
         : pendingOut_.commands.empty() ? "no turn running" : "the work outliving the last turn is being stopped") +
        "; " + std::to_string(pendingOut_.taken) + " queued prompt(s) dropped" +
        (clearGoal.empty() ? std::string() : "; its harness's goal is cleared (" + clearGoal +
                                             ") before the person's next prompt"));
    return changes(pendingOut_, *pendingSup_, 0, id);
}

std::size_t Drivers::cancelSelfWakes(const std::string& ai) {
    NoteStore* book = noteBook();
    if (book == nullptr) return 0;
    sync::Notes& notes = book->notes();
    const sync::Notes before = notes;
    const std::size_t cancelled = sync::cancelSelfWakes(notes, ai);
    if (cancelled == 0) return 0;
    std::string failed;
    if (!book->save(&failed)) {
        notes = before;
        log(0, "notes: the blank slate's " + std::to_string(cancelled) + " self-wake(s) of " + ai +
            " were not cancelled: " + failed);
        return 0;
    }
    showWaiting(ai, nullptr);
    return cancelled;
}

// An empty Enter the server policy took: the open turn stopped, the queue the next turn's one prompt. Logged like a
// stop, with what it did.
std::vector<sync::SessionChange> Drivers::takeQueue(sync::SessionId id, const std::string& join) {
    pendingSup_.reset();
    pendingOut_ = Output{};
    auto it = slots_.find(id);
    if (it == slots_.end()) {
        log(id, "take-queue: no driver runs, nothing to stop");
        return {};
    }
    const Phase before = it->second.sup.phase();
    const std::uint64_t turn = it->second.sup.state().openTurn;
    const std::size_t queued = it->second.sup.queue().size();
    const std::uint32_t agents = it->second.sup.activeAgents() - (turn != 0 ? 1 : 0);
    pendingSup_ = it->second.sup;
    append(pendingOut_, pendingSup_->takeQueue(join, options_.clock()));
    const Phase after = pendingSup_->phase();
    const std::string t = "take-queue: turn " + std::to_string(turn);
    log(id, pendingOut_.taken != 0 ? t + ": " + std::to_string(pendingOut_.taken) + " of the " + std::to_string(queued) +
            " queued written into it, nothing stopped"
        : !pendingSup_->joining() ? "take-queue: no turn open or nothing queued, nothing taken"
        : before == Phase::Working && after == Phase::Stopping ? t + " is being stopped; the " +
            std::to_string(queued) + " queued go as the next turn's one prompt"
        : before == Phase::Stopping ? t + " is already being stopped; the " + std::to_string(queued) +
            " queued go as the next turn's one prompt"
        : t + " runs on (" + std::to_string(agents) + " child agents, which a stop would end); the " +
            std::to_string(queued) + " queued go as the next turn's one prompt at its end");
    return changes(pendingOut_, *pendingSup_, 0, id);
}

std::vector<sync::SessionChange> Drivers::flushGrowing(sync::SessionId id) {
    const Millis now = options_.clock();
    pendingSup_.reset();
    pendingOut_ = Output{};
    auto it = slots_.find(id);
    if (it == slots_.end() || !it->second.sup.gathering() || it->second.sup.state().openTurn == 0) {
        return {};
    }
    pendingSup_ = it->second.sup;
    append(pendingOut_, pendingSup_->flushOpen(now));
    return changes(pendingOut_, *pendingSup_, 0, id);
}

void Drivers::sent(sync::SessionId id, bool committed) {
    const std::uint64_t delivered = std::exchange(pendingDelivered_, 0);
    if (!committed) {
        pendingSup_.reset();
        return;
    }
    if (auto at = slots_.find(id); at != slots_.end() && delivered != 0)
        at->second.stall.delivered(delivered, options_.clock());
    if (!pendingSup_) {
        showResolved(id, resolve(id));  // refused for want of a driver, or a stop with none running
        return;
    }
    auto it = slots_.find(id);
    if (it == slots_.end()) {
        slots_.emplace(id, Slot(std::move(*pendingSup_)));
    } else {
        it->second.sup = std::move(*pendingSup_);
    }
    pendingSup_.reset();
    run(id, std::move(pendingOut_), options_.clock(), true);
}

// Brings a slot's supervisor to the session's settings, account, limit, place and resolved command as the store, the
// accounts and the drivers file hold them now, tightening before opening: a move off this machine or a command that no
// longer resolves holds back before anything can take from the queue, and the limit and account are set before a
// resolved command or a move onto this machine lets what waits go on.
Output Drivers::syncSlot(sync::SessionId id, Supervisor& sup, Millis now) {
    const sync::StoredSession* s = store_.find(id);
    if (s == nullptr) {
        return {};
    }
    const ResolvedDriver r = resolve(id);
    if (r.problem.empty()) {
        unresolved_.erase(id);
    } else {
        unresolved_.insert(id);
    }
    const bool none = !r.problem.empty();
    std::string dir;
    bool here = true;
    if (const accounts::Instance* in = instanceOf(s->info)) {
        here = sameMachine(in->machine, options_.machine, options_.hostName);
        dir = in->dir;
    } else {
        // No instance (its AI has none now): the drivers file's directory, on this machine, so that a session
        // whose instance was elsewhere is never left not here.
        const ResolvedDriver line = resolveAI(s->info.aiName, nullptr);
        dir = line.problem.empty() ? line.cwd : sup.cwd();
    }
    Output out;
    if (!here) {
        append(out, sup.setPlace(dir, false, now));
    }
    if (none) {
        append(out, sup.configure({}, dir, options_.table, now));
    }
    append(out, sup.setOptions(s->info.model, s->info.effort, now));
    sup.acceptModelChoice(s->driver);
    append(out, sup.setAccount(s->info.account, now, s->info.autoAccount, &r.command));
    append(out, sup.setLimited(limitedOf(s->info), now));
    append(out, sup.setAdmin(adminOf(s->info), now));
    append(out, sup.setKeepsOut(keepsOut(), now));
    append(out, sup.setReads(readsOf(s->info.aiName, s->info.harness), now));
    if (!none) {
        append(out, sup.configure(r.command, dir, options_.table, now));
    }
    if (here) {
        append(out, sup.setPlace(dir, true, now));
    }
    return out;
}

// The session's account, model, effort or instance changed, durably: a supervisor already running takes them from its
// next turn (one started later reads them from the store and the accounts). An account change ends its driver once no
// turn is open, so the next starts under the new account, with the same session and transcript; so does a change of
// the instance's directory (the next starts there, afresh when the harness session was made elsewhere) or a move of
// the instance to another machine (then none starts here). A session left with no instance works in the drivers file's
// directory, here.
void Drivers::configured(sync::SessionId id, const sync::SessionInfo& info) {
    (void)info;
    auto it = slots_.find(id);
    if (it == slots_.end()) {
        if (started_) {
            showResolved(id, resolve(id));
        }
        return;
    }
    const Millis now = options_.clock();
    run(id, syncSlot(id, it->second.sup, now), now, false);
}

// The person's switch of the session's account, committed and already given to its supervisor by configured(): the AI
// is told to go on on the new account (Supervisor::accountSwitched). A session with no supervisor yet has nothing
// running to go on from: its first start reads the store.
void Drivers::accountSwitched(sync::SessionId id) {
    auto it = slots_.find(id);
    if (it == slots_.end()) {
        return;
    }
    const Millis now = options_.clock();
    run(id, it->second.sup.accountSwitched(now), now, false);
}

// Before the drivers start or adopt (the server's start tells the hub's primary conversation present and may make it
// first), nothing is made here: start() and adopt() go over every session. A supervisor made ahead of an adoption
// would cut the open turn the swap record carries and start a second driver on its session.
void Drivers::made(sync::SessionId id) {
    if (!started_) {
        return;
    }
    showResolved(id, resolve(id));
}

std::string Drivers::retireForSignOut(const std::string& account) {
    for (const auto& [id, slot] : slots_) {
        (void)id;
        const auto& sup = slot.sup;
        if ((sup.driverAccount() == account && (sup.phase() == Phase::Starting || sup.state().openTurn != 0)) ||
                (sup.account() == account && !sup.state().waiting.empty()))
            return "Finish or stop the work using " + account + ", then retry /logout.";
    }
    const auto now = options_.clock();
    for (auto& [id, slot] : slots_)
        if (slot.sup.driverAccount() == account && slot.sup.phase() == Phase::Idle &&
                !run(id, slot.sup.retireIdleLogin(now), now, false))
            return "nexus could not retire the driver for " + account + ". Check the server and retry /logout.";
    return {};
}

Drivers::AccountUse Drivers::accountUse(const std::string& account) const {
    AccountUse use;
    for (const auto& [id, slot] : slots_) {
        (void)id;
        const auto& sup = slot.sup;
        if (!sup.alive() || sup.driverAccount() != account) continue;
        use.inUse = true;
        // Any work the driver holds runs on the access token: a turn, a driver starting, a background agent or
        // command (Supervisor::holdsWork). A driver held (its token refused) holds none.
        use.busy = use.busy || (!sup.held() && sup.holdsWork());
    }
    return use;
}

void Drivers::signedIn(const std::string& account) {
    const Millis now = options_.clock();
    for (auto& [id, t] : slots_) {
        const sync::StoredSession* s = store_.find(id);
        if (s == nullptr || s->info.account != account || !t.sup.held()) {
            continue;
        }
        log(id, "the account " + account + " signed in: its driver may start again");
        run(id, t.sup.signedIn(now), now, false);
    }
}

// The hub has committed the notice of an AI taken out, or settled a session whose AI is back: its supervisor is
// told (stopping what runs, or letting what waits go on). Put back, it first takes the settings, account, command,
// limit, directories kept out and place that the session and the AI's record say now, which may differ from those
// it held when the AI was taken out, so that the next driver starts under them. With none, a session put back with
// prompts queued gets one, which reads them as it starts and takes the oldest; otherwise only what it shows changes.
void Drivers::present(sync::SessionId id, bool present) {
    auto it = slots_.find(id);
    if (it == slots_.end()) {
        if (started_) {     // before start() or adopt(), as made() above
            showResolved(id, resolve(id));
        }
        return;
    }
    const Millis now = options_.clock();
    if (it->second.sup.present() != present) {
        log(id, present ? "its AI is in ais.json again: what waits goes on" :
            "its AI was taken out of ais.json: what runs is stopped and its driver ended");
    }
    Output out;
    if (present) {
        out = syncSlot(id, it->second.sup, now);
    }
    append(out, it->second.sup.setPresent(present, now));
    run(id, std::move(out), now, false);
}

void Drivers::closed(sync::SessionId id) {
    unresolved_.erase(id);
    std::string ai = aiOf(id);
    if (ai.empty()) {
        if (const auto s = sessionAIs_.find(id); s != sessionAIs_.end()) ai = s->second;
    }
    sessionAIs_.erase(id);
    auto it = slots_.find(id);
    if (it != slots_.end()) {
        log(id, "the session was closed: its driver is ended");
        const Millis now = options_.clock();
        closedAt_[id] = now;
        run(id, it->second.sup.shutdown(now), now, false);
    }
    if (!ai.empty()) showWaiting(ai, nullptr);
}

void Drivers::loaded(sync::SessionId id) {
    unresolved_.erase(id);
    if (auto it = slots_.find(id); it != slots_.end()) {
        Slot& t = it->second;
        if (t.proc) {
            // The archive's end of the driver is still under way: it ends now, and nothing it wrote is read.
            const Millis now = options_.clock();
            endTree(id, t, now);
            host_->killGroup(t.proc->pid, SIGKILL);
            // Collected here: nothing kept for it is carried out at release(), whose pid may name another group by then.
            std::erase_if(held_, [&](const Held& h) { return h.pid == t.proc->pid; });
            log(id, "driver " + std::to_string(t.proc->pid) + " of the archived session " + host_->reap(t.proc->pid));
            if (t.proc->out >= 0) host_->close(t.proc->out);
            if (t.proc->in >= 0) host_->close(t.proc->in);
        }
        slots_.erase(it);
    }
    log(id, "the archived session was loaded: its next prompt starts its driver on the harness's own session");
    if (started_) showResolved(id, resolve(id));
}

void Drivers::tellSecret(sync::SessionId id, const std::string& line) {
    auto it = slots_.find(id);
    if (id == 0 || it == slots_.end() || !it->second.proc) {
        return;
    }
    const Phase phase = it->second.sup.phase();
    if (phase != Phase::Idle && phase != Phase::Working && phase != Phase::Stopping) {
        return;
    }
    tell(*it->second.proc, line, options_.clock());
}

// A session's driver as the drivers file now says, for what the window shows of it: a session with no supervisor
// shows down when its AI has none configured, idle otherwise (nothing runs in it); one with a supervisor is told,
// and shows what that makes of it (Supervisor::activity).
// It is read again each kResolveMs while the AI has none (serve()). False when the store did not take a step.
bool Drivers::showResolved(sync::SessionId id, const ResolvedDriver& driver) {
    if (driver.problem.empty()) {
        unresolved_.erase(id);
    } else {
        unresolved_.insert(id);
    }
    auto it = slots_.find(id);
    const Millis now = options_.clock();
    if (it == slots_.end()) {
        const sync::StoredSession* stored = store_.find(id);
        const bool listedNow = listed(id);
        if (!driver.problem.empty() || !listedNow || stored == nullptr || stored->queue.empty()) {
            const sync::Activity base = driver.problem.empty() && listedNow ? sync::Activity::Idle : sync::Activity::Down;
            hub_->setWaiting(id, waitingInSession(id), fileJobIn(id));
            hub_->setActivity(id, base);
            hub_->setTurnOpen(id, false);
            return true;
        }
        // A driver at last for the prompts queued without one: a supervisor for the session, which takes the oldest.
        Output out;
        slots_.emplace(id, Slot(Supervisor(config(id, driver), stored->driver, now, &out, stored->queue)));
        return run(id, std::move(out), now, false);
    }
    const bool none = !driver.problem.empty();
    Supervisor& sup = it->second.sup;
    return run(id, sup.configure(none ? std::vector<std::string>{} : driver.command, none ? sup.cwd() : driver.cwd,
        options_.table, now), now, false);
}

bool Drivers::shutdown(Millis now) {
    for (auto& [id, t] : slots_) {
        if (!run(id, t.sup.shutdown(now), now, false)) {
            return false;
        }
    }
    return true;
}

bool Drivers::alive() const {
    return !sweeps_.empty() ||
        std::any_of(slots_.begin(), slots_.end(), [](const auto& t) { return t.second.proc != nullptr; });
}

bool Drivers::busy() const {
    return std::any_of(slots_.begin(), slots_.end(),
        [](const auto& t) { return t.second.sup.holdsWork(); });
}

bool Drivers::swappable(std::string* why) const {
    if (holding_ || !held_.empty()) {
        *why = "a batch is held";
        return false;
    }
    if (pendingSup_) {
        *why = "a send is between its step and its commit";
        return false;
    }
    if (!asks_.empty() || !mail_.empty()) {
        *why = "a driver's ask or message is read and not yet handed on";
        return false;
    }
    if (!relay_.idle()) {
        *why = "a message to an AI outside nexus is being sent on the message bus";
        return false;
    }
    if (!fileJobs_.empty()) {
        *why = "a board file copy or discord call is running";
        return false;
    }
    for (const auto& [id, t] : slots_) {
        if (t.sup.phase() == Phase::Starting) {
            *why = "session " + std::to_string(id) + "'s driver is starting";
            return false;
        }
        // A closed session (an archive, Command-W) whose driver is still ending: its process belongs to no session the
        // record could name, so the swap waits for it to exit (models/SwapAdopt.tla SwapPoint, witness
        // WSwapAdoptClosedLive).
        if (t.proc && store_.closed(id) && options_.swapFault != Options::SwapFault::ClosedLive) {
            // No bound here: the swap waits, and at its deadline is given up and the server drains (the fail-safe).
            // The line names what it waits for, and for how long, so a driver that never exits is seen.
            const auto at = closedAt_.find(id);
            *why = "session " + std::to_string(id) + " was closed and its driver (process " +
                   std::to_string(t.proc->pid) + ") is still ending" +
                   (at == closedAt_.end() ? std::string()
                                          : ", " + std::to_string(options_.clock() - at->second) + " ms after the close");
            return false;
        }
    }
    return true;
}

std::vector<SwapSession> Drivers::swapSessions() const {
    std::vector<SwapSession> out;
    for (const auto& [id, t] : slots_) {
        // Only what the store holds: a closed session's supervisor stays in slots_ after its driver ended, and the image
        // swapped to, whose store finds no closed session, would refuse the record for naming it (the studio, 2026-12-05:
        // session 6 archived at 02:17, the swap at 02:24 refused by both images, every driver ended; SwapAdopt.tla
        // RecordHeld, witness WSwapAdoptRecordClosed).
        if (store_.find(id) == nullptr && options_.swapFault != Options::SwapFault::RecordClosed) continue;
        SwapSession s;
        s.id = id;
        s.sup = t.sup.snapshot();
        if (t.proc) {
            const Process& p = *t.proc;
            s.process = SwapProcess{p.pid, p.in, p.out, p.nativeBus, p.pending, p.closeInput, p.reader.state(),
                                    p.brokenSince, p.broken, p.brokenTold};
        }
        out.push_back(std::move(s));
    }
    return out;
}

bool Drivers::adopt(const std::vector<SwapSession>& sessions, std::string* why, std::string from) {
    if (!options_.creditsBook.empty() && options_.wall)
        creditsBook_ = loadCreditsBook(options_.creditsBook, options_.wall() / 1000);
    std::map<sync::SessionId, Slot> slots;
    // One entry that cannot be adopted is dropped, loudly, and every other adopted. A refusal of the whole record ends
    // every driver (the image swapped to execs back, and one that cannot take it either ends as at a crash: the studio,
    // 2026-12-05), so no single entry may cost the rest (models/SwapAdopt.tla SwapKeepsAdoptable, witness
    // WSwapAdoptAllOrNone). Nothing of a dropped entry is touched here: its driver is ended by endDropped once the image
    // serves, so a refusal after this (the store failing below, or the start's later steps) hands the record back
    // whole, every descriptor open (witness WSwapAdoptDropEarly).
    std::vector<Dropped> dropped;
    auto drop = [&](const SwapSession& s, const std::string& what) {
        if (options_.swapFault == Options::SwapFault::AllOrNone) {
            *why = "the swap record's entry for session " + std::to_string(s.id) + ": " + what;
            return false;
        }
        dropped.push_back(Dropped{s.id, s.process, what});
        if (options_.swapFault == Options::SwapFault::DropEarly && s.process) {
            host_->close(s.process->in);
            host_->close(s.process->out);
            host_->killGroup(s.process->pid, SIGKILL);
        }
        return true;
    };
    for (const SwapSession& s : sessions) {
        if (store_.find(s.id) == nullptr) {
            if (!drop(s, store_.closed(s.id) ? "the session is closed" : "the store does not hold the session")) return false;
            continue;
        }
        std::unique_ptr<Process> p;
        if (s.process) {
            p = std::make_unique<Process>();
            if (!p->reader.restore(s.process->reader)) {
                if (!drop(s, "its driver output reader cannot be where the record says")) return false;
                continue;
            }
            p->pid = s.process->pid;
            p->nativeBus = s.process->nativeBus;
            p->in = s.process->in;
            p->out = s.process->out;
            p->pending = s.process->pending;
            p->closeInput = s.process->closeInput;
            p->brokenSince = s.process->brokenSince;
            p->broken = s.process->broken;
            p->brokenTold = s.process->brokenTold;
        }
        Slot slot(Supervisor::adopt(config(s.id, resolve(s.id)), s.sup));
        if (slot.sup.credits().out && slot.sup.credits().resetAt != 0 && !slot.sup.credits().account.empty())
            slot.booked = slot.sup.credits().account;
        slot.proc = std::move(p);
        slots.emplace(s.id, std::move(slot));
    }
    slots_ = std::move(slots);
    swappedFrom_ = std::move(from);
    started_ = true;
    for (sync::SessionId id : store_.ids()) {
        auto it = slots_.find(id);
        if (it != slots_.end()) {
            showOpen(id, it->second);
            continue;
        }
        const sync::StoredSession* stored = store_.find(id);
        const ResolvedDriver r = resolve(id);
        const bool isDropped = std::any_of(dropped.begin(), dropped.end(),
                                           [id](const Dropped& d) { return d.id == id; });
        const bool outInBook = !isDropped && options_.wall && stored != nullptr && !stored->info.account.empty() &&
            creditsBook_.until(stored->info.account, options_.wall() / 1000) != 0;
        if (outInBook && r.problem.empty() && listed(id) && stored->driver.openTurn == 0) {
            unresolved_.erase(id);
            Output out;
            const Millis adoptNow = options_.clock();
            auto [ins, ok] = slots_.emplace(
                id, Slot(Supervisor(config(id, r), stored->driver, adoptNow, &out, stored->queue)));
            (void)ok;
            if (ins->second.sup.credits().out && ins->second.sup.credits().resetAt != 0 &&
                !ins->second.sup.credits().account.empty()) {
                ins->second.booked = ins->second.sup.credits().account;
            }
            if (!run(id, std::move(out), adoptNow, false)) {
                *why = "the store failed while session " + std::to_string(id) + "'s credits state was adopted";
                return false;
            }
            continue;
        }
        if (r.problem.empty()) {
            unresolved_.erase(id);
        } else {
            unresolved_.insert(id);
        }
        const sync::Activity base = r.problem.empty() && listed(id) ? sync::Activity::Idle : sync::Activity::Down;
        hub_->setWaiting(id, waitingInSession(id), fileJobIn(id));
        hub_->setActivity(id, base);
        hub_->setTurnOpen(id, false);
    }
    for (const auto& [id, t] : slots_) {
        if (t.proc) {
            log(id, "driver " + std::to_string(t.proc->pid) + " adopted from the build swapped from");
        }
    }
    // Each held to this image's configuration: a turn running weaker than its AI's limit now, or for an AI taken out
    // of ais.json, is stopped as a reload would stop it (Supervisor::adopted).
    const Millis now = options_.clock();
    for (auto& [id, t] : slots_) {
        Output out = t.sup.adopted(now);
        if (out == Output{}) {
            continue;
        }
        log(id, "the adopted turn runs under a weaker limit than this build's configuration, or for an AI no "
            "longer in ais.json: it is stopped");
        if (!run(id, std::move(out), now, false)) {
            *why = "the store failed while session " + std::to_string(id) + "'s adopted turn was stopped";
            return false;
        }
    }
    // Each driver adopted runs the build swapped from: marked, and one at an idle point now retired, quietly, so the next
    // prompt starts one of this build (Supervisor::adoptedFromSwap, retireStale; Supervisor.tla Adopt, RetireStale).
    for (auto& [id, t] : slots_) {
        t.sup.adoptedFromSwap(options_.retireAtIdle.contains(sessionHarness(id)), !retireAtIdleOf(id));
        if (!t.proc) {
            continue;
        }
        Output out;
        retireStale(id, t.sup, out, now);
        if (out == Output{}) {
            continue;
        }
        if (!run(id, std::move(out), now, false)) {
            *why = "the store failed while session " + std::to_string(id) + "'s driver from the build before was retired";
            return false;
        }
    }
    adopted_ = 0;
    for (const SwapSession& s : sessions) {
        if (s.process && std::none_of(dropped.begin(), dropped.end(), [&](const Dropped& d) { return d.id == s.id; }))
            ++adopted_;
    }
    dropped_ = std::move(dropped);
    for (const Dropped& d : dropped_) {
        log(d.id, "the swap record's entry for this session is dropped: " + d.what +
            (d.process ? "; its driver " + std::to_string(d.process->pid) + " is ended once this image serves"
                       : std::string()) + "; every other driver is adopted");
    }
    return true;
}

bool Drivers::endDropped(Millis now, std::size_t* adopted, std::string* why) {
    if (adopted != nullptr) *adopted = adopted_;
    std::vector<Dropped> dropped = std::move(dropped_);
    dropped_.clear();
    for (Dropped& d : dropped) {
        if (d.process) {
            // The whole tree, as any driver's end (endJobs: its background jobs in their own groups too), then its
            // own group, its descriptors closed; its exit collected by serve, never waited for here.
            Process p;
            p.pid = d.process->pid;
            std::vector<std::string> lines;
            if (options_.swapFault != Options::SwapFault::DropEarly) {
                (void)endJobs(d.id, p, now, &lines);
                host_->close(d.process->in);
                host_->close(d.process->out);
            }
            host_->killGroup(p.pid, SIGKILL);
            strays_.push_back(Stray{d.id, p.pid, now + options_.timing.termGrace, false});
            log(d.id, "driver " + std::to_string(p.pid) + " of the dropped swap record entry ended (SIGKILL)");
            // Owed to the AI, durably, before its session is started again over the store: nexus saw this driver end,
            // so what it ran is said as it is, never as unknown (Supervisor::noteEndedWork).
            if (const sync::StoredSession* stored = store_.find(d.id); stored != nullptr && hub_ != nullptr && !slots_.contains(d.id)) {
                sync::DriverState state = stored->driver;
                state.driverLive = false;
                if (state.endedWorkId == 0) state.endedWorkId = state.nextTurn;
                if (state.endedWorkTurn != 0) {
                    state.endedWorkTurn = 0;
                    state.endedWorkRepeat = 2;
                    sync::supersedeEndedWork(state.endedWork, std::exchange(state.endedWorkLater, {}), true);
                }
                state.endedWork.push_back("your previous driver (pid " + std::to_string(p.pid) + "), and the "
                    "sub-agents it ran in its harness: nexus killed it at " + sync::utcOf(wallNow()) + " (its swap "
                    "record entry was dropped); outcome unknown");
                for (auto& line : lines) state.endedWork.push_back(std::move(line));
                std::string failed;
                if (!hub_->commit(d.id, {sync::SessionChange{nullptr, {}, std::move(state)}}, &failed))
                    log(d.id, "what ended with the dropped driver was not kept for the AI: " + failed);
            }
        }
        // A session the store still holds goes through the start's own path: an open turn is recovered, what waits
        // is started, as after a restart; nothing of it shows idle with work stranded (SwapAdopt.tla NoStranded,
        // witness WSwapAdoptDroppedIdle).
        if (store_.find(d.id) != nullptr && options_.swapFault != Options::SwapFault::DroppedIdle &&
            slots_.find(d.id) == slots_.end()) {
            if (!startSession(d.id, now)) {
                *why = "the store failed while session " + std::to_string(d.id) + " was started after its swap record "
                       "entry was dropped";
                return false;
            }
        }
    }
    return true;
}

void Drivers::collectStrays(Millis now) {
    for (auto it = strays_.begin(); it != strays_.end();) {
        if (host_->exited(it->pid)) {
            log(it->id, "driver " + std::to_string(it->pid) + " of the dropped swap record entry " + host_->reap(it->pid));
            it = strays_.erase(it);
            continue;
        }
        if (!it->told && now >= it->deadline) {
            it->told = true;
            log(it->id, "driver " + std::to_string(it->pid) + " of the dropped swap record entry is still running " +
                std::to_string(now - (it->deadline - options_.timing.termGrace)) + " ms after its SIGKILL: it is "
                "collected once it exits; nothing waits for it");
        }
        ++it;
    }
}

const Supervisor* Drivers::supervisor(sync::SessionId id) const {
    auto it = slots_.find(id);
    return it == slots_.end() ? nullptr : &it->second.sup;
}

std::size_t Drivers::unwritten(sync::SessionId id) const {
    auto it = slots_.find(id);
    return it == slots_.end() || !it->second.proc ? 0 : it->second.proc->pending.size();
}

pid_t Drivers::pid(sync::SessionId id) const {
    auto it = slots_.find(id);
    return it == slots_.end() || !it->second.proc ? -1 : it->second.proc->pid;
}

// An output as the changes of one step of the store: the prompts it took from the queue's head, its entries, and the
// supervisor's durable state when it changed.
std::vector<sync::SessionChange> Drivers::changes(const Output& out, const Supervisor& sup, sync::SessionId id,
                                                  sync::SessionId session) const {
    std::vector<sync::SessionChange> changes;
    for (std::size_t i = 0; i < out.taken; ++i) {
        changes.push_back(sync::takeQueued());
    }
    for (const Effect& e : out.effects) {
        if (hiddenFailure(id, e)) {
            continue;
        }
        if (e.what == Effect::What::Compacted) {
            // The harness compacted the AI's context: the one entry of that compaction, drawn as the light blue bubble.
            auto compacted = std::make_shared<sync::SessionEntry>(sync::SessionEntry{EntryKind::Notice, e.text, true});
            compacted->compaction = true;
            changes.push_back(sync::SessionChange{std::move(compacted), {}});
            continue;
        }
        sync::EntryRef plain = id != 0 && !e.problemCode.empty() ? plainEntry(id, e) : nullptr;
        if (!plain && e.peer) {
            // Peer talk: the AI's text or tool line in a turn another AI's message opened (models/PeerTalk.tla).
            auto made = std::make_shared<sync::SessionEntry>(sync::SessionEntry{entryKind(e.what), e.text, true, 0, 0,
                                                                                false, e.continues});
            made->peer = true;
            plain = std::move(made);
        }
        changes.push_back(sync::SessionChange{plain ? plain : entry(entryKind(e.what), e.text, e.continues), {}});
    }
    // The driver's state with the step's effects, and with it the Nexus AIs' messages written in the open turn: in this
    // one record, so that no durable prefix of the store holds the turn without them (a write into a running turn
    // changes no other state, and is recorded for them alone; Hub::turnMailAfter, Hub::cutTurnMail).
    if (out.durable || !out.busWritten.empty()) {
        sync::DriverState state = sup.state();
        const sync::StoredSession* stored = store_.find(session != 0 ? session : id);
        state.turnMail = sync::Hub::turnMailAfter(stored != nullptr ? stored->driver : sync::DriverState{}, state,
                                                  out.busIds);
        changes.push_back(sync::SessionChange{nullptr, {}, std::move(state)});
    }
    return changes;
}

// What the person is not told in the transcript (server/driver_messages.h MessageShown): a turn cut short (the
// server restarted, the driver went, a message written into it may not have arrived), a turn stopped, a line of the
// server's own marked logOnly, and driver failures except toolbox failures and answers to the person's ask. Each goes
// to the server log with its cause, so nothing fails silently; a failure that breaks the session shows in the state
// cursor, red until it works again (showOpen).
bool Drivers::hiddenFailure(sync::SessionId id, const Effect& e) const {
    if (shownInTranscript(e)) {
        return false;
    }
    const MessageShown how = e.problemCode.empty() ? MessageShown::Quiet :
        driverMessageShown(driverMessageId(e.problemCode, e.problemCause));
    const std::string cause = e.problemCause.empty() ? std::string() : " [" + e.problemCode + ": " + e.problemCause + "]";
    if (e.problemCode == "rate-limit") log(id, "provider rate limit (no automatic retry): " + e.text + cause);
    else if (how == MessageShown::Broken) log(id, "failure (session broken): " + e.text + cause);
    else if (e.what == Effect::What::Stopped) log(id, "turn stopped");
    else if (e.what == Effect::What::Cut || !e.problemCode.empty()) log(id, "turn cut short: " + e.text + cause);
    else log(id, e.text + cause);
    return true;
}

// A failure told in plain words (server/driver_messages.h): the policy's sentence for its message id, naming the AI and
// its harness, then a blank line and the technical text, which the window shows one click away (detailStart). Null,
// and the text goes as it is, when the session is not held or the policy gives nothing usable.
sync::EntryRef Drivers::plainEntry(sync::SessionId id, const Effect& e) const {
    const sync::StoredSession* stored = store_.find(id);
    if (stored == nullptr || hub_ == nullptr) return nullptr;
    const std::string_view messageId = driverMessageId(e.problemCode, e.problemCause);
    const std::string plain = hub_->policyNotice("driver_error", {
        {"id", std::string(messageId)},
        {"ai", stored->info.aiName},
        {"harness", harnessName(stored->info.harness)},
        {"harness_id", stored->info.harness},
        {"cause", causeInWords(e.problemCause)},
    });
    const std::size_t limit = hub_->limits().text;
    if (plain.empty() || plain.rfind("Notice policy", 0) == 0 || plain.size() + 2 + e.text.size() > limit) {
        return nullptr;
    }
    auto made = std::make_shared<sync::SessionEntry>();
    made->kind = EntryKind::Notice;
    made->text = plain + "\n\n" + e.text;
    made->detailStart = static_cast<std::uint32_t>(plain.size() + 2);
    return made;
}

// The AI's text still growing, as the session's open entry, and what the AI is doing (the window's state
// cursor): in memory only, never in the store. True when either changed.
bool Drivers::waitingInSession(sync::SessionId id) {
    if (hub_ == nullptr) return false;
    const sync::StoredSession* stored = store_.find(id);
    if (stored == nullptr || store_.closed(id)) return false;
    const std::string& ai = stored->info.aiName;
    sessionAIs_[id] = ai;
    // Open notes lazily so persisted self-wakes keep the cursor blue on cold start and swap before serveWakes().
    if (NoteStore* book = noteBook()) {
        for (const sync::Wake& w : book->notes().wakes)
            if (w.author == ai && w.to == ai && w.every == 0 && hub_->wakeSession(ai, w.session) == id) return true;
    }
    // Unreleased ledger declarations (`nexus_own`, including auto-declared `nexus_ssh` jobs) keep the target
    // session pulsing blue until released (docs/coming-back.md; Glenn, 2026-12-06), unless the person started that
    // conversation fresh after it was made (/clear, /close all): nothing of the old one follows them in, and a stop
    // ends grey (Glenn, 2026-12-09). The declaration stays on the ledger.
    const std::uint64_t start = hub_->conversationStart(id);
    for (const sync::Ownership& own : hub_->ownedBy(ai))
        if (hub_->wakeSession(ai, own.session) == id && own.since >= start) return true;
    // A message it sent another AI with no reply from that AI yet: it waits on work, not on the person (Glenn,
    // 2026-12-12: "When you are waiting for her reply, you should not have a grey pip, but a blue one."; Hub::awaitsReply).
    return hub_->awaitsReply(id, hub_->clockNow());
}

// A file job of session `id` that runs: work that runs, shown at work whatever holds (Hub::setWaiting `running`).
bool Drivers::fileJobIn(sync::SessionId id) const {
    return std::any_of(fileJobs_.begin(), fileJobs_.end(), [id](const FileJob& j) { return j.id == id; });
}

bool Drivers::showOpen(sync::SessionId id, const Slot& t) {
    const bool open = hub_->setOpen(id, t.sup.gathered(), t.sup.continuing(), t.sup.peerTurn());
    const bool credits = hub_->setCredits(id, t.sup.credits());
    if (credits) keepBook(t);
    const bool waiting = hub_->setWaiting(id, waitingInSession(id), fileJobIn(id));
    hub_->setTurnOpen(id, t.sup.turnOpen());
    hub_->setSessionUsage(id, t.sup.sessionUsage());
    // What friends see of it (nexus_bus_status who): its children's labels, and each recovery that ran.
    hub_->setChildren(id, t.sup.activeAgents() - (t.sup.state().openTurn != 0), t.sup.childLabels(), t.sup.childModels(),
        t.sup.childEfforts());
    // Why it is down, if it is, and how its last driver ended (nexus_bus_status who; docs/continuity.md).
    const Supervisor::Ended& ended = t.sup.lastEnd();
    hub_->setDriverEnd(id, t.sup.downWhy(), ended.exit.empty() ? std::string() : ended.exit + ": " + ended.why);
    for (; t.recoveries < t.sup.recoveries(); ++t.recoveries) hub_->noteRestart(id);
    t.recoveries = t.sup.recoveries();
    // A failure is no transcript item, so the cursor says it: red after a crash or a turn that ended in an error, once
    // the recoveries the window allows are spent (Supervisor::activity, kMaxRecoveries; shownActivity).
    const bool activity = hub_->setActivity(id, t.sup.shownActivity(), t.sup.activeAgents());
    // The "Compacting…" bubble while the harness compacts (Supervisor::compacting; models/Compaction.tla).
    const bool compacting = hub_->setCompacting(id, t.sup.compacting());
    return open || waiting || activity || credits || compacting;
}

// A session's credits into the book (server/credits_book.h): out with a reset time puts its account in, until then;
// back (a turn answered, the account switched) takes the account it put in out. Written whole when it changed; a
// failure to write is said once, and the book in memory still serves this run.
void Drivers::keepBook(const Slot& t) {
    if (options_.creditsBook.empty() || !options_.wall) return;
    const sync::Credits& c = t.sup.credits();
    bool changed = creditsBook_.expire(options_.wall() / 1000);
    if (c.out && c.resetAt != 0 && !c.account.empty()) {
        if (!t.booked.empty() && t.booked != c.account) changed = creditsBook_.back(t.booked) || changed;
        changed = creditsBook_.out(c.account, c.resetAt) || changed;
        t.booked = c.account;
    } else if (!t.booked.empty()) {
        changed = creditsBook_.back(t.booked) || changed;
        t.booked.clear();
    }
    if (!changed) return;
    if (saveCreditsBook(options_.creditsBook, creditsBook_)) {
        creditsBookSaid_.clear();
    } else if (creditsBookSaid_ != options_.creditsBook) {
        creditsBookSaid_ = options_.creditsBook;
        std::fprintf(stderr, "nexus-server: credits: cannot write %s: an account out of credits is not remembered "
                     "across a restart until it can be written\n", options_.creditsBook.c_str());
    }
}

bool Drivers::accountCreditsAvailable(const std::string& account, Millis now, bool* changed) {
    if (account.empty()) return true;
    bool bookChanged = false;
    if (!options_.creditsBook.empty() && options_.wall) {
        bookChanged = creditsBook_.expire(options_.wall() / 1000);
        bookChanged = creditsBook_.back(account) || bookChanged;
    }
    for (auto& [sid, slot] : slots_) {
        if (slot.booked == account) {
            slot.booked.clear();
            if (!options_.creditsBook.empty() && options_.wall) {
                bookChanged = creditsBook_.back(account) || bookChanged;
            }
        }
    }
    if (bookChanged && !options_.creditsBook.empty()) {
        if (saveCreditsBook(options_.creditsBook, creditsBook_)) {
            creditsBookSaid_.clear();
        } else if (creditsBookSaid_ != options_.creditsBook) {
            creditsBookSaid_ = options_.creditsBook;
            std::fprintf(stderr, "nexus-server: credits: cannot write %s: an account out of credits is not remembered "
                         "across a restart until it can be written\n", options_.creditsBook.c_str());
        }
    }
    for (auto& [sid, slot] : slots_) {
        Output out = slot.sup.creditsAvailable(account, now);
        const bool any = !out.effects.empty() || out.durable || !out.commands.empty() || out.taken != 0;
        if (any) {
            if (!run(sid, std::move(out), now, false, changed)) return false;
        } else if (hub_ != nullptr && showOpen(sid, slot) && changed != nullptr) {
            *changed = true;
        }
    }
    return true;
}

std::map<std::string, std::string> Drivers::unreachable() const {
    std::map<std::string, std::string> out;
    for (const auto& [id, slot] : slots_) {
        const Supervisor& sup = slot.sup;
        if (sup.unreachable().empty()) continue;
        const std::string& account = sup.driverAccount().empty() ? sup.account() : sup.driverAccount();
        if (!account.empty()) out[account] = sup.unreachable();
    }
    return out;
}

std::map<std::string, std::uint64_t> Drivers::outUntil() const {
    std::map<std::string, std::uint64_t> out;
    if (!options_.wall) return out;
    const std::uint64_t now = options_.wall() / 1000;
    for (const auto& [account, at] : creditsBook_.entries())
        if (at > now) out.emplace(account, at);
    return out;
}

// The step's effects and durable state, in one step of the store.
bool Drivers::commit(sync::SessionId id, const Output& out, bool* changed) {
    const std::vector<sync::SessionChange> changes = this->changes(out, slots_.at(id).sup, id);
    if (changes.empty()) {
        return true;
    }
    if (store_.closed(id)) {
        // A closed session takes nothing more: what its ending driver reports is dropped, and said in the log.
        log(id, "the session is closed: " + std::to_string(changes.size()) + " change" +
            (changes.size() == 1 ? "" : "s") + " from its driver dropped");
        return true;
    }
    std::string why;
    if (!hub_->commit(id, changes, &why)) {
        log(id, "the store did not take the driver's step: " + why);
        return false;
    }
    if (changed != nullptr) {
        *changed = true;
    }
    return true;
}

// An output: committed (unless it was already, with the window's action), then its commands carried out in order;
// what carrying them out gives (a driver that could not start) goes the same way.
bool Drivers::run(sync::SessionId id, Output out, Millis now, bool committed, bool* changed) {
    std::vector<Output> queue;
    queue.push_back(std::move(out));
    for (std::size_t i = 0; i < queue.size(); ++i) {
        Output o = std::move(queue[i]);
        if (!(i == 0 && committed) && !commit(id, o, changed)) {
            return false;
        }
        if (hub_ != nullptr) {
            // Other AIs' messages written to the driver are delivered; ones that wait when its start failed met a
            // failed wake (Hub::busWritten, Hub::busWakeFailed; models/BusMail.tla Open, WakeFail).
            const Supervisor& sup = slots_.at(id).sup;
            if (!hub_->busWritten(id, o.busIds)) {
                log(id, "the store did not take a message's delivered mark");
                return false;
            }
            if (o.friendNotesAt) hub_->friendNotesGiven(id, *o.friendNotesAt);
            const bool failed = std::any_of(o.effects.begin(), o.effects.end(),
                [](const Effect& e) { return !e.problemCode.empty(); });
            if (failed && sup.state().openTurn == 0 && !sup.state().waiting.empty()) {
                hub_->busWakeFailed(id, sup.state().waiting);
            }
        }
        if (o.credential) {
            log(id, "the driver's credential: " + std::string(driver::billingName(o.credential->billing)) +
                (o.credential->plan.empty() ? std::string() : " (" + o.credential->plan + ")"));
        }
        if (o.staleRetired) {
            const Slot& r = slots_.at(id);
            if (r.proc) {
                retiredAtIdle_[id] = r.proc->pid;
            }
            log(id, "driver " + (r.proc ? std::to_string(r.proc->pid) : std::string("(none)")) +
                " retired at idle: it runs build " + (swappedFrom_.empty() ? std::string("(none)") : swappedFrom_) +
                ", the server " + (options_.build.empty() ? std::string("(none)") : options_.build));
        }
        for (const std::string& note : o.notes) {
            log(id, note);
        }
        if (o.sessionCostUsd) {
            char cost[64];
            std::snprintf(cost, sizeof cost, "the session has cost $%.4f so far", *o.sessionCostUsd);
            log(id, cost);
        }
        Slot& t = slots_.at(id);
        std::vector<Output> more;
        for (const Command& c : o.commands) {
            carryOut(id, t, c, more, now);
        }
        for (Output& m : more) {
            queue.push_back(std::move(m));
        }
    }
    if (showOpen(id, slots_.at(id)) && changed != nullptr) {
        *changed = true;
    }
    return true;
}

void Drivers::carryOut(sync::SessionId id, Slot& t, const Command& c, std::vector<Output>& more, Millis now) {
    Process* p = t.proc.get();
    switch (c.kind) {
        case Command::Kind::Start: {
            if (p != nullptr) {
                log(id, "a driver start while one runs was ignored: a bug in the supervisor");
                return;
            }
            if (const std::string refused = policy::workDirRefusal(c.argv, options_.home); !refused.empty()) {
                log(id, "the driver was not started: " + refused);
                more.push_back(t.sup.exited("could not be started: " + refused, now));
                return;
            }
            // The default home of an AI added with every default (health::defaultHome) is made here too, as the health
            // pass makes it (Server's health tick): a driver started before that pass's next look (an AI added and
            // signed in within the same second) found no directory, failed to start three times ("cannot work in")
            // and was held (setup_functional_mock, 2026-12-04, once its sign-in no longer waited 3 s).
            for (std::size_t i = 1; i + 1 < c.argv.size(); ++i) {
                if (c.argv[i] != "--cwd") continue;
                health::Subject home;
                home.cwd = c.argv[i + 1];
                home.defaultDir = !options_.home.empty() && home.cwd == health::defaultHome(options_.home, aiOf(id));
                home.here = true;   // a driver this server starts works on this machine
                if (health::makeDefaultHome(home)) log(id, "made " + home.cwd + ", " + aiOf(id) + "'s home as added");
            }
            // Each directory the wall grants a walled AI to write is the directory itself at every start: its own
            // directory and its memory directory (policy::grantRootsRefusal), then its temporary directory (wallEnv,
            // ownTemp). One that is a link, has a link in its path, is no directory or is another user's is never
            // resolved and granted as what it names, and nothing stands in for it: the AI is not started, and the
            // session says which directory and why. After the default home is made, so one not there yet is no refusal.
            if (const std::string refused = policy::grantRootsRefusal(c.argv, ::getuid()); !refused.empty()) {
                log(id, "the driver was not started: " + refused);
                more.push_back(t.sup.exited("could not be started: " + refused, now));
                return;
            }
            // A configured directory the wall refuses (policy::configuredDirRefusal: a link, on the floor, inside a
            // directory an AI writes) is never passed to the driver, which would grant it itself: it starts without
            // it, and the session says which and why.
            std::vector<std::string> argv = c.argv;
            std::vector<std::string> refused;
            std::string tempRefused;
            const std::vector<std::string> env = wallEnv(argv, &refused, &tempRefused);
            if (!tempRefused.empty()) {
                const std::string why = "it has no temporary directory of its own: " + tempRefused + ". nexus makes that "
                    "directory for the AI alone, and an AI that is not the admin is given no other: remove what stands "
                    "at that name, or correct the server's TMPDIR, and start it again";
                log(id, "the driver was not started: " + why);
                more.push_back(t.sup.exited("could not be started: " + why, now));
                return;
            }
            if (!refused.empty()) {
                argv = policy::withoutRefusedDirs(argv, refused);
                std::string text = "The wall did not grant " + std::string(refused.size() == 1 ? "a directory" :
                    "directories") + " configured for " + aiOf(id) + ", and it starts without " +
                    (refused.size() == 1 ? "it" : "them") + ":";
                for (const std::string& r : refused) {
                    text += "\n- " + r;
                    log(id, "the wall does not grant " + r);
                }
                text += "\nName a directory that is its own real path, off ~/.ssh, ~/.nexus and the credential stores, "
                    "and inside no AI's directory, in ais.json, and start it again.";
                Output notice;
                notice.effects.push_back(Effect{Effect::What::Notice, text, 0});
                more.push_back(std::move(notice));
            }
            auto proc = std::make_unique<Process>();
            std::string why;
            proc->pid = host_->spawn(argv, env, &proc->in, &proc->out, &why);
            if (proc->pid < 0) {
                more.push_back(t.sup.exited("could not be started: " + why, now));
                return;
            }
            if (options_.sessionStarted) options_.sessionStarted(sessionHarness(id));
            log(id, "driver " + std::to_string(proc->pid) + " started: " + c.argv[0]);
            if (hub_ != nullptr && t.sup.state().nextTurn > 1) hub_->noteDriverRestart(id);
            t.proc = std::move(proc);
            return;
        }
        case Command::Kind::Write:
            if (p != nullptr) {
                // Its harness is alive to tell the AI of the jobs that finished so far: endJobs names only later ones.
                p->finished.clear();
                p->pending += c.line;
                if (holding_) {
                    held_.push_back(Held{p->pid, 0});
                } else {
                    flushInput(*p, now);
                }
            }
            return;
        case Command::Kind::CloseInput:
            if (p != nullptr) {
                // The driver is being ended: its tree is looked at while the driver still holds it together, so a
                // harness that ends before its shells leaves none unseen (models/DriverEnd.tla EndLook).
                lookAtTrees(p);
                p->closeInput = true;
                if (holding_) {
                    held_.push_back(Held{p->pid, 0});
                } else {
                    flushInput(*p, now);
                }
            }
            return;
        case Command::Kind::Terminate:
        case Command::Kind::Kill:
            if (p != nullptr) {
                lookAtTrees(p);
                const int sig = c.kind == Command::Kind::Terminate ? SIGTERM : SIGKILL;
                if (holding_) {
                    held_.push_back(Held{p->pid, sig});
                } else {
                    host_->killGroup(p->pid, sig);
                }
            }
            return;
    }
}

// The batch is durable: what its steps told the drivers goes out in the order they told it, each write or close of a
// driver's input and each signal in turn, as carryOut does them unheld. A process's input is written up to where it was
// told (its bytes are queued in order, and a close waits for them); a write the pipe will not take now is finished by
// serve() later, as unheld. Then whatever an earlier pass left unwritten, which serve() kept while holding. Every
// process a signal was kept for is still uncollected (only serve() collects, and the server releases before it serves
// again), so its pid still names its group.
void Drivers::release(Millis now) {
    holding_ = false;
    for (const Held& h : held_) {
        if (h.sig != 0) {
            host_->killGroup(h.pid, h.sig);
            continue;
        }
        for (auto& [id, t] : slots_) {
            if (t.proc && t.proc->pid == h.pid) {
                flushInput(*t.proc, now);
            }
        }
    }
    held_.clear();
    for (auto& [id, t] : slots_) {
        if (t.proc) {
            flushInput(*t.proc, now);
        }
    }
}

// A line for the driver that is no step of its supervisor's (the server's features, a secret's answer): queued after
// what it was told before, and held like the rest until the batch is durable.
void Drivers::tell(Process& p, const std::string& line, Millis now) {
    p.pending += line;
    if (holding_) {
        held_.push_back(Held{p.pid, 0});
    } else {
        flushInput(p, now);
    }
}

// Writes what the driver will take now; a driver that stopped reading its input loses what is left.
void Drivers::flushInput(Process& p, Millis now) {
    while (!p.pending.empty() && p.in >= 0) {
        int err = 0;
        const ssize_t n = host_->write(p.in, p.pending.data(), p.pending.size(), &err);
        if (n > 0) {
            p.pending.erase(0, static_cast<std::size_t>(n));
        } else if (n < 0 && err == EINTR) {
            continue;
        } else if (n < 0 && err == EAGAIN && p.pending.size() <= options_.maxInput) {
            return;
        } else {
            // A pipe that failed, or a driver that stopped reading with more than maxInput bytes waiting for it
            // (kMaxDriverInput): taken as broken alike, so what waits for a driver is bounded.
            const bool full = n < 0 && err == EAGAIN;
            p.pending.clear();
            host_->close(p.in);
            p.in = -1;
            if (!p.brokenSince) {
                p.brokenSince = now;
                p.broken = full ? "input (it stopped reading it, with more than " + std::to_string(options_.maxInput) +
                    " bytes waiting)" : "input";
            }
        }
    }
    if (p.closeInput && p.pending.empty() && p.in >= 0) {
        host_->close(p.in);
        p.in = -1;
    }
}

// Up to `limit` bytes of the driver's output, as messages to its supervisor.
std::string Drivers::releaseEndedWork(sync::SessionId id, Output& out, const std::string& number,
                                      std::string& why) {
    std::uint64_t notice = 0;
    const bool valid = !number.empty() && number.size() <= 19 && number[0] != '0' &&
        number.find_first_not_of("0123456789") == std::string::npos;
    if (valid) notice = std::stoull(number);
    const std::string ai = aiOf(id);
    std::string answer;
    for (auto& [sid, slot] : slots_) {
        if (notice == 0 || aiOf(sid) != ai) continue;
        std::vector<std::string> carried;
        Output o = slot.sup.releaseEndedWork(notice, carried);
        if (sid == id) append(out, std::move(o));
        else if (!carried.empty()) releasedElsewhere_.emplace_back(sid, std::move(o));
        if (carried.empty()) continue;
        answer += std::string(answer.empty() ? "" : "\n") + "Released ended-work-" + number + ", conversation " +
                  std::to_string(sid) + ". What it said, now off your ledger:";
        for (const auto& line : carried) answer += "\n- " + line;
    }
    if (answer.empty())
        why = "No notice ended-work-" + number + " of yours waits. nexus_own list shows what does.";
    return answer;
}

void Drivers::readSome(sync::SessionId id, Slot& t, Output& out, Millis now, std::size_t limit, bool* changed) {
    Process& p = *t.proc;
    std::vector<driver::DriverReader::Item> items;
    char buffer[16 * 1024];
    std::size_t total = 0;
    while (p.out >= 0 && total < limit) {
        int err = 0;
        const ssize_t n = host_->read(p.out, buffer, sizeof buffer, &err);
        if (n > 0) {
            p.reader.feed(std::string_view(buffer, static_cast<std::size_t>(n)), items);
            total += static_cast<std::size_t>(n);
        } else if (n < 0 && err == EINTR) {
            continue;
        } else if (n < 0 && err == EAGAIN) {
            break;
        } else {
            p.reader.finish(items);
            host_->close(p.out);
            p.out = -1;
            if (!p.brokenSince) {
                p.brokenSince = now;
                p.broken = "output";
            }
        }
    }
    for (driver::DriverReader::Item& item : items) {
        if (!item.message) {
            append(out, t.sup.refused(item.error, now));
            continue;
        }
        // Output of the AI's own (server/turn_stall.h): its text, a tool call (nexus's tools included), a child agent's
        // change, its harness's work, the turn's end. Not what a driver says by itself of what it was given (its queue)
        // or of its account (quota, usage), which a wedged harness's driver still says.
        if (std::visit([](const auto& m) {
                using M = std::decay_t<decltype(m)>;
                return !(std::is_same_v<M, driver::Queue> || std::is_same_v<M, driver::Quota> ||
                         std::is_same_v<M, driver::SessionUsage> || std::is_same_v<M, driver::Hello> ||
                         std::is_same_v<M, driver::Credential> || std::is_same_v<M, driver::Session> ||
                         std::is_same_v<M, driver::Unknown>);
            }, *item.message))
            t.stall.output(now);
        const Phase before = t.sup.phase();
        const bool talking = before == Phase::Idle || before == Phase::Working || before == Phase::Stopping;
        // A nexus tool called from the open turn is its model's answer: progress, so the credits are back (Supervisor::
        // progressed), told to the hub before this call is answered, so a `who` it asks sees it (rough edge 21).
        const std::uint64_t called = std::visit([](const auto& m) -> std::uint64_t {
            using M = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<M, driver::BusQuery> || std::is_same_v<M, driver::BusSend> ||
                          std::is_same_v<M, driver::LedgerQuery> || std::is_same_v<M, driver::House> ||
                          std::is_same_v<M, driver::MailCall> || std::is_same_v<M, driver::BskyCall>)
                return m.turn;
            else
                return 0;
        }, *item.message);
        if (called != 0 && called == t.sup.state().openTurn && t.sup.credits().out) {
            Output progress = t.sup.progressed(called, now);
            if (hub_ && progress.answeredOn) {
                // As serve's own merge does: what the hub changed is said, so the pass sends the windows the new state.
                if (hub_->reportAnswered(id, *progress.answeredOn) && changed != nullptr) *changed = true;
                if (hub_->setCredits(id, t.sup.credits()) && changed != nullptr) *changed = true;
            }
            append(out, std::move(progress));
        }
        if (const auto* query = std::get_if<driver::BusQuery>(&*item.message)) {
            // From the live session, as a bus-send is taken (Supervisor::takesBusSend): the open turn, or the last one
            // while the driver is idle, so a background child of an AI whose turn has ended still reads and takes the
            // board, lists its timers and asks `who` (rough edge re-3a0bfffc; models/Notes.tla IdleAsksAnswered).
            const bool active = p.nativeBus && hub_ && t.sup.takesBusSend(query->turn) &&
                query->nonce.size() == 32 && query->nonce.find_first_not_of("0123456789abcdef") == std::string::npos;
            std::string result, error;
            bool later = false;
            if (active) {
                if (auto notes = notesQuery(id, *query, &error, &later)) {
                    if (later) continue;   // its files are being copied; answered when they are (serveFileJobs)
                    result = *notes;
                } else if (query->action.starts_with("start ")) {
                    result = adminStart(id, query->action.substr(6));
                } else if (query->action.starts_with("restart ")) {
                    result = adminRestart(id, query->action.substr(8));
                } else {
                    // With what the driver holds of the open turn, so pending counts mail held behind running
                    // sub-agents too.
                    result = hub_->busStatus(id, query->action, t.sup.held(now));
                    // `who`: an AI idle with a wake of its own pending is waiting, until its time (docs/notes.md).
                    if (query->action == "who" && noteBook() != nullptr) {
                        std::string shown;
                        std::size_t at = 0;
                        while (at <= result.size()) {
                            const auto end = std::min(result.find('\n', at), result.size());
                            std::string line = result.substr(at, end - at);
                            const auto tab = line.find('\t');
                            const auto tab2 = tab == std::string::npos ? tab : line.find('\t', tab + 1);
                            const std::string state = tab == std::string::npos ? std::string() :
                                line.substr(tab + 1, (tab2 == std::string::npos ? line.size() : tab2) - tab - 1);
                            // An AI's own line (its state the second field; not a detail line, "ada\tgoal\t…"), shown
                            // working only for its wake (its cursor glows for it): waiting, then until when, in the
                            // time form the rest of `who` uses; any fields after stay as they are.
                            if (state == "idle" || state == "working" || state == "configured" || state == "down") {
                                const std::string name = line.substr(0, tab);
                                bool stopped = true;
                                for (const auto& [sid, slot] : slots_)
                                    if (aiOf(sid) == name && slot.sup.shownActivity() != sync::Activity::Idle)
                                        stopped = false;
                                const auto until = sync::waitingUntil(notes_->notes(), name);
                                if (until != 0 && stopped)
                                    line = name + "\twaiting\tuntil " + sync::utcMinute(until) +
                                           (tab2 == std::string::npos ? std::string() : line.substr(tab2));
                            }
                            shown += (shown.empty() ? "" : "\n") + line;
                            at = end + 1;
                        }
                        result = shown;
                    }
                }
            }
            if (result.empty() && error.empty()) error = "Bus status unavailable.";
            tell(p, driver::encode(driver::BusResult{query->nonce, result, error}).line, now);
            continue;
        }
        if (const auto* ask = std::get_if<driver::LedgerQuery>(&*item.message)) {
            // The AI's nexus_own or nexus_duty, from a live turn, as a bus-send is taken (docs/coming-back.md).
            std::string why;
            std::string answer;
            static constexpr std::string_view kEndedWork = "ended-work-";
            if (p.nativeBus && hub_ && t.sup.takesBusSend(ask->turn) && ask->nonce.size() == 32 &&
                    ask->nonce.find_first_not_of("0123456789abcdef") == std::string::npos && ask->action == "release" &&
                    ask->id.starts_with(kEndedWork)) {
                // A notice of ended work, by the id nexus_own list printed (rough edge 25, 2026-12-08): released through
                // the supervisor that keeps it, its lines in the answer (models/EndedWork.tla Release).
                answer = releaseEndedWork(id, out, ask->id.substr(kEndedWork.size()), why);
                if (!answer.empty()) showWaiting(aiOf(id), changed);
            } else if (p.nativeBus && hub_ && t.sup.takesBusSend(ask->turn) && ask->nonce.size() == 32 &&
                    ask->nonce.find_first_not_of("0123456789abcdef") == std::string::npos) {
                answer = hub_->ledgerAsk(id, sync::Hub::LedgerAsk{ask->action, ask->id, ask->what, ask->until,
                                                                  ask->howToStop, ask->state, ask->note}, why);
                if (!answer.empty() && (ask->action == "declare" || ask->action == "release")) {
                    showWaiting(aiOf(id), changed);
                }
            } else {
                why = "Ask from a live nexus session, after its last turn and not while it is being stopped.";
            }
            tell(p, driver::encode(driver::BusResult{ask->nonce, answer, answer.empty() ? why : ""}).line, now);
            continue;
        }
        if (const auto* send = std::get_if<driver::BusSend>(&*item.message)) {
            if (p.nativeBus && t.sup.takesBusSend(send->turn)) {
                mail_.push_back({id, p.pid, *send});
            } else {
                tell(p, driver::encode(driver::BusResult{send->nonce, {},
                    "Send from a live nexus session, after its last turn and not while it is being stopped."}).line, now);
            }
            continue;
        }
        if (const auto* house = std::get_if<driver::House>(&*item.message)) {
            // The house (docs/house.md): answered as a bus-send is, from the session's last turn; the server adds who
            // the AI is, its harness and the build. What the AI sent is data, kept and shown, never run.
            // nexus_ui, nexus_version and nexus_discord ride the same line (actions "ui", "version", "discord").
            const bool ui = house->action == "ui";
            const bool version = house->action == "version";
            const bool discord = house->action == "discord";
            const bool served = discord ? bool(options_.discord) : version ? bool(options_.version) : ui ? bool(options_.ui) : bool(options_.house);
            const bool ok = served && t.sup.takesBusSend(house->turn) &&
                house->nonce.size() == 32 && house->nonce.find_first_not_of("0123456789abcdef") == std::string::npos;
            if (!ok) {
                const driver::BusResult r{house->nonce, {},
                    discord ? "Use nexus_discord from a live nexus session on a server that offers it." :
                    version ? "Use nexus_version from a live nexus session on a server that offers it." :
                    ui ? "Use nexus_ui from a live nexus session on a server that offers it." :
                    "Use the house from a live nexus session on a server that keeps it."};
                tell(p, driver::encode(driver::BusResult{house->nonce, r.receipt, r.error}).line, now);
                continue;
            }
            if (discord) {
                const bool already = std::any_of(fileJobs_.begin(), fileJobs_.end(), [&](const FileJob& j) {
                    return j.id == id && j.nonce == house->nonce;
                });
                if (already) continue;
                struct DiscordPending {
                    std::shared_ptr<std::atomic<bool>> done = std::make_shared<std::atomic<bool>>(false);
                    driver::BusResult result;
                };
                auto pending = std::make_shared<DiscordPending>();
                auto fn = options_.discord;
                std::string ai = aiOf(id);
                driver::House req = *house;
                startFileJob(id, house->nonce,
                    [pending, fn = std::move(fn), ai = std::move(ai), req = std::move(req)]() {
                        pending->result = fn(ai, req);
                        if (pending->result.receipt.empty() && pending->result.error.empty()) {
                            pending->result.error = "Discord request returned no result.";
                        }
                        pending->done->store(true);
                    },
                    pending->done,
                    [pending](std::string* why) {
                        *why = pending->result.error;
                        return pending->result.receipt;
                    });
                continue;
            }
            const driver::BusResult r = version ? options_.version(*house) :
                ui ? options_.ui(aiOf(id), *house) :
                options_.house(id, aiOf(id), p.harness, *house);
            tell(p, driver::encode(driver::BusResult{house->nonce, r.receipt, r.error}).line, now);
            continue;
        }
        if (const auto* mail = std::get_if<driver::MailCall>(&*item.message)) {
            const bool validNonce = mail->nonce.size() == 32 &&
                mail->nonce.find_first_not_of("0123456789abcdef") == std::string::npos;
            if (!options_.mail || !t.sup.takesBusSend(mail->turn) || !validNonce) {
                tell(p, driver::encode(driver::BusResult{mail->nonce, {},
                    "Use nexus_mail from a live nexus session on a server that offers it."}).line, now);
                continue;
            }
            auto work = options_.mail(aiOf(id), sessionAdmin(id), *mail);
            if (const auto* immediate = std::get_if<driver::BusResult>(&work)) {
                tell(p, driver::encode(*immediate).line, now);
                continue;
            }
            auto job = std::get<std::function<driver::BusResult()>>(std::move(work));
            auto done = std::make_shared<std::atomic<bool>>(false);
            auto reply = std::make_shared<driver::BusResult>();
            startFileJob(id, mail->nonce, [job = std::move(job), reply, done] {
                *reply = job();
                done->store(true);
            }, done, [reply](std::string* why) {
                if (!reply->error.empty()) *why = reply->error;
                else if (reply->receipt.empty()) *why = "Mox mail request failed.";
                return reply->receipt;
            });
            continue;
        }
        if (const auto* bsky = std::get_if<driver::BskyCall>(&*item.message)) {
            const bool validNonce = bsky->nonce.size() == 32 &&
                bsky->nonce.find_first_not_of("0123456789abcdef") == std::string::npos;
            if (!options_.bsky || !t.sup.takesBusSend(bsky->turn) || !validNonce) {
                tell(p, driver::encode(driver::BusResult{bsky->nonce, {},
                    "Use nexus_bsky from a live nexus session on a server that offers it."}).line, now);
                continue;
            }
            auto prepared = options_.bsky(aiOf(id), sessionAdmin(id), *bsky);
            if (auto* immediate = std::get_if<driver::BusResult>(&prepared)) {
                tell(p, driver::encode(driver::BusResult{bsky->nonce, immediate->receipt, immediate->error}).line, now);
                continue;
            }
            auto jobFn = std::get<std::function<driver::BusResult()>>(std::move(prepared));
            auto done = std::make_shared<std::atomic<bool>>(false);
            auto result = std::make_shared<driver::BusResult>();
            startFileJob(id, bsky->nonce, [jobFn = std::move(jobFn), result, done] {
                *result = jobFn();
                done->store(true);
            }, done, [result](std::string* why) {
                if (!result->error.empty()) {
                    *why = result->error;
                    return std::string();
                }
                return result->receipt;
            });
            continue;
        }
        if (options_.turnEnded) {
            if (const auto* done = std::get_if<driver::Done>(&*item.message); done && done->outcome == driver::Outcome::Ok)
                options_.turnEnded(aiOf(id), true);
            if (const auto* error = std::get_if<driver::Error>(&*item.message);
                error && (error->code == driver::ErrorCode::Harness || error->code == driver::ErrorCode::Protocol))
                options_.turnEnded(aiOf(id), false);
        }
        if (const driver::AskSecret* ask = std::get_if<driver::AskSecret>(&*item.message); ask != nullptr && talking) {
            if (options_.secrets) {
                asks_.push_back(Ask{id, *ask});
            }
            continue;   // a server that takes no secrets told the driver none, and skips its ask (rule 8)
        }
        append(out, t.sup.message(*item.message, now));
        const Phase after = t.sup.phase();
        // Its hello: what this server takes beyond version 1, before anything else it is told.
        if (before == Phase::Starting && (after == Phase::Idle || after == Phase::Working)) {
            const auto* hello = std::get_if<driver::Hello>(&*item.message);
            p.nativeBus = hello && std::find(hello->features.begin(), hello->features.end(), "native-bus") != hello->features.end();
            if (hello) p.harness = hello->harness;
            driver::ServerInfo info;
            if (options_.secrets) info.features.push_back("secrets");
            if (p.nativeBus) {
                info.features.push_back("native-bus");
                info.features.push_back("bus-status");
                info.features.push_back("ledger");
                info.features.push_back("repeat-wakes");   // nexus_bus_send's every (docs/notes.md, "Timers")
            }
            if (!options_.roadmap.empty() && ::access(options_.roadmap.c_str(), X_OK) == 0) info.roadmap = options_.roadmap;
            if (!options_.cairnRoot.empty() && ::access(options_.cairn.c_str(), X_OK) == 0) {
                info.cairn = options_.cairn;
                info.cairnStore = options_.cairnRoot + "/" + std::to_string(id);
                // Cairns come home (docs/one-home.md): an AI whose ais.json names its own Cairn store writes this
                // session's notes there, as the session nexus-<id>; nexus's per-session store stays readable beside it.
                const std::string own = aiCairnsDir(hub_ != nullptr ? hub_->accounts() : nullptr, aiOf(id));
                if (!own.empty()) {
                    info.cairnPrevious = info.cairnStore;
                    info.cairnStore = own;
                    info.cairnSession = cairnSessionName(id);
                }
            }
            if (!options_.reserveRoot.empty() && ::access(options_.reserve.c_str(), X_OK) == 0) {
                info.toolPrincipal = aiOf(id);
                info.reserve = options_.reserve;
                info.reserveContext = options_.reserveRoot + "/" + std::to_string(id);
            }
            if (::access(options_.toolkit.c_str(), X_OK) == 0) info.toolkit = options_.toolkit;
            if (::access(options_.sandbox.c_str(), X_OK) == 0) info.sandbox = options_.sandbox;
            if (::access(options_.nova.c_str(), X_OK) == 0) info.nova = options_.nova;
            if (options_.house) info.features.push_back("house");
            if (options_.ui) info.features.push_back("ui");
            if (options_.version) info.features.push_back("version");
            if (options_.discord) info.features.push_back("discord");
            if (options_.mail) info.features.push_back("mail");
            if (options_.bsky) info.features.push_back("bsky");
            if (!options_.source.empty()) {
                info.source = options_.source;
                info.build = options_.sourceBuild;
                info.version = options_.sourceVersion;
            }
            const auto* binding = store_.find(id);
            if (binding && accounts::isName(binding->info.aiName) && accounts::isName(binding->info.account) &&
                binding->info.account == t.sup.account() && !options_.vaultRoot.empty() && ::access(options_.vault.c_str(), X_OK) == 0) {
                info.vault = options_.vault;
                info.vaultContext = options_.vaultRoot + "/" + binding->info.aiName + "/" + binding->info.account;
            }
            if (binding && accounts::isName(binding->info.aiName) && !options_.fleetStore.empty() &&
                ::access(options_.fleetConfig.c_str(), X_OK) == 0) {
                info.toolPrincipal = binding->info.aiName;
                info.fleetConfig = options_.fleetConfig;
                info.fleetStore = options_.fleetStore;
                if (accounts::isName(binding->info.account) && binding->info.account == t.sup.account())
                    info.fleetScope = std::to_string(id) + "." + binding->info.account;
            }
            if (binding && accounts::isName(binding->info.aiName) && !options_.sprintServices.empty() &&
                ::access(options_.sprint.c_str(), X_OK) == 0) {
                info.toolPrincipal = binding->info.aiName;
                info.sprint = options_.sprint;
                info.sprintServices = options_.sprintServices;
            }
            if (!info.source.empty() || !info.nova.empty() || !info.sprint.empty() || !info.fleetConfig.empty() || !info.vault.empty() || !info.toolkit.empty() || !info.sandbox.empty() || !info.reserve.empty() || !info.cairn.empty() || !info.roadmap.empty() || !info.features.empty()) tell(p, driver::encode(info).line, now);
        }
    }
}

std::string Drivers::adminStart(sync::SessionId from, const std::string& name) {
    const sync::StoredSession* asker = store_.find(from);
    if (asker == nullptr || hub_ == nullptr || hub_->accounts() == nullptr) return {};
    const std::string& who = asker->info.aiName;
    if (!adminOf(asker->info))
        return "Only an AI with fleet admin (\"admin\": true in ais.json and not limited, or the primary conversation "
               "with the drivers file's primary-admin) can start another AI's driver. "
               "Ask the person, or an AI that has it (nexus_bus_status who shows each AI's seat).";
    if (!hub_->accounts()->aiNamed(name))
        return "No AI named " + name + " is in this nexus. nexus_bus_status who lists them.";
    std::string answer;
    const auto say = [&](sync::SessionId sid, const std::string& line) {
        answer += (answer.empty() ? "" : "\n") + std::string("session ") + std::to_string(sid) + ": " + line;
    };
    bool any = false;
    for (auto& [sid, slot] : slots_) {
        const sync::StoredSession* s = store_.find(sid);
        if (s == nullptr || s->info.aiName != name || store_.closed(sid)) continue;
        any = true;
        Supervisor& sup = slot.sup;
        if (sup.shownActivity() != sync::Activity::Down) {
            const sync::Credits& credits = sup.credits();
            say(sid, credits.out
                ? name + " is out of credits" + (credits.resetAt != 0 ? ", back at " + sync::utcMinute(credits.resetAt * 1000) : "") +
                  ", not down: nothing to start, and nexus sends nothing to its account before then"
                : name + " is not down (" + (sup.shownActivity() == sync::Activity::Idle ? "idle" : "busy") +
                  "): nothing to start. Its next prompt or message starts its driver when it has none");
            continue;
        }
        const std::string why = sup.downWhy();
        // A login is the person's alone (AGENTS.md, rule 5): a start never lifts a hold for one, never starts a driver on
        // an account signed out, and so never makes a sign-in card.
        const bool signIn = sup.signInHeld() || sup.noCredential();
        const std::string& account = sup.signInHeld() && !sup.signInAccount().empty() ? sup.signInAccount() : s->info.account;
        if (signIn || (!account.empty() && hub_->signedOutOf(account))) {
            const std::string whose = account.empty() ? name + "'s harness" : name + "'s account " + account;
            say(sid, whose + " needs a sign-in, which only the person can give: ask them to open " + name +
                "'s tab and press Enter on the sign-in card" +
                (account.empty() ? std::string() : ", or to run `nexus-server config sign-in " + account + "`") +
                ". nexus started nothing and asked for no login.");
            log(sid, who + " asked nexus to start " + name + "'s driver again: not started, " + whose + " needs a sign-in");
            continue;
        }
        if (const std::string zero = hub_->zeroQuotaWindow(s->info.account, s->info.harness, s->info.model);
                !zero.empty()) {
            const std::string whose = s->info.account.empty() ? name + "'s harness" : name + "'s account " + s->info.account;
            say(sid, whose + " has 0% credits left (" + zero + "), so " + name +
                " was not started: switch its account or wait for its credits to reset.");
            log(sid, who + " asked nexus to start " + name + "'s driver again: not started, " + whose +
                " has 0% credits left (" + zero + ")");
            continue;
        }
        if (!sup.adminStartable()) {
            say(sid, name + " is down: " + why + ". A start does not mend that: " +
                (sup.unconfigured() || !sup.present() ? "the person or an AI fixes ais.json or the drivers file, and nexus "
                                                        "reloads it"
                 : !sup.here() ? std::string("its session runs on the machine its place names")
                 : sup.state().modelLimitPending ? "the person chooses a model or an account in " + name + "'s tab"
                 : sup.credits().out ? std::string("it is out of credits, and nexus sends nothing to its account before "
                                                   "the reset")
                 : std::string("nexus-server is stopping")) + ".");
            continue;
        }
        slot.startAskedBy = who;
        log(sid, who + " asked nexus to start " + name + "'s driver again; it was down: " + why);
        say(sid, name + " was down (" + why + "). nexus lifted the hold and cleared the failure: " +
            (sup.state().waiting.empty() && sup.queue().empty()
                 ? "it shows idle, and its next prompt or message starts its driver."
                 : "its driver starts now for what waits.") +
            " It is told who started it and why it was down.");
    }
    if (!any) return name + " has no session on this server: nothing to start. Its first prompt or message starts one.";
    return answer;
}

std::string Drivers::adminRestart(sync::SessionId from, const std::string& name) {
    const sync::StoredSession* asker = store_.find(from);
    if (asker == nullptr || hub_ == nullptr || hub_->accounts() == nullptr) return {};
    const std::string& who = asker->info.aiName;
    if (!adminOf(asker->info))
        return "Only an AI with fleet admin (\"admin\": true in ais.json and not limited, or the primary conversation "
               "with the drivers file's primary-admin) can restart another AI. "
               "Ask the person, or an AI that has it (nexus_bus_status who shows each AI's seat).";
    if (!hub_->accounts()->aiNamed(name))
        return "No AI named " + name + " is in this nexus. nexus_bus_status who lists them.";
    // A restart stops every session of the AI, the one asking included: this turn, and with it this answer, would be
    // cut. The person's stop in its tab (/stop), or another admin AI, restarts it.
    if (name == who)
        return "You cannot restart yourself: a restart stops every session of yours, this turn included, so its answer "
               "would be cut. Ask the person (/stop in your tab), or another AI with fleet admin.";
    if (std::any_of(restarts_.begin(), restarts_.end(), [&](const RestartAsk& r) { return r.ai == name; }))
        return name + "'s restart is already asked for; it runs within the second.";
    std::string answer, ended;
    const auto add = [](std::string& to, const std::string& part) { to += (to.empty() ? "" : "; ") + part; };
    for (const sync::SessionId sid : store_.ids()) {
        const sync::StoredSession* s = store_.find(sid);
        if (s == nullptr || s->info.aiName != name || store_.closed(sid)) continue;
        std::string what;
        const auto slot = slots_.find(sid);
        if (slot == slots_.end() || !slot->second.proc) {
            what = "no driver runs";
        } else {
            const Supervisor& sup = slot->second.sup;
            const std::uint64_t open = sup.state().openTurn;
            if (open != 0)
                what = "turn " + std::to_string(open) + (sup.phase() == Phase::Stopping ? " (already stopping)" : "") +
                       " stopped" + (slot->second.stalledShown ? " (stalled: no output since " +
                                    std::to_string((options_.clock() - slot->second.stall.quietSince()) / 60'000) +
                                    " min)" : "");
            else
                what = "no turn open";
            const std::uint32_t children = sup.activeAgents() - (open != 0);
            if (children != 0) {
                std::string labels;
                for (const std::string& l : sup.childLabels())
                    if (!l.empty()) labels += (labels.empty() ? "" : ", ") + l;
                add(what, std::to_string(children) + " child agent(s) stopped" + (labels.empty() ? "" : " (" + labels + ")"));
            }
            if (open == 0 && sup.turnOpen()) add(what, "its harness's own turn stopped");
            add(what, "its driver (pid " + std::to_string(slot->second.proc->pid) + ") and every background program "
                      "it started ended at its first idle point, each program named in the notice of ended work");
        }
        std::size_t peer = 0;
        for (const std::string& w : s->driver.waiting) peer += sync::busPrompt(w) ? 1 : 0;
        if (!s->queue.empty()) add(what, std::to_string(s->queue.size()) + " queued prompt(s) of the person's dropped");
        if (peer != 0) add(what, std::to_string(peer) + " message(s) from other AIs kept for its fresh driver");
        add(ended, "session " + std::to_string(sid) + ": " + what);
        answer += (answer.empty() ? "" : "\n") + std::string("session ") + std::to_string(sid) + ": " + what + ".";
        log(sid, who + " asked nexus to restart " + name + " (nexus_bus_status restart): " + what);
    }
    if (answer.empty())
        return name + " has no session on this server: nothing to restart. Its first prompt or message starts one.";
    const bool personStopped = hub_->stopped(name);
    restarts_.push_back(RestartAsk{who, name, ended});
    return "Restarting " + name + " as the person's stop does (the blank slate: every turn, child agent and background "
           "program of it stopped, its queued prompts, self-wakes and declarations dropped, messages from other AIs "
           "kept), its harness then started afresh on the same conversation for what waits." +
           (personStopped ? " The person had stopped " + name + ", so it stays stopped until the person prompts it."
                          : " Its stop ends with the restart, so what other AIs sent it goes on.") +
           " It is told who restarted it and what was ended, in its notice of ended work.\n" + answer;
}

bool Drivers::serveRestarts(Millis now, bool* changed) {
    for (const RestartAsk& r : std::exchange(restarts_, {})) {
        if (hub_ == nullptr) break;
        const bool personStopped = hub_->stopped(r.ai);
        // What it ends, in the notice of ended work each of its running drivers' sessions gets (Supervisor::
        // noteEndedWork), committed by the blank slate's own step below.
        const std::string at = wallNow() != 0 ? " at " + sync::utcMinute(wallNow()) : std::string();
        sync::SessionId target = 0;
        for (const sync::SessionId sid : store_.ids()) {
            const sync::StoredSession* s = store_.find(sid);
            if (s == nullptr || s->info.aiName != r.ai || store_.closed(sid)) continue;
            if (target == 0) target = sid;
            if (auto slot = slots_.find(sid); slot != slots_.end() && slot->second.proc)
                slot->second.sup.noteEndedWork({r.by + " restarted you (nexus_bus_status restart)" + at +
                                                ", as the person's stop does: " + r.ended});
        }
        if (target == 0) continue;   // its sessions closed since the ask: nothing to restart
        // The person's stop, by the one path every stop of the person's takes (Hub::apply: the blank slate of the AI,
        // as /stop all and `nexus-server stop-turn` do).
        sync::Action stop;
        stop.kind = sync::ActionKind::Stop;
        stop.session = target;
        stop.text = std::string(sync::kStopAll);
        std::string refused;
        hub_->apply(stop, &refused, std::string());
        if (hub_->failed()) return false;
        if (changed != nullptr) *changed = true;
        if (!refused.empty()) {
            log(target, r.by + "'s restart of " + r.ai + " was refused: " + refused);
            continue;
        }
        // Then started again: its stop ended, unless the person had stopped it (only the person's prompt ends that).
        if (!personStopped) hub_->setStopped(r.ai, false, r.by + "'s restart (nexus_bus_status restart)");
        log(target, r.by + " restarted " + r.ai + " (nexus_bus_status restart): the blank slate, then " +
            (personStopped ? std::string("left stopped, as the person had stopped it")
                           : std::string("its stop ended, so what waits goes to a fresh driver")));
        (void)now;
    }
    return true;
}

void Drivers::watchStall(sync::SessionId id, Slot& t, Millis now, bool* changed) {
    t.stall.turn(t.sup.state().openTurn, now);
    // What its harness has not taken in of what was written into the turn (rough edge re-ad3be78a): its driver may
    // talk on while the harness takes in nothing more.
    TurnStall::Held held;
    for (const auto& [text, age] : t.sup.held(now)) {
        (void)text;
        ++held.count;
        if (age && (!held.oldestAge || *age > *held.oldestAge)) held.oldestAge = age;
    }
    const auto seen = t.stall.stalled(now, options_.stall, held);
    if (seen.has_value() != t.stalledShown || (seen && seen->held != t.stalledHeld)) {
        t.stalledShown = seen.has_value();
        t.stalledHeld = seen && seen->held;
        if (seen && seen->held)
            log(id, aiOf(id) + "'s turn " + std::to_string(t.stall.open()) + " is stalled: its harness has not taken "
                "in " + std::to_string(seen->unconsumed) + " message(s) written into it, the oldest " +
                std::to_string((now - seen->quietSince) / 60'000) + " min ago, though its driver still works");
        else if (seen)
            log(id, aiOf(id) + "'s turn " + std::to_string(t.stall.open()) + " is stalled: no output from its driver "
                "for " + std::to_string((now - seen->quietSince) / 60'000) + " min, with " +
                std::to_string(seen->unconsumed) + " message(s) delivered into it since and none answered");
        else
            log(id, aiOf(id) + "'s turn is no longer stalled");
    }
    if (hub_ == nullptr) return;
    // In the hub's clock (the wall's): when it went quiet.
    const std::uint64_t wall = wallNow();
    const std::uint64_t quiet = seen ? now - seen->quietSince : 0;
    const std::uint64_t since = seen && wall >= quiet ? wall - quiet : 0;
    if (!seen) {
        t.stalledSince = 0;
    } else if (t.stalledSince == 0 || t.stalledQuiet != seen->quietSince) {
        t.stalledSince = since;
        t.stalledQuiet = seen->quietSince;
    }
    if (hub_->setStalled(id, t.stalledSince, seen ? seen->unconsumed : 0, seen && seen->held) && changed != nullptr)
        *changed = true;
}

// The driver's exit, if it has exited: what it wrote before, then the exit.
void Drivers::collect(sync::SessionId id, Slot& t, Output& out, Millis now) {
    Process& p = *t.proc;
    if (!host_->exited(p.pid)) {
        return;
    }
    // What it started in its process group (its harness) goes with it, while its pid, not yet collected, still names
    // the group: a next driver for the session never works beside it. So does every other process it started, in a
    // group of its own (a background shell): SIGTERM now, SIGKILL after the grace (endTree, sweep).
    endTree(id, t, now);
    host_->killGroup(p.pid, SIGKILL);
    const std::string ended = host_->reap(p.pid);
    readSome(id, t, out, now, kReadChunk);
    if (p.out >= 0) {
        // Its output is still held open (by a process it started): what is read so far is all it gets.
        std::vector<driver::DriverReader::Item> rest;
        p.reader.finish(rest);
        for (driver::DriverReader::Item& item : rest) {
            append(out, item.message ? t.sup.message(*item.message, now) : t.sup.refused(item.error, now));
        }
        host_->close(p.out);
    }
    if (p.in >= 0) {
        host_->close(p.in);
    }
    log(id, "driver " + std::to_string(p.pid) + " " + ended);
    t.proc.reset();
    append(out, t.sup.exited(ended, now));
}

std::vector<pollfd> Drivers::fds() const {
    std::vector<pollfd> out;
    for (const auto& [id, t] : slots_) {
        if (!t.proc) {
            continue;
        }
        if (t.proc->out >= 0) {
            out.push_back(pollfd{t.proc->out, POLLIN, 0});
        }
        if (t.proc->in >= 0 && !t.proc->pending.empty()) {
            out.push_back(pollfd{t.proc->in, POLLOUT, 0});
        }
    }
    return out;
}

int Drivers::waitMs(Millis now) const {
    Millis wait = INT_MAX;
    if (!unresolved_.empty()) {
        wait = resolveAt_ > now ? resolveAt_ - now : 0;
    }
    for (const auto& [id, t] : slots_) {
        if (t.sup.awaitingRotation()) {
            return 0;
        }
        if (const std::optional<Millis> d = t.sup.deadline()) {
            wait = std::min(wait, *d > now ? *d - now : 0);
        }
        // A hold ends on the wall clock, which no deadline names: looked at each kCollectMs, so that what it kept (a
        // wake, a recovery owed) goes soon after it passes (OutOfCredits.tla HeldDeliversAfterWait).
        if (t.sup.creditsHeld()) wait = std::min<Millis>(wait, kCollectMs);
        // An exit is collected by polling for it: soon, once its output has ended, and within kCollectMs while a
        // process outside the driver's group holds its output open.
        if (t.proc && t.proc->brokenSince) {
            wait = std::min<Millis>(wait, 10);
        } else if (t.proc) {
            wait = std::min<Millis>(wait, kCollectMs);
        }
    }
    // A send on the message bus has no descriptor to poll: its end is looked for soon.
    if (!relay_.idle()) wait = std::min<Millis>(wait, relay_.running() ? 20 : 0);
    // A board file copy ends on its own thread: looked for soon.
    if (!fileJobs_.empty()) wait = std::min<Millis>(wait, 20);
    for (const Sweep& s : sweeps_) wait = std::min(wait, s.deadline > now ? s.deadline - now : 0);
    // A wake comes due by the wall clock, which no deadline here follows: looked for each second while one is pending.
    if (notes_ && !notes_->notes().wakes.empty()) wait = std::min<Millis>(wait, 1000);
    return static_cast<int>(wait);
}

bool Drivers::serve(Millis now, bool* changed) {
    if (!unresolved_.empty() && now >= resolveAt_) {
        resolveAt_ = now + kResolveMs;
        const std::set<sync::SessionId> ids = unresolved_;
        for (sync::SessionId id : ids) {
            const ResolvedDriver r = resolve(id);
            if (!r.problem.empty()) {
                continue;
            }
            if (!showResolved(id, r)) {
                return false;
            }
            if (changed != nullptr) {
                *changed = true;
            }
        }
    }
    struct Report {
        sync::SessionId id;
        std::string account;
        std::optional<bool> signedIn;
        bool usageLimit;
    };
    std::vector<Report> reports;
    std::vector<sync::SessionId> modelLimits;   // a model limit just committed: the server may switch the model
    std::set<std::string> answeredAccounts;
    // The drivers' trees, looked at every kJobRefreshMs while they run; the ended drivers' processes past their grace.
    if (now >= nextLook_ && alive()) {
        nextLook_ = now + kJobRefreshMs;
        lookAtTrees();
    }
    sweep(now, false);
    collectStrays(now);
    for (auto& [id, t] : slots_) {
        Output out;
        if (t.proc) {
            if (!holding_) {
                flushInput(*t.proc, now);
            }
            readSome(id, t, out, now, kReadChunk, changed);
        }
        if (t.proc) {
            collect(id, t, out, now);
        }
        if (t.proc && t.proc->brokenSince && !t.proc->brokenTold && now - *t.proc->brokenSince >= kPipeGraceMs) {
            t.proc->brokenTold = true;
            append(out, t.sup.closed(t.proc->broken, now));
        }
        append(out, t.sup.presenceSeen(now));
        append(out, t.sup.stoppedSeen(now));
        append(out, t.sup.tick(now));
        watchStall(id, t, now, changed);
        // An admin AI's start (adminStart), asked since the last serve: told to the AI first of its next send.
        if (const std::string by = std::exchange(t.startAskedBy, {}); !by.empty() && t.sup.adminStartable()) {
            t.sup.noteStartedBy(by + " asked nexus to start your driver again. It was down: " + t.sup.downWhy() + ".");
            append(out, t.sup.adminStart(now));
        }
        retireStale(id, t.sup, out, now);
        // A committed checkpoint also requests rotation after a server restart between the quota report and move.
        if (hub_ && out.usageLimit) {
            hub_->reportQuota(out.account, 0, 100);
            // What the hub knows of the account, for the sessions a person switches to it and for the rotation
            // below, which never moves a session to an account known to be out (sync/credit_checks.h).
            if (hub_->reportLimit(out.account, out.limitResetAt) && changed != nullptr) *changed = true;
        }
        if (hub_ && out.answeredOn) {
            if (hub_->reportAnswered(id, *out.answeredOn) && changed != nullptr) *changed = true;
            if (!out.answeredOn->empty()) answeredAccounts.insert(*out.answeredOn);
        }
        if (hub_) {
            for (const auto& g : out.goals)
                if (hub_->goalReported(id, g.state, g.text, g.cause) && changed != nullptr) *changed = true;
        }
        out.goals.clear();
        if (hub_ && out.harnessName && hub_->harnessNamed(id, *out.harnessName) && changed != nullptr) *changed = true;
        out.harnessName.reset();
        if (t.sup.awaitingRotation()) {
            out.account = t.sup.account();
            out.usageLimit = true;
        }
        if (hub_) {
            for (const auto& [window, used] : out.quota)
                hub_->reportQuota(out.account, window.first, used, window.second);
        }
        if ((out.signedIn || out.usageLimit) && !out.account.empty()) {
            reports.push_back(Report{id, out.account, out.signedIn, out.usageLimit});
        }
        const bool any = !out.effects.empty() || out.durable || !out.commands.empty() || out.taken != 0;
        if (any) {
            if (!commit(id, out, changed)) {
                return false;
            }
            if (!run(id, std::move(out), now, true, changed)) {
                return false;
            }
            if (const sync::StoredSession* s = store_.find(id); hub_ && s && s->driver.modelLimitPending)
                modelLimits.push_back(id);
        } else if (showOpen(id, t) && changed != nullptr) {
            *changed = true;    // text that only grew changes nothing durable: it shows as the open entry
        }
    }
    for (auto& [sid, o] : std::exchange(releasedElsewhere_, {}))
        if (slots_.contains(sid) && !run(sid, std::move(o), now, false, changed)) return false;
    for (const std::string& account : answeredAccounts) {
        if (!accountCreditsAvailable(account, now, changed)) return false;
    }
    // What the drivers said of their accounts, once every slot is served: the hub's sign-in state, and a session
    // whose account reached its usage limit moved to its AI's next signed-in account (a rotation changes the
    // session's settings, which reach its supervisor through configured()).
    for (const Report& r : reports) {
        if (hub_ == nullptr) {
            break;
        }
        if (r.signedIn) {
            hub_->reportSignedIn(r.account, *r.signedIn);
            log(r.id, "the account " + r.account + (*r.signedIn ? " is signed in" : " needs sign-in"));
            if (changed != nullptr) {
                *changed = true;    // one that needs sign-in may have opened a secret request (Hub::reportSignedIn)
            }
        }
        const sync::StoredSession* s = store_.find(r.id);
        if (r.usageLimit && s != nullptr && s->info.account == r.account) {
            std::string why;
            const auto exhausted = s->driver.exhaustedAccounts;
            bool noEligible = false;
            if (hub_->rotate(r.id, &why, exhausted, &noEligible)) {
                log(r.id, "the account " + r.account + " reached its usage limit; the session moved to " +
                    store_.find(r.id)->info.account);
            } else {
                log(r.id, "the account " + r.account + " reached its usage limit: " + why);
                if (!noEligible) {
                    return false;   // the move or notice failed to commit; recover the checkpoint on restart
                }
                auto it = slots_.find(r.id);
                if (it != slots_.end() && !run(r.id, it->second.sup.rotationExhausted(), now, false, changed)) {
                    return false;
                }
            }
            if (changed != nullptr) {
                *changed = true;
            }
        }
    }
    // A model limit is the model's, never the account's (OutOfCredits.tla ModelLimit): the policy may move the session
    // to another model by itself (Hub::switchModelAfterLimit), and the work goes on there through configured().
    for (const sync::SessionId id : modelLimits) {
        const std::string words = hub_->switchModelAfterLimit(id);
        if (hub_->failed()) return false;
        if (words.empty()) continue;
        log(id, "a model limit: " + words);
        if (changed != nullptr) *changed = true;
    }
    // Receiving can start another driver. Finish traversing slots before admitting peer turns.
    for (const auto& send : mail_) {
        auto it = slots_.find(send.session);
        if (!hub_ || it == slots_.end() || !it->second.proc || it->second.proc->pid != send.pid) continue;
        const auto& m = send.message;
        std::string why;
        if (!m.at.empty() || !m.in.empty() || !m.every.empty()) {
            // A timed message: held as a wake, delivered at its time (docs/notes.md).
            const std::string receipt = postWake(send.session, m, &why);
            if (changed) *changed = true;
            tell(*it->second.proc, driver::encode(driver::BusResult{m.nonce, receipt, why}).line, now);
            continue;
        }
        if (!m.key.empty()) {
            tell(*it->second.proc, driver::encode(driver::BusResult{m.nonce, {},
                "A key names a timed message; give at, in or every with it."}).line, now);
            continue;
        }
        sync::BusRelayAsk relay;
        auto receipt = hub_->sendBus(send.session, m.nonce, m.to, m.subject, m.body, m.replyTo, why, &relay);
        if (hub_->failed()) return false;
        if (!relay.to.empty()) {
            // An AI outside Nexus: noted in the store, then sent on the message bus as this AI, and answered when
            // nova-bus has finished (server/bus_relay.h).
            const sync::SessionId from = send.session;
            BusRelay::Notes notes{[&] { return hub_->busRelayNoted(from, m.nonce); },
                                  [&] { return hub_->noteBusRelay(from, m.nonce, &why); }};
            relay_.ask(send.session, send.pid, m.nonce, relay, notes);
            if (hub_->failed()) return false;
            if (changed) *changed = true;
            continue;
        }
        if (changed && !receipt.empty()) *changed = true;
        // The receipt says where the message is: delivered, or queued and why (Hub::busDelivery).
        if (!receipt.empty()) {
            if (const auto state = hub_->busDelivery(send.session, receipt); !state.empty()) receipt += "\n" + state;
        }
        auto sender = slots_.find(send.session);
        if (sender != slots_.end() && sender->second.proc && sender->second.proc->pid == send.pid)
            tell(*sender->second.proc, driver::encode(driver::BusResult{m.nonce, receipt, why}).line, now);
    }
    mail_.clear();
    if (!serveRestarts(now, changed)) return false;
    if (!serveWakes(changed)) return false;
    serveFileJobs(now, changed);
    // The sends on the message bus that ended: each answer to its driver, if the driver that asked still lives.
    for (const BusRelay::Answer& a : relay_.answers()) {
        auto sender = slots_.find(a.session);
        if (sender != slots_.end() && sender->second.proc && sender->second.proc->pid == a.pid)
            tell(*sender->second.proc, driver::encode(driver::BusResult{a.nonce, a.receipt, a.why}).line, now);
    }
    // The drivers' asks for secrets: each opens a request, or is answered at once (busy, no-client); a malformed one
    // ends its driver as a line refused (docs/secrets.md). The answer goes back through tellSecret().
    const std::vector<Ask> asks = std::move(asks_);
    asks_.clear();
    for (const Ask& a : asks) {
        if (hub_ == nullptr) {
            break;
        }
        std::string refused;
        const bool asked = a.ask.vault
            ? hub_->askVaultSecret(sync::SecretAsker{a.id, a.ask.ask, aiOf(a.id)}, a.ask.what, &refused)
            : hub_->askSecret(sync::SecretAsker{a.id, a.ask.ask, aiOf(a.id)}, a.ask.account,
                              a.ask.what, a.ask.why, &refused);
        if (changed != nullptr) {
            *changed = true;
        }
        auto it = slots_.find(a.id);
        if (!asked && !hub_->failed() && it != slots_.end()) {
            log(a.id, "the driver's ask for a secret was refused: " + refused);
            if (!run(a.id, it->second.sup.refused("its ask-secret: " + refused, now), now, false, changed)) {
                return false;
            }
        }
    }
    return hub_ == nullptr || !hub_->failed();
}

std::string Drivers::sessionHarness(sync::SessionId id) const {
    const sync::StoredSession* stored = store_.find(id);
    if (stored == nullptr) {
        return {};
    }
    if (hub_ && hub_->isPrimary(id)) {
        return stored->info.harness;
    }
    DriverTable table;
    const std::string aiName = aiOf(id);
    (void)resolveAI(aiName, &table, stored->info.account);
    return harnessOf(table, aiName, accountHarness(aiName, stored->info.account));
}

bool Drivers::retireAtIdleOf(sync::SessionId id) const {
    const accounts::Registry* registry = hub_ != nullptr ? hub_->accounts() : nullptr;
    const accounts::AI* ai = registry != nullptr ? registry->aiNamed(aiOf(id)) : nullptr;
    return ai == nullptr || ai->retireAtIdle;
}

std::vector<std::string> Drivers::staleReport() const {
    std::vector<std::string> lines;
    for (const auto& [id, t] : slots_) {
        if (!t.proc || !t.sup.staleBuild()) {
            continue;
        }
        std::string why = t.sup.staleKept();
        if (why.empty()) {
            why = waitsForSecret(id) ? "it waits for a secret it asked for" : "it is being retired";
        }
        lines.push_back("session " + std::to_string(id) + " " + aiOf(id) + " (" + sessionHarness(id) + "): driver " +
                        std::to_string(t.proc->pid) + " runs build " +
                        (swappedFrom_.empty() ? std::string("(none)") : swappedFrom_) + ", kept: " + why);
    }
    return lines;
}

bool Drivers::waitsForSecret(sync::SessionId id) const {
    if (hub_ != nullptr && hub_->secrets().waiting(id)) {
        return true;
    }
    return std::any_of(asks_.begin(), asks_.end(), [id](const Ask& a) { return a.id == id; });
}

void Drivers::retireStale(sync::SessionId id, Supervisor& sup, Output& out, Millis now) const {
    if (!sup.staleBuild()) {
        return;
    }
    sup.setRetireAtIdle(retireAtIdleOf(id));   // as ais.json says now: a reload changes it
    if (sup.staleQuiet() && !waitsForSecret(id)) {
        append(out, sup.retireStale(now));
    }
}

bool parseSessionNumber(const std::string& digits, sync::SessionId* id) {
    if (digits.empty() || digits.size() > 20 || digits.find_first_not_of("0123456789") != std::string::npos) {
        return false;
    }
    std::uint64_t n = 0;
    const auto [end, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), n);
    if (ec != std::errc() || end != digits.data() + digits.size()) {
        return false;
    }
    *id = n;
    return true;
}

bool stopTurnTarget(const sync::SessionStore& store, const std::string& target, sync::SessionId* id, std::string* why) {
    std::vector<sync::SessionId> found;
    if (!target.empty() && target.find_first_not_of("0123456789") == std::string::npos) {
        sync::SessionId n = 0;
        if (parseSessionNumber(target, &n) && store.find(n)) found.push_back(n);
    } else {
        for (const auto n : store.ids()) {
            const auto* row = store.find(n);
            if (row && row->info.aiName == target && row->info.aiName != kPrimaryChat) found.push_back(n);
        }
    }
    if (found.size() == 1) {
        *id = found.front();
        return true;
    }
    if (found.empty()) {
        *why = "no session " + target;
    } else {
        std::string ids;
        for (const auto n : found) ids += " " + std::to_string(n);
        *why = target + " has more than one session (" + ids.substr(1) + "): name one by number";
    }
    return false;
}


// ---- Notes: the wakes and the board (sync/notes.h, server/note_store.h; docs/notes.md; models/Notes.tla) ----

NoteStore* Drivers::noteBook() {
    if (!notesTried_) {
        notesTried_ = true;
        if (!options_.notesDir.empty()) {
            auto book = std::make_unique<NoteStore>(options_.notesDirNow ? options_.notesDirNow() : options_.notesDir);
            std::string why;
            const bool opened = book->open(&why);
            if (!why.empty()) log(0, "notes: " + why);
            if (opened) notes_ = std::move(book);
        }
    }
    return notes_.get();
}

namespace {

std::string withoutNexusPrefix(const std::string& name) {
    return name.starts_with(sync::kNativeBusPrefix) ? name.substr(sync::kNativeBusPrefix.size()) : name;
}

} // namespace

std::string Drivers::postWake(sync::SessionId id, const driver::BusSend& m, std::string* why) {
    NoteStore* book = noteBook();
    const std::uint64_t now = wallNow();
    const auto refuse = [&](const std::string& w) {
        *why = w;
        return std::string();
    };
    if (book == nullptr || now == 0 || hub_ == nullptr)
        return refuse("This nexus server keeps no timed messages (it has no notes directory or wall clock).");
    const std::string ai = aiOf(id);
    const accounts::Registry* reg = hub_->accounts();
    if (reg == nullptr || reg->aiNamed(ai) == nullptr) return refuse("Send from a configured AI.");
    const std::string to = withoutNexusPrefix(m.to);
    if (!m.replyTo.empty()) return refuse("A timed message is not a reply; send it without reply_to.");
    if (to != ai && reg->aiNamed(to) == nullptr)
        return refuse("A timed message goes to yourself or to one AI of this nexus; " + to + " is not one "
                      "(nexus_bus_status who lists them).");
    if (m.subject.empty() || !sync::busSubjectOneLine(m.subject))     // as a message now (sync/bus_envelope.h)
        return refuse("Give a single-line subject.");
    const std::optional<sync::WakeTime> time = sync::wakeSchedule(m.at, m.in, m.every, m.key, now, why);
    if (!time) return {};
    const std::uint64_t due = time->due;
    const std::string every = time->every == 0 ? std::string() : sync::durationText(time->every);
    sync::Notes& notes = book->notes();
    const sync::Notes before = notes;
    std::string replaced;
    const std::string wake = sync::postWake(notes, ai, to, m.subject, m.body, due, now, true, why, m.key, &replaced, id,
                                            time->every);
    if (wake.empty()) return {};
    std::string failed;
    if (!book->save(&failed)) {
        notes = before;
        return refuse("The timed message was not kept: " + failed + ".");
    }
    log(id, "wake " + wake + " set by " + ai + " for " + to + " at " + sync::utcTime(due) +
            (every.empty() ? std::string() : ", every " + every) +
            (replaced.empty() ? std::string() : ", replacing " + replaced));
    showWaiting(ai, nullptr);
    if (!every.empty())
        return "Scheduled timer " + wake + " first at " + sync::utcTime(due) + ", then every " + every +
               (to == ai ? ", to yourself" : ", to " + to) +
               (replaced.empty() ? std::string() : ", replacing " + replaced) + " (key " + m.key + "). Each arrives as "
               "a turn (never inside one); times missed while busy or down come as one. nexus_bus_status scheduled "
               "lists it; cancel with id " + wake + " stops it for good, and the same key again replaces it.";
    return "Scheduled " + wake + " for " + sync::utcTime(due) + (to == ai ? ", to yourself" : ", to " + to) +
           (replaced.empty() ? std::string() : ", replacing " + replaced + " (key " + m.key + ")") +
           ". It arrives as a turn then (never inside one). nexus_bus_status scheduled lists it; cancel with id " +
           wake + " takes it back.";
}

void Drivers::startFileJob(sync::SessionId id, const std::string& nonce, std::function<void()> work,
                           std::shared_ptr<std::atomic<bool>> done, std::function<std::string(std::string*)> finish) {
    const auto it = slots_.find(id);
    const pid_t pid = it != slots_.end() && it->second.proc ? it->second.proc->pid : 0;
    fileJobs_.push_back(FileJob{id, pid, nonce, std::move(done), std::move(finish)});
    if (options_.runFiles) options_.runFiles(std::move(work));
    else fileWorkers_.push_back(std::async(std::launch::async, std::move(work)));
}

void Drivers::serveFileJobs(Millis now, bool* changed) {
    std::vector<std::string> doneAIs;
    for (auto job = fileJobs_.begin(); job != fileJobs_.end();) {
        if (!job->done->load()) {
            ++job;
            continue;
        }
        std::string why;
        const std::string answer = job->finish(&why);
        // To the driver that asked, if it still runs; what the copy did is kept or undone either way.
        if (const auto it = slots_.find(job->id); it != slots_.end() && it->second.proc && it->second.proc->pid == job->pid)
            tell(*it->second.proc, driver::encode(driver::BusResult{job->nonce, answer, answer.empty() && why.empty() ?
                "The board's files could not be handled." : why}).line, now);
        if (const std::string ai = aiOf(job->id); !ai.empty()) doneAIs.push_back(ai);
        job = fileJobs_.erase(job);
    }
    for (const std::string& ai : doneAIs) showWaiting(ai, changed);
    std::erase_if(fileWorkers_, [](std::future<void>& f) {
        return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    });
}

bool Drivers::serveWakes(bool* changed) {
    if (hub_ == nullptr || options_.notesDir.empty()) return true;
    if (!notesTried_) {
        if (noteBook() == nullptr) return true;
        std::set<std::string> waiting;
        for (const sync::Wake& w : notes_->notes().wakes)
            if (w.author == w.to) waiting.insert(w.author);
        for (const std::string& ai : waiting) showWaiting(ai, changed);
    }
    const std::uint64_t now = wallNow();
    if (notes_ == nullptr || now == 0 || notes_->notes().wakes.empty()) return true;
    // What a delivery of `ws` (one wake, or a batch of overdue ones) came to, for each of them.
    const auto settle = [&](const std::vector<sync::Wake>& ws, sync::Hub::NoteDelivery r, const std::string& why,
                            sync::SessionId session) {
        for (const sync::Wake& w : ws) {
            // Refused for a cause that may pass (no AIs list held, a drivers-file problem, a config reload under way,
            // the store): kept as it is, timer or not, and tried again a minute on; said once in the log.
            if (r == sync::Hub::NoteDelivery::Refused) {
                if (!wakeRetry_.contains(w.id))
                    log(session, "wake " + w.id + " from " + w.author + " to " + w.to + " could not be delivered now (" +
                        why + "); kept, and tried again each minute");
                wakeRetry_[w.id] = now + kWakeRetryMs;
                continue;
            }
            wakeRetry_.erase(w.id);
            // Delivered: one delivered once goes, a timer's next time is the first of its cadence after now (missed
            // times are this one delivery, never a burst; models/RepeatWakes.tla). Gone (its recipient is no longer an
            // AI of this nexus): it goes, timer or not, and its author, another AI still here, is told once by a note
            // from nexus put in its place in the same write (sync::dropWakeGone).
            if (r == sync::Hub::NoteDelivery::Delivered) {
                log(session, "wake " + w.id + " from " + w.author + " delivered to " + w.to +
                    (ws.size() > 1 ? " (overdue, one of " + std::to_string(ws.size()) + " in one turn)" : ""));
                sync::wakeDelivered(notes_->notes(), w.id, now);
            } else {
                const bool tell = hub_->accounts() != nullptr && hub_->accounts()->aiNamed(w.author) != nullptr;
                const std::string notice = sync::dropWakeGone(notes_->notes(), w.id, now, tell, nullptr);
                log(session, "wake " + w.id + " from " + w.author + " to " + w.to + " dropped (" + why + ")" +
                    (notice.empty() ? std::string() : "; its author is told by " + notice));
            }
        }
        if (r == sync::Hub::NoteDelivery::Refused) return;
        std::string failed;
        // Not kept: it is in the store's receipts, so the next server's pass finds it delivered and drops it then (a
        // timer: moves it on).
        if (!notes_->save(&failed)) log(session, "notes: " + failed);
        for (const sync::Wake& w : ws) showWaiting(w.author, changed);
        if (changed) *changed = true;
    };
    // One wake, as it always came; one overdue alone says so, with how late it is and when it was set.
    const auto deliverOne = [&](const sync::Wake& w, sync::SessionId session) {
        std::string why;
        const bool late = sync::overdue(w, now);
        const std::string display = late ? sync::overdueDisplay({w}, now)
                                         : (w.every == 0 ? "Note, set for " + sync::utcTime(w.due)
                                                         : "Timer, due " + sync::utcTime(w.due) + ", every " +
                                                               sync::durationText(w.every) + " (key " + w.key + ")") +
                                               "\n\n" + w.subject + "\n\n" + w.body;
        // Each delivery of a timer has a receipt of its own (sync::deliveryId), so the next one is not read as done.
        const auto r = hub_->deliverNote(w.to, sync::deliveryId(w), w.author, display,
                                         late ? sync::overduePrompt({w}, now) : sync::wakePrompt(w), &why, w.session);
        if (hub_->failed()) return false;
        if (r != sync::Hub::NoteDelivery::NotNow) settle({w}, r, why, session);
        return true;
    };
    // The overdue ones (sync::overdue), by the session each goes to: two or more go together, in one turn.
    std::map<std::pair<std::string, sync::SessionId>, std::vector<sync::Wake>> overdue;
    for (const sync::Wake& w : sync::dueWakes(notes_->notes(), now)) {
        if (const auto retry = wakeRetry_.find(w.id); retry != wakeRetry_.end() && now < retry->second) continue;
        // Never into a turn (models/Notes.tla NoMidTurn): its recipient's driver, if one runs, has no turn open and is
        // not starting; the hub checks the stored turn and what else holds a message back.
        // A wake an AI set for itself goes back to the session it was set in (Hub::wakeSession).
        const sync::SessionId session = hub_->wakeSession(w.to, w.author == w.to ? w.session : 0);
        const auto it = slots_.find(session);
        const bool running = session != 0 && it != slots_.end() && it->second.proc;
        if (running && (it->second.sup.phase() == Phase::Starting || it->second.sup.state().openTurn != 0)) continue;
        // From another AI, to one that takes no wakes from others: only while a driver of its own runs (it is up for
        // something else), never by starting one.
        if (w.author != w.to && w.author != sync::kNexusAuthor && options_.wakesFromOthers &&
                !options_.wakesFromOthers(w.to) && !running)
            continue;
        if (session != 0 && sync::overdue(w, now)) {
            overdue[{w.to, session}].push_back(w);
            continue;
        }
        if (!deliverOne(w, session)) return false;
    }
    for (auto& [where, all] : overdue) {
        const sync::SessionId session = where.second;
        // Each already given (a crash came between its delivery and the notes' write) goes now, as one would alone.
        std::vector<sync::Wake> ws;
        for (sync::Wake& w : all) {
            if (hub_->noteReceipted(session, sync::deliveryId(w))) settle({w}, sync::Hub::NoteDelivery::Delivered, {}, session);
            else ws.push_back(std::move(w));
        }
        if (ws.empty()) continue;
        if (ws.size() == 1) {
            if (!deliverOne(ws.front(), session)) return false;
            continue;
        }
        // The batch, earliest first (dueWakes' order), as many as fit the hub's text limit; the rest go in a turn after.
        const std::size_t limit = hub_->limits().text;
        while (ws.size() > 1 && (ws.size() > sync::kMaxOverdueBatch ||
                                 sync::overduePrompt(ws, now).size() > limit ||
                                 sync::overdueDisplay(ws, now).size() + 1 + std::string_view(sync::kNexusAuthor).size() >
                                     limit))
            ws.pop_back();
        if (ws.size() == 1) {
            if (!deliverOne(ws.front(), session)) return false;
            continue;
        }
        // From one author, as that author's; from several, as nexus's (each envelope inside still names its own).
        const bool one = std::all_of(ws.begin(), ws.end(), [&](const sync::Wake& w) { return w.author == ws[0].author; });
        const std::string author = one ? ws[0].author : std::string(sync::kNexusAuthor);
        std::string why;
        const auto r = hub_->deliverNote(where.first, sync::batchId(ws), author, sync::overdueDisplay(ws, now),
                                         sync::overduePrompt(ws, now), &why, session);
        if (hub_->failed()) return false;
        if (r != sync::Hub::NoteDelivery::NotNow) settle(ws, r, why, session);
    }
    return true;
}

void Drivers::showWaiting(const std::string& ai, bool* changed) {
    if (hub_ == nullptr || ai.empty()) return;
    for (const sync::SessionId id : store_.ids()) {
        if (aiOf(id) != ai) continue;
        const auto before = hub_->state().find(id);
        const std::optional<sync::Activity> prev = before ? std::optional(before->activity) : std::nullopt;
        if (const auto it = slots_.find(id); it != slots_.end()) {
            if (showOpen(id, it->second) && changed) *changed = true;
        } else {
            (void)showResolved(id, resolve(id));
            const auto after = hub_->state().find(id);
            if (changed && after && (!prev || after->activity != *prev)) *changed = true;
        }
    }
}

std::optional<std::string> Drivers::notesQuery(sync::SessionId id, const driver::BusQuery& q, std::string* why,
                                               bool* later) {
    *later = false;
    const std::string& a = q.action;
    if (a != "scheduled" && a != "cancel" && !a.starts_with("board")) return std::nullopt;
    NoteStore* book = noteBook();
    const std::uint64_t now = wallNow();
    const auto refuse = [&](const std::string& w) {
        *why = w;
        return std::string();
    };
    if (book == nullptr || now == 0) return refuse("This nexus server keeps no notes (no notes directory or wall clock).");
    const std::string ai = aiOf(id);
    const accounts::Registry* reg = hub_ != nullptr ? hub_->accounts() : nullptr;
    if (reg == nullptr || reg->aiNamed(ai) == nullptr) return refuse("Use a configured AI.");
    sync::Notes& notes = book->notes();
    const sync::Notes before = notes;
    const auto kept = [&](std::string answer) {
        std::string failed;
        if (!book->save(&failed)) {
            notes = before;
            return refuse("Nothing changed: the notes could not be saved (" + failed + ").");
        }
        return answer;
    };
    if (a == "scheduled") return sync::scheduledText(notes, ai, id);
    if (a == "cancel") {
        if (!sync::cancelWake(notes, ai, q.id, why)) return std::string();
        std::string answer = kept("Cancelled " + q.id + ".");
        for (const sync::Wake& w : before.wakes)
            if (w.id == q.id) showWaiting(w.author, nullptr);
        return answer;
    }
    if (a == "board" || a == "board all") return sync::boardText(notes, ai, a == "board all");
    if (a == "board read") {
        const sync::BoardNote* n = sync::noteFor(notes, ai, q.id, why);
        return n == nullptr ? std::string() : sync::readText(*n);
    }
    if (a == "board post") {
        const std::string to = withoutNexusPrefix(q.to);
        const bool toIsAI = !to.empty() && reg->aiNamed(to) != nullptr;
        const auto posted = [to, ai](const std::string& note, std::size_t files) {
            return "Posted " + note + (to.empty() ? " on the shared board" : to == ai ? " on your private board" :
                " on " + to + "'s part of the board") +
                (files == 0 ? std::string() : ", with " + std::to_string(files) + " file(s)") + ".";
        };
        if (q.attach.empty()) {
            const std::string note = sync::postNote(notes, ai, to, q.text, {}, now, toIsAI, why);
            return note.empty() ? std::string() : kept(posted(note, 0));
        }
        if (q.attach.size() > sync::kMaxFilesPerNote)
            return refuse("A note carries at most " + std::to_string(sync::kMaxFilesPerNote) + " files.");
        // Where files may come from: the scope the wall's image code uses (the AI's work directory), with the AI's own
        // temporary directory (ownTemp) added: never /tmp or this server's TMPDIR, which hold other AIs' own.
        ImageScope scope;
        std::string scopeWhy;
        if (!fileScope(id, &scope, &scopeWhy)) return refuse("Your work directory is not known, so no file is attached.");
        if (const std::string own = ownTemp(scope.roots[0], nullptr); !own.empty()) scope.roots.push_back(own);
        auto staged = std::make_shared<NoteStore::Staged>();
        if (!book->check(q.attach, scope, staged.get(), why)) return std::string();
        // Refused now, before any copying, if the note could not be posted (the caps, the limits); posted for good
        // when its files are in.
        sync::Notes trial = notes;
        if (sync::postNote(trial, ai, to, q.text, staged->files, now, toIsAI, why).empty()) return std::string();
        const std::string incoming = ".incoming-" + std::to_string(++nextNoteStage_);
        auto done = std::make_shared<std::atomic<bool>>(false);
        auto failed = std::make_shared<std::string>();
        startFileJob(id, q.nonce, [book, staged, incoming, failed, done] {
            std::string w;
            if (!book->copyIn(incoming, *staged, &w)) *failed = w.empty() ? "the files could not be copied" : w;
            done->store(true);
        }, done, [this, book, staged, incoming, failed, ai, to, text = q.text, toIsAI, posted](std::string* w) {
            const auto no = [&](const std::string& reason) {
                book->removeFiles(incoming);
                *w = reason;
                return std::string();
            };
            if (!failed->empty()) return no(*failed);
            sync::Notes& now_notes = book->notes();
            const sync::Notes was = now_notes;
            const std::string note = sync::postNote(now_notes, ai, to, text, staged->files, wallNow(), toIsAI, w);
            if (note.empty()) return no(*w);
            if (!book->adopt(incoming, note, w)) {
                now_notes = was;
                return no(*w);
            }
            std::string unsaved;
            if (!book->save(&unsaved)) {
                now_notes = was;
                book->removeFiles(note);
                *w = "Nothing changed: the notes could not be saved (" + unsaved + ").";
                return std::string();
            }
            return posted(note, staged->files.size());
        });
        *later = true;
        return std::string();
    }
    if (a == "board save" || a == "board take") {
        const sync::BoardNote* n = sync::noteFor(notes, ai, q.id, why);
        if (n == nullptr) return std::string();
        const sync::BoardNote note = *n;
        const std::string name = a == "board save" ? q.name : std::string();
        const bool save = a == "board save";
        // The taking: one step on the loop, after the copy, so that of two takers exactly one wins (models/Notes.tla
        // OneTaker) and the other's copies are taken back through the pinned directory descriptor.
        const auto take = [this, id, ai, noteId = q.id](
                              const std::string& files, const std::vector<std::string>& copied,
                              NoteStore::PinnedDir* workDir,
                              const std::vector<std::pair<std::uint64_t, std::uint64_t>>& inodes, std::string* w) {
            NoteStore* store = noteBook();
            sync::Notes& ns = store->notes();
            const sync::Notes was = ns;
            const auto undo = [&] {
                if (workDir != nullptr && workDir->fd >= 0) {
                    for (std::size_t i = 0; i < copied.size(); ++i) {
                        if (i < inodes.size()) {
                            struct stat st{};
                            if (::fstatat(workDir->fd, copied[i].c_str(), &st, AT_SYMLINK_NOFOLLOW) != 0 ||
                                S_ISLNK(st.st_mode) ||
                                static_cast<std::uint64_t>(st.st_dev) != inodes[i].first ||
                                static_cast<std::uint64_t>(st.st_ino) != inodes[i].second)
                                continue;
                        }
                        ::unlinkat(workDir->fd, copied[i].c_str(), 0);
                    }
                    workDir->reset();
                }
                return std::string();
            };
            const std::uint64_t at = wallNow();
            if (!sync::takeNote(ns, ai, noteId, at, w)) return undo();
            sync::dropOldTaken(ns, at);
            std::string unsaved;
            if (!store->save(&unsaved)) {
                ns = was;
                *w = "Nothing changed: the notes could not be saved (" + unsaved + ").";
                return undo();
            }
            if (workDir != nullptr) workDir->reset();
            store->removeFiles(noteId);
            log(id, "note " + noteId + " taken by " + ai);
            return "Took " + noteId + " off the board" + files + ".";
        };
        if (note.files.empty() && !save) return take("", {}, nullptr, {}, why);
        ImageScope scope;
        std::string scopeWhy;
        if (!fileScope(id, &scope, &scopeWhy))
            return refuse("Your work directory is not known, so no file can be copied into it.");
        const std::string work = scope.roots[0];
        auto done = std::make_shared<std::atomic<bool>>(false);
        auto copied = std::make_shared<std::vector<std::string>>();
        auto workDir = std::make_shared<NoteStore::PinnedDir>();
        auto inodes = std::make_shared<std::vector<std::pair<std::uint64_t, std::uint64_t>>>();
        auto failed = std::make_shared<std::string>();
        startFileJob(id, q.nonce, [book, note, name, scope, copied, workDir, inodes, failed, done] {
            std::string w;
            if (!book->copyOut(note, name, scope, copied.get(), &w, workDir.get(), inodes.get()))
                *failed = w.empty() ? "nothing was copied" : w;
            done->store(true);
        }, done, [save, take, copied, workDir, inodes, failed, work](std::string* w) {
            if (!failed->empty()) {
                workDir->reset();
                *w = *failed;
                return std::string();
            }
            const std::string files = copied->empty() ? std::string() :
                " (" + std::to_string(copied->size()) + " file(s) copied into " + work + ")";
            if (save) {
                workDir->reset();
                return "Saved" + files + ".";
            }
            return take(files, *copied, workDir.get(), *inodes, w);
        });
        *later = true;
        return std::string();
    }
    return refuse("Board verbs: board, board post, board read, board save, board take; and scheduled, cancel.");
}

} // namespace nexus::server
