#include "server/drivers.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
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

#include "server/driver_messages.h"
#include "server/home.h"
#include "policy/host.h"

extern char** environ;

namespace nexus::server {

namespace {

// The line a supervisor is given for a read with a problem under the walk's ProblemActs fault (Drivers::takeRead), as
// before the second cold read. Never a line's name: those are lowercase letters, digits, - and one colon.
constexpr const char* kProblemActsLine = "(none)";

// posix_spawn's way to start a child with no descriptor of ours but the ones its file actions name: on macOS the flag
// POSIX_SPAWN_CLOEXEC_DEFAULT (and addinherit_np for one to keep as it is); on Linux, glibc's addclosefrom_np(3) after
// the other file actions, which leaves 0 to 2 as they are.
#if defined(__APPLE__)
constexpr short kSpawnCloseOthers = POSIX_SPAWN_CLOEXEC_DEFAULT;
#else
constexpr short kSpawnCloseOthers = 0;
#endif
// The descriptor a driver holds its build on (Options::buildHold).
constexpr int kDriverBuildHoldFd = 3;

sync::EntryRef entry(EntryKind kind, std::string text) {
    return std::make_shared<const sync::SessionEntry>(sync::SessionEntry{kind, std::move(text), true});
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
    }
    if (from.answeredOn) into.answeredOn = from.answeredOn;
    into.staleRetired = into.staleRetired || from.staleRetired;
    into.choiceRetired = into.choiceRetired || from.choiceRetired;
    if (!from.startWaits.empty()) into.startWaits = from.startWaits;
    into.taken += from.taken;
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
// oldest first, within kSummaryBytes, each said whose it is. Only the turns before `prompt`: the transcript already
// ends with it (the person's entry, shown when it left the queue, and what followed it), and the send carries it
// after.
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
        part += tailOf(envelope ? *envelope : (*it)->text, left - part.size() - 1) + "\n";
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

Drivers::~Drivers() {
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
        host_->killGroup(t.proc->pid, SIGKILL);
        host_->reap(t.proc->pid);
    }
}

std::string Drivers::aiOf(sync::SessionId id) const {
    const sync::StoredSession* stored = store_.find(id);
    return stored == nullptr ? std::string() : stored->info.aiName;
}

// With no registry held (the committed files did not read at the start) no AI is known to be in ais.json, so
// none is listed: the deny direction, as limitedFor reads no registry as limited (models/Supervisor.tla NoSendUnknown).
bool Drivers::listed(sync::SessionId id) const {
    const accounts::Registry* registry = hub_ != nullptr ? hub_->accounts() : nullptr;
    return (hub_ && hub_->isPrimary(id)) || (registry && registry->aiNamed(aiOf(id)));
}

// The session's driver: its AI's line of the drivers file. The supervisor binds any `--account` argument at
// process start. A command that takes an account starts for a session with one only: a session on no account (one
// whose AI had no signed-in account left when its own was unlinked) gets the reason and how to link one. A session
// using a provider other than its AI's configured harness needs an account on that harness.
ResolvedDriver Drivers::resolve(sync::SessionId id) const {
    const std::string aiName = aiOf(id);
    DriverTable table;
    const sync::StoredSession* stored = store_.find(id);
    ResolvedDriver r = resolveAI(aiName, &table, stored != nullptr ? stored->info.account : std::string());
    const bool primary = hub_ && hub_->isPrimary(id);
    if (primary && stored) {
        if (!table.errors.empty() || !table.primary || !table.primary->matches(stored->info) ||
                !table.primaryDrivers.contains(table.primary->harness))
            return {{}, {}, "The primary harness configuration changed. Reconnect to the current workspace.", {}};
        r = {table.primaryDrivers.at(table.primary->harness), table.primary->cwd, {}, {}};
        if (std::find(r.command.begin(), r.command.end(), "--account") == r.command.end())
            r.command.insert(r.command.end(), {"--account", stored->info.account});
        if (!table.primary->resume.empty() && stored->driver.nextTurn == 1 && stored->driver.session.empty())
            r.command.insert(r.command.end(), {"--resume", table.primary->resume});
    }
    if (stored == nullptr) {
        return r;
    }
    if (!r.problem.empty()) {
        // The instance's directory comes with a problem too: a supervisor made now (an adoption, a server start) starts
        // from the directory its AI works in, never the drivers file's (the second cold read, 2026-12-01).
        if (const accounts::Instance* in = instanceOf(stored->info)) r.cwd = in->dir;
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
    addMemoryDir(&r.command, harness, aiMemoryDir(options_.home, hub_ != nullptr ? hub_->accounts() : nullptr, aiName));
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
bool Drivers::limitedOf(const sync::SessionInfo& info) const {
    return accounts::limitedFor(hub_ != nullptr ? hub_->accounts() : nullptr, info.aiName, info.account);
}

// Whether the session's driver starts with no sandbox: ais.json's admin (accounts::adminFor), never when limited.
bool Drivers::adminOf(const sync::SessionInfo& info) const {
    return !limitedOf(info) &&
        accounts::adminFor(hub_ != nullptr ? hub_->accounts() : nullptr, info.aiName, info.account);
}

// The directories a limited driver keeps out on top of its own (ais.json "limit_keeps_out"); none without files.
std::vector<std::string> Drivers::keepsOut() const {
    return hub_ != nullptr && hub_->accounts() != nullptr ? hub_->accounts()->keepsOut : std::vector<std::string>{};
}

std::vector<std::string> Drivers::wallEnv(const std::vector<std::string>& argv) const {
    policy::WallContext context;
    context.home = options_.home;
    std::string problem;
    const DriverTable table = readDriverTable(problem);
    for (const auto& [name, ai] : table.ais)
        if (!ai.cwd.empty()) context.aiDirs.push_back(ai.cwd);
    // The admin AI's directories on this machine (ais.json "admin"): no other AI's wall writes them.
    std::vector<std::string> adminDirs;
    if (const accounts::Registry* registry = hub_ != nullptr ? hub_->accounts() : nullptr)
        for (const auto& ai : registry->ais) {
            if (ai.admin) {
                const auto row = table.ais.find(ai.name);
                if (row != table.ais.end() && !row->second.cwd.empty()) adminDirs.push_back(row->second.cwd);
            }
            for (const auto& in : ai.instances)
                if (!in.dir.empty() && sameMachine(in.machine, options_.machine, options_.hostName)) {
                    context.aiDirs.push_back(in.dir);
                    if (ai.admin) adminDirs.push_back(in.dir);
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
    wall = policy::limitedWall(wall, argv, context.temp);
    wall = policy::adminKeptOut(wall, argv, adminDirs, context.temp, context.home);
    return {std::string(policy::kWallReadVariable) + "=" + policy::joinWall(wall.read),
            std::string(policy::kWallWriteVariable) + "=" + policy::joinWall(wall.write),
            std::string(policy::kWallDenyVariable) + "=" + policy::joinWall(wall.deny)};
}

bool Drivers::imageScope(sync::SessionId id, ImageScope* scope, std::string* why) const {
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
    if (!driver.problem.empty() || driver.cwd.empty() || driver.cwd[0] != '/' || driver.cwd == "/") {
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
    std::string lines = lineProblemsNotice(table, options_.table);
    if (lines != lineProblemsSaid_) {
        if (!lines.empty()) std::fprintf(stderr, "nexus-server: %s\n", lines.c_str());
        lineProblemsSaid_ = std::move(lines);
    }
    return table;
}

std::optional<sync::AccountRoutes> Drivers::accountRoutes() const {
    std::string problem;
    const DriverTable table = readDriverTable(problem);
    sync::AccountRoutes routes;
    if (problem.empty()) {
        for (const auto& [name, row] : table.ais) {
            const auto driver = table.drivers.find(chosenLine(table, name, row.harness));   // its chosen line's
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
    c.line = driver.line;
    c.problem = driver.problem;   // made while the AI's driver does not read: the rule holds from the start
    if (options_.choiceFault == Options::ChoiceFault::ProblemActs && !driver.problem.empty()) {
        c.line = kProblemActsLine;
        c.problem.clear();
    }
    // Each start reads the AI's whole configuration again (Supervisor::startDriver): the line and directory of that
    // start run.
    if (options_.choiceFault != Options::ChoiceFault::NoReread)
        c.reread = [this, id] {
            const ResolvedDriver r = resolve(id);
            if (options_.choiceFault == Options::ChoiceFault::ProblemActs && !r.problem.empty())
                return Reread{{}, kProblemActsLine, slots_.contains(id) ? slots_.at(id).sup.cwd() : r.cwd, {}};
            return Reread{r.command, r.line, r.cwd, r.problem};
        };
    c.cwd = driver.cwd;
    c.keepsOut = keepsOut();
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
    c.summarize = [this, id, name = c.name](const std::string& prompt) {
        const sync::StoredSession* s = store_.find(id);
        return s == nullptr ? std::string() : summaryOf(name, *s, prompt);
    };
    c.continuationContext = [this, id, name = c.name] {
        const sync::StoredSession* s = store_.find(id);
        return s == nullptr ? std::string() :
            summaryOf(name, *s, s->driver.continuationPrompt, &s->driver.waiting);
    };
    c.configured = options_.table;
    c.timing = options_.timing;
    c.maxRecoveries = options_.maxRecoveries;
    c.recoveryWindow = options_.recoveryWindow;
    c.recoveryBackoff = options_.recoveryBackoff;
    c.maxEntryBytes = hub_->limits().text;
    return c;
}

bool Drivers::start(Millis now) {
    started_ = true;
    for (sync::SessionId id : store_.ids()) {
        const sync::StoredSession* stored = store_.find(id);
        sync::DriverState state = stored->driver;
        const ResolvedDriver r = resolve(id);
        if (state.openTurn == 0 && !state.working && state.waiting.empty() && state.continuationPrompt.empty() &&
            (stored->queue.empty() || !r.problem.empty() || !listed(id))) {
            // Nothing to run, or only queued prompts and no driver to give them (they stay queued, as they are): the
            // session shows idle, or down when its AI has no driver configured or is not in ais.json.
            showResolved(id, r);
            continue;
        }
        std::string dropped;
        if (!r.problem.empty() && !state.waiting.empty()) {
            dropped = std::to_string(state.waiting.size()) + " prompt" + (state.waiting.size() == 1 ? "" : "s") +
                " waiting for " + stored->info.aiName + " when nexus-server stopped could not be sent: " +
                r.problem;
            state.waiting.clear();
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
    }
    return true;
}

// The session's supervisor as the action in progress changes it: a copy of the one running, or a new one over what the
// store holds, kept aside until the hub has committed the action (sent()).
Supervisor& Drivers::pending(sync::SessionId id, const ResolvedDriver& driver, Millis now) {
    auto it = slots_.find(id);
    if (it != slots_.end()) {
        pendingSup_ = it->second.sup;
        // An AI whose driver no longer resolves has none: what is queued stays queued until it has one again, and the
        // driver running is not touched (the rule, Supervisor::configure). One whose AI is out of ais.json (so its
        // instances are not read) keeps the directory it has: a driver running or waiting there is not moved by it.
        append(pendingOut_, takeRead(*pendingSup_, driver, listed(id) ? driver.cwd : pendingSup_->cwd(), now));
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

std::vector<sync::SessionChange> Drivers::remind(sync::SessionId id, const std::string& prompt) {
    return preparePrompt(id, prompt, nullptr, false);
}

std::vector<sync::SessionChange> Drivers::prepareBus(sync::SessionId id, const std::string& prompt, std::string& why) {
    why.clear();
    return preparePrompt(id, prompt, &why, false);
}

std::vector<sync::SessionChange> Drivers::preparePrompt(sync::SessionId id, const std::string& prompt,
                                                       std::string* busRefusal, bool person) {
    const Millis now = options_.clock();
    pendingSup_.reset();
    pendingOut_ = Output{};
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
        // before then (Supervisor::creditsHeld; OutOfCredits.tla Held). A bus message stays in its inbox and is
        // delivered again later; a goal reminder is skipped, and the next comes at its time.
        pendingSup_.reset();
        pendingOut_ = Output{};
        if (busRefusal) *busRefusal = "The recipient's account is out of credits until its reset time. Delivery "
            "will retry.";
        return {};
    }
    // Into the turn that runs when its driver takes a message there (its hello named steer): the person, or another
    // AI over the bus, reaches the AI at its next tool boundary instead of after the whole turn (models/Steering.tla
    // Steer; models/TurnStop.tla Steer, Accept). Otherwise, or when the turn cannot take it, it waits as the next prompt.
    // A driver adopted from an older build, idle, is retired first: this prompt starts one of this build.
    retireStale(id, sup, pendingOut_, now);
    // Another AI's message never overtakes an older one that waits (Supervisor::bus).
    const bool into = sup.phase() == Phase::Working && sup.driverSteers();
    auto submitted = busRefusal ? sup.bus(prompt, now) : into ? sup.steer(prompt, now) : sup.prompt(prompt, now, person);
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
        submitted.effects.erase(admitted);
    }
    append(pendingOut_, std::move(submitted));
    return changes(pendingOut_, sup);
}

// The prompt at the end of the queue first: the supervisor's output follows it, and takes from the head.
std::vector<sync::SessionChange> Drivers::queue(sync::SessionId id, const std::string& prompt) {
    const Millis now = options_.clock();
    pendingSup_.reset();
    pendingOut_ = Output{};
    std::vector<sync::SessionChange> out = {sync::SessionChange{nullptr, prompt}};
    const ResolvedDriver r = resolve(id);
    if ((!r.problem.empty() || !listed(id)) && slots_.find(id) == slots_.end()) {
        return out;     // no driver to give it to, or its AI not in ais.json: it stays queued until then
    }
    Supervisor& sup = pending(id, r, now);
    retireStale(id, sup, pendingOut_, now);   // a stale driver idle: the queued prompt starts one of this build
    append(pendingOut_, sup.queued(prompt, now));
    for (sync::SessionChange& c : changes(pendingOut_, sup)) {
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
    auto& cached = catalogs_[info.harness];
    if (now < cached.nextRead) return cached.json;
    cached.nextRead = now + 1000;
    cached.json.clear();
    const auto path = std::filesystem::path(options_.table).parent_path() / "catalogs" / (info.harness + ".json");
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    std::string json(16385, '\0');
    input.read(json.data(), static_cast<std::streamsize>(json.size()));
    json.resize(static_cast<size_t>(input.gcount()));
    if (json.size() > 16384) return {};
    std::unique_ptr<PrJson, decltype(&prJsonDestroy)> parsed(prJsonCreate(), prJsonDestroy);
    if (!prJsonParse(parsed.get(), {json.data(), json.size()}, nullptr) ||
            prJsonKind(parsed.get(), prJsonMember(parsed.get(), 0, {"models", 6})) != PrJsonKind_Object) return {};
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
    return changes(pendingOut_, *pendingSup_);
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
    return changes(pendingOut_, *pendingSup_);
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
    return changes(pendingOut_, *pendingSup_);
}

void Drivers::sent(sync::SessionId id, bool committed) {
    if (!committed) {
        pendingSup_.reset();
        return;
    }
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
        markUnresolved(id);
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
        append(out, takeRead(sup, r, dir, now));   // the problem only: the driver running keeps its fields
    }
    append(out, sup.setOptions(s->info.model, s->info.effort, now));
    sup.acceptModelChoice(s->driver);
    append(out, sup.setAccount(s->info.account, now, s->info.autoAccount, none ? nullptr : &r.command));
    append(out, sup.setLimited(limitedOf(s->info), now));
    append(out, sup.setAdmin(adminOf(s->info), now));
    append(out, sup.setKeepsOut(keepsOut(), now));
    if (!none) {
        append(out, sup.configure(r.command, dir, options_.table, now, r.line));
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
            return "Nexus could not retire the driver for " + account + ". Check the server and retry /logout.";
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
    auto it = slots_.find(id);
    if (it == slots_.end()) {
        return;
    }
    log(id, "the session was closed: its driver is ended");
    const Millis now = options_.clock();
    run(id, it->second.sup.shutdown(now), now, false);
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
        markUnresolved(id);
    }
    auto it = slots_.find(id);
    const Millis now = options_.clock();
    if (it == slots_.end()) {
        const sync::StoredSession* stored = store_.find(id);
        const bool listedNow = listed(id);
        if (!driver.problem.empty() || !listedNow || stored == nullptr || stored->queue.empty()) {
            hub_->setActivity(id, driver.problem.empty() && listedNow ? sync::Activity::Idle : sync::Activity::Down);
            return true;
        }
        // A driver at last for the prompts queued without one: a supervisor for the session, which takes the oldest.
        Output out;
        slots_.emplace(id, Slot(Supervisor(config(id, driver), stored->driver, now, &out, stored->queue)));
        return run(id, std::move(out), now, false);
    }
    Supervisor& sup = it->second.sup;
    return run(id, takeRead(sup, driver, driver.cwd, now), now, false);
}

// A read of the session's driver given to its supervisor: a problem alone, or the whole configuration
// (Supervisor::configure, the rule). Under the walk's ProblemActs fault, as before the second cold read: a problem
// blanks the command and line, and the supervisor compares the blanks with the driver running.
Output Drivers::takeRead(Supervisor& sup, const ResolvedDriver& driver, const std::string& cwd, Millis now) {
    if (options_.choiceFault == Options::ChoiceFault::ProblemActs && !driver.problem.empty())
        return sup.configure({}, sup.cwd(), options_.table, now, kProblemActsLine);
    return sup.configure(driver.command, cwd, options_.table, now, driver.line, driver.problem);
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
    return std::any_of(slots_.begin(), slots_.end(), [](const auto& t) { return t.second.proc != nullptr; });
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
        *why = "a message to an AI outside Nexus is being sent on the message bus";
        return false;
    }
    for (const auto& [id, t] : slots_) {
        if (t.sup.phase() == Phase::Starting) {
            *why = "session " + std::to_string(id) + "'s driver is starting";
            return false;
        }
    }
    return true;
}

std::vector<SwapSession> Drivers::swapSessions() const {
    std::vector<SwapSession> out;
    for (const auto& [id, t] : slots_) {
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
    std::map<sync::SessionId, Slot> slots;
    for (const SwapSession& s : sessions) {
        if (store_.find(s.id) == nullptr) {
            *why = "the swap record names session " + std::to_string(s.id) + ", which the store does not hold";
            return false;
        }
        Slot slot(Supervisor::adopt(config(s.id, resolve(s.id)), s.sup));
        if (s.process) {
            auto p = std::make_unique<Process>();
            p->pid = s.process->pid;
            p->nativeBus = s.process->nativeBus;
            p->in = s.process->in;
            p->out = s.process->out;
            p->pending = s.process->pending;
            p->closeInput = s.process->closeInput;
            if (!p->reader.restore(s.process->reader)) {
                *why = "session " + std::to_string(s.id) + "'s driver output reader cannot be where the record says";
                return false;
            }
            p->brokenSince = s.process->brokenSince;
            p->broken = s.process->broken;
            p->brokenTold = s.process->brokenTold;
            slot.proc = std::move(p);
        }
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
        const ResolvedDriver r = resolve(id);
        if (r.problem.empty()) {
            unresolved_.erase(id);
        } else {
            markUnresolved(id);
        }
        hub_->setActivity(id, r.problem.empty() && listed(id) ? sync::Activity::Idle : sync::Activity::Down);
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
        t.sup.adoptedFromSwap(options_.retireAtIdle.contains(adoptedHarness(id, t.sup)), !retireAtIdleOf(id));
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
    // A session whose start waited for a read that gives a driver (Supervisor::unresolved) has none to adopt, and
    // the swap record does not carry its problem: this image reads it now, and the read starts it, or leaves it
    // waiting on the problem, read again each second (models/DriverChoice.tla Swap).
    for (auto& [id, t] : slots_) {
        if (t.proc || t.sup.alive() || (t.sup.state().waiting.empty() && t.sup.state().continuationPrompt.empty()))
            continue;
        const ResolvedDriver r = resolve(id);
        if (!run(id, takeRead(t.sup, r, r.cwd, now), now, false)) {
            *why = "the store failed while session " + std::to_string(id) + "'s waiting start was read again";
            return false;
        }
    }
    return true;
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
std::vector<sync::SessionChange> Drivers::changes(const Output& out, const Supervisor& sup, sync::SessionId id) const {
    std::vector<sync::SessionChange> changes;
    for (std::size_t i = 0; i < out.taken; ++i) {
        changes.push_back(sync::takeQueued());
    }
    for (const Effect& e : out.effects) {
        if (hiddenFailure(id, e)) {
            continue;
        }
        sync::EntryRef plain = id != 0 && !e.problemCode.empty() ? plainEntry(id, e) : nullptr;
        changes.push_back(sync::SessionChange{plain ? plain : entry(entryKind(e.what), e.text), {}});
    }
    if (out.durable) {
        changes.push_back(sync::SessionChange{nullptr, {}, sup.state()});
    }
    return changes;
}

// A failure the person is not told in the transcript (server/driver_messages.h MessageShown): a turn cut short (the
// server restarted, the driver went, a message written into it may not have arrived) and every failure of a driver but
// the ones that answer the person's own ask. Each goes to the server log with its cause, so nothing fails silently; a
// failure that breaks the session shows in the state cursor, red until it works again (showOpen).
bool Drivers::hiddenFailure(sync::SessionId id, const Effect& e) const {
    if (shownInTranscript(e)) {
        return false;
    }
    const MessageShown how = e.problemCode.empty() ? MessageShown::Quiet :
        driverMessageShown(driverMessageId(e.problemCode, e.problemCause));
    log(id, std::string(how == MessageShown::Broken ? "failure (session broken)" : "turn cut short") + ": " +
        e.text + (e.problemCause.empty() ? std::string() : " [" + e.problemCode + ": " + e.problemCause + "]"));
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
bool Drivers::showOpen(sync::SessionId id, const Slot& t) {
    const bool open = hub_->setOpen(id, t.sup.gathered());
    // A failure is no transcript item, so the cursor says it: red after a crash or a turn that ended in an error, once
    // the recoveries the window allows are spent (Supervisor::activity, kMaxRecoveries; shownActivity).
    const sync::Activity shown = t.sup.shownActivity();
    const bool activity = hub_->setActivity(id, shown, t.sup.activeAgents());
    const bool credits = hub_->setCredits(id, t.sup.credits());
    return open || activity || credits;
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
        if (o.credential) {
            log(id, "the driver's credential: " + std::string(driver::billingName(o.credential->billing)) +
                (o.credential->plan.empty() ? std::string() : " (" + o.credential->plan + ")"));
        }
        if (!o.startWaits.empty()) log(id, o.startWaits);
        if (o.staleRetired && o.choiceRetired) {
            const Slot& r = slots_.at(id);
            log(id, "driver " + (r.proc ? std::to_string(r.proc->pid) : std::string("(none)")) +
                " retired at idle: it runs " + r.sup.driverLine() + ", and " + aiOf(id) + " has chosen " +
                r.sup.line() + " since; the next start runs that");
        } else if (o.staleRetired) {
            const Slot& r = slots_.at(id);
            log(id, "driver " + (r.proc ? std::to_string(r.proc->pid) : std::string("(none)")) +
                " retired at idle: it runs build " + (swappedFrom_.empty() ? std::string("(none)") : swappedFrom_) +
                ", the server " + (options_.build.empty() ? std::string("(none)") : options_.build));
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
    // A start that waits for a read that gives a driver (Supervisor::unresolved) is read again each second (serve).
    if (slots_.at(id).sup.unresolved()) markUnresolved(id);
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

            auto proc = std::make_unique<Process>();
            std::string why;
            proc->pid = host_->spawn(c.argv, wallEnv(c.argv), &proc->in, &proc->out, &why);
            if (proc->pid < 0) {
                more.push_back(t.sup.exited("could not be started: " + why, now));
                return;
            }
            // Which driver line the AI started on (its choice: docs/driver-protocol.md "Choosing an AI's driver").
            const std::string& line = t.sup.driverLine();
            log(id, "driver " + std::to_string(proc->pid) + " started" +
                (line.empty() ? std::string() : " on " + line) + ": " + c.argv[0]);
            t.proc = std::move(proc);
            return;
        }
        case Command::Kind::Write:
            if (p != nullptr) {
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
void Drivers::readSome(sync::SessionId id, Slot& t, Output& out, Millis now, std::size_t limit) {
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
        const Phase before = t.sup.phase();
        const bool talking = before == Phase::Idle || before == Phase::Working || before == Phase::Stopping;
        if (const auto* query = std::get_if<driver::BusQuery>(&*item.message)) {
            const bool active = p.nativeBus && hub_ && before == Phase::Working && t.sup.state().openTurn == query->turn &&
                query->nonce.size() == 32 && query->nonce.find_first_not_of("0123456789abcdef") == std::string::npos;
            auto result = active ? hub_->busStatus(id, query->action) : std::string{};
            tell(p, driver::encode(driver::BusResult{query->nonce, result, result.empty() ? "Bus status unavailable." : ""}).line, now);
            continue;
        }
        if (const auto* send = std::get_if<driver::BusSend>(&*item.message)) {
            if (p.nativeBus && t.sup.takesBusSend(send->turn)) {
                mail_.push_back({id, p.pid, *send});
            } else {
                tell(p, driver::encode(driver::BusResult{send->nonce, {},
                    "Send from a live Nexus session, after its last turn and not while it is being stopped."}).line, now);
            }
            continue;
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
            driver::ServerInfo info;
            if (options_.secrets) info.features.push_back("secrets");
            if (p.nativeBus) {
                info.features.push_back("native-bus");
                info.features.push_back("bus-status");
            }
            if (!options_.roadmap.empty() && ::access(options_.roadmap.c_str(), X_OK) == 0) info.roadmap = options_.roadmap;
            if (!options_.cairnRoot.empty() && ::access(options_.cairn.c_str(), X_OK) == 0) {
                info.cairn = options_.cairn;
                info.cairnStore = options_.cairnRoot + "/" + std::to_string(id);
            }
            if (!options_.reserveRoot.empty() && ::access(options_.reserve.c_str(), X_OK) == 0) {
                info.toolPrincipal = aiOf(id);
                info.reserve = options_.reserve;
                info.reserveContext = options_.reserveRoot + "/" + std::to_string(id);
            }
            if (::access(options_.toolkit.c_str(), X_OK) == 0) info.toolkit = options_.toolkit;
            if (::access(options_.sandbox.c_str(), X_OK) == 0) info.sandbox = options_.sandbox;
            if (::access(options_.nova.c_str(), X_OK) == 0) info.nova = options_.nova;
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
            if (!info.nova.empty() || !info.sprint.empty() || !info.fleetConfig.empty() || !info.vault.empty() || !info.toolkit.empty() || !info.sandbox.empty() || !info.reserve.empty() || !info.cairn.empty() || !info.roadmap.empty() || !info.features.empty()) tell(p, driver::encode(info).line, now);
        }
    }
}

// The driver's exit, if it has exited: what it wrote before, then the exit.
void Drivers::collect(sync::SessionId id, Slot& t, Output& out, Millis now) {
    Process& p = *t.proc;
    if (!host_->exited(p.pid)) {
        return;
    }
    // What it started in its process group (its harness) goes with it, while its pid, not yet collected, still names
    // the group: a next driver for the session never works beside it.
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
    for (auto& [id, t] : slots_) {
        Output out;
        if (t.proc) {
            if (!holding_) {
                flushInput(*t.proc, now);
            }
            readSome(id, t, out, now, kReadChunk);
        }
        if (t.proc) {
            collect(id, t, out, now);
        }
        if (t.proc && t.proc->brokenSince && !t.proc->brokenTold && now - *t.proc->brokenSince >= kPipeGraceMs) {
            t.proc->brokenTold = true;
            append(out, t.sup.closed(t.proc->broken, now));
        }
        append(out, t.sup.tick(now));
        retireStale(id, t.sup, out, now);
        // A committed checkpoint also requests rotation after a server restart between the quota report and move.
        if (hub_ && out.usageLimit) {
            hub_->reportQuota(out.account, 0, 100);
            // What the hub knows of the account, for the sessions a person switches to it and for the rotation
            // below, which never moves a session to an account known to be out (sync/credit_checks.h).
            if (hub_->reportLimit(out.account, out.limitResetAt) && changed != nullptr) *changed = true;
        }
        if (hub_ && out.answeredOn && hub_->reportAnswered(id, *out.answeredOn) && changed != nullptr) *changed = true;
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
        } else if (showOpen(id, t) && changed != nullptr) {
            *changed = true;    // text that only grew changes nothing durable: it shows as the open entry
        }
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
    // Receiving can start another driver. Finish traversing slots before admitting peer turns.
    for (const auto& send : mail_) {
        auto it = slots_.find(send.session);
        if (!hub_ || it == slots_.end() || !it->second.proc || it->second.proc->pid != send.pid) continue;
        const auto& m = send.message;
        std::string why;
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
        auto sender = slots_.find(send.session);
        if (sender != slots_.end() && sender->second.proc && sender->second.proc->pid == send.pid)
            tell(*sender->second.proc, driver::encode(driver::BusResult{m.nonce, receipt, why}).line, now);
    }
    mail_.clear();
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
        const bool asked = hub_->askSecret(sync::SecretAsker{a.id, a.ask.ask, aiOf(a.id)}, a.ask.account,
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

// The harness an adopted driver runs, which judges whether it reports all its work: the harness of the drivers-file line
// it was started on, which the swap record carries from version 2; from a version 1 record, the provider of the account
// it was started on (an account runs on its provider's harness only). Never what the file says of its AI now, which a
// change of its ai line moves. A driver from a version 1 record started on no account, or on one ais.json no longer
// holds, runs a harness the server cannot know: empty, judged as not reporting its work, kept until its next start
// (models/DriverChoice.tla Accounted).
std::string Drivers::adoptedHarness(sync::SessionId id, const Supervisor& sup) const {
    if (!sup.driverLine().empty() && options_.choiceFault != Options::ChoiceFault::AdoptedGuess)
        return harnessOfLine(sup.driverLine());
    const accounts::Registry* registry = hub_ != nullptr ? hub_->accounts() : nullptr;
    const accounts::Account* held = registry != nullptr && !sup.driverAccount().empty() ?
        registry->account(sup.driverAccount()) : nullptr;
    if (held != nullptr) return held->provider;
    return options_.choiceFault == Options::ChoiceFault::AdoptedGuess ? sessionHarness(id) : std::string();
}

bool Drivers::retireAtIdleOf(sync::SessionId id) const {
    const accounts::Registry* registry = hub_ != nullptr ? hub_->accounts() : nullptr;
    const accounts::AI* ai = registry != nullptr ? registry->aiNamed(aiOf(id)) : nullptr;
    return ai == nullptr || ai->retireAtIdle;
}

std::vector<std::string> Drivers::staleReport() const {
    std::vector<std::string> lines;
    for (const auto& [id, t] : slots_) {
        if (!t.proc || (!t.sup.staleBuild() && !t.sup.choiceMoved() && !t.sup.unresolved())) {
            continue;
        }
        Supervisor judged = t.sup;   // judged now as retireStale judges it, by the line it runs and ais.json
        judge(id, judged);
        std::string why = judged.staleKept();
        if (t.sup.staleBuild() && !t.sup.unresolved() && adoptedHarness(id, t.sup).empty())
            why = "its harness is not known (its AI has no account), so its work may not be reported";
        if (why.empty()) {
            why = waitsForSecret(id) ? "it waits for a secret it asked for" : "it is being retired";
        }
        // What it runs that is not what the AI would start now: the build before a swap, a driver line its AI no
        // longer has chosen (models/DriverChoice.tla Moved), or a line kept while its AI's driver does not read.
        const std::string runs = t.sup.staleBuild()
            ? "runs build " + (swappedFrom_.empty() ? std::string("(none)") : swappedFrom_)
            : "runs driver " + t.sup.driverLine() + (t.sup.unresolved()
                ? std::string(", and its AI's driver does not read now") : ", chosen now " + t.sup.line());
        const std::string harness = t.sup.driverLine().empty() ? sessionHarness(id) : harnessOfLine(t.sup.driverLine());
        lines.push_back("session " + std::to_string(id) + " " + aiOf(id) + " (" + harness + "): driver " +
                        std::to_string(t.proc->pid) + " " + runs + ", kept: " + why);
    }
    return lines;
}

bool Drivers::waitsForSecret(sync::SessionId id) const {
    if (hub_ != nullptr && hub_->secrets().waiting(id)) {
        return true;
    }
    return std::any_of(asks_.begin(), asks_.end(), [id](const Ask& a) { return a.id == id; });
}

void Drivers::judge(sync::SessionId id, Supervisor& sup) const {
    // A driver on a line its AI no longer has chosen is retired as a stale one is: only when its harness reports all
    // its live work (models/DriverChoice.tla reports, Quiet). The harness is the one it runs, the line it was started
    // on: never what the file says of its AI now, which a change of its ai line moves (and never a read of the file).
    if (!sup.staleBuild() && !sup.driverLine().empty())
        sup.setReportsWork(options_.retireAtIdle.contains(options_.choiceFault == Options::ChoiceFault::FileHarness
            ? sessionHarness(id) : harnessOfLine(sup.driverLine())));
    sup.setRetireAtIdle(retireAtIdleOf(id));   // as ais.json says now: a reload changes it
}

void Drivers::retireStale(sync::SessionId id, Supervisor& sup, Output& out, Millis now) const {
    if (!sup.staleBuild() && !sup.choiceMoved()) {
        return;
    }
    judge(id, sup);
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

} // namespace nexus::server
